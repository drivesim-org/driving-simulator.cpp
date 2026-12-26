// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Unit tests & live in-engine QHD (2560x1440) OpenGL ES 3.2 visual verification
 * for the International Border Checkpoints (KPP / Grenzuebergang / Customs) system.
 *
 * Verifies:
 *   1. All 10 real-world European & Eurasian border checkpoints + exact lcc_eurasia parity.
 *   2. Schengen open-flow (40 km/h, barriers up) vs active spot-check (3.5 s).
 *   3. Approach funnel speed advisories (80 -> 60 -> 40 -> 20 km/h -> STOP at booth).
 *   4. Wrong-lane heavy TIR truck detection in PKW car lane.
 *   5. Full external customs/passport inspection flow (5.5 s car, 8.5 s TIR truck),
 *      smooth barrier arm lift 0 deg -> 85 deg, and auto-close after 18 m exit.
 *   6. Illegal border breach detection (down barrier < 45 deg and RED X closed lane).
 *   7. Interactive training/demo KPP + 3D renderer streaming lifecycle (650 m radius).
 *   8. 28-language i18n coverage (EN/DE builtins + all 28 web/lang and i18n-extra JSONs).
 *   9. Optional live in-engine QHD (2560x1440) OpenGL ES 3.2 showcase renders on real
 *      Nordhessen Autobahn A7 terrain, forests, far hills, clouds, real VW Passat B5 GP,
 *      queued TIR trucks & cars, and Border Patrol Passat (pass output dir as argv[1]).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "game/clock.h"
#include "game/game.h"
#include "geo/proj.h"
#include "i18n/index.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/borderkpp.h"
#include "render/expvehicle.h"
#include "render/vehiclestream.h"
#include "sim/borderkpp.h"
#include "physics/vehicle/vehicle.h"

using namespace fs;

namespace {

int failures = 0;

#define CHECK(cond, fmt, ...)                                              \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL [%s:%d]: " fmt "\n", __FILE__, __LINE__,  \
                   ##__VA_ARGS__);                                         \
      failures++;                                                          \
    }                                                                      \
  } while (0)

KppVehicleInput makeVehicleAtLocal(const BorderCheckpoint& cp, double localX, double localZ,
                                   double speed = 0.0, bool isTruck = false, bool isBus = false,
                                   bool lowBeam = true) {
  const auto [wx, wz] = kppLocalToWorld(cp, localX, localZ);
  KppVehicleInput in;
  in.x = wx;
  in.y = cp.y;
  in.z = wz;
  in.yaw = cp.yaw;
  in.speed = speed;
  in.length = isTruck ? 16.5 : isBus ? 12.0 : 4.70;
  in.width = isTruck || isBus ? 2.55 : 1.78;
  in.frontOffset = isTruck ? 3.2 : isBus ? 3.0 : 2.35;
  in.engineRunning = true;
  in.lowBeam = lowBeam;
  in.isTruck = isTruck;
  in.isBus = isBus;
  in.isCar = !isTruck && !isBus;
  return in;
}

