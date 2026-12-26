// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.x: End-to-end verification of VW Passat B5.5 (3BG) 3D instrument clusters (4 GLBs: stock OEM Highline default,
 * sport_r36, digital_cockpit, motorsport_race) and 3D OEM stock + custom tuning front/rear bumpers (8 GLBs: stock,
 * sport_rline, gt_aero, drift_bash) wired into TuningSpec, PartModels, ExpVehicleRig, TuningKitRig & VehicleDamageRig.
 *
 * When FS_PASSAT_QA_DIR is set in the environment, also renders 4 headless OpenGL ES 3.2 verification PNGs
 * (cockpit stock cluster, cockpit digital cluster w/ ShiftLEDs, exterior stock OEM bumpers, exterior GT Aero + Drift Bash).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "render/car.h"
#include "render/carshapes.h"
#include "render/damage.h"
#include "render/expvehicle.h"
#include "render/partmodels.h"
#include "engine/sky.h"
#include "render/tuningkit.h"
#include "render/vehiclestream.h"
#include "physics/vehicle/health.h"
#include "sim/vehicle/tuning.h"

using namespace fs;

namespace {

int gPass = 0;
int gFail = 0;

#define CHECK(cond, fmt, ...)                            \
  do {                                                   \
    if (cond) {                                          \
      gPass++;                                           \
      std::printf("  [PASS] " fmt "\n", ##__VA_ARGS__);  \
    } else {                                             \
      gFail++;                                           \
      std::printf("  [FAIL] " fmt "\n", ##__VA_ARGS__);  \
    }                                                    \
  } while (0)

const char* ASSETS_DIR = "/home/user/Documents/driving-simulator.blend/docs/game_assets";

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::unique_ptr<PlayerCar> loadPassat(const std::string& modelId = "passat3bg", int paintHex = 0xf4f4f0) {
  auto car = std::make_unique<PlayerCar>(carModelDims(modelId));
  car->exterior.syncExperimental(modelId, ModelLod::Full, paintHex);
  for (int i = 0; i < 12; i++) plat::native::pump();
  car->exterior.syncExperimental(modelId, ModelLod::Full, paintHex);
  CarVisualState vs{};
  vs.wheelY = {0.32, 0.32, 0.32, 0.32};
  vs.wheelSteer = {0, 0, 0, 0};
  vs.wheelSpin = {0, 0, 0, 0};
  vs.fuel = 0.78;
  car->update(vs, 0.016, 1.0);
  return car;
}

void applyKitAndPump(TuningKitRig& kit, PlayerCar& car, const TuningSpec& spec, const CarVisualState& vs) {
  kit.apply(&car, spec);
  for (int i = 0; i < 40; i++) {
    plat::native::pump();
    kit.update(vs);
  }
}

size_t countBodyFrontBumperTris(ExpVehicleRig* rig) {
  if (!rig || !rig->holder) return 0;
  rig->holder->updateMatrixWorld(true);
  const Matrix4 invHolder = rig->holder->matrixWorld.clone().invert();
  size_t count = 0;
  rig->holder->traverse([&](Object3D& o) {
    for (const Object3D* c = &o; c && c != rig->holder.get(); c = c->parent) {
      if (c->name.rfind("tuning:", 0) == 0 || c->name.rfind("stock_upgrade:", 0) == 0 ||
          c->name.rfind("cluster3d:", 0) == 0)
        return;
    }
    if (o.type != ObjectType::Mesh) return;
    auto& mesh = static_cast<Mesh&>(o);
    if (!mesh.material || !mesh.geometry) return;
    if (lower(mesh.material->name) != "paint") return;
    const AttrPtr pos = mesh.geometry->position();
    if (!pos) return;
    const Matrix4 rel = invHolder.clone().multiply(mesh.matrixWorld);
    const AttrPtr idx = mesh.geometry->index;
    const size_t n = idx ? idx->count() : pos->count();
    for (size_t t = 0; t + 2 < n; t += 3) {
      const auto at = [&](size_t k) { return idx ? static_cast<uint32_t>(idx->getX(k)) : static_cast<uint32_t>(k); };
      Vector3 va, vb, vc;
      va.set(pos->getX(at(t)), pos->getY(at(t)), pos->getZ(at(t))).applyMatrix4(rel);
      vb.set(pos->getX(at(t + 1)), pos->getY(at(t + 1)), pos->getZ(at(t + 1))).applyMatrix4(rel);
      vc.set(pos->getX(at(t + 2)), pos->getY(at(t + 2)), pos->getZ(at(t + 2))).applyMatrix4(rel);
      const double gy = (va.y + vb.y + vc.y) / 3.0;
      const double gz = (va.z + vb.z + vc.z) / 3.0;
      if (gz < -1.90 && gy < 0.560) count++;
    }
  });
  return count;
}

void testSpecCatalogAndSerialization() {
  std::printf("\n1. TuningSpec cluster & bumper catalog + metadata + serialization\n");
  CHECK(tuningClusters().size() == 4, "4 clusters registered (%zu)", tuningClusters().size());
  CHECK(tuningBumpers().size() == 4, "4 bumpers registered (%zu)", tuningBumpers().size());
  CHECK(tuningClusterInfo().size() == tuningClusters().size() && tuningBumperInfo().size() == tuningBumpers().size(),
        "cluster & bumper metadata tables align 1:1 with catalogs");
  bool allInfoNonZero = true;
  for (const std::string& cl : tuningClusters()) {
    const TuningClusterInfo* ci = findTuningClusterInfo(cl);
    if (!ci || ci->maxSpeedKmh < 200.0 || ci->maxRpm < 5000.0) allInfoNonZero = false;
  }
  for (const std::string& bp : tuningBumpers()) {
    const TuningBumperInfo* bi = findTuningBumperInfo(bp);
    if (!bi || bi->frontPdcSensors != 4 || bi->rearPdcSensors != 4) allInfoNonZero = false;
  }
  CHECK(allInfoNonZero, "all clusters expose dial limits and all bumpers declare 4 front + 4 rear PDC sensors");

  TuningSpec s;
  CHECK(s.isStock() && s.cluster == "stock" && s.bumperFront == "stock" && s.bumperRear == "stock",
        "default TuningSpec is stock (Passat B5.5 OEM Highline cluster default)");
  s.cluster = "digital_cockpit";
  s.bumperFront = "gt_aero";
  s.bumperRear = "drift_bash";
  CHECK(!s.isStock(), "modified cluster/bumpers mark TuningSpec non-stock");
  const std::string ser = s.serialize();
  const TuningSpec parsed = TuningSpec::parse(ser);
  CHECK(parsed == s && ser.find("cl=digital_cockpit") != std::string::npos &&
            ser.find("bf=gt_aero") != std::string::npos && ser.find("br=drift_bash") != std::string::npos,
        "serialize/parse round-trip preserves cluster & bumpers (%s)", ser.c_str());
}

void testStockPassatAutoUpgrades() {
  std::printf("\n2. Stock Passat B5.5 auto-mounts OEM 3D cluster & OEM PDC bumpers\n");
  auto car = loadPassat("passat3bg", 0xf4f4f0);
  ExpVehicleRig* rig = car->exterior.expRig();
  CHECK(rig != nullptr && rig->assetId() == "passat3bg", "Passat B5.5 GLB loaded");
  if (!rig) return;

  const size_t untrimmedFrontTris = countBodyFrontBumperTris(rig);
  CHECK(untrimmedFrontTris > 50, "untrimmed passat3bg_lod0.glb has merged front bumper triangles (%zu)", untrimmedFrontTris);

  TuningKitRig kit;
  CarVisualState vs{};
  vs.wheelY = {0.32, 0.32, 0.32, 0.32};
  vs.wheelSteer = {0, 0, 0, 0};
  vs.wheelSpin = {0, 0, 0, 0};
  vs.rpm = 900.0;
  vs.speedKmh = 0.0;
  vs.fuel = 0.78;
  vs.engineRunning = true;
  applyKitAndPump(kit, *car, TuningSpec{}, vs);

  CHECK(kit.cluster3dMounted() && kit.mountedClusterId() == "stock",
        "stock 3D OEM Highline cluster auto-mounted (%s)", kit.mountedClusterId().c_str());
  CHECK(rig->clusterOverlaySuppressed(), "flat 2D cluster overlay suppressed behind 3D cluster");
  CHECK(kit.bumperMounted(true) && kit.mountedBumperId(true) == "stock" &&
            kit.bumperMounted(false) && kit.mountedBumperId(false) == "stock",
        "stock OEM front & rear PDC bumpers auto-mounted");
  CHECK(kit.bumperPdcSensorCount(true) == 4 && kit.bumperPdcSensorCount(false) == 4,
        "stock OEM bumpers expose 4 front + 4 rear PDC sensor coordinates (front=%zu rear=%zu)",
        kit.bumperPdcSensorCount(true), kit.bumperPdcSensorCount(false));
  CHECK(kit.activePartCount() == 0, "stock upgrades do not inflate activePartCount (%zu)", kit.activePartCount());

  // Passat B5 (3B) also auto-mounts stock OEM Highline cluster & stock PDC bumpers.
  {
    auto car3b = loadPassat("passat3b", 0xf4f4f0);
    TuningKitRig kit3b;
    applyKitAndPump(kit3b, *car3b, TuningSpec{}, vs);
    CHECK(kit3b.cluster3dMounted() && kit3b.mountedClusterId() == "stock" &&
              kit3b.bumperMounted(true) && kit3b.mountedBumperId(true) == "stock" &&
              kit3b.bumperMounted(false) && kit3b.mountedBumperId(false) == "stock",
          "Passat B5 (3B) also auto-mounts OEM 3D Highline cluster & stock PDC bumpers");
  }
  const size_t trimmedFrontTris = countBodyFrontBumperTris(rig);
  CHECK(trimmedFrontTris == 0, "merged stock front bumper triangles cleanly trimmed (remaining=%zu)", trimmedFrontTris);
  CHECK(kit.clusterMfdTexture() != nullptr && !kit.clusterMfdTexture()->flipY,
        "live MFD canvas texture attached with glTF flipY=false");

  // Restoring removes 3D cluster & brings back original merged bumper triangles
  kit.apply(nullptr, TuningSpec{});
  const size_t restoredTris = countBodyFrontBumperTris(rig);
  CHECK(restoredTris == untrimmedFrontTris && !rig->clusterOverlaySuppressed(),
        "restoreCarState cleanly restores merged stock geometry (%zu == %zu) & 2D cluster overlay",
        restoredTris, untrimmedFrontTris);
}

void testAllFourClustersTelemetry() {
  std::printf("\n3. All 4 3D clusters: needle calibration, MFD texture & ShiftLED progression\n");
  auto car = loadPassat("passat3bg", 0xf4f4f0);
  TuningKitRig kit;

  for (const std::string& clId : tuningClusters()) {
    TuningSpec spec;
    spec.cluster = clId;
    CarVisualState idle{};
    idle.wheelY = {0.32, 0.32, 0.32, 0.32};
    idle.wheelSteer = {0, 0, 0, 0};
    idle.wheelSpin = {0, 0, 0, 0};
    idle.rpm = 800.0;
    idle.speedKmh = 0.0;
    idle.gear = 1;
    idle.fuel = 0.25;
    idle.engineRunning = false;

    applyKitAndPump(kit, *car, spec, idle);
    CHECK(kit.cluster3dMounted() && kit.mountedClusterId() == clId, "mounted cluster '%s'", clId.c_str());

    ObjectPtr nRpm = kit.clusterNeedle("Needle_RPM");
    ObjectPtr nSpd = kit.clusterNeedle("Needle_Speed");
    ObjectPtr nTmp = kit.clusterNeedle("Needle_Temp");
    ObjectPtr nFue = kit.clusterNeedle("Needle_Fuel");
    CHECK(nRpm && nSpd && nTmp && nFue, "cluster '%s' exposes all 4 3D needles", clId.c_str());
    if (!nRpm || !nSpd || !nTmp || !nFue) continue;

    const double rpmZ0 = nRpm->rotation.z;
    const double spdZ0 = nSpd->rotation.z;
    const double tmpZ0 = nTmp->rotation.z;
    const double fueZ0 = nFue->rotation.z;

    CarVisualState fast = idle;
    fast.rpm = 5800.0;
    fast.speedKmh = 180.0;
    fast.gear = 5;
    fast.fuel = 0.92;
    fast.engineRunning = true;
    kit.update(fast);

    // Clockwise sweep from 12 o'clock decreases rotation.z around local +Z
    CHECK(static_cast<double>(nRpm->rotation.z) < rpmZ0 - 1.5, "cluster '%s' RPM needle sweeps clockwise (%.2f -> %.2f rad)",
          clId.c_str(), rpmZ0, static_cast<double>(nRpm->rotation.z));
    CHECK(static_cast<double>(nSpd->rotation.z) < spdZ0 - 1.5, "cluster '%s' Speed needle sweeps clockwise (%.2f -> %.2f rad)",
          clId.c_str(), spdZ0, static_cast<double>(nSpd->rotation.z));
    CHECK(static_cast<double>(nTmp->rotation.z) < tmpZ0 - 0.5 && static_cast<double>(nFue->rotation.z) < fueZ0 - 1.0,
          "cluster '%s' Temp & Fuel needles sweep clockwise", clId.c_str());

    if (clId == "digital_cockpit") {
      CHECK(kit.clusterShiftLedCount() == 16, "digital_cockpit exposes 16 ShiftLEDs (%zu)", kit.clusterShiftLedCount());
    } else if (clId == "motorsport_race") {
      CHECK(kit.clusterShiftLedCount() == 10, "motorsport_race exposes 10 ShiftLEDs (%zu)", kit.clusterShiftLedCount());
    }
  }
}

void testCustomBumpersPaintAndJBeamDeform() {
  std::printf("\n4. All 4 front/rear bumpers: paint tinting, plate hide & JBeam crash deformation\n");
  auto car = loadPassat("passat3bg", 0x1b3252);
  TuningKitRig kit;
  CarVisualState vs{};
  vs.wheelY = {0.32, 0.32, 0.32, 0.32};
  vs.wheelSteer = {0, 0, 0, 0};
  vs.wheelSpin = {0, 0, 0, 0};
  vs.fuel = 0.8;

  for (const std::string& b : tuningBumpers()) {
    TuningSpec spec;
    spec.bumperFront = b;
    spec.bumperRear = b;
    spec.paint = 0x1b3252;
    applyKitAndPump(kit, *car, spec, vs);
    CHECK(kit.bumperMounted(true) && kit.mountedBumperId(true) == b &&
              kit.bumperMounted(false) && kit.mountedBumperId(false) == b,
          "bumper pair '%s' mounted cleanly", b.c_str());
    if (b != "stock") {
      int tintedCount = 0;
      kit.root->traverse([&](Object3D& o) {
        if (o.type != ObjectType::Mesh) return;
        auto& m = static_cast<Mesh&>(o);
        if (m.material && lower(m.material->name) == "body_paint" && m.material->color.getHex() == 0x1b3252)
          tintedCount++;
      });
      CHECK(tintedCount >= 2, "bumper pair '%s' tinted body_paint to 0x1b3252 (%d meshes)", b.c_str(), tintedCount);
    }
  }

  // Verify JBeam crash deformation binds & crushes custom GT Aero front bumper after rebuild()
  TuningSpec aero;
  aero.bumperFront = "gt_aero";
  aero.bumperRear = "drift_bash";
  aero.paint = 0x1b3252;
  applyKitAndPump(kit, *car, aero, vs);

  VehicleDamageRig dmg;
  dmg.attachTo(car.get(), 4.70, 1.75, 1.46);

  // Measure frontmost Z of gt_aero bumper before impact
  auto frontBumperMinZ = [&]() {
    double minZ = 1e9;
    car->root->updateMatrixWorld(true);
    const Matrix4 inv = car->root->matrixWorld.clone().invert();
    kit.root->traverse([&](Object3D& o) {
      if (o.name.rfind("tuning:bumper_front_", 0) != 0) return;
      o.traverse([&](Object3D& ch) {
        if (ch.type != ObjectType::Mesh) return;
        auto& m = static_cast<Mesh&>(ch);
        const AttrPtr pos = m.geometry ? m.geometry->position() : nullptr;
        if (!pos) return;
        const Matrix4 rel = inv.clone().multiply(m.matrixWorld);
        for (size_t i = 0; i < pos->count(); i++) {
          Vector3 v(pos->getX(i), pos->getY(i), pos->getZ(i));
          v.applyMatrix4(rel);
          minZ = std::min(minZ, v.z);
        }
      });
    });
    return minZ;
  };

  const double zBefore = frontBumperMinZ();
  VehicleHealth health;
  LocalImpact imp{.lx = 0.0, .ly = 0.45, .lz = -2.30, .nx = 0.0, .ny = 0.0, .nz = 1.0,
                  .speed = 18.0, .impulse = 1520.0 * 18.0, .geometry = ImpactGeometry::FlatWall};
  health.applyImpact(imp, 4.70, 1.75, 1.46);
  dmg.onImpact(imp, health, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, 0), 0x1b3252);
  double simNow = 0.0;
  for (int i = 0; i < 200; i++) {
    simNow += 0.005;
    dmg.step(health, Vector3(0, 0, 0), Quaternion(), 0.005, simNow, [](double, double) { return 0.0; });
  }
  const double zAfter = frontBumperMinZ();
  CHECK(zAfter > zBefore + 0.04, "custom GT Aero front bumper crushes rearward in frontal crash (z %.3f -> %.3f m)",
        zBefore, zAfter);
}

void testWidebodyFlareCornerImpacts() {
  std::printf("\n5. Widebody fender flare / arch-extension corner impact deformation\n");
  auto car = loadPassat("passat3bg", 0x1b3252);
  TuningKitRig kit;
  TuningSpec spec;
  spec.widebody = true;
  spec.paint = 0x1b3252;
  CarVisualState vs{};
  vs.wheelY = {0.32, 0.32, 0.32, 0.32};
  vs.wheelSteer = {0, 0, 0, 0};
  vs.wheelSpin = {0, 0, 0, 0};
  vs.fuel = 0.8;
  applyKitAndPump(kit, *car, spec, vs);

  auto snapFlare = [&](const char* suffix) {
    std::vector<Vector3> pts;
    const std::string target = std::string("tuning:widebody_flare_") + suffix;
    car->root->updateMatrixWorld(true);
    const Matrix4 inv = car->root->matrixWorld.clone().invert();
    kit.root->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh || o.name != target) return;
      auto& m = static_cast<Mesh&>(o);
      const AttrPtr pos = m.geometry ? m.geometry->getAttribute("position") : nullptr;
      if (!pos) return;
      const Matrix4 rel = inv.clone().multiply(m.matrixWorld);
      pts.reserve(pos->count());
      for (size_t i = 0; i < pos->count(); i++) {
        Vector3 v(pos->getX(i), pos->getY(i), pos->getZ(i));
        v.applyMatrix4(rel);
        pts.push_back(v);
      }
    });
    return pts;
  };
  auto maxDelta = [](const std::vector<Vector3>& a, const std::vector<Vector3>& b) {
    double mx = 0.0;
    if (a.size() != b.size()) return mx;
    for (size_t i = 0; i < a.size(); i++) mx = std::max(mx, a[i].distanceTo(b[i]));
    return mx;
  };

  VehicleDamageRig dmg;
  dmg.attachTo(car.get(), 4.70, 1.75, 1.46);
  VehicleHealth h;
  // Initialize copies via a light touch and repair to clean rest state.
  auto runImpact = [&](const LocalImpact& imp) {
    h.applyImpact(imp, 4.70, 1.75, 1.46);
    dmg.onImpact(imp, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, 0), 0x1b3252);
    double now = 0.0;
    for (int i = 0; i < 160; i++) {
      now += 0.005;
      dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
    }
  };
  runImpact(LocalImpact{.lx = 0.0, .ly = 0.5, .lz = -2.30, .nx = 0, .ny = 0, .nz = 1, .speed = 2.4, .impulse = 1520 * 2.4,
                        .geometry = ImpactGeometry::FlatWall});
  dmg.repair();

  // Front-left corner barrier hit: FL flare cruelly deforms, FR stays nearly intact.
  const auto fl0 = snapFlare("FL"), fr0 = snapFlare("FR"), rl0 = snapFlare("RL"), rr0 = snapFlare("RR");
  runImpact(LocalImpact{.lx = -0.62, .ly = 0.55, .lz = -2.30, .nx = 0, .ny = 0, .nz = 1, .speed = 20.0,
                        .impulse = 1520 * 20.0, .geometry = ImpactGeometry::OffsetBarrier, .contactWidth = 0.75});
  const double flMoved = maxDelta(fl0, snapFlare("FL"));
  const double frMoved = maxDelta(fr0, snapFlare("FR"));
  const double rlMoved = maxDelta(rl0, snapFlare("RL"));
  const double rrMoved = maxDelta(rr0, snapFlare("RR"));
  CHECK(flMoved > 0.08 && dmg.fenderFlareDamage(0) > 0.18,
        "front-left corner impact crushes & peels FL flare (moved=%.3f m, damage=%.2f)", flMoved, dmg.fenderFlareDamage(0));
  CHECK(frMoved < flMoved * 0.5 && frMoved < 0.10 && rlMoved < 0.05 && rrMoved < 0.04,
        "unhit flares remain largely intact on FL corner hit (FR=%.3f, RL=%.3f, RR=%.3f m vs FL=%.3f m)",
        frMoved, rlMoved, rrMoved, flMoved);
  dmg.repair();

  // Rear-right corner hit: RR flare deforms specifically.
  const auto rrBefore = snapFlare("RR"), flBefore2 = snapFlare("FL");
  runImpact(LocalImpact{.lx = 0.62, .ly = 0.52, .lz = 2.32, .nx = 0, .ny = 0, .nz = -1, .speed = 18.0,
                        .impulse = 1520 * 18.0, .geometry = ImpactGeometry::LocalContact, .contactWidth = 0.75});
  const double rrMoved2 = maxDelta(rrBefore, snapFlare("RR"));
  const double flMoved2 = maxDelta(flBefore2, snapFlare("FL"));
  CHECK(rrMoved2 > 0.08 && dmg.fenderFlareDamage(3) > 0.15,
        "rear-right corner impact crushes RR flare (moved=%.3f m, damage=%.2f)", rrMoved2, dmg.fenderFlareDamage(3));
  CHECK(flMoved2 < 0.04, "front-left flare stays intact on RR corner hit (moved=%.3f m)", flMoved2);
  dmg.repair();
}

