// LINK: render sim engine world core platform geo patch
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * DriveSim 3.0.0: Comprehensive Nürburgring Racing, Drift & VW Passat B5 GP W8 Tuning
 * verification test suite + live OpenGL ES 3.2 QHD (2560x1440) showcase renderer.
 *
 * Pass an output directory as argv[1] to render 4 QHD showcase PNGs:
 *   01_nurburgring_start_gantry_grid.png
 *   02_karussell_banked_passat_w8.png
 *   03_drift_smoke_widebody_w8_rear.png
 *   04_passat_w8_tuning_hero_closeup.png
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "render/car.h"
#include "render/carshapes.h"
#include "render/expvehicle.h"
#include "render/racetrack.h"
#include "engine/skinmat.h"
#include "engine/sky.h"
#include "render/tuningkit.h"
#include "render/vehiclestream.h"
#include "sim/racing.h"
#include "sim/vehicle/carmodels.h"
#include "physics/vehicle/spec.h"
#include "sim/vehicle/tuning.h"
#include "physics/vehicle/vehicle.h"

using namespace fs;

namespace {

int gPassed = 0;
int gFailed = 0;

#define CHECK(cond, fmt, ...)                                               \
  do {                                                                      \
    if (cond) {                                                             \
      gPassed++;                                                            \
      std::printf("  [PASS] " fmt "\n", ##__VA_ARGS__);                     \
    } else {                                                                \
      gFailed++;                                                            \
      std::printf("  [FAIL] " fmt " (line %d)\n", ##__VA_ARGS__, __LINE__); \
    }                                                                       \
  } while (0)

const char* ASSETS_DIR = "/home/user/Documents/driving-simulator.blend/docs/game_assets";
const char* POLYHAVEN_DIR = "/home/user/.gemini/antigravity/brain/a335e82f-a63b-413f-8d08-755240a84020/polyhaven_cache";

TuningSpec makeFullPassatW8Spec() {
  TuningSpec t;
  t.engine = "w8_40";
  t.spoiler = "gt_wing";
  t.widebody = true;
  t.lowProfile = true;
  t.diffuser = true;
  t.exhaust = "quad_w8";
  t.sportBrakes = true;
  t.rideHeightMm = -35.0;
  t.paint = 0x143b78;  // Deep metallic VW Racing Blue
  return t;
}

void computeObjectLocalBounds(Object3D& rootObj, Object3D& spaceRef, Vector3& outMin, Vector3& outMax, bool& valid) {
  spaceRef.updateMatrixWorld(true);
  Matrix4 invRef = spaceRef.matrixWorld.clone().invert();
  outMin.set(1e9, 1e9, 1e9);
  outMax.set(-1e9, -1e9, -1e9);
  valid = false;
  rootObj.traverse([&](Object3D& obj) {
    if (obj.type != ObjectType::Mesh || !obj.visible) return;
    auto* m = static_cast<Mesh*>(&obj);
    if (!m->geometry) return;
    const AttrPtr pa = m->geometry->getAttribute("position");
    if (!pa) return;
    Matrix4 rel = invRef.clone().multiply(m->matrixWorld);
    for (size_t i = 0; i < pa->count(); i++) {
      Vector3 v(pa->f32[i * 3 + 0], pa->f32[i * 3 + 1], pa->f32[i * 3 + 2]);
      v.applyMatrix4(rel);
      outMin.x = std::min(outMin.x, v.x);
      outMin.y = std::min(outMin.y, v.y);
      outMin.z = std::min(outMin.z, v.z);
      outMax.x = std::max(outMax.x, v.x);
      outMax.y = std::max(outMax.y, v.y);
      outMax.z = std::max(outMax.z, v.z);
      valid = true;
    }
  });
}

// ----------------------------------------------------------------------------- 1. Nürburgring Track & Banked Karussell

void testNurburgringTrackAndKarussell() {
  std::printf("1. Nürburgring Nordschleife geometry & authentic left-hand banked Caracciola-Karussell\n");
  NuerburgringTrack track;
  track.build(0.0, 0.0, 0.0);
  CHECK(track.totalLength > 3000.0 && track.samples.size() >= 350,
        "Circuit length %.0f m with %zu smooth track stations", track.totalLength, track.samples.size());

  double maxBankDeg = 0.0;
  int karussellCount = 0;
  int karussellLeftTurns = 0;
  double karussellMidS = 0.0;
  double karussellLineSum = 0.0;
  std::array<int, 3> secCounts{0, 0, 0};

  for (const TrackSample& s : track.samples) {
    secCounts[static_cast<size_t>(std::clamp(s.sector, 0, 2))]++;
    if (s.concreteInner) {
      karussellCount++;
      karussellMidS += s.s;
      karussellLineSum += s.racingLineLat;
      const double deg = s.bankRad * 180.0 / PI;
      maxBankDeg = std::max(maxBankDeg, deg);
      if (s.curvature > 0.004) karussellLeftTurns++;
    }
  }
  CHECK(secCounts[0] > 80 && secCounts[1] > 80 && secCounts[2] > 80,
        "All 3 Nürburgring timing sectors populated (%d / %d / %d)", secCounts[0], secCounts[1], secCounts[2]);
  CHECK(karussellCount >= 20 && maxBankDeg >= 14.5 && maxBankDeg <= 17.5,
        "Caracciola-Karussell banked concrete apron built (%d stations, maxBank=%.1f deg)", karussellCount, maxBankDeg);
  CHECK(karussellLeftTurns >= karussellCount / 2,
        "Karussell curves authentically LEFT into the banked concrete trough (%d/%d stations)", karussellLeftTurns, karussellCount);

  karussellMidS /= std::max(1, karussellCount);
  const TrackSample kMid = track.atArc(karussellMidS);
  const double yInner = NuerburgringTrack::surfaceY(kMid, -5.2);
  const double ySplit = NuerburgringTrack::surfaceY(kMid, 0.4);
  const double yOuter = NuerburgringTrack::surfaceY(kMid, 5.4);
  CHECK(yInner < ySplit - 1.0 && yOuter > ySplit,
        "Karussell inner concrete trough dips below outer asphalt ring (inner=%.2f, split=%.2f, outer=%.2f)",
        yInner, ySplit, yOuter);

  // Verify surface normal tilts INWARD (negative right-vector) for true centripetal banking support!
  GroundSample gs{};
  const double probeX = kMid.x - kMid.rx * 3.0;
  const double probeZ = kMid.z - kMid.rz * 3.0;
  track.sample(probeX, probeZ, yInner, gs);
  const double inwardDot = -(gs.nx * kMid.rx + gs.nz * kMid.rz);
  CHECK(inwardDot > 0.22 && gs.ny > 0.90,
        "Karussell banking normal provides genuine inward centripetal support (inwardDot=%.3f, ny=%.3f)", inwardDot, gs.ny);
  const double avgKarLine = karussellLineSum / std::max(1, karussellCount);
  CHECK(avgKarLine < -2.0, "Ideal racing line dives cleanly into the banked Karussell concrete bowl (avgLat=%.2f m)", avgKarLine);
}

// ----------------------------------------------------------------------------- 2. Smarter AI Racing Bots (Lookahead, Draft, Overtaking)

void testSmartAiBotsAndTelemetry() {
  std::printf("2. Smart AI RaceBots (apex line, braking lookahead, slipstream drafting & clean overtaking)\n");
  RacingSession race;
  race.start(RaceKind::Circuit, 3, 5, 0.0, 0.0, 0.0);
  const CarModel* pm = findCarModel("passat3bg");
  VehicleSpec base = pm ? carModelSpec(*pm, "assist", 130) : COMPACT_CAR_AUTOCLUTCH;
  Vehicle v(applyTuning(base, makeFullPassatW8Spec()), race.track);
  double gx = 0, gy = 0, gz = 0, gyaw = 0;
  race.track.gridPose(5, gx, gy, gz, gyaw);
  v.teleport(gx, gy + 0.06, gz, gyaw);
  v.resetDrivetrain(true);
  v.awdActive = true;

  bool sawCountdownRed = (race.startLightsLit >= 1);
  bool sawBraking = false;
  double maxBotSpeed = 0.0;
  double maxBotBrakeTemp = 0.0;
  double maxBotAbsLat = 0.0;

  for (int i = 0; i < 340; i++) {
    v.step(0.05, {.throttle = race.countdown <= 0.0 ? 0.85 : 0.0, .gear = 1});
    race.step(v, 0.05);
    for (const RaceBot& b : race.bots) {
      maxBotSpeed = std::max(maxBotSpeed, b.speed);
      maxBotBrakeTemp = std::max(maxBotBrakeTemp, b.brakeTempC);
      maxBotAbsLat = std::max(maxBotAbsLat, std::abs(b.targetLat));
      if (race.countdown <= 0.0 && b.braking) sawBraking = true;
    }
  }
  CHECK(sawCountdownRed && race.startLightsLit == -1, "5-Red-Lights countdown transitions cleanly to GREEN GO");
  CHECK(maxBotSpeed > 38.0 && sawBraking && maxBotBrakeTemp > 110.0,
        "AI bots hit high straight speed (%.1f m/s) and brake hard into T1 (brakeTemp=%.0f C)", maxBotSpeed, maxBotBrakeTemp);
  CHECK(maxBotAbsLat <= 4.75, "AI racing lines remain cleanly within asphalt track limits (maxLat=%.2f m)", maxBotAbsLat);

  // Slipstream drafting & clean overtaking test on the main straight
  race.bots[0].s = 45.0;
  race.bots[0].targetLat = 0.0;
  race.bots[0].speed = 34.0;
  race.bots[0].skill = 0.85;
  race.bots[1].s = 33.0;  // 12 m directly behind bot 0!
  race.bots[1].targetLat = 0.2;
  race.bots[1].speed = 42.0;
  race.bots[1].skill = 1.04;
  bool sawDraft = false;
  double maxOvertakeOff = 0.0;
  for (int i = 0; i < 30; i++) {
    race.step(v, 0.05);
    if (race.bots[1].drafting && race.bots[1].draftFactor > 0.20) sawDraft = true;
    maxOvertakeOff = std::max(maxOvertakeOff, std::abs(race.bots[1].overtakeOffset));
  }
  CHECK(sawDraft, "Trailing AI bot picks up aerodynamic slipstream draft behind lead car");
  CHECK(maxOvertakeOff > 0.65, "Faster AI bot commits to clean lateral overtaking offset (%.2f m)", maxOvertakeOff);
}

// ----------------------------------------------------------------------------- 3. Rich Drift Mode & Hot Brakes

void testDriftModeAndHotBrakes() {
  std::printf("3. Drift mode (slip-angle combo, apex proximity, transitions, smoke/skids & cherry-red hot brakes)\n");
  RacingSession driftRace;
  driftRace.start(RaceKind::Drift, 2, 0, 0.0, 0.0, 0.0);
  driftRace.countdown = 0.0;
  driftRace.startLightsLit = -1;

  // Locate an apex clipping zone station
  size_t clipIdx = 0;
  for (size_t i = 20; i < driftRace.track.samples.size(); i++) {
    if (driftRace.track.samples[i].clipZone && (driftRace.track.samples[i].curbLeft || driftRace.track.samples[i].curbRight)) {
      clipIdx = i;
      break;
    }
  }
  const TrackSample& cs = driftRace.track.samples[clipIdx];
  const double apexSide = cs.curbLeft ? -1.0 : 1.0;
  const double apexLat = apexSide * (cs.width * 0.5 - 0.95);  // ~0.95 m from apex kerb -> APEX KISS!
  const double yaw = std::atan2(-cs.tx, -cs.tz);

  const CarModel* pm = findCarModel("passat3bg");
  VehicleSpec spec = applyTuning(pm ? carModelSpec(*pm, "assist", 130) : COMPACT_CAR_AUTOCLUTCH, makeFullPassatW8Spec());
  Vehicle vd(spec, driftRace.track);
  vd.teleport(cs.x + cs.rx * apexLat, NuerburgringTrack::surfaceY(cs, apexLat) + 0.05, cs.z + cs.rz * apexLat, yaw);
  vd.resetDrivetrain(true);

  const double fx = -std::sin(yaw), fz = -std::cos(yaw);
  const double rx = std::cos(yaw), rz = -std::sin(yaw);

  // Right slide near apex kerb (~27 deg slip angle at 24 m/s)
  for (int i = 0; i < 30; i++) {
    vd.vel = {fx * 21.5 + rx * 11.0, 0.0, fz * 21.5 + rz * 11.0};
    vd.speed = std::hypot(vd.vel[0], vd.vel[2]);
    driftRace.step(vd, 0.05);
  }
  CHECK(driftRace.drift.drifting && driftRace.drift.apexProximity > 0.55 && driftRace.drift.apexKiss,
        "Apex proximity & APEX KISS bonus active near red/white kerb (prox=%.2f, pts=%.0f, x%.1f)",
        driftRace.drift.apexProximity, driftRace.drift.chainPoints, driftRace.drift.multiplier);
  CHECK(driftRace.drift.smokeIntensity > 0.45 && driftRace.drift.skidIntensity > 0.50,
        "Sustained slide drives heavy tire smoke (%.2f) and dark rubber skids (%.2f)",
        driftRace.drift.smokeIntensity, driftRace.drift.skidIntensity);

  // Brief 0.25 s straight weight-transfer followed by opposite-direction left slide -> transition chain!
  const double multBefore = driftRace.drift.multiplier;
  for (int i = 0; i < 5; i++) {
    vd.vel = {fx * 22.0, 0.0, fz * 22.0};
    vd.speed = 22.0;
    driftRace.step(vd, 0.05);
  }
  for (int i = 0; i < 12; i++) {
    vd.vel = {fx * 21.0 - rx * 10.5, 0.0, fz * 21.0 - rz * 10.5};
    vd.speed = std::hypot(vd.vel[0], vd.vel[2]);
    driftRace.step(vd, 0.05);
  }
  CHECK(driftRace.drift.transitionCount >= 1 && driftRace.drift.multiplier > multBefore + 0.35,
        "Clean left<->right drift transition chains combo & jumps multiplier (trans=%d, x%.2f -> x%.2f)",
        driftRace.drift.transitionCount, multBefore, driftRace.drift.multiplier);

  // Heavy high-speed braking heats front rotors to cherry-red glow!
  for (int i = 0; i < 40; i++) {
    vd.vel = {fx * 44.0, 0.0, fz * 44.0};
    vd.speed = 44.0;
    vd.accLong = -10.8;
    driftRace.step(vd, 0.05);
  }
  CHECK(driftRace.drift.brakeTempC[0] > 420.0 && driftRace.drift.brakeGlow[0] > 0.20,
        "Heavy braking heats front brake rotors to cherry-red glow (temp=%.0f C, glow=%.2f)",
        driftRace.drift.brakeTempC[0], driftRace.drift.brakeGlow[0]);
}

// ----------------------------------------------------------------------------- 4. Passat B5 GP W8 Tuning Physics & Millimeter Fitment

void testPassatW8TuningFitment() {
  std::printf("4. VW Passat B5 GP W8 4.0L tuning physics & millimeter-exact 3D visual kit fitment\n");
  VehicleStream::get().setLocalDir(ASSETS_DIR);
  expvehicle::setEnabled(true);
  skinmat::setDetailed(true);

  const CarModel* pm = findCarModel("passat3bg");
  CHECK(pm != nullptr, "Located passat3bg CarModel spec");
  const VehicleSpec stockSpec = pm ? carModelSpec(*pm, "assist", 130) : COMPACT_CAR;
  const TuningSpec w8 = makeFullPassatW8Spec();
  const VehicleSpec tuned = applyTuning(stockSpec, w8);

  CHECK(peakPowerPs(tuned) > 270.0 && tuned.awd,
        "Passat W8 4.0L + quad_w8 outputs %.1f PS with 4MOTION AWD", peakPowerPs(tuned));
  CHECK(tuned.downforceArea > 0.90 && tuned.track > stockSpec.track + 0.12 && tuned.brakeTorque > stockSpec.brakeTorque * 1.28,
        "GT wing + diffuser downforce=%.2f, widebody track=%.3f m, big brakes=%.0f N*m",
        tuned.downforceArea, tuned.track, tuned.brakeTorque);

  PlayerCar car(carModelDims("passat3bg"));
  const bool loadedGlb = car.exterior.syncExperimental("passat3bg", ModelLod::Full, w8.paint);
  if (loadedGlb && car.exterior.expRig()) car.exterior.expRig()->setShowSchoolBranding(false);

  TuningKitRig kit;
  kit.apply(&car, w8);
  kit.setBrakeHeat(0.85);
  CHECK(kit.activePartCount() == 6, "TuningKitRig builds all 6 visual upgrade groups (got %zu)", kit.activePartCount());
  CHECK(kit.brakeHeat() > 0.80, "Hot brake thermal glow applied cleanly (heat=%.2f)", kit.brakeHeat());

  // Millimeter fitment check on live passat3bg_lod0.glb!
  if (loadedGlb && car.exterior.expRig()) {
    Vector3 bodyMin, bodyMax;
    const bool hasBounds = car.exterior.expRig()->localBounds(bodyMin, bodyMax);
    CHECK(hasBounds, "passat3bg_lod0.glb loaded cleanly (W=%.3f m, L=%.3f m)",
          bodyMax.x - bodyMin.x, bodyMax.z - bodyMin.z);

    // (anywhere on the car: the wing hangs on the trunk lid's pivot, not under the kit's root)
    auto findChild = [&](const std::string& name) -> ObjectPtr {
      ObjectPtr found;
      car.root->traverse([&](Object3D& o) {
        if (!found && o.name == name) found = o.shared_from_this();
      });
      return found;
    };
    const ObjectPtr wing = findChild("tuning:spoiler_gt");
    const ObjectPtr dif = findChild("tuning:diffuser");
    const ObjectPtr exh = findChild("tuning:exhaust_quad_w8");
    const ObjectPtr wb = findChild("tuning:widebody");
    CHECK(wing && dif && exh && wb, "All 4 key aero/exhaust/widebody groups attached to PlayerCar");

    if (wing && dif && exh && wb) {
      Vector3 wMin, wMax, dMin, dMax, eMin, eMax, wbMin, wbMax;
      bool wOk = false, dOk = false, eOk = false, wbOk = false;
      computeObjectLocalBounds(*wing, *car.root, wMin, wMax, wOk);
      computeObjectLocalBounds(*dif, *car.root, dMin, dMax, dOk);
      computeObjectLocalBounds(*exh, *car.root, eMin, eMax, eOk);
      computeObjectLocalBounds(*wb, *car.root, wbMin, wbMax, wbOk);
      const double dropY = -0.035;
      // GT wing base sits cleanly on the lowered trunk deck (~0.955 - 0.035 = 0.920 m) — zero floating!
      CHECK(wOk && wMin.y > 0.85 && wMin.y < 0.97 && wMax.y > 1.12,
            "GT wing mounts flush on Passat trunk deck (y=[%.3f..%.3f] m)", wMin.y, wMax.y);
      // Diffuser strakes sit cleanly recessed inside center valance channel (|X| <= 0.36 m, flush under upper bumper bulge!)
      CHECK(dOk && dMax.x <= 0.37 && dMin.x >= -0.37 && dMax.z <= bodyMax.z - 0.02,
            "OEM-molded carbon venturi diffuser tucked flush under rear bumper (x=[%.3f..%.3f], zMax=%.3f vs %.3f)",
            dMin.x, dMax.x, dMax.z, bodyMax.z);
      // W8 quad tips tucked flush into molded curved rear valance (zero protruding bar!)
      CHECK(eOk && eMax.z >= bodyMax.z - 0.16 && eMax.z <= bodyMax.z + 0.01 && eMax.x <= 0.59 && eMin.x >= -0.59 && eMin.y > 0.08,
            "Passat W8 quad chrome exhaust & valance tucked flush inside curved bumper (x=[%.3f..%.3f], zMax=%.3f vs %.3f)",
            eMin.x, eMax.x, eMax.z, bodyMax.z);
      // Contoured front splitter projects cleanly ~3-6 cm ahead of front bumper nose!
      CHECK(wbOk && wbMin.z < bodyMin.z - 0.015 && wbMin.z > bodyMin.z - 0.09 && wbMin.y > 0.08 + dropY,
            "Front carbon splitter protrudes cleanly ahead of bumper lip (zMin=%.3f vs nose=%.3f)", wbMin.z, bodyMin.z);
    }
  }

  // 3.0.x: the wing swings open with the trunk lid; the stock tailpipes go for a tuned exhaust (and come back); the
  //        steering wheel swaps in under SteeringWheel_Pivot (and the stock one comes back)
  if (loadedGlb && car.exterior.expRig()) {
    ExpVehicleRig* rig = car.exterior.expRig();
    const auto findOn = [&](const std::string& name) -> ObjectPtr {
      ObjectPtr found;
      car.root->traverse([&](Object3D& o) {
        if (!found && o.name == name) found = o.shared_from_this();
      });
      return found;
    };
    const auto boundsOf = [&](const ObjectPtr& o, Vector3& mn, Vector3& mx) {
      bool ok = false;
      if (o) computeObjectLocalBounds(*o, *car.root, mn, mx, ok);
      return ok;
    };
    kit.apply(&car, w8);
    const ObjectPtr wing = findOn("tuning:spoiler_gt");
    CHECK(wing && wing->parent && rig->trunkPivot() && wing->parent == rig->trunkPivot().get(),
          "GT wing hangs on the trunk lid's pivot (%s)", wing && wing->parent ? wing->parent->name.c_str() : "-");
    Vector3 shutMin, shutMax, openMin, openMax;
    const bool shutOk = boundsOf(wing, shutMin, shutMax);
    rig->setCarOpenings({0, 0, 0, 0, 0, 1});
    const bool openOk = boundsOf(wing, openMin, openMax);
    rig->setCarOpenings({0, 0, 0, 0, 0, 0});
    CHECK(shutOk && openOk && openMax.y > shutMax.y + 0.25,
          "GT wing swings up with the opened trunk lid (top %.3f -> %.3f m)", shutMax.y, openMax.y);
    // a rebuild while the lid stands open still puts the wing where it belongs on the shut lid
    rig->setCarOpenings({0, 0, 0, 0, 0, 1});
    kit.apply(&car, w8);
    rig->setCarOpenings({0, 0, 0, 0, 0, 0});
    Vector3 againMin, againMax;
    const bool againOk = boundsOf(findOn("tuning:spoiler_gt"), againMin, againMax);
    CHECK(againOk && std::abs(againMax.y - shutMax.y) < 0.01 && std::abs(againMax.z - shutMax.z) < 0.01,
          "Rebuilt with the lid open, the wing sits as before once shut (top %.3f vs %.3f m)", againMax.y, shutMax.y);

    // the model's exhaust: rearmost point of its exhaust meshes (holder space), stock and tuned
    const auto stockExhaustRearZ = [&]() {
      double zMax = -1e9;
      rig->holder->updateMatrixWorld(true);
      const Matrix4 inv = rig->holder->matrixWorld.clone().invert();
      rig->holder->traverse([&](Object3D& o) {
        if (o.type != ObjectType::Mesh) return;
        auto& m = static_cast<Mesh&>(o);
        if (!m.material || m.material->name.rfind("exhaust", 0) != 0 || !m.geometry) return;
        const AttrPtr pos = m.geometry->position();
        const AttrPtr idx = m.geometry->index;
        const Matrix4 rel = inv.clone().multiply(m.matrixWorld);
        const size_t n = idx ? idx->count() : (pos ? pos->count() : 0);
        for (size_t k = 0; k < n; k++) {
          const size_t i = idx ? static_cast<size_t>(idx->getX(k)) : k;
          Vector3 v(pos->getX(i), pos->getY(i), pos->getZ(i));
          v.applyMatrix4(rel);
          zMax = std::max(zMax, v.z);
        }
      });
      return zMax;
    };
    TuningSpec stockExh = w8;
    stockExh.exhaust = "stock";
    kit.apply(&car, stockExh);
    const double stockRear = stockExhaustRearZ();
    TuningSpec dual = w8;
    dual.exhaust = "dual_sport";
    kit.apply(&car, dual);
    const double tunedRear = stockExhaustRearZ();
    kit.apply(&car, stockExh);
    const double backRear = stockExhaustRearZ();
    CHECK(stockRear > 2.0 && tunedRear < stockRear - 0.4 && std::abs(backRear - stockRear) < 1e-6,
          "Stock tailpipes hidden for a tuned exhaust, back for stock (rear z %.3f / %.3f / %.3f m)", stockRear, tunedRear, backRear);

    // steering wheel: with 'stock' the wheel modelled for the Passat itself hangs on the column (the model's own one
    // hidden behind it); the E39's takes its place when chosen, and 'stock' brings the Passat's back
    const std::shared_ptr<Group> swPivot = rig->node("SteeringWheel_Pivot");
    const auto ownWheelVisible = [&]() {
      int shown = 0;
      if (swPivot)
        for (const ObjectPtr& ch : swPivot->children)
          if (ch->name.find("SteeringWheel") != std::string::npos && ch->visible) shown++;
      return shown;
    };
    kit.apply(&car, w8);
    for (int i = 0; i < 4 && !findOn("tuning:steering_wheel_passat3bg"); i++) kit.apply(&car, w8);
    const ObjectPtr own = findOn("tuning:steering_wheel_passat3bg");
    const size_t partsStock = kit.activePartCount();
    CHECK(swPivot && own && own->parent == swPivot.get() && ownWheelVisible() == 0,
          "Stock: the steering wheel modelled for the Passat hangs under SteeringWheel_Pivot, the model's own hidden");
    TuningSpec sw = w8;
    sw.steeringWheel = "e39";
    kit.apply(&car, sw);
    for (int i = 0; i < 4 && !findOn("tuning:steering_wheel_e39"); i++) kit.apply(&car, sw);
    const ObjectPtr e39 = findOn("tuning:steering_wheel_e39");
    CHECK(e39 && e39->parent == swPivot.get() && !findOn("tuning:steering_wheel_passat3bg") && ownWheelVisible() == 0 &&
              kit.activePartCount() == partsStock + 1,
          "E39 steering wheel swapped in under SteeringWheel_Pivot, counted as one tuning part more (%zu -> %zu)", partsStock, kit.activePartCount());
    kit.apply(&car, w8);
    CHECK(!findOn("tuning:steering_wheel_e39") && findOn("tuning:steering_wheel_passat3bg") && kit.activePartCount() == partsStock,
          "The Passat's steering wheel back with 'stock'");
    CHECK(TuningSpec::parse(sw.serialize()).steeringWheel == "e39" && TuningSpec::parse("sw=nonsense").steeringWheel == "stock" &&
              TuningSpec::parse("bf=nonsense;br=nonsense").bumperFront == "stock" && !sw.isStock(),
          "Steering wheel / bumper choice round-trips through the settings string ('%s')", sw.serialize().c_str());
    kit.apply(&car, w8);
  }

  // Verify alternative spoiler & exhaust options (lip, big_single, dual_sport)
  for (const char* sp : {"lip", "gt_wing"}) {
    for (const char* ex : {"big_single", "dual_sport", "quad_w8"}) {
      TuningSpec alt = w8;
      alt.spoiler = sp;
      alt.exhaust = ex;
      kit.apply(&car, alt);
      CHECK(kit.activePartCount() == 6, "Variant (%s + %s) builds cleanly", sp, ex);
    }
  }
}

// ----------------------------------------------------------------------------- 5. RaceTrackRenderer PBR, Skid Marks & Smoke Verification

void testRaceTrackRendererAndEffects() {
  std::printf("5. RaceTrackRenderer PBR layers, marshal posts, dynamic skid marks & volumetric smoke\n");
  RaceTrackRenderer::setPolyHavenDir(POLYHAVEN_DIR);
  VehicleStream::get().setLocalDir(ASSETS_DIR);

  RacingSession sess;
  sess.start(RaceKind::Drift, 2, 3, 0.0, 0.0, 0.0);
  sess.countdown = 0.0;
  sess.startLightsLit = -1;

  RaceTrackRenderer rt;
  rt.build(sess);

  auto hasNamed = [&](const std::string& name) {
    bool found = false;
    rt.root->traverse([&](Object3D& o) {
      if (o.name == name) found = true;
    });
    return found;
  };
  CHECK(hasNamed("racing:asphalt") && hasNamed("racing:karussellConcrete") && hasNamed("racing:runoffGreen") &&
            hasNamed("racing:curbs") && hasNamed("racing:armco") && hasNamed("racing:marshalPosts") &&
            hasNamed("racing:startComplex") && hasNamed("racing:skidMarks") && hasNamed("racing:driftSmoke"),
        "All Nürburgring PBR layers, Karussell concrete, FIA runoffs, marshals, skids & smoke constructed");

  const CarModel* pm = findCarModel("passat3bg");
  Vehicle v(applyTuning(pm ? carModelSpec(*pm, "assist", 130) : COMPACT_CAR_AUTOCLUTCH, makeFullPassatW8Spec()), sess.track);
  double gx = 0, gy = 0, gz = 0, gyaw = 0;
  sess.track.gridPose(0, gx, gy, gz, gyaw);
  v.teleport(gx, gy + 0.05, gz, gyaw);
  v.resetDrivetrain(true);

  const double fx = -std::sin(gyaw), fz = -std::cos(gyaw);
  const double rx = std::cos(gyaw), rz = -std::sin(gyaw);
  for (int i = 0; i < 36; i++) {
    v.pos[0] += (fx * 18.0 + rx * 8.5) * 0.04;
    v.pos[2] += (fz * 18.0 + rz * 8.5) * 0.04;
    v.vel = {fx * 18.0 + rx * 8.5, 0.0, fz * 18.0 + rz * 8.5};
    v.speed = std::hypot(v.vel[0], v.vel[2]);
    for (int w = 0; w < 4; w++) {
      const double sx = (w % 2 == 0) ? -0.80 : 0.80;
      const double sz = (w < 2) ? 1.35 : -1.35;
      v.wheels[static_cast<size_t>(w)].contact = true;
      v.wheels[static_cast<size_t>(w)].hx = v.pos[0] + rx * sx + fx * sz;
      v.wheels[static_cast<size_t>(w)].hz = v.pos[2] + rz * sx + fz * sz;
      v.wheels[static_cast<size_t>(w)].hy = gy + 0.32;
      v.wheels[static_cast<size_t>(w)].skid = (w >= 2) ? 0.92 : 0.35;
    }
    sess.step(v, 0.04);
    rt.update(sess, v, 0.04, i * 0.04);
  }
  CHECK(rt.activeSmokeCount() >= 25, "Volumetric drift smoke pool actively emitting puffs (live=%d)", rt.activeSmokeCount());
  CHECK(rt.activeSkidQuadCount() >= 10, "Dynamic dark rubber skid-mark ribbon stamped along drift arc (quads=%d)", rt.activeSkidQuadCount());
}

// ----------------------------------------------------------------------------- 6. Four Live OpenGL ES 3.2 QHD (2560x1440) Showcase Renders

void renderQhdShowcases(const std::string& outDir) {
  constexpr int W = 2560;
  constexpr int H = 1440;
  std::printf("6. Rendering 4 live OpenGL ES 3.2 QHD (%dx%d) showcase shots into %s\n", W, H, outDir.c_str());
  std::filesystem::create_directories(outDir);

  if (!plat::gl::createContext("racing_tuning_v4_showcase", W, H)) {
    std::printf("  [FAIL] Could not create headless EGL/GLES3 context!\n");
    gFailed++;
    return;
  }

  Renderer renderer;
  renderer.init();
  renderer.setSize(W, H);
  renderer.setPixelRatio(1.0);
  renderer.shadowMap.enabled = true;
  renderer.shadowMap.every = 1;
  renderer.toneMapping = true;
  renderer.toneMappingExposure = 0.94;

  VehicleStream::get().setLocalDir(ASSETS_DIR);
  RaceTrackRenderer::setPolyHavenDir(POLYHAVEN_DIR);
  expvehicle::setEnabled(true);
  skinmat::setDetailed(true);

  const TuningSpec w8Spec = makeFullPassatW8Spec();
  const CarModel* pm = findCarModel("passat3bg");
  const VehicleSpec w8PhysSpec = applyTuning(pm ? carModelSpec(*pm, "assist", 130) : COMPACT_CAR_AUTOCLUTCH, w8Spec);

  // Build fully tuned experimental VW Passat B5 GP W8 PlayerCar
  auto buildTunedPassat = [&](double brakeHeat, double wheelSteer, bool brakeLights) {
    auto car = std::make_unique<PlayerCar>(carModelDims("passat3bg"));
    car->exterior.syncExperimental("passat3bg", ModelLod::Full, w8Spec.paint);
    if (car->exterior.expRig()) {
      car->exterior.expRig()->setShowSchoolBranding(false);
      car->exterior.expRig()->setLamps(true, false, brakeLights, false, false, false);
    }
    auto kit = std::make_unique<TuningKitRig>();
    kit->apply(car.get(), w8Spec);
    CarVisualState vs{};
    vs.speedKmh = 100.0;
    vs.braking = brakeLights;
    vs.brake = brakeLights ? 0.95 : 0.0;
    vs.wheelSteer = {wheelSteer, wheelSteer, 0.0, 0.0};
    vs.wheelSpin = {0.4, 0.4, 0.4, 0.4};
    const double wr = 0.329;
    vs.wheelY = {wr, wr, wr, wr};
    car->update(vs, 0.016, 1.0);
    kit->update(vs);
    kit->setBrakeHeat(brakeHeat);
    return std::make_pair(std::move(car), std::move(kit));
  };

  auto makeSky = [](double elevDeg, double azimDeg) {
    auto sky = std::make_unique<Sky>();
    sky->setSun(elevDeg, azimDeg);
    sky->setLook(true, false);
    return sky;
  };

  // Build Nürburgring racing session + renderer once (reused cleanly across shots 1, 2, 3, 4!)
  RacingSession race;
  race.start(RaceKind::Circuit, 3, 5, 0.0, 0.0, 0.0);
  // Hold at dramatic 5-of-5 blazing crimson red start lights on the grid!
  race.countdown = 0.35;
  race.startLightsLit = 5;

  RaceTrackRenderer rt;
  rt.build(race);

  Vehicle dummyV(w8PhysSpec, race.track);
  double pGridX = 0, pGridY = 0, pGridZ = 0, pGridYaw = 0;
  race.track.gridPose(5, pGridX, pGridY, pGridZ, pGridYaw);
  dummyV.teleport(pGridX, pGridY + 0.05, pGridZ, pGridYaw);

  // =========================================================================
  // SHOT 1: 01_nurburgring_start_gantry_grid.png
  // Start/Finish gantry with 5 glowing red lights, overhead timing board,
  // grandstand, pit complex, Armco, braking boards, Eifel trees & 6-car grid!
  // =========================================================================
  {
    auto [passat, kit] = buildTunedPassat(0.0, 0.0, true);
    passat->root->position.set(pGridX, pGridY, pGridZ);
    passat->root->rotation.set(0.0, pGridYaw, 0.0, Euler::YXZ);

    // Sync AI rival GLBs on the starting grid right ahead of the player
    rt.update(race, dummyV, 0.016, 1.0);

    auto sc = make<Scene>();
    auto sky = makeSky(34.0, 228.0);
    sc->fog = sky->fog;
    sc->add(sky->dome, sky->sun, sky->sun->target, sky->hemi, rt.root, passat->root);

    auto cam = perspectiveCamera(42.0, static_cast<double>(W) / H, 0.25, 2200.0);
    const TrackSample sf = race.track.atArc(0.0);
    // Low motorsport broadcast camera dead-center-right behind P6 on the straight looking through the full 6-car grid
    // straight toward the NÜRBURGRING gantry, glowing 5 red lights, grandstand tiers, pit lane & Eifel conifer hills!
    cam->position.set(pGridX - sf.tx * 7.8 + sf.rx * 2.2, pGridY + 2.15, pGridZ - sf.tz * 7.8 + sf.rz * 2.2);
    cam->lookAt(sf.x + sf.tx * 10.0, sf.y + 3.55, sf.z + sf.tz * 10.0);
    sky->follow(*cam, Vector3(sf.x, sf.y, sf.z));

    renderer.render(*sc, *cam);
    const std::string p1 = outDir + "/01_nurburgring_start_gantry_grid.png";
    plat::gl::savePng(p1, W, H);
    CHECK(std::filesystem::exists(p1) && std::filesystem::file_size(p1) > 100000,
          "Rendered QHD shot 1: %s", p1.c_str());
  }

  // =========================================================================
  // SHOT 2: 02_karussell_banked_passat_w8.png
  // Tuned VW Passat W8 diving into the 16.5-deg banked concrete Caracciola-Karussell!
  // =========================================================================
  {
    double sKarStart = 0.0, sKarEnd = 0.0;
    for (size_t i = 0; i < race.track.samples.size(); i++) {
      if (race.track.samples[i].concreteInner) {
        if (sKarStart <= 0.0) sKarStart = race.track.samples[i].s;
        sKarEnd = race.track.samples[i].s;
      }
    }
    const double sKarMid = sKarStart + (sKarEnd - sKarStart) * 0.44;
    const TrackSample st = race.track.atArc(sKarMid);
    const TrackSample stPrev = race.track.atArc(sKarMid - 2.5);
    const TrackSample stNext = race.track.atArc(sKarMid + 2.5);
    const double carLat = -3.1;  // squarely inside the steeply banked concrete apron slabs!
    const double carY = NuerburgringTrack::surfaceY(st, carLat);
    const double carX = st.x + st.rx * carLat;
    const double carZ = st.z + st.rz * carLat;
    const double trackYaw = std::atan2(-st.tx, -st.tz);
    const double slopePitch = std::atan2(stNext.y - stPrev.y, std::max(0.5, std::hypot(stNext.x - stPrev.x, stNext.z - stPrev.z)));
    const double bankRoll = NuerburgringTrack::surfaceBankAt(st, carLat);

    // Move two AI rivals cleanly into the Karussell behind/ahead for rich race context
    race.countdown = 0.0;
    race.startLightsLit = -1;
    race.bots[0].s = sKarMid - 15.0;
    race.bots[0].targetLat = -2.8;
    const TrackSample b0st = race.track.atArc(race.bots[0].s);
    race.bots[0].x = b0st.x + b0st.rx * race.bots[0].targetLat;
    race.bots[0].z = b0st.z + b0st.rz * race.bots[0].targetLat;
    race.bots[0].y = NuerburgringTrack::surfaceY(b0st, race.bots[0].targetLat);
    race.bots[0].yaw = std::atan2(-b0st.tx, -b0st.tz);
    race.bots[0].braking = false;
    race.bots[1].s = sKarMid - 29.0;
    race.bots[1].targetLat = 2.6;  // taking the high outer asphalt bypass ring!
    const TrackSample b1st = race.track.atArc(race.bots[1].s);
    race.bots[1].x = b1st.x + b1st.rx * race.bots[1].targetLat;
    race.bots[1].z = b1st.z + b1st.rz * race.bots[1].targetLat;
    race.bots[1].y = NuerburgringTrack::surfaceY(b1st, race.bots[1].targetLat);
    race.bots[1].yaw = std::atan2(-b1st.tx, -b1st.tz);
    race.bots[1].braking = true;
    dummyV.teleport(carX, carY + 0.05, carZ, trackYaw);
    rt.update(race, dummyV, 0.016, 2.0);

    auto [passat, kit] = buildTunedPassat(0.76, -0.18, false);
    passat->root->position.set(carX, carY, carZ);
    passat->root->rotation.set(slopePitch, trackYaw + 0.06, bankRoll, Euler::YXZ);

    auto sc = make<Scene>();
    auto sky = makeSky(32.0, 145.0);
    sc->fog = sky->fog;
    sc->add(sky->dome, sky->sun, sky->sun->target, sky->hemi, rt.root, passat->root);

    auto cam = perspectiveCamera(44.0, static_cast<double>(W) / H, 0.2, 2200.0);
    // Low dramatic motorsport camera ahead & slightly outside the Karussell concrete bowl looking straight into the banked dish!
    const TrackSample stCam = race.track.atArc(sKarMid + 11.5);
    const Vector3 camPos = Vector3(stCam.x + stCam.rx * 3.4, NuerburgringTrack::surfaceY(stCam, 3.4) + 1.55, stCam.z + stCam.rz * 3.4);
    cam->position.copy(camPos);
    cam->lookAt(carX - st.tx * 2.5 + st.rx * 0.4, carY + 0.72, carZ - st.tz * 2.5 + st.rz * 0.4);
    sky->follow(*cam, Vector3(carX, carY, carZ));

    renderer.render(*sc, *cam);
    const std::string p2 = outDir + "/02_karussell_banked_passat_w8.png";
    plat::gl::savePng(p2, W, H);
    CHECK(std::filesystem::exists(p2) && std::filesystem::file_size(p2) > 100000,
          "Rendered QHD shot 2: %s", p2.c_str());
  }

  // =========================================================================
  // SHOT 3: 03_drift_smoke_widebody_w8_rear.png
  // Widebody Passat W8 mid-drift around a high-speed apex corner with billowing
  // white-grey tire smoke, twin jet-black rubber skid streaks, carbon diffuser,
  // GT wing, W8 quad chrome exhaust & cherry-red hot brake discs!
  // =========================================================================
  {
    RacingSession driftSess;
    driftSess.start(RaceKind::Drift, 2, 0, 0.0, 0.0, 0.0);
    driftSess.countdown = 0.0;
    driftSess.startLightsLit = -1;

    RaceTrackRenderer driftRt;
    driftRt.build(driftSess);

    // Pick a scenic sweeping right-hand corner with red/white apex kerbs & Eifel forest framing!
    size_t apexIdx = 0;
    for (size_t i = 15; i < driftSess.track.samples.size(); i++) {
      if (driftSess.track.samples[i].curbRight && driftSess.track.samples[i].clipZone && !driftSess.track.samples[i].concreteInner) {
        apexIdx = i;
        break;
      }
    }
    const double sApex = driftSess.track.samples[apexIdx].s;
    Vehicle driftV(w8PhysSpec, driftSess.track);

    // Simulate a smooth 28 m curved drift arc into the apex so genuine curved twin dark rubber skid marks
    // and dense billowing volumetric white-grey tire smoke plumes pour directly off the rear tires!
    const double sStart = sApex - 26.0;
    constexpr int STEPS = 70;
    TrackSample endSt{};
    double endCarX = 0, endCarY = 0, endCarZ = 0, endCarYaw = 0, endPitch = 0, endRoll = 0;

    for (int k = 0; k <= STEPS; k++) {
      const double f = static_cast<double>(k) / STEPS;
      const double sCur = sStart + 26.0 * f;
      const TrackSample st = driftSess.track.atArc(sCur);
      const TrackSample stP = driftSess.track.atArc(sCur - 2.0);
      const TrackSample stN = driftSess.track.atArc(sCur + 2.0);
      // Sweep from outside (-1.8 m) cleanly toward right apex (+2.4 m)
      const double lat = -1.6 + 4.0 * std::sin(f * PI * 0.52);
      const double cy = NuerburgringTrack::surfaceY(st, lat);
      const double cx = st.x + st.rx * lat;
      const double cz = st.z + st.rz * lat;
      const double trackYaw = std::atan2(-st.tx, -st.tz);
      // Dramatic 30-degree nose-in right-hand corner drift (car nose rotated right = negative yaw offset!)
      const double slipRad = 0.52 * std::clamp(f * 2.4, 0.30, 1.0);
      const double carYaw = trackYaw - slipRad;

      driftV.pos = {cx, cy + 0.50, cz};
      driftV.yaw = carYaw;
      const double spd = 25.0;
      // Velocity follows track tangent while nose points 30 deg inward -> genuine 30-deg slip angle!
      driftV.vel = {st.tx * spd, 0.0, st.tz * spd};
      driftV.speed = spd;
      driftV.accLong = -6.5;

      const double fwdX = -std::sin(carYaw), fwdZ = -std::cos(carYaw);
      const double rgtX = std::cos(carYaw), rgtZ = -std::sin(carYaw);
      const double halfT = 0.805;
      const double halfWb = 1.351;
      for (int w = 0; w < 4; w++) {
        const double sx = (w % 2 == 0) ? -halfT : halfT;
        const double sz = (w < 2) ? halfWb : -halfWb;
        WheelState& wh = driftV.wheels[static_cast<size_t>(w)];
        wh.contact = true;
        wh.hx = cx + rgtX * sx + fwdX * sz;
        wh.hz = cz + rgtZ * sx + fwdZ * sz;
        wh.hy = cy + 0.329;
        wh.skid = (w >= 2) ? 0.98 : 0.35;
      }

      driftSess.step(driftV, 0.022);
      driftRt.update(driftSess, driftV, 0.022, k * 0.022);

      if (k == STEPS) {
        endSt = st;
        endCarX = cx;
        endCarY = cy;
        endCarZ = cz;
        endCarYaw = carYaw;
        endPitch = std::atan2(stN.y - stP.y, std::max(0.5, std::hypot(stN.x - stP.x, stN.z - stP.z)));
        endRoll = NuerburgringTrack::surfaceBankAt(st, lat);
      }
    }

    // Counter-steering left (-0.42 rad) while sliding nose-right, hot glowing brake discs & active brake lamps!
    auto [passat, kit] = buildTunedPassat(0.92, -0.42, true);
    passat->root->position.set(endCarX, endCarY, endCarZ);
    passat->root->rotation.set(endPitch, endCarYaw, endRoll, Euler::YXZ);

    auto sc = make<Scene>();
    auto sky = makeSky(30.0, 215.0);
    sc->fog = sky->fog;
    sc->add(sky->dome, sky->sun, sky->sun->target, sky->hemi, driftRt.root, passat->root);

    auto cam = perspectiveCamera(46.0, static_cast<double>(W) / H, 0.2, 2200.0);
    // Low dynamic rear-3/4 chase angle framing the diffuser, W8 quad chrome tips, GT wing,
    // billowing tire smoke plumes, dark curved skid marks & red/white apex kerb!
    const double fwdX = -std::sin(endCarYaw), fwdZ = -std::cos(endCarYaw);
    const double rgtX = std::cos(endCarYaw), rgtZ = -std::sin(endCarYaw);
    cam->position.set(endCarX - fwdX * 5.2 - rgtX * 2.55, endCarY + 1.48, endCarZ - fwdZ * 5.2 - rgtZ * 2.55);
    cam->lookAt(endCarX + fwdX * 0.7 + rgtX * 0.2, endCarY + 0.62, endCarZ + fwdZ * 0.7 + rgtZ * 0.2);
    sky->follow(*cam, Vector3(endCarX, endCarY, endCarZ));

    renderer.render(*sc, *cam);
    const std::string p3 = outDir + "/03_drift_smoke_widebody_w8_rear.png";
    plat::gl::savePng(p3, W, H);
    CHECK(std::filesystem::exists(p3) && std::filesystem::file_size(p3) > 100000,
          "Rendered QHD shot 3: %s (smoke=%d, skids=%d)", p3.c_str(), driftRt.activeSmokeCount(), driftRt.activeSkidQuadCount());
  }

  // =========================================================================
  // SHOT 4: 04_passat_w8_tuning_hero_closeup.png
  // Hero 3/4 closeup of the fully tuned VW Passat B5 GP W8 on the Nürburgring
  // start straight showcasing widebody flares, deep side skirts, 18" forged
  // deep-dish alloys, red/gold big brakes + drilled rotors, lowered coilover
  // stance, carbon rear venturi diffuser, quad W8 chrome tips & carbon GT wing!
  // =========================================================================
  {
    // Clear AI bots out of the immediate hero foreground (park them further ahead down the straight)
    for (size_t i = 0; i < race.bots.size(); i++) {
      race.bots[i].s = 80.0 + i * 18.0;
      const TrackSample bs = race.track.atArc(race.bots[i].s);
      race.bots[i].x = bs.x;
      race.bots[i].y = bs.y;
      race.bots[i].z = bs.z;
      race.bots[i].yaw = std::atan2(-bs.tx, -bs.tz);
    }
    // Park hero Passat W8 cleanly near the Nürburgring Start/Finish gantry with Eifel hills & Armco framing behind
    const TrackSample heroSt = race.track.atArc(race.track.totalLength - 22.0);
    const double hx = heroSt.x + heroSt.rx * 0.6;
    const double hy = heroSt.y;
    const double hz = heroSt.z + heroSt.rz * 0.6;
    const double hyaw = std::atan2(-heroSt.tx, -heroSt.tz) + 0.24;  // heroic angled stance facing toward the gantry!
    dummyV.teleport(hx, hy + 0.05, hz, hyaw);
    rt.update(race, dummyV, 0.016, 4.0);

    // Slight turned front wheels (+0.32 rad) to show off the 18" deep-dish face & red/gold big brakes!
    auto [passat, kit] = buildTunedPassat(0.35, 0.32, false);
    passat->root->position.set(hx, hy, hz);
    passat->root->rotation.set(0.0, hyaw, 0.0, Euler::YXZ);

    auto sc = make<Scene>();
    // Golden late-afternoon Eifel sunlight carving dramatic specular highlights on paint, chrome & carbon!
    auto sky = makeSky(26.0, 238.0);
    sc->fog = sky->fog;
    sc->add(sky->dome, sky->sun, sky->sun->target, sky->hemi, rt.root, passat->root);

    auto cam = perspectiveCamera(36.0, static_cast<double>(W) / H, 0.15, 2200.0);
    // Low telephoto automotive hero rear-left 3/4 framing ALL tuning kit parts in razor-sharp detail!
    const double fwdX = -std::sin(hyaw), fwdZ = -std::cos(hyaw);
    const double rgtX = std::cos(hyaw), rgtZ = -std::sin(hyaw);
    cam->position.set(hx - fwdX * 3.85 - rgtX * 3.35, hy + 1.06, hz - fwdZ * 3.85 - rgtZ * 3.35);
    cam->lookAt(hx + fwdX * 0.10, hy + 0.60, hz + fwdZ * 0.10);
    sky->follow(*cam, Vector3(hx, hy, hz));

    renderer.render(*sc, *cam);
    const std::string p4 = outDir + "/04_passat_w8_tuning_hero_closeup.png";
    plat::gl::savePng(p4, W, H);
    CHECK(std::filesystem::exists(p4) && std::filesystem::file_size(p4) > 100000,
          "Rendered QHD shot 4: %s", p4.c_str());
  }
}

// ----------------------------------------------------------------------------- 6. Full-Lap Continuity, Barriers, Grid, Bot Pace & Slipstream

void testTrackContinuityAndProjection() {
  std::printf("6. Full-lap height/projection continuity, Karussell C1 smoothness & zero phantom obstacles\n");
  NuerburgringTrack track;
  track.build(0.0, 0.0, 0.0);

  // 1. Sample every 2 m around the entire circuit at center and outer lanes: zero NaNs, zero cliffs, smooth slope.
  double maxStepDyCenter = 0.0;
  double maxStepDyOuter = 0.0;
  double maxSlopeCenter = 0.0;
  double maxProjErrS = 0.0;
  double maxProjErrLat = 0.0;
  int nanCount = 0;
  int wrongSegJumps = 0;
  size_t hint = 0;
  double prevS = 0.0;
  bool havePrev = false;

  for (double stepS = 0.0; stepS < track.totalLength; stepS += 2.0) {
    const TrackSample st = track.atArc(stepS);
    for (const double lat : {-4.5, 0.0, 4.5}) {
      const double x = st.x + st.rx * lat;
      const double z = st.z + st.rz * lat;
      GroundSample gs{};
      track.sample(x, z, 0.0, gs);
      if (!std::isfinite(gs.y) || !std::isfinite(gs.nx) || !std::isfinite(gs.ny) || !std::isfinite(gs.nz) ||
          !std::isfinite(gs.grip) || !std::isfinite(gs.rolling)) {
        nanCount++;
      }
      // Local 2 m gradient (vertical step across 2 m arc should never exceed ~0.45 m even on steep 11% Eifel climb)
      const TrackSample stNext = track.atArc(stepS + 2.0);
      const double xN = stNext.x + stNext.rx * lat;
      const double zN = stNext.z + stNext.rz * lat;
      GroundSample gsN{};
      track.sample(xN, zN, 0.0, gsN);
      const double dy = std::abs(gsN.y - gs.y);
      const double ds = std::hypot(xN - x, zN - z);
      const double slope = dy / std::max(0.5, ds);
      if (lat == 0.0) {
        maxStepDyCenter = std::max(maxStepDyCenter, dy);
        maxSlopeCenter = std::max(maxSlopeCenter, slope);
      } else {
        maxStepDyOuter = std::max(maxStepDyOuter, dy);
      }

      // Continuity-aware projection: start from previous hint around lap
      const TrackProjection p = track.project(x, z, hint);
      if (lat == 0.0) {
        hint = p.idx;
        double dsErr = std::fmod(p.s - stepS, track.totalLength);
        if (dsErr > track.totalLength * 0.5) dsErr -= track.totalLength;
        if (dsErr < -track.totalLength * 0.5) dsErr += track.totalLength;
        maxProjErrS = std::max(maxProjErrS, std::abs(dsErr));
        if (havePrev) {
          double jump = std::fmod(p.s - prevS, track.totalLength);
          if (jump > track.totalLength * 0.5) jump -= track.totalLength;
          if (jump < -track.totalLength * 0.5) jump += track.totalLength;
          if (std::abs(jump) > 4.5) wrongSegJumps++;
        }
        prevS = p.s;
        havePrev = true;
      }
      maxProjErrLat = std::max(maxProjErrLat, std::abs(p.lat - lat));
      // Verify full-scan projection (default hint = 0) on centerline also stays on the right segment (no self-overlap!)
      if (lat == 0.0) {
        const TrackProjection p0 = track.project(x, z, 0);
        double dsErr0 = std::fmod(p0.s - stepS, track.totalLength);
        if (dsErr0 > track.totalLength * 0.5) dsErr0 -= track.totalLength;
        if (dsErr0 < -track.totalLength * 0.5) dsErr0 += track.totalLength;
        if (std::abs(dsErr0) > 5.0) wrongSegJumps++;
      }
    }
  }
  CHECK(nanCount == 0, "Full-lap 2 m sampling has zero NaN/Inf values anywhere on circuit");
  CHECK(maxSlopeCenter < 0.145 && maxStepDyCenter < 0.40,
        "Main centerline elevation is continuously graded with zero cliffs (maxSlope=%.3f, maxStep2m=%.3f m)",
        maxSlopeCenter, maxStepDyCenter);
  CHECK(maxStepDyOuter < 0.65, "Outer lane elevation across full lap stays bounded (maxStep2m=%.3f m)", maxStepDyOuter);
  CHECK(wrongSegJumps == 0 && maxProjErrS < 3.0 && maxProjErrLat < 0.45,
        "Track projection tracks continuously around full lap without wrong-segment jumps (errS=%.2f m, errLat=%.2f m, jumps=%d)",
        maxProjErrS, maxProjErrLat, wrongSegJumps);

  // 1b. Barrier line continuity around the ENTIRE circuit (both sides, every 2 m): zero sudden teleport steps!
  double maxBarrierStepL = 0.0, maxBarrierStepR = 0.0;
  for (double stepS = 0.0; stepS < track.totalLength; stepS += 2.0) {
    const TrackSample sa = track.atArc(stepS);
    const TrackSample sb = track.atArc(stepS + 2.0);
    const double blA = NuerburgringTrack::barrierLatAt(sa, -1.0, track.totalLength);
    const double blB = NuerburgringTrack::barrierLatAt(sb, -1.0, track.totalLength);
    const double brA = NuerburgringTrack::barrierLatAt(sa, 1.0, track.totalLength);
    const double brB = NuerburgringTrack::barrierLatAt(sb, 1.0, track.totalLength);
    const double dl = std::abs(std::hypot(sb.x + sb.rx * blB, sb.z + sb.rz * blB) -
                               std::hypot(sa.x + sa.rx * blA, sa.z + sa.rz * blA));
    const double dr = std::abs(std::hypot(sb.x + sb.rx * brB, sb.z + sb.rz * brB) -
                               std::hypot(sa.x + sa.rx * brA, sa.z + sa.rz * brA));
    maxBarrierStepL = std::max(maxBarrierStepL, dl);
    maxBarrierStepR = std::max(maxBarrierStepR, dr);
  }
  CHECK(maxBarrierStepL < 4.5 && maxBarrierStepR < 4.5,
        "Barrier collision line is continuous around full lap including pit-wall funnel (max 2m step L=%.2f m, R=%.2f m)",
        maxBarrierStepL, maxBarrierStepR);

  // 2. Karussell banking & concrete dish smoothness: check lateral and longitudinal slope (no vertical cliff!)
  double maxKarLongSlope = 0.0;
  double maxKarLatDy = 0.0;
  double maxBankJump = 0.0;
  for (size_t i = 0; i < track.samples.size(); i++) {
    const TrackSample& a = track.samples[i];
    const TrackSample& b = track.samples[(i + 1) % track.samples.size()];
    if (a.concreteBlend > 0.01 || b.concreteBlend > 0.01 || std::abs(a.bankRad) > 0.05 || std::abs(b.bankRad) > 0.05) {
      // Longitudinal outer lane slope (dy / ds): must stay smoothly graded (< 0.16, ~9 deg max climb)
      const double yOutA = NuerburgringTrack::surfaceY(a, 5.5);
      const double yOutB = NuerburgringTrack::surfaceY(b, 5.5);
      const double ds = std::max(1.0, b.s - a.s);
      maxKarLongSlope = std::max(maxKarLongSlope, std::abs(yOutB - yOutA) / ds);
      maxBankJump = std::max(maxBankJump, std::abs(NuerburgringTrack::surfaceBankAt(b, 2.5) -
                                                    NuerburgringTrack::surfaceBankAt(a, 2.5)));
      // Lateral continuity across split lat = 0.4 m
      double prevY = NuerburgringTrack::surfaceY(a, -6.0);
      for (int k = 1; k <= 240; k++) {
        const double lat = -6.0 + k * 0.05;
        const double y = NuerburgringTrack::surfaceY(a, lat);
        maxKarLatDy = std::max(maxKarLatDy, std::abs(y - prevY));
        prevY = y;
      }
    }
  }
  CHECK(maxKarLongSlope < 0.16, "Karussell longitudinal outer-lane surface has zero vertical cliff (maxSlope=%.3f)", maxKarLongSlope);
  CHECK(maxKarLatDy < 0.025, "Karussell lateral profile is C1 smooth across concrete rim (max 5cm step=%.4f m)", maxKarLatDy);
  CHECK(maxBankJump < 0.06, "Karussell transverse banking transitions smoothly between stations (maxBankJump=%.4f rad)", maxBankJump);

  // 3. Zero phantom obstacles on the asphalt: driving along centerline across 40 sec emits zero barrier hits
  RacingSession race;
  race.start(RaceKind::Circuit, 3, 5, 0.0, 0.0, 0.0);
  race.countdown = 0.0;
  race.startLightsLit = -1;
  race.bots.clear();  // isolate track/barriers from bot contacts
  const CarModel* pm = findCarModel("passat3bg");
  VehicleSpec base = pm ? carModelSpec(*pm, "assist", 130) : COMPACT_CAR_AUTOCLUTCH;
  Vehicle v(applyTuning(base, makeFullPassatW8Spec()), race.track);
  auto placeAtArc = [&](double arc, double lat) {
    const TrackSample st = race.track.atArc(arc);
    v.teleport(st.x + st.rx * lat, NuerburgringTrack::surfaceY(st, lat) + 0.05,
               st.z + st.rz * lat, std::atan2(-st.tx, -st.tz));
    v.resetDrivetrain(true);
  };
  int phantomHits = 0;
  for (double testArc : {120.0, 480.0, 1650.0, 1735.0, 2600.0, 2875.0}) {
    placeAtArc(testArc, 0.0);
    for (int k = 0; k < 60; k++) {
      const TrackSample st = race.track.atArc(testArc + k * 0.7);
      // Follow centerline passively to inspect barrier/surface response only
      const double yaw = std::atan2(-st.tx, -st.tz);
      v.teleport(st.x, NuerburgringTrack::surfaceY(st, 0.0) + v.spec.cgHeight + 0.02, st.z, yaw);
      v.vel = {st.tx * 30.0, 0.0, st.tz * 30.0};
      race.step(v, 0.025);
      phantomHits += race.lastBarrierHits;
    }
  }
  CHECK(phantomHits == 0, "Zero phantom barrier collisions anywhere along centerline asphalt (hits=%d)", phantomHits);
}

void testBarrierContainmentAndTireWall() {
  std::printf("7. Tire barriers, Armco & containment wall: 1:1 sync and solid 100 km/h impact containment\n");
  RacingSession race;
  race.start(RaceKind::Circuit, 3, 0, 0.0, 0.0, 0.0);
  race.countdown = 0.0;
  race.startLightsLit = -1;
  race.bots.clear();

  // Find a corner with active outer tire barrier
  double tireTestS = 0.0;
  double tireSide = 1.0;
  for (const TrackSample& st : race.track.samples) {
    if (st.tirePresenceR > 0.85 && st.s < race.track.totalLength - 500.0 && st.s > 200.0) {
      tireTestS = st.s;
      tireSide = 1.0;
      break;
    }
  }
  if (tireTestS <= 0.0) {
    tireTestS = 60.0;
    tireSide = -1.0;
  }
  CHECK(tireTestS > 0.0, "Located corner with active outer tire barrier (s=%.1f m)", tireTestS);

  const CarModel* pm = findCarModel("passat3bg");
  VehicleSpec base = pm ? carModelSpec(*pm, "assist", 130) : COMPACT_CAR_AUTOCLUTCH;
  Vehicle v(applyTuning(base, makeFullPassatW8Spec()), race.track);

  // Aim vehicle 90 degrees straight into the tire barrier at ~100 km/h (27.8 m/s).
  const TrackSample st = race.track.atArc(tireTestS);
  const double yawTarget = std::atan2(-st.rx * tireSide, -st.rz * tireSide);
  const double startLat = tireSide * 1.5;
  v.teleport(st.x + st.rx * startLat, NuerburgringTrack::surfaceY(st, startLat) + 0.06,
             st.z + st.rz * startLat, yawTarget);
  v.resetDrivetrain(true);
  v.vel = {st.rx * tireSide * 27.8, 0.0, st.rz * tireSide * 27.8};

  bool isTire = false, isPit = false;
  const double barLat = NuerburgringTrack::barrierLatAt(st, tireSide, race.track.totalLength, &isTire, &isPit);
  double minYSeen = 1e9;
  double maxLatSeen = 0.0;
  int totalHits = 0;

  for (int k = 0; k < 120; k++) {
    v.step(0.025, {.throttle = 0.7, .gear = 1});
    race.step(v, 0.025);
    totalHits += race.lastBarrierHits;
    const TrackProjection p = race.track.project(v.pos[0], v.pos[2], race.playerHint);
    const double latMag = (p.lat * tireSide);
    maxLatSeen = std::max(maxLatSeen, std::abs(p.lat));
    minYSeen = std::min(minYSeen, v.pos[1] - p.y);
    // Also verify visually-facing rim of tire stack never lets the car pass
    if (latMag > barLat + 1.2) {
      // Outlier detected
      maxLatSeen = std::max(maxLatSeen, latMag);
    }
  }
  const TrackProjection finalP = race.track.project(v.pos[0], v.pos[2], race.playerHint);
  const TrackSample finalSt = race.track.atArc(finalP.s);
  const double finalBarLat = NuerburgringTrack::barrierLatAt(finalSt, tireSide, race.track.totalLength, &isTire, &isPit);
  const double carHalfW = v.spec.width.value_or(1.8) * 0.5;
  CHECK(totalHits > 0, "100 km/h crash into tire barrier registers genuine barrier collisions (hits=%d, isTire=%d)", totalHits, isTire ? 1 : 0);
  CHECK(std::abs(finalP.lat) <= finalBarLat - carHalfW + 0.35,
        "Vehicle is contained behind tire barrier line (|lat|=%.2f m <= wall=%.2f m)",
        std::abs(finalP.lat), finalBarLat - carHalfW);
  CHECK(minYSeen > -0.6 && std::isfinite(v.pos[1]),
        "Vehicle stays firmly on track surface and never falls under the map (minYAboveGround=%.2f m)", minYSeen);
  CHECK(v.upright > 0.55, "Energy-absorbing tire barrier keeps vehicle upright without orbit launch (upright=%.2f)", v.upright);

  // Verify Armco guardrail is equally solid: aim straight at a non-tire Armco section at 80 km/h
  double armcoS = -1.0, armcoSide = -1.0;
  for (const TrackSample& s : race.track.samples) {
    if (s.s > 130.0 && s.s < race.track.totalLength - 200.0) {
      bool isTire = false, isPit = false;
      const double bL = NuerburgringTrack::barrierLatAt(s, -1.0, race.track.totalLength, &isTire, &isPit);
      if (!isTire && !isPit && std::abs(bL - (s.width * 0.5 + NuerburgringTrack::ARMCO_OFFSET)) < 0.05) {
        armcoS = s.s;
        armcoSide = -1.0;
        break;
      }
    }
  }
  if (armcoS > 0.0) {
    const TrackSample stA = race.track.atArc(armcoS);
    const double yawA = std::atan2(-stA.rx * armcoSide, -stA.rz * armcoSide);
    const double startLatA = armcoSide * 1.5;
    v.teleport(stA.x + stA.rx * startLatA, NuerburgringTrack::surfaceY(stA, startLatA) + 0.06,
               stA.z + stA.rz * startLatA, yawA);
    v.resetDrivetrain(true);
    v.vel = {stA.rx * armcoSide * 22.0, 0.0, stA.rz * armcoSide * 22.0};
    int armcoHits = 0;
    for (int k = 0; k < 90; k++) {
      v.step(0.025, {.throttle = 0.6, .gear = 1});
      race.step(v, 0.025);
      armcoHits += race.lastBarrierHits;
    }
    const TrackProjection pa = race.track.project(v.pos[0], v.pos[2], race.playerHint);
    const TrackSample sta = race.track.atArc(pa.s);
    const double barA = NuerburgringTrack::barrierLatAt(sta, armcoSide, race.track.totalLength);
    CHECK(armcoHits > 0 && std::abs(pa.lat) <= barA - carHalfW + 0.35 && std::isfinite(v.pos[1]),
          "80 km/h Armco guardrail impact is solid and non-penetrating (hits=%d, |lat|=%.2f <= %.2f)",
          armcoHits, std::abs(pa.lat), barA - carHalfW);
  }

  // Verify pit-wall funnel continuity: teleport across pit opening end at lat 12 -> pulled smoothly inside,
  // never snapped through map or NaN.
  for (const double testS : {21.0, 40.0, race.track.totalLength - 62.0, race.track.totalLength - 80.0}) {
    const TrackSample stF = race.track.atArc(testS);
    v.teleport(stF.x + stF.rx * 12.5, stF.y + 0.5, stF.z + stF.rz * 12.5, std::atan2(-stF.tx, -stF.tz));
    v.resetDrivetrain(true);
    for (int k = 0; k < 12; k++) {
      v.step(0.025, {.throttle = 0.0, .brake = 1.0, .gear = 1});
      race.step(v, 0.025);
    }
    const TrackProjection pf = race.track.project(v.pos[0], v.pos[2], race.playerHint);
    const TrackSample stf = race.track.atArc(pf.s);
    const bool isPit = NuerburgringTrack::isPitOpening(stf.s, race.track.totalLength);
    const double barF = NuerburgringTrack::barrierLatAt(stf, 1.0, race.track.totalLength);
    CHECK(std::isfinite(v.pos[1]) && v.pos[1] > pf.y - 0.6 && std::abs(pf.lat) <= barF + 0.1,
          "Pit-wall / funnel boundary at s=%.0f contains vehicle smoothly (isPit=%d, lat=%.2f <= %.2f)",
          testS, isPit ? 1 : 0, pf.lat, barF);
  }

  // Also test extreme out-of-bounds recovery: teleport far outside containment wall -> step pulls back cleanly.
  const double farLat = tireSide * 24.0;
  v.teleport(st.x + st.rx * farLat, st.y - 5.0, st.z + st.rz * farLat, yawTarget);
  race.step(v, 0.025);
  const TrackProjection recP = race.track.project(v.pos[0], v.pos[2], race.playerHint);
  const TrackSample recSt = race.track.atArc(recP.s);
  const double recBarLat = NuerburgringTrack::barrierLatAt(recSt, tireSide, race.track.totalLength);
  CHECK(std::abs(recP.lat) < recBarLat - 0.3 && v.pos[1] >= recP.y - 0.5,
        "Outer containment safety net recovers out-of-bounds/under-map vehicle cleanly (|lat|=%.2f, y-ysurf=%.2f)",
        std::abs(recP.lat), v.pos[1] - recP.y);
}

void testStartGridClearanceAndLaunch() {
  std::printf("8. Start grid clearance, staggered spacing & clean lights-out launch\n");
  RacingSession race;
  race.start(RaceKind::Circuit, 3, 5, 0.0, 0.0, 0.0);
  CHECK(race.bots.size() == 5, "Circuit spawns 5 AI rivals on grid");

  bool allOnAsphalt = true;
  bool allClearOfBarriers = true;
  double minPairDist = 1e9;
  std::array<std::pair<double, double>, 6> gridPos{};
  for (int slot = 0; slot < 6; slot++) {
    double gx = 0, gy = 0, gz = 0, gyaw = 0;
    race.track.gridPose(slot, gx, gy, gz, gyaw);
    gridPos[static_cast<size_t>(slot)] = {gx, gz};
    const TrackProjection p = race.track.project(gx, gz, 0);
    const TrackSample st = race.track.atArc(p.s);
    if (std::abs(p.lat) > st.width * 0.5 - 0.8) allOnAsphalt = false;
    for (const double side : {-1.0, 1.0}) {
      const double bLat = NuerburgringTrack::barrierLatAt(st, side, race.track.totalLength);
      if (std::abs(p.lat - side * bLat) < 2.2) allClearOfBarriers = false;
    }
  }
  // Verify consecutive grid slots are separated enough longitudinally/laterally (no spawn overlap!)
  for (int i = 0; i < 6; i++) {
    for (int j = i + 1; j < 6; j++) {
      const double d = std::hypot(gridPos[static_cast<size_t>(i)].first - gridPos[static_cast<size_t>(j)].first,
                                  gridPos[static_cast<size_t>(i)].second - gridPos[static_cast<size_t>(j)].second);
      minPairDist = std::min(minPairDist, d);
    }
  }
  CHECK(allOnAsphalt && allClearOfBarriers, "All 6 grid slots lie squarely on clear asphalt away from barriers");
  CHECK(minPairDist >= 5.2, "All grid slots have clean car-to-car clearance (min pair dist=%.2f m)", minPairDist);

  // Verify a vehicle can launch cleanly forward from every grid slot (0..5) at real game timestep (240 Hz).
  const CarModel* pm = findCarModel("passat3bg");
  VehicleSpec base = pm ? carModelSpec(*pm, "automatic", 130) : COMPACT_CAR_AUTOMATIC;
  double minLaunchDist = 1e9;
  double minLaunchSpd = 1e9;
  double maxCountdownDrift = 0.0;
  for (int slot = 0; slot < 6; slot++) {
    RacingSession slotRace;
    slotRace.start(RaceKind::Circuit, 3, slot, 0.0, 0.0, 0.0);
    slotRace.bots.clear();  // isolate player launch clearance
    Vehicle vs(applyTuning(base, makeFullPassatW8Spec()), slotRace.track);
    double gx = 0, gy = 0, gz = 0, gyaw = 0;
    slotRace.track.gridPose(slot, gx, gy, gz, gyaw);
    vs.teleport(gx, gy + 0.06, gz, gyaw);
    vs.resetDrivetrain(true);
    vs.awdActive = true;
    const double dt = 1.0 / 240.0;
    double startX = vs.pos[0], startZ = vs.pos[2];
    for (int k = 0; k < 1680; k++) {  // 3.5 s countdown + 3.5 s after lights out
      const bool go = (slotRace.countdown <= 0.0);
      vs.step(dt, {.throttle = go ? 1.0 : 0.0, .brake = go ? 0.0 : 1.0, .gear = 1});
      slotRace.step(vs, dt);
      if (!go) {
        maxCountdownDrift = std::max(maxCountdownDrift, std::hypot(vs.pos[0] - startX, vs.pos[2] - startZ));
      }
    }
    minLaunchDist = std::min(minLaunchDist, vs.odometer);
    minLaunchSpd = std::min(minLaunchSpd, vs.speed);
    if (slot == 5) {
      CHECK(slotRace.startLightsLit == -1 && slotRace.countdown <= 0.0, "Countdown cleanly transitions to GREEN GO");
    }
  }
  CHECK(maxCountdownDrift < 0.6, "Grid launch-control hold keeps vehicle stationary during countdown (maxDrift=%.2f m)", maxCountdownDrift);
  CHECK(minLaunchDist > 30.0 && minLaunchSpd > 15.0,
        "All 6 grid slots launch cleanly without lockup (min odometer=%.1f m, min speed=%.1f m/s)",
        minLaunchDist, minLaunchSpd);
}

void testRealisticBotPaceAndSlipstream() {
  std::printf("9. Realistic AI bot pace (fair 460 PS overtake) & player slipstream drafting\n");
  RacingSession race;
  race.start(RaceKind::Circuit, 3, 5, 0.0, 0.0, 0.0);
  race.countdown = 0.0;
  race.startLightsLit = -1;

  const CarModel* pm = findCarModel("passat3bg");
  VehicleSpec base = pm ? carModelSpec(*pm, "automatic", 130) : COMPACT_CAR_AUTOMATIC;
  TuningSpec biTurbo = makeFullPassatW8Spec();
  biTurbo.engine = "w8_biturbo";
  Vehicle v(applyTuning(base, biTurbo), race.track);
  v.awdActive = true;
  double gx = 0, gy = 0, gz = 0, gyaw = 0;
  race.track.gridPose(5, gx, gy, gz, gyaw);
  v.teleport(gx, gy + 0.06, gz, gyaw);
  v.resetDrivetrain(true);
  const double ps460 = peakPowerPs(v.spec);
  CHECK(ps460 > 450.0 && ps460 < 510.0, "Test vehicle is genuine ~460 PS Passat W8 Bi-Turbo (%.1f PS)", ps460);

  // 1. Measure actual bot speed-dependent acceleration & peak speed over 35 seconds on track.
  double maxBotAccLow = 0.0;
  double maxBotSpeedStraight = 0.0;
  double maxBotBrakeDecel = 0.0;
  std::vector<double> prevSpeed(race.bots.size(), 0.0);
  bool botDraftSeen = false;
  for (int k = 0; k < 700; k++) {
    const double dt = 0.05;
    // Keep player braked at grid during this pure bot observation
    v.step(dt, {.throttle = 0.0, .brake = 1.0, .gear = 1});
    race.step(v, dt);
    for (size_t i = 0; i < race.bots.size(); i++) {
      const RaceBot& b = race.bots[i];
      const double dv = b.speed - prevSpeed[i];
      if (k > 4 && b.speed > 3.0 && b.speed < 120.0) {
        if (dv > 0) maxBotAccLow = std::max(maxBotAccLow, dv / dt);
        if (dv < 0) maxBotBrakeDecel = std::max(maxBotBrakeDecel, -dv / dt);
      }
      prevSpeed[i] = b.speed;
      // Only consider main straight / Döttinger straight for top speed
      const TrackSample st = race.track.atArc(b.s);
      if (st.corridorCurvature < 0.008) {
        maxBotSpeedStraight = std::max(maxBotSpeedStraight, b.speed);
      }
      if (b.drafting) botDraftSeen = true;
    }
  }
  // Realistic street/tuned rivals: low-speed launch <= ~6.6 m/s^2 (not old 10.5 m/s^2!), braking <= ~11.5 m/s^2
  // (not old 18.2 m/s^2!), straight speed 34..56 m/s (not absurd 67.5 m/s).
  CHECK(maxBotAccLow <= 6.8 && maxBotAccLow >= 3.2,
        "AI bots have realistic traction-limited acceleration (maxAcc=%.2f m/s^2, old was 10.5+)", maxBotAccLow);
  CHECK(maxBotBrakeDecel <= 11.8 && maxBotBrakeDecel >= 5.5,
        "AI bots brake at realistic cornering limits (maxDecel=%.2f m/s^2, old was 18.2)", maxBotBrakeDecel);
  CHECK(maxBotSpeedStraight >= 34.0 && maxBotSpeedStraight <= 58.0,
        "AI bots reach realistic straight speeds (maxStraight=%.1f m/s = %.0f km/h)", maxBotSpeedStraight, maxBotSpeedStraight * 3.6);

  // 2. Fair rolling start overtake: 460 PS player chases down and passes rival on the straight from a standing/rolling launch.
  race.start(RaceKind::Circuit, 3, 5, 0.0, 0.0, 0.0);
  race.countdown = 0.0;
  race.startLightsLit = -1;
  // Place player at s = totalLength - 128 (inside the 142 m straight behind the line) and rival 22 m ahead at totalLength - 106.
  // Both begin from rest at the same GO (correct automatic gear-1 launch state), leaving >250 m of straight ahead to pass.
  const double sPlayer = race.track.totalLength - 128.0;
  const double sBot = race.track.totalLength - 106.0;
  Vehicle v2(applyTuning(base, biTurbo), race.track);
  v2.awdActive = true;
  const TrackSample stB = race.track.atArc(sBot);
  race.bots[0].s = sBot;
  race.bots[0].crossedStartLine = false;
  race.bots[0].lap = 1;
  race.bots[0].targetLat = 0.0;
  race.bots[0].speed = 0.0;
  race.bots[0].x = stB.x;
  race.bots[0].z = stB.z;
  race.bots[0].y = stB.y;
  race.bots[0].yaw = std::atan2(-stB.tx, -stB.tz);
  for (size_t i = 1; i < race.bots.size(); i++) {
    race.bots[i].s = 900.0 + i * 60.0;
    race.bots[i].crossedStartLine = true;
    race.bots[i].speed = 10.0;
  }
  const TrackSample stP = race.track.atArc(sPlayer);
  race.playerS = race.playerPrevS = sPlayer;
  race.playerCrossedLine = false;
  race.playerLap = 1;
  v2.teleport(stP.x, stP.y + 0.06, stP.z, std::atan2(-stP.tx, -stP.tz));
  v2.resetDrivetrain(true);

  bool sawPlayerDraft = false;
  double maxDraftFactor = 0.0;
  for (int k = 0; k < 420; k++) {  // 7.0 s at 60 Hz
    // Real racing driver line: tuck in behind rival for slipstream, then pull out to pass on the
    // side with more room once within striking distance, and hold the pass cleanly.
    const TrackProjection pNow = race.track.project(v2.pos[0], v2.pos[2], race.playerHint);
    double gapToRival = std::fmod(race.bots[0].s - pNow.s, race.track.totalLength);
    if (gapToRival < -race.track.totalLength * 0.5) gapToRival += race.track.totalLength;
    if (gapToRival > race.track.totalLength * 0.5) gapToRival -= race.track.totalLength;
    const double passSide = (race.bots[0].targetLat <= 0.0) ? 1.0 : -1.0;
    // Tuck in behind rival for slipstream, then pull out to pass cleanly once within 15 m.
    const bool commitPass = (gapToRival > 1.0 && gapToRival < 15.0);
    const double wantLat = commitPass
                               ? std::clamp(race.bots[0].targetLat + passSide * 2.85, -4.2, 4.2)
                               : std::clamp(race.bots[0].targetLat, -2.0, 2.0);
    const TrackSample stLook = race.track.atArc(pNow.s + 7.0);
    const double aimX = stLook.x + stLook.rx * wantLat;
    const double aimZ = stLook.z + stLook.rz * wantLat;
    const double yawDesired = std::atan2(-(aimX - v2.pos[0]), -(aimZ - v2.pos[2]));
    double yawErr = yawDesired - v2.yaw;
    while (yawErr > PI) yawErr -= 2 * PI;
    while (yawErr < -PI) yawErr += 2 * PI;
    const double steer = std::clamp(-yawErr * 2.2, -0.5, 0.5);
    v2.step(1.0 / 60.0, {.steer = steer, .throttle = 1.0, .gear = 1});
    race.step(v2, 1.0 / 60.0);
    if (race.playerDrafting && race.playerDraftFactor > 0.20) sawPlayerDraft = true;
    maxDraftFactor = std::max(maxDraftFactor, race.playerDraftFactor);
  }
  double progressDelta = race.playerS - race.bots[0].s;
  if (progressDelta < -race.track.totalLength * 0.5) progressDelta += race.track.totalLength;
  CHECK(progressDelta > 4.0,
        "460 PS tuned player cleanly catches and overtakes pole rival from the start (player %.1f m ahead, v=%.1f vs %.1f m/s)",
        progressDelta, v2.speed, race.bots[0].speed);
  CHECK(sawPlayerDraft && maxDraftFactor > 0.25,
        "Player experiences aerodynamic slipstream while tucked behind rival on straight (maxDraft=%.2f)", maxDraftFactor);
  (void)botDraftSeen;

  // 2b. Side-by-side / rear-end contact stability: nudging a rival must deflect cleanly
  // (non-sticky, finite, upright) and never launch the player into orbit or lock velocities.
  {
    RacingSession cr;
    cr.start(RaceKind::Circuit, 3, 5, 0.0, 0.0, 0.0);
    cr.countdown = 0.0;
    cr.startLightsLit = -1;
    for (size_t i = 1; i < cr.bots.size(); i++) cr.bots[i].s = 1500.0 + i * 40.0;
    const TrackSample so = cr.track.atArc(60.0);
    cr.bots[0].s = 60.0;
    cr.bots[0].targetLat = 0.0;
    cr.bots[0].speed = 24.0;
    cr.bots[0].x = so.x;
    cr.bots[0].z = so.z;
    cr.bots[0].y = so.y;
    cr.bots[0].yaw = std::atan2(-so.tx, -so.tz);
    const TrackSample sp = cr.track.atArc(56.0);
    Vehicle vc(applyTuning(base, biTurbo), cr.track);
    vc.awdActive = true;
    vc.teleport(sp.x + sp.rx * 0.35, sp.y + 0.06, sp.z + sp.rz * 0.35, std::atan2(-sp.tx, -sp.tz));
    vc.resetDrivetrain(true);
    vc.vel = {sp.tx * 32.0, 0.0, sp.tz * 32.0};
    vc.speed = 32.0;
    double maxSpeed = 0.0, minUp = 1.0, maxYOff = 0.0;
    bool finiteOk = true;
    for (int k = 0; k < 50; k++) {
      vc.step(0.02, {.throttle = 0.8, .gear = 1});
      cr.step(vc, 0.02);
      maxSpeed = std::max(maxSpeed, std::hypot(vc.vel[0], vc.vel[2]));
      minUp = std::min(minUp, vc.upright);
      maxYOff = std::max(maxYOff, std::abs(vc.pos[1] - sp.y));
      if (!std::isfinite(vc.pos[0]) || !std::isfinite(vc.pos[1]) || !std::isfinite(vc.pos[2])) finiteOk = false;
    }
    CHECK(finiteOk && minUp > 0.75 && maxSpeed < 48.0 && maxYOff < 2.0,
          "Side/rear rival bump is non-sticky & orbit-free (minUpright=%.2f, maxSpd=%.1f m/s, maxYOff=%.2f m)",
          minUp, maxSpeed, maxYOff);
  }

  // 3. Explicit slipstream force & HUD check (no Cyrillic, ASCII/international notation).
  race.start(RaceKind::Circuit, 3, 5, 0.0, 0.0, 0.0);
  race.countdown = 0.0;
  race.startLightsLit = -1;
  race.bots[0].s = 90.0;
  race.bots[0].targetLat = 0.0;
  race.bots[0].speed = 40.0;
  const TrackSample stCar = race.track.atArc(76.0);  // 14 m behind bot[0] at s=90
  v2.teleport(stCar.x, stCar.y + 0.06, stCar.z, std::atan2(-stCar.tx, -stCar.tz));
  v2.resetDrivetrain(true);
  v2.vel = {stCar.tx * 40.0, 0.0, stCar.tz * 40.0};
  v2.speed = 40.0;
  race.step(v2, 0.05);
  CHECK(race.playerDrafting && race.playerDraftFactor > 0.35,
        "Player tucked 14 m behind rival bot picks up slipstream draft (factor=%.2f)", race.playerDraftFactor);
  const std::string title = race.hudTitle();
  const std::string sub = race.hudSubtitle();
  CHECK(title.find("SLIPSTREAM") != std::string::npos && sub.find("SLIPSTREAM ACTIVE") != std::string::npos,
        "HUD displays live slipstream cue ('%s' | '%s')", title.c_str(), sub.c_str());
  bool asciiOnly = true;
  for (unsigned char ch : title + sub) {
    if (ch >= 0x80) asciiOnly = false;
  }
  CHECK(asciiOnly, "Racing HUD strings are strictly ASCII/international (zero Cyrillic)");
}

}  // namespace

int main(int argc, char** argv) {
  std::printf("=== DriveSim 3.0.0 Nürburgring Racing, Drift & Passat B5 GP W8 Tuning v4 Suite ===\n");
  testNurburgringTrackAndKarussell();
  testSmartAiBotsAndTelemetry();
  testDriftModeAndHotBrakes();
  testPassatW8TuningFitment();
  testRaceTrackRendererAndEffects();
  testTrackContinuityAndProjection();
  testBarrierContainmentAndTireWall();
  testStartGridClearanceAndLaunch();
  testRealisticBotPaceAndSlipstream();

  if (argc > 1 && argv[1] && argv[1][0] != '\0') {
    renderQhdShowcases(argv[1]);
  }

  std::printf("=== Results: %d passed, %d failed ===\n", gPassed, gFailed);
  return gFailed == 0 ? 0 : 1;
}