void testTenRealCheckpoints() {
  std::printf("1. Verifying 10 real-world European & Eurasian border checkpoints\n");
  BorderKppSystem sys;
  CHECK(sys.checkpoints().size() == 10, "Expected 10 real checkpoints, got %zu", sys.checkpoints().size());

  struct Expected {
    const char* id;
    const char* from;
    const char* to;
    KppKind kind;
  };
  const Expected expected[10] = {
      {"de_pl_swiecko", "DE", "PL", KppKind::SchengenSpotCheck},
      {"de_cz_breitenau", "DE", "CZ", KppKind::SchengenSpotCheck},
      {"de_at_walserberg", "DE", "AT", KppKind::SchengenSpotCheck},
      {"de_ch_basel", "DE", "CH", KppKind::FullCustoms},
      {"de_fr_kehl", "DE", "FR", KppKind::SchengenFree},
      {"de_nl_elten", "DE", "NL", KppKind::SchengenFree},
      {"pl_by_terespol", "PL", "BY", KppKind::FullCustoms},
      {"pl_ua_korczowa", "PL", "UA", KppKind::FullCustoms},
      {"lt_by_medininkai", "LT", "BY", KppKind::FullCustoms},
      {"by_ru_redki", "BY", "RU", KppKind::TransportControl},
  };

  for (const Expected& ex : expected) {
    const BorderCheckpoint* cp = sys.findById(ex.id);
    CHECK(cp != nullptr, "Missing checkpoint '%s'", ex.id);
    if (!cp) continue;
    CHECK(cp->fromCountry == ex.from && cp->toCountry == ex.to,
          "%s country pair mismatch: got %s-%s expected %s-%s",
          ex.id, cp->fromCountry.c_str(), cp->toCountry.c_str(), ex.from, ex.to);
    CHECK(cp->kind == ex.kind, "%s kind mismatch", ex.id);
    const auto [exX, exZ] = lccEurasiaLatLonToWorld(cp->lat, cp->lon);
    const double err = std::hypot(cp->x - exX, cp->z - exZ);
    CHECK(err < 1e-6, "%s lcc_eurasia projection error %.9f m", ex.id, err);
    CHECK(cp->lanes[0].role == KppLaneRole::EuCars &&
              cp->lanes[1].role == KppLaneRole::AllPassports &&
              cp->lanes[2].role == KppLaneRole::Bus &&
              cp->lanes[3].role == KppLaneRole::TirTrucks,
          "%s lane roles invalid", ex.id);
    const auto [wx, wz] = kppLocalToWorld(*cp, -8.25, 14.5);
    const auto [lx, lz] = kppWorldToLocal(*cp, wx, wz);
    CHECK(std::abs(lx - (-8.25)) < 1e-6 && std::abs(lz - 14.5) < 1e-6,
          "%s local<->world roundtrip error (%.6f, %.6f)", ex.id, lx, lz);
  }
}

void testSchengenOpenFlowAndApproachFunnel() {
  std::printf("2. Verifying Schengen open-flow (40 km/h) & approach funnel advisories\n");
  BorderKppSystem sys;
  const BorderCheckpoint* kehl = sys.findById("de_fr_kehl");
  CHECK(kehl != nullptr, "de_fr_kehl must exist");
  if (!kehl) return;
  CHECK(kehl->lanes[0].status == KppLaneStatus::OpenPass, "DE-FR Lane 0 should be OpenPass");
  CHECK(std::abs(kehl->lanes[0].barrierAngle - 85.0) < 1e-6, "DE-FR Lane 0 barrier should start raised at 85 deg");

  bool crossedCountry = false;
  for (double z = 50.0; z >= -22.0; z -= 2.0) {
    const KppStepResult r = sys.update(0.18, makeVehicleAtLocal(*kehl, KppLayout::LANE_X[0], z, 10.55));
    CHECK(!r.justBreached && !r.barrierHit, "Schengen OpenPass should never breach at z=%.1f", z);
    if (z > 2.0) CHECK(r.advisorySpeedKmh == 40.0, "Schengen OpenPass advisory should be 40 km/h (got %.1f)", r.advisorySpeedKmh);
    if (r.enteredNewCountry) {
      crossedCountry = true;
      CHECK(r.newCountryIso == "FR", "Expected new country FR, got %s", r.newCountryIso.c_str());
    }
  }
  CHECK(crossedCountry, "Driving through DE-FR should trigger country handover to FR");

  sys.resetTransientState();
  const BorderCheckpoint* terespol = sys.findById("pl_by_terespol");
  CHECK(terespol != nullptr, "pl_by_terespol must exist");
  if (!terespol) return;

  const auto checkAdv = [&](double z, double expectedKmh) {
    const KppStepResult r = sys.update(0.05, makeVehicleAtLocal(*terespol, KppLayout::LANE_X[0], z, 15.0));
    CHECK(r.nearCheckpoint && std::abs(r.advisorySpeedKmh - expectedKmh) < 1e-6,
          "At z=%.0f m expected advisory %.0f km/h, got %.0f km/h", z, expectedKmh, r.advisorySpeedKmh);
  };
  checkAdv(200.0, 80.0);
  checkAdv(120.0, 60.0);
  checkAdv(55.0, 40.0);
  checkAdv(20.0, 20.0);
  checkAdv(4.0, 0.0);
}