void renderVisualQaShots(const std::string& outDir) {
  constexpr int W = 1440;
  constexpr int H = 900;
  std::printf("\n5. Rendering 4 live OpenGL ES 3.2 Passat B5.5 QA shots into %s\n", outDir.c_str());
  std::filesystem::create_directories(outDir);

  if (!plat::gl::createContext("passat_clusters_bumpers_qa", W, H)) {
    std::printf("  [FAIL] Could not create headless EGL/GLES3 context\n");
    gFail++;
    return;
  }

  Renderer renderer;
  renderer.init();
  renderer.setSize(W, H);
  renderer.setPixelRatio(1.0);
  renderer.shadowMap.enabled = true;
  renderer.shadowMap.every = 1;
  renderer.toneMapping = true;
  renderer.toneMappingExposure = 1.05;

  auto makeSky = [](double elevDeg, double azimDeg) {
    auto sky = std::make_unique<Sky>();
    sky->setSun(elevDeg, azimDeg);
    sky->setLook(true, false);
    return sky;
  };

  // Helper to render cockpit close-up looking directly at Cluster_Root inside Passat B5.5
  auto renderCockpit = [&](const std::string& clId, const CarVisualState& vs, const std::string& filename) {
    auto car = loadPassat("passat3bg", 0xf4f4f0);
    TuningKitRig kit;
    TuningSpec spec;
    spec.cluster = clId;
    applyKitAndPump(kit, *car, spec, vs);
    car->update(vs, 0.016, 2.0);
    kit.update(vs);

    // Place camera between steering wheel & cluster looking straight into Cluster_Root (-0.36, 0.855, -0.56)
    auto sc = make<Scene>();
    auto sky = makeSky(40.0, 210.0);
    sc->fog = sky->fog;
    auto fill = directionalLight(0xffffff, 1.35);
    fill->position.set(-0.36, 1.15, 0.45);
    fill->target->position.set(-0.36, 0.85, -0.56);
    sc->add(sky->dome, sky->sun, sky->sun->target, sky->hemi, fill, fill->target, car->root);

    auto cam = perspectiveCamera(36.0, static_cast<double>(W) / H, 0.03, 120.0);
    cam->position.set(-0.36, 0.905, -0.17);
    cam->lookAt(-0.36, 0.852, -0.56);
    sky->follow(*cam, Vector3(0, 0, 0));

    renderer.render(*sc, *cam);
    const std::string path = outDir + "/" + filename;
    plat::gl::savePng(path, W, H);
    CHECK(std::filesystem::exists(path) && std::filesystem::file_size(path) > 40000,
          "Rendered cockpit QA shot: %s", path.c_str());
  };

  CarVisualState sStock{};
  sStock.wheelY = {0.32, 0.32, 0.32, 0.32};
  sStock.wheelSteer = {0, 0, 0, 0};
  sStock.wheelSpin = {0, 0, 0, 0};
  sStock.rpm = 3400.0;
  sStock.speedKmh = 110.0;
  sStock.gear = 4;
  sStock.fuel = 0.76;
  sStock.odometerKm = 184250.4;
  sStock.engineRunning = true;
  renderCockpit("stock", sStock, "cpp_cockpit_stock_cluster.png");

  CarVisualState sDig = sStock;
  sDig.rpm = 6500.0;
  sDig.speedKmh = 188.0;
  sDig.gear = 5;
  sDig.fuel = 0.62;
  renderCockpit("digital_cockpit", sDig, "cpp_cockpit_digital_cluster.png");

  // Helper to render twin exterior cars (left = front 3/4, right = rear 3/4) on sunlit studio asphalt
  auto renderExteriorPair = [&](const std::string& frontId, const std::string& rearId, int paintHex,
                                const std::string& filename) {
    auto carL = loadPassat("passat3bg", paintHex);
    auto carR = loadPassat("passat3bg", paintHex);
    TuningKitRig kitL, kitR;
    TuningSpec spec;
    spec.bumperFront = frontId;
    spec.bumperRear = rearId;
    spec.paint = paintHex;
    applyKitAndPump(kitL, *carL, spec, sStock);
    applyKitAndPump(kitR, *carR, spec, sStock);

    carL->root->position.set(-1.75, 0.0, 0.0);
    carL->root->rotation.y = PI + 0.52;  // front 3/4 facing camera
    carR->root->position.set(1.75, 0.0, 0.0);
    carR->root->rotation.y = -0.52;      // rear 3/4 facing camera

    auto sc = make<Scene>();
    auto sky = makeSky(36.0, 215.0);
    sc->fog = sky->fog;
    auto ground = make<Mesh>(planeGeometry(40.0, 40.0)->rotateX(-PI * 0.5).shared_from_this(),
                             lambert({.color = 0x383c42}));
    ground->receiveShadow = true;
    sc->add(sky->dome, sky->sun, sky->sun->target, sky->hemi, ground, carL->root, carR->root);

    auto cam = perspectiveCamera(34.0, static_cast<double>(W) / H, 0.15, 300.0);
    cam->position.set(0.0, 1.55, 6.2);
    cam->lookAt(0.0, 0.65, 0.0);
    sky->follow(*cam, Vector3(0, 0, 0));

    renderer.render(*sc, *cam);
    const std::string path = outDir + "/" + filename;
    plat::gl::savePng(path, W, H);
    CHECK(std::filesystem::exists(path) && std::filesystem::file_size(path) > 40000,
          "Rendered exterior QA shot: %s", path.c_str());
  };

  renderExteriorPair("stock", "stock", 0xf4f4f0, "cpp_exterior_stock_bumpers.png");
  renderExteriorPair("gt_aero", "drift_bash", 0x1b3252, "cpp_exterior_gt_aero_drift.png");
}

}  // namespace