void testWrongLaneTruckDetection() {
  std::printf("3. Verifying wrong-lane detection for 40 t TIR truck in PKW car lane\n");
  BorderKppSystem sys;
  const BorderCheckpoint* basel = sys.findById("de_ch_basel");
  CHECK(basel != nullptr, "de_ch_basel must exist");
  if (!basel) return;

  for (int step = 0; step < 80; step++) {
    const KppStepResult r = sys.update(0.1, makeVehicleAtLocal(*basel, KppLayout::LANE_X[0], 0.5, 0.0, true, false));
    CHECK(r.wrongLane, "TIR truck in PKW car lane must set wrongLane=true");
    CHECK(r.hudKey == "kpp.wrongLane", "Expected kpp.wrongLane HUD key, got '%s'", r.hudKey.c_str());
    CHECK(!r.justCleared, "TIR truck in wrong lane must never clear inspection");
  }
  CHECK(basel->lanes[0].barrierAngle < 1.0, "Barrier must stay down (0 deg) when truck is in wrong lane (got %.1f)",
        basel->lanes[0].barrierAngle);
}

void testInspectionLiftAndAutoClose() {
  std::printf("4. Verifying spot-check (3.5s), full customs car (5.5s), TIR truck (8.5s), lift 0->85 deg & auto-close\n");
  BorderKppSystem sys;

  const BorderCheckpoint* swiecko = sys.findById("de_pl_swiecko");
  CHECK(swiecko != nullptr && swiecko->lanes[1].status == KppLaneStatus::InspectionRequired,
        "DE-PL Lane 1 should require spot-check inspection");
  if (swiecko) {
    bool cleared = false;
    double elapsed = 0.0;
    for (int i = 0; i < 60; i++) {
      const KppStepResult r = sys.update(0.1, makeVehicleAtLocal(*swiecko, KppLayout::LANE_X[1], 0.0, 0.0, false, false, false));
      elapsed += 0.1;
      CHECK(r.lightsWarning, "Entering PL with lowBeam=false should flag lightsWarning");
      if (r.justCleared) {
        cleared = true;
        CHECK(elapsed >= 3.4 && elapsed <= 3.7, "Schengen spot-check should clear at ~3.5 s (cleared at %.2f s)", elapsed);
        break;
      }
      CHECK(r.state == KppInspectionState::Inspecting && r.hudKey == "kpp.checking",
            "Expected Inspecting/kpp.checking at t=%.1f s", elapsed);
    }
    CHECK(cleared, "Schengen spot-check must clear cleanly");
  }

  sys.resetTransientState();
  const BorderCheckpoint* terespol = sys.findById("pl_by_terespol");
  CHECK(terespol != nullptr, "pl_by_terespol must exist");
  if (terespol) {
    bool cleared = false;
    double elapsed = 0.0;
    for (int i = 0; i < 80; i++) {
      const KppStepResult r = sys.update(0.1, makeVehicleAtLocal(*terespol, KppLayout::LANE_X[0], 0.2, 0.0, false, false, true));
      elapsed += 0.1;
      if (r.justCleared) {
        cleared = true;
        CHECK(elapsed >= 5.4 && elapsed <= 5.7, "Full external car customs should clear at ~5.5 s (got %.2f s)", elapsed);
        break;
      }
    }
    CHECK(cleared, "PL-BY car customs must clear");
    double prevAngle = terespol->lanes[0].barrierAngle;
    bool sawMidLift = false;
    for (int i = 0; i < 20; i++) {
      sys.update(0.1, makeVehicleAtLocal(*terespol, KppLayout::LANE_X[0], 0.2, 0.0));
      const double a = terespol->lanes[0].barrierAngle;
      CHECK(a >= prevAngle - 1e-6, "Barrier angle must increase monotonically during lift");
      if (a > 15.0 && a < 70.0) sawMidLift = true;
      prevAngle = a;
    }
    CHECK(sawMidLift, "Barrier should animate smoothly through intermediate angles");
    CHECK(std::abs(terespol->lanes[0].barrierAngle - 85.0) < 0.1,
          "Barrier must reach 85 deg open (got %.2f)", terespol->lanes[0].barrierAngle);

    bool crossedBy = false;
    for (double z = 0.0; z >= -20.0; z -= 1.0) {
      const KppStepResult r = sys.update(0.1, makeVehicleAtLocal(*terespol, KppLayout::LANE_X[0], z, 8.0));
      CHECK(!r.justBreached && !r.barrierHit, "Cleared transit must not breach at z=%.1f", z);
      if (r.enteredNewCountry && r.newCountryIso == "BY") crossedBy = true;
    }
    CHECK(crossedBy, "Exiting Terespol/Brest must hand over active country to BY");
    for (int i = 0; i < 22; i++) {
      sys.update(0.1, makeVehicleAtLocal(*terespol, KppLayout::LANE_X[0], -21.0, 10.0));
    }
    CHECK(terespol->lanes[0].barrierAngle < 0.1,
          "Barrier must smoothly lower back to 0 deg after 18 m exit (got %.2f)", terespol->lanes[0].barrierAngle);

    sys.resetTransientState();
    bool tirCleared = false;
    double tirElapsed = 0.0;
    for (int i = 0; i < 110; i++) {
      const KppStepResult r = sys.update(0.1, makeVehicleAtLocal(*terespol, KppLayout::LANE_X[3], 0.0, 0.0, true, false, true));
      tirElapsed += 0.1;
      CHECK(!r.wrongLane, "TIR truck in Lane 3 must be accepted as valid lane");
      if (r.justCleared) {
        tirCleared = true;
        CHECK(tirElapsed >= 8.4 && tirElapsed <= 8.7, "TIR cargo manifest inspection should clear at ~8.5 s (got %.2f s)", tirElapsed);
        break;
      }
    }
    CHECK(tirCleared, "TIR truck in Lane 3 must clear after 8.5 s");
  }
}

void testIllegalBorderBreach() {
  std::printf("5. Verifying illegal breach (down barrier < 45 deg & RED X closed lane)\n");
  BorderKppSystem sys;

  const BorderCheckpoint* basel = sys.findById("de_ch_basel");
  CHECK(basel != nullptr, "de_ch_basel must exist");
  if (basel) {
    bool breached = false;
    bool hit = false;
    for (double z = 12.0; z >= -7.0; z -= 1.0) {
      const KppStepResult r = sys.update(0.08, makeVehicleAtLocal(*basel, KppLayout::LANE_X[0], z, 14.0));
      if (r.justBreached) {
        breached = true;
        CHECK(r.hudKey == "kpp.breach", "Breach must emit kpp.breach HUD key");
      }
      if (r.barrierHit) {
        hit = true;
        CHECK(r.barrierHitSpeed >= 10.0, "Barrier hit speed should reflect impact speed (got %.1f)", r.barrierHitSpeed);
      }
    }
    CHECK(breached, "Driving past lowered barrier must trigger justBreached");
    CHECK(hit, "Driving into lowered barrier must trigger physical barrierHit");
    CHECK(basel->lanes[0].alarmTimer > 5.0, "Breach must activate roof alarm beacon timer (got %.1f)", basel->lanes[0].alarmTimer);
  }

  sys.resetTransientState();
  const BorderCheckpoint* korczowa = sys.findById("pl_ua_korczowa");
  CHECK(korczowa != nullptr && korczowa->lanes[2].status == KppLaneStatus::Closed,
        "PL-UA Lane 2 must default to Closed (RED X)");
  if (korczowa) {
    bool closedBreach = false;
    for (double z = 8.0; z >= -2.0; z -= 1.0) {
      const KppStepResult r = sys.update(0.08, makeVehicleAtLocal(*korczowa, KppLayout::LANE_X[2], z, 9.0));
      if (r.justBreached) closedBreach = true;
    }
    CHECK(closedBreach, "Entering a RED X closed lane must trigger illegal border breach");
    CHECK(korczowa->lanes[2].alarmTimer > 5.0, "Closed lane breach must flash roof alarm beacon");
  }
}