int main() {
  std::printf("=== Passat B5.5 3D Instrument Clusters & Bumpers Test ===\n");
  testSpecCatalogAndSerialization();

  if (!std::filesystem::exists(std::string(ASSETS_DIR) + "/passat3bg_lod0.glb")) {
    std::printf("  [SKIP] %s/passat3bg_lod0.glb not present\n", ASSETS_DIR);
    return gFail ? 1 : 0;
  }
  const std::string parts = (std::filesystem::path(__FILE__).parent_path().parent_path() / "web" / "game_assets").string();
  if (!std::filesystem::exists(parts + "/clusters/passat3bg_stock.glb")) {
    std::printf("  [SKIP] %s/clusters/passat3bg_stock.glb not present\n", parts.c_str());
    return gFail ? 1 : 0;
  }
  setenv("FS_EXPERIMENTAL_ASSETS", parts.c_str(), 1);
  plat::native::manualClock(true);
  expvehicle::setEnabled(true);
  VehicleStream::setLodBias(0);
  VehicleStream::get().setLocalDir(ASSETS_DIR);

  testStockPassatAutoUpgrades();
  testAllFourClustersTelemetry();
  testCustomBumpersPaintAndJBeamDeform();
  testWidebodyFlareCornerImpacts();

  if (const char* qaDir = std::getenv("FS_PASSAT_QA_DIR"); qaDir && *qaDir) {
    renderVisualQaShots(qaDir);
  }

  std::printf("\nSummary: %d passed, %d failed\n", gPass, gFail);
  return gFail ? 1 : 0;
}