void testDemoAndRendererStreaming() {
  std::printf("6. Verifying interactive demo KPP & 3D renderer streaming (650 m radius)\n");
  BorderKppSystem sys;
  const int demoIdx = sys.placeDemoCheckpoint(1200.0, 215.0, -850.0, 0.35, "de_pl_swiecko", KppKind::FullCustoms);
  CHECK(demoIdx >= 10 && sys.checkpoints()[static_cast<size_t>(demoIdx)].isDemo, "Demo checkpoint must be placed");
  sys.setLaneStatus(static_cast<size_t>(demoIdx), 0, KppLaneStatus::InspectionRequired);
  sys.setLaneStatus(static_cast<size_t>(demoIdx), 1, KppLaneStatus::InspectionRequired);
  sys.setLaneStatus(static_cast<size_t>(demoIdx), 2, KppLaneStatus::Closed);
  sys.setLaneStatus(static_cast<size_t>(demoIdx), 3, KppLaneStatus::InspectionRequired);

  BorderKppRenderer view;
  view.update(sys, 1200.0 + 1500.0, -850.0, 0.0);
  CHECK(view.activeSiteCount() == 0, "Renderer must instantiate 0 sites beyond 650 m (got %zu)", view.activeSiteCount());

  view.update(sys, 1200.0 + 100.0, -850.0, 1.0);
  CHECK(view.activeSiteCount() == 1 && view.isSiteActive("kpp_demo"), "Demo KPP must stream in within 650 m");
  CHECK(view.laneMatrixGreen("kpp_demo", 0), "Lane 0 matrix must show Green arrow");
  CHECK(view.laneMatrixGreen("kpp_demo", 1), "Lane 1 matrix must show Green arrow");
  CHECK(!view.laneMatrixGreen("kpp_demo", 2), "Closed Lane 2 matrix must show Red X");
  CHECK(view.laneMatrixGreen("kpp_demo", 3), "Lane 3 matrix must show Green arrow");
  CHECK(std::abs(view.barrierPivotRad("kpp_demo", 0)) < 1e-4, "Lowered barrier pivot rotation.z should be 0 rad");

  const BorderCheckpoint& demo = sys.checkpoints()[static_cast<size_t>(demoIdx)];
  for (int i = 0; i < 65; i++) {
    sys.update(0.1, makeVehicleAtLocal(demo, KppLayout::LANE_X[0], 0.0, 0.0));
  }
  view.update(sys, 1200.0, -850.0, 8.0);
  const double expectedRad = sys.checkpoints()[static_cast<size_t>(demoIdx)].lanes[0].barrierAngle * (3.14159265358979323846 / 180.0);
  CHECK(expectedRad > 0.4, "Barrier should be lifting/lifted after clearance (got %.3f rad)", expectedRad);
  CHECK(std::abs(view.barrierPivotRad("kpp_demo", 0) - expectedRad) < 1e-4,
        "Renderer barrierPivot->rotation.z must match lane.barrierAngle exactly");

  view.update(sys, 1200.0 + 900.0, -850.0, 9.0);
  CHECK(view.activeSiteCount() == 0, "Renderer must unload site cleanly beyond drop radius (got %zu)", view.activeSiteCount());
}

void testI18nCoverage() {
  std::printf("7. Verifying 28-language KPP i18n keys\n");
  const char* keys[] = {
      "kpp.approach", "kpp.stop", "kpp.checking", "kpp.cleared",
      "kpp.wrongLane", "kpp.breach", "v.borderBreach.title", "v.borderBreach.why",
  };
  for (const char* k : keys) {
    const std::string en = tr(k, "en", {{"name", "Terespol / Brest"}, {"from", "PL"}, {"to", "BY"}, {"speed", 40}, {"sec", 5}});
    const std::string de = tr(k, "de", {{"name", "Terespol / Brest"}, {"from", "PL"}, {"to", "BY"}, {"speed", 40}, {"sec", 5}});
    CHECK(!en.empty() && en != k, "Missing EN builtin translation for '%s'", k);
    CHECK(!de.empty() && de != k, "Missing DE builtin translation for '%s'", k);
  }
  const std::vector<std::string> langs = {
      "ar", "bg", "bn", "cs", "de", "el", "en", "es", "fa", "fr", "hi", "hr", "hu", "id",
      "it", "ja", "ko", "nl", "pl", "pt", "ro", "ru", "sq", "tr", "uk", "ur", "vi", "zh",
  };
  for (const std::string& lc : langs) {
    for (const std::string dir : {"web/lang/", "i18n-extra/"}) {
      const std::string path = dir + lc + ".json";
      std::ifstream in(path);
      CHECK(in.good(), "Cannot open %s", path.c_str());
      if (!in.good()) continue;
      std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      for (const char* k : keys) {
        const std::string needle = std::string("\"") + k + "\"";
        CHECK(content.find(needle) != std::string::npos, "%s missing key %s", path.c_str(), k);
      }
    }
  }
}

void renderLiveInEngineQhdShowcase(const std::string& outDir) {
  std::printf("8. Rendering live in-engine QHD (2560x1440) OpenGL ES 3.2 KPP showcase on real Nordhessen Autobahn A7 into %s\n",
              outDir.c_str());
  std::filesystem::create_directories(outDir);
  constexpr int W = 2560;
  constexpr int H = 1440;

  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  const std::string webDir = "/home/user/Documents/driving-simulator.cpp/web/";
  const std::string glbDir = "/home/user/Documents/driving-simulator.blend/docs/game_assets";
  CHECK(std::filesystem::exists(mapDir + "map.json"), "Real Nordhessen map required at %s", mapDir.c_str());
  if (!std::filesystem::exists(mapDir + "map.json")) return;

  if (std::filesystem::exists(glbDir + "/passat3bg_lod0.glb")) {
    VehicleStream::get().setLocalDir(glbDir);
    expvehicle::setEnabled(true);
  }

  plat::native::mount(plat::locationBase(), webDir);
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(W, H, 1);
  plat::native::setLanguages({"de"});
  if (!plat::gl::createContext("borderkpp_live_qhd", W, H)) {
    std::fprintf(stderr, "FAIL: Could not create OpenGL ES 3.2 context\n");
    failures++;
    return;
  }

  // Real straight flat Autobahn A7 dual-carriageway corridor surrounded by dense Nordhessen forests & hills!
  const double kppX = 4856.8;
  const double kppZ = 6598.9;
  const double kppYaw = 0.302;  // Heading NNW along A7 (~17.3 deg west of north)
  const double spawnYawDeg = kppYaw * (180.0 / 3.14159265358979323846);

  char query[256];
  std::snprintf(query, sizeof query, "?start=free&vehicle=car&quality=ultra&mirrors=off&traffic=0&at=%.2f,%.2f,%.2f",
                kppX, kppZ, spawnYawDeg);

  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams(query)));
  game.looping = false;
  game.settings.daylight = "fixed";
  game.settings.weather = "clear";
  game.applySettings();

  double now = plat::nowMs();
  const auto tick = [&](int frames) {
    for (int i = 0; i < frames; i++) {
      plat::native::pump();
      now += 1000.0 / 30.0;
      game.frame(now);
    }
  };

  // Wait until drive state is active AND all surrounding Nordhessen tiles, trees, grass & FarTerrain settle!
  for (int i = 0; i < 4000 && game.state != "drive"; i++) tick(1);
  CHECK(game.state == "drive", "Game failed to enter drive state (got '%s')", game.state.c_str());
  if (game.state != "drive") return;
  for (int i = 0; i < 360 && !game.app.tiles->settled(); i++) tick(1);
  tick(24);

  const double kppY = game.groundHeight(kppX, kppZ);
  CHECK(std::isfinite(kppY), "Autobahn groundHeight must be finite at (%.1f, %.1f)", kppX, kppZ);
  const double baseY = std::isfinite(kppY) ? kppY : 219.1;

  // Place our full 4-lane Border Checkpoint directly onto the real Autobahn A7!
  const int demoIdx = game.borderKpp->placeDemoCheckpoint(kppX, baseY, kppZ, kppYaw, "de_pl_swiecko", KppKind::FullCustoms);
  game.borderKpp->setLaneStatus(static_cast<size_t>(demoIdx), 0, KppLaneStatus::InspectionRequired);
  game.borderKpp->setLaneStatus(static_cast<size_t>(demoIdx), 1, KppLaneStatus::InspectionRequired);
  game.borderKpp->setLaneStatus(static_cast<size_t>(demoIdx), 2, KppLaneStatus::Closed);
  game.borderKpp->setLaneStatus(static_cast<size_t>(demoIdx), 3, KppLaneStatus::InspectionRequired);

  const BorderCheckpoint& cpRef = game.borderKpp->checkpoints()[static_cast<size_t>(demoIdx)];

  // Populate realistic queued waiting Blender GLB vehicles in adjacent KPP lanes (TIR trucks + cars)!
  auto queueGroup = make<Group>();
  queueGroup->position.set(kppX, baseY + 0.03, kppZ);
  queueGroup->rotation.y = kppYaw;
  const auto placeQueuedGlb = [&](const std::string& id, double lx, double lz, double yawOff = 0.0) {
    std::array<double, 6> box{0, 0, 0, 0, 0, 0};
    gltf::BuiltHierarchy h = VehicleStream::get().instantiate(id, ModelLod::Full, nullptr, nullptr, &box);
    if (!h.root) return;
    h.root->position.set(lx, -box[1], lz);
    h.root->rotation.y = yawOff;
    queueGroup->add(h.root);
  };
  // Lane 3 (LKW / TIR / WAAGE): Articulated TIR Semi-Truck queued at booth + 26t cargo truck on the LKW-Waage weighbridge!
  placeQueuedGlb("semi_tractor", KppLayout::LANE_X[3], 1.2);
  placeQueuedGlb("semi_trailer", KppLayout::LANE_X[3], 10.6);
  placeQueuedGlb("box_truck_26t", KppLayout::LANE_X[3], 23.0);
  // Lane 1 (ALL PASSPORTS): Queued Audi A4 Avant at booth + BMW E39 + VW Golf IV in queue!
  placeQueuedGlb("a4avant", KppLayout::LANE_X[1], 0.8);
  placeQueuedGlb("e39", KppLayout::LANE_X[1], 8.6);
  placeQueuedGlb("golf4", KppLayout::LANE_X[1], 16.5);
  // Secondary left inspection bay: VW T4 van under secondary customs check!
  placeQueuedGlb("t4", -19.2, 7.2, 0.08);
  game.app.scene->add(queueGroup);

  const auto aimDevCamLocal = [&](double camLx, double camLy, double camLz,
                                  double tgtLx, double tgtLy, double tgtLz, double fovDeg) {
    const auto [cwx, cwz] = kppLocalToWorld(cpRef, camLx, camLz);
    const auto [twx, twz] = kppLocalToWorld(cpRef, tgtLx, tgtLz);
    const double dx = twx - cwx;
    const double dy = (baseY + tgtLy) - (baseY + camLy);
    const double dz = twz - cwz;
    const double horiz = std::hypot(dx, dz);
    game.cameraMode = "dev";
    game.devFov = fovDeg;
    game.free.pos.set(cwx, baseY + camLy, cwz);
    game.free.yaw = std::atan2(-dx, -dz);
    game.free.pitch = std::atan2(dy, std::max(1e-6, horiz));
  };

  const auto placePlayerAtLocal = [&](double lx, double lz, bool lowBeam) {
    const auto [px, pz] = kppLocalToWorld(cpRef, lx, lz);
    game.vehicle->teleport(px, baseY + 0.06, pz, kppYaw);
    game.vehicle->resetDrivetrain(true);
    game.input->c.handbrake = 1.0;
    game.input->c.brake = 1.0;
    game.input->c.throttle = 0.0;
    game.input->c.lowBeam = lowBeam;
  };

  // --- Shot 1: Wide 3/4 Autobahn Approach View (DE <-> PL, daylight, real forest/hills horizon) ---
  placePlayerAtLocal(KppLayout::LANE_X[0], 11.8, true);
  // Position camera elevated behind the approach gantry/funnel so gantry, rumble strips, Passat, TIR trucks,
  // Border Patrol Passat, Customs Terminal, weighbridge, floodlights, fence, and real forested hills all frame cleanly!
  aimDevCamLocal(-12.5, 5.2, 46.5, 1.8, 3.0, 2.0, 48.0);
  tick(14);
  {
    const std::string p1 = outDir + "/kpp_approach_qhd.png";
    CHECK(plat::gl::savePng(p1, W, H), "Failed to write %s", p1.c_str());
  }

  // --- Shot 2: Close-Up at Inspection Booth Window — Passat stopped, barrier lifting (55 deg) & Green GO lamp! ---
  placePlayerAtLocal(KppLayout::LANE_X[0], 0.35, true);
  {
    BorderCheckpoint& cpMut = game.borderKpp->checkpoints()[static_cast<size_t>(demoIdx)];
    cpMut.lanes[0].barrierCleared = true;
    cpMut.lanes[0].barrierAngle = 55.0;
    cpMut.lanes[0].targetBarrierAngle = 55.0;
  }
  // Keep barrier frozen right at mid-lift (55 deg) while rendering close-up frame!
  aimDevCamLocal(-3.6, 2.35, 10.2, -8.3, 1.9, -3.5, 45.0);
  tick(4);
  {
    // Re-pin exact 55 deg mid-lift right before final capture frame.
    BorderCheckpoint& cpMut = game.borderKpp->checkpoints()[static_cast<size_t>(demoIdx)];
    cpMut.lanes[0].barrierAngle = 55.0;
    cpMut.lanes[0].targetBarrierAngle = 55.0;
    tick(1);
    const std::string p2 = outDir + "/kpp_inspection_lift_qhd.png";
    CHECK(plat::gl::savePng(p2, W, H), "Failed to write %s", p2.c_str());
  }

  // --- Shot 3: Golden-Hour / Dusk Full External Schengen Customs (Terespol / Brest PL <-> BY) ---
  // Shows illuminated Customs Terminal windows, canopy LED strips, 14.5 m floodlight masts, glowing LKW-Waage LED,
  // parked Border Patrol Passat with blue beacons, Belarusian speed board, waving flags, and raised 85 deg barrier!
  const int extIdx = game.borderKpp->placeDemoCheckpoint(kppX, baseY, kppZ, kppYaw, "pl_by_terespol", KppKind::FullCustoms);
  {
    BorderCheckpoint& cpExt = game.borderKpp->checkpoints()[static_cast<size_t>(extIdx)];
    cpExt.lanes[0].barrierCleared = true;
    cpExt.lanes[0].barrierAngle = 85.0;
    cpExt.lanes[0].targetBarrierAngle = 85.0;
  }
  game.settings.daylight = "clock";
  // 1 Dec 2026 14:42 UTC (~15:42 CET): dramatic low golden-hour / dusk sky in Kassel!
  gameClock.set(1796083200000.0 + 14.70 * 3600000.0);
  game.clockJumped();
  placePlayerAtLocal(KppLayout::LANE_X[0], 1.2, true);
  aimDevCamLocal(17.2, 6.4, 31.5, -1.2, 3.2, 1.0, 48.0);
  tick(10);
  {
    const std::string p3 = outDir + "/kpp_terespol_dusk_qhd.png";
    CHECK(plat::gl::savePng(p3, W, H), "Failed to write %s", p3.c_str());
  }

  game.app.scene->remove(queueGroup);
}

}  // namespace

int main(int argc, char** argv) {
  testTenRealCheckpoints();
  testSchengenOpenFlowAndApproachFunnel();
  testWrongLaneTruckDetection();
  testInspectionLiftAndAutoClose();
  testIllegalBorderBreach();
  testDemoAndRendererStreaming();
  testI18nCoverage();

  if (argc > 1 && argv[1] && argv[1][0] != '\0') {
    renderLiveInEngineQhdShowcase(argv[1]);
  }

  if (failures > 0) {
    std::printf("FAILED: %d check(s)\n", failures);
    return 1;
  }
  std::printf("OK: all Border Checkpoints (KPP) simulation, renderer, and 28-language i18n checks passed!\n");
  return 0;
}
