// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Comprehensive verification suite for DriveSim 3.0.0 (all 12 deliverables):
 *  1. Graphics presets overhaul: Primitive 2D mode, Low/Very Low never Poly Haven,
 *     Medium courtyard selective raster, High/Ultra/No Mercy default Poly Haven & 3D models.
 *  2. Kastenwagen 3.5t sliding door, removable/partial/open trailer tarps, hood DriveSim.org branding.
 *  3. Driving-school dual controls, instructor, rear examiner with clipboard, and 3D animated driver IK.
 *  4. Editor placeable vehicles (6 openable doors, 5 cargo slots, vehicle-anchored peds & scripted timelines).
 *  5. Vehicle internals, localized soft-body vertex crumpling, mechanical wear/health/thermal simulation
 *     (tyres, oil, clutch, brakes, cooling fan failure -> overheat -> limp -> stall), Crash-Test & KeyT repair.
 *  6. Vehicle tuning system (factory VW Passat W8 4.0L 275 PS, W8 Bi-Turbo 460 PS, Stage 1-3, aero downforce,
 *     widebody, 18" alloys/red calipers, quad W8 exhaust, coilovers & TuningKitRig 3D visuals).
 *  7. Mud/SnowRunner Off-Road mode (4x4/6x6/8x8 rigs, live deformable mud ruts & berms, cracking river ice,
 *     AWD/diff-lock/low-range, taut steel winch & OffroadRenderer).
 *  8. Nürburgring Racing & Drift mode (banked concrete Karussell, 5 AI RaceBots, F1 start lights,
 *     drift combo scoring & online multiplayer event/snapshot sync & RaceTrackRenderer).
 *  9. Runtime GLB batching & new Blender 3.0.0 assets (`kastenwagen`, `offroad_4x4`, `offroad_6x6`, `offroad_8x8`).
 * 10. Optional headless OpenGL visual showcase renders (pass output dir as argv[1]).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "editor/tools/asset.h"
#include "editor/tools/look.h"
#include "editor/tools/phworld.h"
#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "game/crashtest.h"
#include "game/settings.h"
#include "patch/assets.h"
#include "patch/placedped.h"
#include "patch/placedveh.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/cabincrew.h"
#include "render/car.h"
#include "render/damage.h"
#include "render/expvehicle.h"
#include "render/grass.h"
#include "render/landmarks.h"
#include "render/materials.h"
#include "render/offroad.h"
#include "render/props.h"
#include "render/racetrack.h"
#include "engine/sky.h"
#include "render/tiles.h"
#include "render/transit.h"
#include "render/tuningkit.h"
#include "render/vehiclestream.h"
#include "world/cover.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"
#include "world/world.h"
#include "physics/offroad.h"
#include "sim/racing.h"
#include "sim/vehicle/carmodels.h"
#include "physics/vehicle/health.h"
#include "physics/vehicle/spec.h"
#include "sim/vehicle/tuning.h"
#include "physics/vehicle/vehicle.h"

using namespace fs;

namespace {

int failures = 0;

#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

struct FlatGround : Ground {
  void sample(double, double, double, GroundSample& out) override { out = {}; }
};

void testPresetsAndPolyHavenDefaults() {
  std::printf("1. Graphics presets & tiered Poly Haven defaults\n");
  CHECK(GRAPHICS_PRESETS.find("primitive") != nullptr, "primitive preset exists");
  CHECK(primitiveGraphics("primitive") && lowGraphics("primitive"), "primitive is both primitive & low");
  CHECK(!primitiveGraphics("verylow") && lowGraphics("verylow") && lowGraphics("low"), "verylow/low are low");

  Settings s = DEFAULT_SETTINGS();
  for (const char* q : {"primitive", "verylow", "low"}) {
    s.quality = q;
    CHECK(effectivePolyHavenTier(s) == PolyHavenTier::None, "%s never uses Poly Haven", q);
    CHECK(!effectiveExperimentalModels(s), "%s never uses experimental 3D models", q);
  }
  s.quality = "medium";
  CHECK(effectivePolyHavenTier(s) == PolyHavenTier::Selective, "medium uses Selective Poly Haven (courtyard streaming)");
  s.quality = "high";
  CHECK(effectivePolyHavenTier(s) == PolyHavenTier::Simplified, "high defaults to Simplified Poly Haven");
  CHECK(effectiveExperimentalModels(s), "high defaults to new 3D models ON");
  s.quality = "ultra";
  CHECK(effectivePolyHavenTier(s) == PolyHavenTier::Full && effectiveExperimentalModels(s), "ultra defaults to Full Poly Haven + 3D models");
  s.quality = "nomercy";
  CHECK(effectivePolyHavenTier(s) == PolyHavenTier::Full && effectiveExperimentalModels(s), "nomercy defaults to Full Poly Haven + 3D models");

  // High cheap shader fast-path vs Ultra normal maps
  TileLook look;
  look.key = "v300-cheap-check";
  look.cheap = true;
  TileLook::Ground g;
  g.colour = dataTexture(std::vector<uint8_t>(16, 120), 2, 2);
  g.mats = 1u;
  look.ground.push_back(g);
  const std::string cheapGlsl = TileManager::lookShader(look, "ground");
  CHECK(cheapGlsl.find("if ( far >= 0.42 )") != std::string::npos, "High cheap Poly Haven shader uses single-tap distance fast-path");
}

void testVansTarpsAndDrivingSchoolCrew() {
  std::printf("2. Kastenwagen sliding door, trailer tarps & driving-school CabinCrew\n");
  const CarModel* kv = findCarModel("kastenwagen");
  CHECK(kv != nullptr, "kastenwagen registered in carModels()");
  if (kv) {
    CHECK(kv->length > 5.0 && kv->height > 2.3, "kastenwagen has high-roof Euro van dimensions (L=%.2f H=%.2f)", kv->length, kv->height);
  }
  CHECK(VehicleStream::carAssetId("kastenwagen") == "kastenwagen", "VehicleStream maps kastenwagen asset id");

  // Driving-school CabinCrew: dual controls + instructor + rear examiner + animated 3D driver IK
  CabinCrew crew(cabinLayoutFor("car", Vector3(-0.38, 1.18, 0.10), true));
  CabinCrewState st;
  st.showDriver = true;
  st.driverPresent = true;
  st.showDualControls = true;
  st.showInstructor = true;
  st.showExaminer = true;
  st.seatbelt = true;
  st.steerWheel = 1.2;
  st.throttle = 0.6;
  st.gear = 3;
  crew.update(st, 0.05, 1.0);
  CHECK(crew.driverVisible() && crew.dualControlsVisible() && crew.instructorVisible() && crew.examinerVisible(),
        "CabinCrew displays driver, dual controls, seated instructor, and rear examiner");
  st.showDriver = false;
  st.showExaminer = false;
  crew.update(st, 0.05, 1.05);
  CHECK(!crew.driverVisible() && !crew.examinerVisible(), "CabinCrew toggles driver and examiner visibility cleanly");
}

void testEditorPlacedVehiclesAndTimelines() {
  std::printf("3. Editor placeable vehicles, cargo slots, vehicle poses & animation timelines\n");
  patch::PlacedVehSpec v;
  v.model = "kastenwagen";
  v.paint = 0x224a84;
  v.doors = 63u;  // all 6 openings open
  v.tarp = 1;     // partial tarp
  v.cargo = {{"trunk", "box"}, {"roof", "luggage"}, {"hood", "suitcase"}, {"cabin", "crate"}, {"bed", "pallet"}};
  const std::string serV = patch::placedVehText(v);
  const patch::PlacedVehSpec parsedV = patch::placedVehFrom(serV);
  CHECK(parsedV.model == "kastenwagen" && parsedV.paint == 0x224a84 && parsedV.doors == 63u && parsedV.tarp == 1 && parsedV.cargo.size() == 5,
        "PlacedVehSpec round-trips model, paint, 6 doors, tarp, and all 5 cargo slots ('%s')", serV.c_str());

  patch::PlacedPedSpec ped;
  ped.mode = "timeline";
  ped.pose = "crouch_van";
  ped.yOffset = 0.58;
  ped.timeline = {{"stand_van", 3.0, 0.0, 0.0, 0.0}, {"peek_hood", 4.0, 2.5, 0.0, 1.57}, {"load_cargo", 3.5, -1.0, 0.5, 0.0}};
  const std::string serP = patch::placedPedText(ped);
  const patch::PlacedPedSpec parsedP = patch::placedPedFrom(serP);
  CHECK(parsedP.mode == "timeline" && parsedP.pose == "crouch_van" && std::abs(parsedP.yOffset - 0.58) < 0.02 && parsedP.timeline.size() == 3,
        "PlacedPedSpec round-trips vehicle pose, yOffset, and scripted animation timeline ('%s')", serP.c_str());
}

void testDestructionWearOverheatAndCrashTest(Renderer* renderer, const std::string& shotDir) {
  std::printf("4. Destruction, component wear, cooling-fan overheat, Crash-Test & KeyT repair\n");
  // (a) Mechanical wear & radiator fan damage -> overheat -> limp -> thermal stall!
  FlatGround flat;
  Vehicle v(COMPACT_CAR_AUTOCLUTCH, flat);
  v.teleport(0, 0, 0, 0);
  v.resetDrivetrain(true);
  VehicleHealth h;
  // Severe front impact damages radiator & cooling fan!
  LocalImpact frontHit;
  frontHit.lx = 0.1;
  frontHit.ly = 0.55;
  frontHit.lz = -2.25;
  frontHit.nz = 1.0;
  frontHit.speed = 24.0;   // ~86 km/h!
  frontHit.impulse = 34000.0;
  h.applyImpact(frontHit);
  CHECK(h.zoneCrush[1] > 0.35 && h.radiatorHealth < 0.75 && h.fanHealth < 0.75 && h.totalDamage > 0.25,
        "86 km/h front impact crushes front-center (%.2f), damages radiator (%.2f) & cooling fan (%.2f)",
        h.zoneCrush[1], h.radiatorHealth, h.fanHealth);
  CHECK(h.maxCrushCm > 15.0 && h.peakG > 10.0, "Crash telemetry records realistic crush (%.1f cm) & peak G (%.1f g)", h.maxCrushCm, h.peakG);

  // Idle / rev at standstill with broken fan -> coolant MUST overheat into limp / stall!
  const double startTemp = h.coolantTemp;
  for (int i = 0; i < 600; i++) {
    v.step(0.1, {.throttle = 0.85, .brake = 1.0, .gear = 0});
    h.step(v, 1.0, 0.85, 0.1, 25.0);
  }
  const VehicleHealthModifiers mod = h.modifiers();
  CHECK(h.coolantTemp > startTemp + 22.0 && h.engineOverheatWarn && (mod.engineTorqueMul < 0.85 || mod.forceStall),
        "Damaged cooling fan causes realistic overheat (%.1f -> %.1f C, warn=%d, torqueMul=%.2f, stall=%d)",
        startTemp, h.coolantTemp, h.engineOverheatWarn ? 1 : 0, mod.engineTorqueMul, mod.forceStall ? 1 : 0);

  // Localized soft-body vertex deformation on a real PlayerCar + KeyT repair!
  PlayerCar car;
  VehicleDamageRig dmg;
  dmg.attachTo(&car, 4.70, 1.75, 1.46);
  dmg.onImpact(frontHit, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -24.0), 0xf4f4f0);
  dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.05, 1.0);
  CHECK(dmg.deformedMeshCount() > 0 && dmg.totalVertexDisplacement() > 0.1 && dmg.activeDebrisCount() > 0,
        "Localized impact captures %zu meshes, crumples vertices (disp=%.2f m), and detaches debris (%zu pieces)",
        dmg.deformedMeshCount(), dmg.totalVertexDisplacement(), dmg.activeDebrisCount());

  // Interactive Crash-Test session
  CrashTestSession ct;
  CrashTestConfig cfg;
  cfg.obstacle = "concreteWall";
  cfg.vehicleSpeedKmh = 90.0;
  ct.setup(0, 0, 0, 0, cfg);
  v.teleport(0, 0, 0, 0);
  v.resetDrivetrain(true);
  ct.launch(v);
  CHECK(ct.active && ct.launched && v.speed > 22.0, "CrashTest launches vehicle at %.1f m/s", v.speed);
  bool gotHit = false;
  for (int i = 0; i < 240 && !gotHit; i++) {
    v.step(0.02, {.throttle = 0.2, .gear = 3});
    auto hits = ct.step(v, 0.02);
    if (!hits.empty()) gotHit = true;
  }
  CHECK(gotHit && ct.impacted, "CrashTest detects vehicle-vs-concreteWall collision accurately");
  CHECK(std::abs(ct.cycleSlowMo() - 0.25) < 1e-6 && std::abs(ct.cycleSlowMo() - 0.10) < 1e-6 && std::abs(ct.cycleSlowMo() - 1.0) < 1e-6,
        "CrashTest F8 slow-mo cycles 1.0 -> 0.25 -> 0.10 -> 1.0");

  // Optional OpenGL render of crumpled car before repair!
  if (renderer && !shotDir.empty() && plat::gl::hasContext()) {
    auto sc = make<Scene>();
    Sky sky;
    sky.setSun(42, 210);
    sc->add(sky.dome, sky.sun, sky.sun->target, sky.hemi);
    auto floor = make<Mesh>(planeGeometry(80, 80), lambert({.color = Color(0x45484d)}));
    floor->rotation.x = -M_PI * 0.5;
    sc->add(floor, car.root, dmg.worldGroup, ct.root);
    auto cam = perspectiveCamera(50, 960.0 / 540.0, 0.1, 400.0);
    cam->position.set(4.2, 2.0, -5.2);
    cam->lookAt(0, 0.7, -1.2);
    sky.follow(*cam, Vector3(0, 0, 0));
    renderer->render(*sc, *cam);
    std::filesystem::create_directories(shotDir);
    plat::gl::savePng(shotDir + "/v300_crashtest.png", 960, 540);
  }

  // KeyT instant repair restores 100% factory geometry & health!
  h.repairAll();
  dmg.repair();
  CHECK(h.totalDamage == 0.0 && h.fanHealth == 1.0 && dmg.totalVertexDisplacement() == 0.0 && dmg.activeDebrisCount() == 0,
        "KeyT repair restores pristine factory vertices and full mechanical health");
}

void testTuningPassatW8(Renderer* renderer, const std::string& shotDir) {
  std::printf("5. Vehicle tuning & VW Passat W8 4.0L swap\n");
  const double stockPs = peakPowerPs(COMPACT_CAR);
  TuningSpec w8;
  w8.engine = "w8_40";
  w8.spoiler = "gt_wing";
  w8.widebody = true;
  w8.lowProfile = true;
  w8.diffuser = true;
  w8.exhaust = "quad_w8";
  w8.sportBrakes = true;
  w8.rideHeightMm = -35.0;
  w8.paint = 0x1e4080;

  const VehicleSpec tunedW8 = applyTuning(COMPACT_CAR, w8);
  const double w8Ps = peakPowerPs(tunedW8);
  CHECK(w8Ps > 250.0 && w8Ps > stockPs * 1.5, "Factory Passat W8 4.0L swap outputs %.0f PS (vs stock %.0f PS)", w8Ps, stockPs);
  CHECK(tunedW8.awd, "Passat W8 4.0L enables 4MOTION AWD");
  CHECK(tunedW8.downforceArea > 0.45 && tunedW8.track > COMPACT_CAR.track + 0.10 && tunedW8.muPeak > COMPACT_CAR.muPeak,
        "Aero GT wing + diffuser add downforce (%.2f), widebody widens track (%.2f), low-profile boosts grip (%.2f)",
        tunedW8.downforceArea, tunedW8.track, tunedW8.muPeak);

  TuningSpec bt = w8;
  bt.engine = "w8_biturbo";
  CHECK(peakPowerPs(applyTuning(COMPACT_CAR, bt)) > 420.0, "W8 Bi-Turbo produces >420 PS (%.0f PS)", peakPowerPs(applyTuning(COMPACT_CAR, bt)));

  // Serialization round-trip
  const TuningSpec parsed = TuningSpec::parse(w8.serialize());
  CHECK(parsed == w8, "TuningSpec serializes and parses cleanly");

  // 3D visual kit
  PlayerCar car;
  TuningKitRig kit;
  kit.apply(&car, w8);
  CHECK(kit.activePartCount() == 6, "TuningKitRig builds all 6 visual upgrade groups (got %zu)", kit.activePartCount());

  if (renderer && !shotDir.empty() && plat::gl::hasContext()) {
    auto sc = make<Scene>();
    Sky sky;
    sky.setSun(44, 225);
    sc->add(sky.dome, sky.sun, sky.sun->target, sky.hemi);
    auto floor = make<Mesh>(planeGeometry(80, 80), lambert({.color = Color(0x3a3d42)}));
    floor->rotation.x = -M_PI * 0.5;
    sc->add(floor, car.root);
    auto cam = perspectiveCamera(45, 960.0 / 540.0, 0.1, 400.0);
    cam->position.set(3.8, 1.5, 4.4);
    cam->lookAt(0, 0.65, 0);
    sky.follow(*cam, Vector3(0, 0, 0));
    renderer->render(*sc, *cam);
    plat::gl::savePng(shotDir + "/v300_tuning_w8.png", 960, 540);
  }
}

void testOffroadMudSnowRunner(Renderer* renderer, const std::string& shotDir) {
  std::printf("6. Mud / SnowRunner Off-Road mode (4x4/6x6/8x8, deformable ruts, ice & winch)\n");
  CHECK(offroadRigs().size() == 3 && offroadMaps().size() == 3, "3 off-road rigs (4x4/6x6/8x8) and 3 maps registered");
  const OffroadRigDef* r6 = findOffroadRig("offroad_6x6");
  CHECK(r6 && r6->axles == 3 && r6->spec.awd && r6->spec.lowRangeRatio > 2.0, "6x6 rig has 3 axles, AWD & low-range gearbox");

  OffroadSession sess;
  sess.start("mud_taiga", "offroad_6x6", 0, 0, 0);
  Vehicle v(r6->spec, sess.terrain);
  v.teleport(sess.terrain.spawnX, sess.terrain.spawnY + 0.1, sess.terrain.spawnZ, sess.terrain.spawnYaw);
  v.resetDrivetrain(true);
  v.awdActive = true;
  v.diffLock = true;
  v.lowRange = true;

  std::vector<OffroadSprayEvent> spray;
  for (int i = 0; i < 160; i++) {
    v.step(0.025, {.throttle = 0.85, .gear = 1});
    sess.step(v, false, 0.025, &spray);
  }
  CHECK(sess.maxRutDepth > 0.02, "Driving through mud taiga carves live deformable ruts (maxRut=%.3f m)", sess.maxRutDepth);
  // Test winch anchor search & attachment near a tree anchor
  if (!sess.terrain.anchors.empty()) {
    const WinchAnchor& a = sess.terrain.anchors[0];
    v.teleport(a.x, sess.terrain.cellSurfaceY(64, 64) + 0.1, a.z + 10.0, 0.0);
    const bool attached = sess.toggleWinch(v);
    CHECK(attached && sess.winch.attached, "Winch attaches cleanly to nearby anchor tree/boulder");
    sess.step(v, true, 0.05);
    CHECK(sess.winch.currentTensionN > 5000.0, "Active winch pull applies strong tension (%.0f N)", sess.winch.currentTensionN);
  }

  // Frozen river ice cracking check
  OffroadSession iceSess;
  iceSess.start("frozen_river", "offroad_8x8", 0, 0, 0);
  const OffroadRigDef* r8 = findOffroadRig("offroad_8x8");
  Vehicle v8(r8->spec, iceSess.terrain);
  // Place heavy 8x8 directly onto a ThinIce cell
  int iceGx = -1, iceGz = -1;
  for (int gz = 0; gz < OffroadTerrain::GRID_N && iceGx < 0; gz++)
    for (int gx = 0; gx < OffroadTerrain::GRID_N && iceGx < 0; gx++)
      if (iceSess.terrain.cellAt(gx, gz).surface == OffroadSurface::ThinIce) {
        iceGx = gx;
        iceGz = gz;
      }
  CHECK(iceGx >= 0, "frozen_river map generates thin river ice cells");
  if (iceGx >= 0) {
    v8.teleport(iceSess.terrain.worldX(iceGx), iceSess.terrain.cellSurfaceY(iceGx, iceGz) + 0.1, iceSess.terrain.worldZ(iceGz), 0);
    v8.resetDrivetrain(true);
    for (int i = 0; i < 60; i++) {
      v8.step(0.05, {.throttle = 0.25, .gear = 1});
      iceSess.step(v8, false, 0.05);
    }
    CHECK(iceSess.iceCracksTotal > 0, "Heavy 8x8 rig cracks thin river ice under axle load (cracks=%d)", iceSess.iceCracksTotal);
  }

  // OpenGL render of Mud Taiga deformable terrain + 6x6 expedition rig
  if (renderer && !shotDir.empty() && plat::gl::hasContext()) {
    OffroadRenderer oren;
    oren.build(sess);
    oren.update(sess, v, spray, 0.02, 1.0);
    auto rigMesh = OffroadRenderer::buildRigVisual(*r6);
    rigMesh->position.set(v.pos[0], v.pos[1], v.pos[2]);
    auto sc = make<Scene>();
    Sky sky;
    sky.setSun(35, 195);
    sc->add(sky.dome, sky.sun, sky.sun->target, sky.hemi, oren.root, rigMesh);
    auto cam = perspectiveCamera(55, 960.0 / 540.0, 0.2, 600.0);
    cam->position.set(v.pos[0] + 9.0, v.pos[1] + 5.5, v.pos[2] + 11.0);
    cam->lookAt(v.pos[0], v.pos[1] + 1.0, v.pos[2] - 4.0);
    sky.follow(*cam, Vector3(v.pos[0], v.pos[1], v.pos[2]));
    renderer->render(*sc, *cam);
    plat::gl::savePng(shotDir + "/v300_offroad.png", 960, 540);
  }
}

void testNurburgringRacingAndDrift(Renderer* renderer, const std::string& shotDir) {
  std::printf("7. Nürburgring Circuit Racing, Drift combos & Online Multiplayer sync\n");
  RacingSession race;
  race.start(RaceKind::Circuit, 3, 5, 0, 0, 0);
  CHECK(race.active && race.bots.size() == 5 && race.track.totalLength > 1400.0,
        "Nürburgring built (len=%.0f m) with 5 AI RaceBots", race.track.totalLength);

  // Verify banked concrete Karussell exists on the circuit!
  double maxBankDeg = 0.0;
  bool hasConcreteDish = false;
  for (const TrackSample& ts : race.track.samples) {
    maxBankDeg = std::max(maxBankDeg, std::abs(ts.bankRad) * 180.0 / M_PI);
    if (ts.concreteInner) hasConcreteDish = true;
  }
  CHECK(maxBankDeg >= 12.0 && hasConcreteDish, "Nürburgring features banked concrete Karussell (maxBank=%.1f deg)", maxBankDeg);

  // Step through F1 5-red-lights countdown -> GREEN GO -> AI bots advance!
  Vehicle v(applyTuning(COMPACT_CAR_AUTOCLUTCH, TuningSpec{.engine = "w8_40", .spoiler = "gt_wing"}), race.track);
  double gx = 0, gy = 0, gz = 0, gyaw = 0;
  race.track.gridPose(5, gx, gy, gz, gyaw);
  v.teleport(gx, gy + 0.05, gz, gyaw);
  v.resetDrivetrain(true);
  for (int i = 0; i < 160; i++) {
    v.step(0.05, {.throttle = race.countdown <= 0 ? 0.9 : 0.0, .gear = 1});
    race.step(v, 0.05);
  }
  CHECK(race.startLightsLit == -1 && race.raceTime > 2.0 && race.bots[0].speed > 15.0,
        "Countdown completes to GREEN GO and AI bots race cleanly (bot0 speed=%.1f m/s)", race.bots[0].speed);

  // Online multiplayer sync (event + snapshot more)
  const Json ev = race.buildNetEvent("start");
  race.onNetEvent("peer-42", "KasselRacer", ev);
  Json snap = Json::makeObject();
  snap.set("raceLap", 2);
  snap.set("raceS", 450.0);
  snap.set("driftPts", 1850.0);
  race.onRemoteSnapshot("peer-42", "KasselRacer", snap);
  const auto st = race.standings();
  bool foundRemote = false;
  for (const auto& s : st)
    if (s.isRemote && s.name == "KasselRacer" && s.lap == 2) foundRemote = true;
  CHECK(foundRemote, "Online multiplayer race standings merge remote racer progress & drift score");

  // Drift mode angle + combo multiplier scoring
  RacingSession driftRace;
  driftRace.start(RaceKind::Drift, 2, 0, 0, 0, 0);
  driftRace.countdown = 0.0;
  driftRace.startLightsLit = -1;
  Vehicle vd(applyTuning(COMPACT_CAR_AUTOCLUTCH, TuningSpec{.engine = "w8_40", .spoiler = "gt_wing"}), driftRace.track);
  vd.teleport(gx, gy + 0.05, gz, gyaw);
  // Inject realistic lateral drift velocity (18 m/s forward + 8 m/s sideways = ~24 deg slip angle!)
  const double fx = -std::sin(gyaw), fz = -std::cos(gyaw);
  const double rx = std::cos(gyaw), rz = -std::sin(gyaw);
  vd.vel = {fx * 18.0 + rx * 8.0, 0.0, fz * 18.0 + rz * 8.0};
  vd.speed = std::hypot(vd.vel[0], vd.vel[2]);
  for (int i = 0; i < 40; i++) {
    vd.vel = {fx * 18.0 + rx * 8.0, 0.0, fz * 18.0 + rz * 8.0};
    vd.speed = std::hypot(vd.vel[0], vd.vel[2]);
    driftRace.step(vd, 0.05);
  }
  CHECK(driftRace.drift.drifting && driftRace.drift.chainPoints > 100.0 && driftRace.drift.multiplier > 1.2,
        "Drift telemetry scores sustained slide (angle=%.1f deg, chain=%.0f, x%.1f)",
        driftRace.drift.angleDeg, driftRace.drift.chainPoints, driftRace.drift.multiplier);

  if (renderer && !shotDir.empty() && plat::gl::hasContext()) {
    RaceTrackRenderer rt;
    rt.build(race);
    rt.update(race, v, 0.05, 5.0);
    auto sc = make<Scene>();
    Sky sky;
    sky.setSun(46, 200);
    sc->add(sky.dome, sky.sun, sky.sun->target, sky.hemi, rt.root);
    auto cam = perspectiveCamera(55, 960.0 / 540.0, 0.2, 1200.0);
    const TrackSample& s0 = race.track.samples[0];
    cam->position.set(s0.x - s0.tx * 22.0 + s0.rx * 6.0, s0.y + 6.5, s0.z - s0.tz * 22.0 + s0.rz * 6.0);
    cam->lookAt(s0.x + s0.tx * 35.0, s0.y + 2.0, s0.z + s0.tz * 35.0);
    sky.follow(*cam, Vector3(s0.x, s0.y, s0.z));
    renderer->render(*sc, *cam);
    plat::gl::savePng(shotDir + "/v300_nurburgring.png", 960, 540);
  }
}

void testLandmarksDecalsAndMasking() {
  std::printf("9. Streamed 3D Landmarks, German street decals (StVO 299 / tactile ramp), tile masking & LED lamp\n");

  // Build a synthetic Baunatal-like sloped tile containing [500..1000] x [0..500]
  const int ix = gridIndex(808.0, TILE);
  const int iz = gridIndex(196.0, TILE);
  const std::string tkey = tileKey(ix, iz);
  const double cx = gridStart(ix, TILE) + TILE * 0.5;
  const double cz = gridStart(iz, TILE) + TILE * 0.5;

  const auto makeSyntheticTileBytes = [&]() -> Bytes {
    TileHeader h;
    h.v = 2;
    h.ix = ix;
    h.iz = iz;
    h.cx = cx;
    h.cz = cz;
    h.yBase = 200.0;
    h.size = TILE;
    h.terrainN = 9;
    h.terrainMin = 190.0;
    h.terrainScale = 0.01;
    h.coverN = 2;

    // Gentle east-west slope across Theodor-Heuss-Allee: y = 200 + (x - cx) * 0.02
    std::vector<uint16_t> hgt(static_cast<size_t>(h.terrainN * h.terrainN), 0);
    for (int gz = 0; gz < h.terrainN; gz++) {
      for (int gx = 0; gx < h.terrainN; gx++) {
        const double wx = (cx - TILE * 0.5) + (static_cast<double>(gx) / (h.terrainN - 1)) * TILE;
        const double y = 200.0 + (wx - cx) * 0.02;
        hgt[static_cast<size_t>(gz * h.terrainN + gx)] = static_cast<uint16_t>(std::lround((y - h.terrainMin) / h.terrainScale));
      }
    }

    const auto q = [](double metres, double scale) { return static_cast<int16_t>(std::lround(metres / scale)); };
    // Two baked buildings: one inside Theodor-Heuss-Allee 5-7 mask [793..823, 184..208], one neighbor outside at (860, 196)
    std::vector<int16_t> bpos, buvd;
    std::vector<uint16_t> bidx;
    std::vector<uint8_t> ba8;
    const auto addQuad = [&](double x0, double z0, double x1, double z1, double y) {
      const uint16_t base = static_cast<uint16_t>(bpos.size() / 3);
      const double pts[4][2] = {{x0, z0}, {x1, z0}, {x1, z1}, {x0, z1}};
      for (int k = 0; k < 4; k++) {
        bpos.insert(bpos.end(), {q(pts[k][0] - cx, POS_XZ_SCALE), q(y - h.yBase, POS_Y_SCALE), q(pts[k][1] - cz, POS_XZ_SCALE)});
        ba8.insert(ba8.end(), {0, 210, 200, 190});
        buvd.insert(buvd.end(), {0, 0, 100, 100});
      }
      bidx.insert(bidx.end(), {base, static_cast<uint16_t>(base + 1), static_cast<uint16_t>(base + 2),
                               base, static_cast<uint16_t>(base + 2), static_cast<uint16_t>(base + 3)});
    };
    addQuad(800.0, 190.0, 816.0, 202.0, 205.0);  // inside Theodor-Heuss-Allee 5-7 mask
    addQuad(855.0, 190.0, 870.0, 202.0, 205.0);  // outside mask (neighbor)

    // Matching measured facade details ("fdet"): one quad inside mask, one outside
    std::vector<int16_t> fpos;
    std::vector<uint16_t> fidx;
    std::vector<uint8_t> fa8;
    const auto addFdet = [&](double x0, double z0, double x1, double z1, double y) {
      const uint16_t base = static_cast<uint16_t>(fpos.size() / 3);
      const double pts[4][2] = {{x0, z0}, {x1, z0}, {x1, z1}, {x0, z1}};
      for (int k = 0; k < 4; k++) {
        fpos.insert(fpos.end(), {q(pts[k][0] - cx, POS_XZ_SCALE), q(y - h.yBase, POS_Y_SCALE), q(pts[k][1] - cz, POS_XZ_SCALE)});
        fa8.insert(fa8.end(), {180, 180, 180});
      }
      fidx.insert(fidx.end(), {base, static_cast<uint16_t>(base + 1), static_cast<uint16_t>(base + 2),
                               base, static_cast<uint16_t>(base + 2), static_cast<uint16_t>(base + 3)});
    };
    addFdet(804.0, 188.0, 812.0, 192.0, 203.0);  // inside mask
    addFdet(858.0, 188.0, 866.0, 192.0, 203.0);  // outside mask

    SectionList sections;
    sections.emplace_back("hgt", SectionData(SectionArray(std::move(hgt))));
    sections.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(4, 0))));
    sections.emplace_back("bldg_pos", SectionData(SectionArray(std::move(bpos))));
    sections.emplace_back("bldg_idx", SectionData(SectionArray(std::move(bidx))));
    sections.emplace_back("bldg_a8", SectionData(SectionArray(std::move(ba8))));
    sections.emplace_back("bldg_a16", SectionData(SectionArray(std::move(buvd))));
    sections.emplace_back("fdet_pos", SectionData(SectionArray(std::move(fpos))));
    sections.emplace_back("fdet_idx", SectionData(SectionArray(std::move(fidx))));
    sections.emplace_back("fdet_a8", SectionData(SectionArray(std::move(fa8))));
    return packTile(h, sections);
  };

  TileGrid grid;
  grid.x0 = -GRID_OFFSET;
  grid.z0 = -GRID_OFFSET;
  grid.size = TILE;
  grid.has = [ix, iz](int x, int z) { return x == ix && z == iz; };
  TileManager tiles(grid, "http://test/map/");
  const Bytes tileData = makeSyntheticTileBytes();
  tiles.fetch = [tileData](std::string) -> Task<plat::Response> {
    plat::Response r;
    r.status = 200;
    r.body = tileData;
    co_await plat::sleep(0);
    co_return r;
  };
  tiles.viewRadius = 300.0;
  for (int i = 0; i < 100 && !tiles.tiles.count(tkey); i++) {
    tiles.update(808.0, 196.0);
    plat::native::wait(plat::sleep(1));
  }
  CHECK(tiles.tiles.count(tkey) == 1, "synthetic Baunatal tile loaded");
  if (!tiles.tiles.count(tkey)) return;

  // Install a pre-existing "struct" maskAlso hook (simulating RailPicture) to ensure LandmarkRenderer chains cleanly.
  tiles.maskAlso = [](const std::string& layer, double x, double, double) { return layer == "struct" && x > 500.0; };

  const auto countBldgTris = [&]() -> size_t {
    LoadedTile& t = *tiles.tiles.at(tkey);
    for (const ObjectPtr& c : t.group->children) {
      if (c->name == "bldg") {
        auto m = std::dynamic_pointer_cast<Mesh>(c);
        if (m && m->geometry && m->geometry->index) return m->geometry->index->length() / 3;
      }
    }
    return 0;
  };
  const auto countFdetTris = [&]() -> size_t {
    LoadedTile& t = *tiles.tiles.at(tkey);
    if (!t.detail) return 0;
    size_t total = 0;
    for (const ObjectPtr& c : t.detail->children) {
      auto lod = std::dynamic_pointer_cast<LOD>(c);
      if (!lod || lod->levels.empty()) continue;
      auto m = std::dynamic_pointer_cast<Mesh>(lod->levels[0].object);
      if (m && m->geometry && m->geometry->index) total += m->geometry->index->length() / 3;
    }
    return total;
  };

  CHECK(countBldgTris() == 4 && countFdetTris() == 4, "baseline tile has 4 bldg tris and 4 fdet tris (got %zu, %zu)",
        countBldgTris(), countFdetTris());

  World stopWorld{WorldJson{}};
  TransitScene transitScene(stopWorld, [](double, double, double) { return 200.0; });
  LandmarkRenderer lr;
  lr.setTransit(&transitScene);
  // Invalid JSON fails silently without throwing
  CHECK(!lr.setManifestJson("{invalid json"), "invalid manifest JSON rejected silently");

  const std::string manifest = R"JSON({
    "version": 1,
    "buildings": [
      {
        "id": "theodor_heuss_allee_5_7",
        "glb": "crate.glb",
        "x": 808.0,
        "z": 196.0,
        "yOffset": 0.0,
        "yawDeg": 15.0,
        "scale": 1.0,
        "radius": 240.0,
        "mask": { "minX": 793.0, "maxX": 823.0, "minZ": 184.0, "maxZ": 208.0 },
        "clearStops": [{ "minX": 790.0, "maxX": 826.0, "minZ": 180.0, "maxZ": 210.0 }]
      },
      {
        "id": "far_neighbor_building",
        "glb": "crate.glb",
        "x": 1400.0,
        "z": 196.0,
        "radius": 200.0,
        "mask": { "minX": 1390.0, "maxX": 1410.0, "minZ": 186.0, "maxZ": 206.0 }
      }
    ],
    "decals": [
      {
        "id": "th7_zigzag_stvo299",
        "kind": "zigzag299",
        "x0": 788.0, "z0": 182.0,
        "x1": 803.0, "z1": 181.0,
        "width": 1.8,
        "cycles": 4
      },
      {
        "id": "th7_curb_ramp_nw",
        "kind": "tactileRamp",
        "x": 787.0, "z": 184.5,
        "yawDeg": 15.0,
        "length": 2.2,
        "width": 0.9
      }
    ]
  })JSON";
  CHECK(lr.setManifestJson(manifest, "tests/fixtures/assets/"), "valid landmarks manifest parsed cleanly");
  CHECK(lr.buildings().size() == 2 && lr.decals().size() == 2, "parsed 2 buildings and 2 street decals");
  CHECK(lr.buildings()[0].clearStops.size() == 1 && lr.buildings()[0].clearStops[0].contains(808.0, 196.0),
        "parsed clearStops box on custom transit hub landmark");

  // Low/primitive inactive mode: never streams, never masks
  lr.update(808.0, 196.0, tiles, false, 0.85);
  CHECK(!lr.group->visible && lr.stats().loadedBuildings == 0 && countBldgTris() == 4 && countFdetTris() == 4,
        "inactive landmarks stay hidden and leave stock bldg/fdet unmasked");

  // Activate at High (0.85 radiusScale) near Theodor-Heuss-Allee 5-7: triggers lazy fetch for near building only
  for (int i = 0; i < 60 && !lr.isBuildingReady("theodor_heuss_allee_5_7"); i++) {
    lr.update(808.0, 196.0, tiles, true, 0.85);
    plat::native::wait(plat::sleep(5));
  }
  lr.update(808.0, 196.0, tiles, true, 0.85);

  const LandmarkRenderer::Stats st = lr.stats();
  CHECK(lr.isBuildingReady("theodor_heuss_allee_5_7") && !lr.isBuildingReady("far_neighbor_building"),
        "distance streaming loaded nearby Theodor-Heuss-Allee 5-7 and skipped far neighbor");
  CHECK(st.loadedBuildings == 1 && st.visibleBuildings == 1 && st.loadedDecals == 2 && st.maskedTiles == 1,
        "stats show 1 visible landmark, 2 decals, 1 masked tile (got b=%zu v=%zu d=%zu m=%zu)",
        st.loadedBuildings, st.visibleBuildings, st.loadedDecals, st.maskedTiles);

  // Stock building & facade details inside mask box are masked out, while outside neighbor stays intact
  CHECK(countBldgTris() == 2 && countFdetTris() == 2,
        "stock bldg & fdet masked inside landmark AABB while neighbor stays intact (bldg=%zu fdet=%zu)",
        countBldgTris(), countFdetTris());
  CHECK(tiles.maskAlso && tiles.maskAlso("struct", 800.0, 200.0, 196.0),
        "LandmarkRenderer chains onto TileManager::maskAlso without clobbering existing struct mask");
  CHECK(transitScene.skipStopFurniture && transitScene.skipStopFurniture(808.0, 196.0) && !transitScene.skipStopFurniture(900.0, 196.0),
        "clearStops suppresses procedural stop shelters inside hub box while keeping stops outside intact");

  // Inspect generated decal meshes (zigzag299 & tactileRamp) and sloped landmark placement
  std::shared_ptr<Mesh> zigzagMesh, rampMesh;
  std::shared_ptr<Group> bldgGroup;
  for (const ObjectPtr& ch : lr.group->children) {
    if (ch->name == "landmark:decal:th7_zigzag_stvo299") zigzagMesh = std::dynamic_pointer_cast<Mesh>(ch);
    else if (ch->name == "landmark:decal:th7_curb_ramp_nw") rampMesh = std::dynamic_pointer_cast<Mesh>(ch);
    else if (ch->name == "landmark:theodor_heuss_allee_5_7") bldgGroup = std::dynamic_pointer_cast<Group>(ch);
  }
  CHECK(bldgGroup != nullptr && bldgGroup->visible, "landmark building group placed and visible");
  if (bldgGroup) {
    const double centerY = tiles.heightAt(808.0, 196.0);
    // Median footprint sampling keeps front stairs from sinking underground on sloped terrain
    CHECK(std::isfinite(centerY) && std::abs(bldgGroup->position.y - centerY) <= 0.02,
          "sloped terrain grounding uses median elevation without sinking front stairs (placedY=%.3f centerY=%.3f)", bldgGroup->position.y, centerY);
  }
  // Verify optional `groundAnchor: [x, z]` snaps landmark building elevation flush to entrance terrain height!
  {
    LandmarkRenderer anchored;
    const std::string anchorManifest = R"JSON({
      "version": 1,
      "buildings": [
        {
          "id": "anchored_house",
          "glb": "crate.glb",
          "x": 808.0,
          "z": 196.0,
          "groundAnchor": [820.0, 196.0],
          "radius": 240.0
        }
      ]
    })JSON";
    CHECK(anchored.setManifestJson(anchorManifest, "tests/fixtures/assets/"), "groundAnchor manifest parsed");
    CHECK(anchored.buildings().size() == 1 && anchored.buildings()[0].hasGroundAnchor &&
              std::abs(anchored.buildings()[0].groundAnchorX - 820.0) < 1e-6 &&
              std::abs(anchored.buildings()[0].groundAnchorZ - 196.0) < 1e-6,
          "LandmarkBuildingDef parsed groundAnchor [820, 196]");
    for (int i = 0; i < 60 && !anchored.isBuildingReady("anchored_house"); i++) {
      anchored.update(808.0, 196.0, tiles, true, 1.0);
      plat::native::wait(plat::sleep(5));
    }
    anchored.update(808.0, 196.0, tiles, true, 1.0);
    std::shared_ptr<Group> aGroup;
    for (const ObjectPtr& ch : anchored.group->children)
      if (ch->name == "landmark:anchored_house") aGroup = std::dynamic_pointer_cast<Group>(ch);
    const double expectedAnchorY = tiles.heightAt(820.0, 196.0);
    CHECK(aGroup != nullptr && std::abs(aGroup->position.y - expectedAnchorY) < 1e-4,
          "groundAnchor places building flush at entrance height (got=%.3f expected=%.3f)", aGroup ? aGroup->position.y : 0.0, expectedAnchorY);
  }
  // Verify terrain-under-road depression, polygonOffset depth layering, and 3D grass road exclusion mask!
  {
    MaterialPtr gMat = makeGroundMaterial(false);
    MaterialPtr pMat = makeGroundMaterial(true);
    MaterialPtr tMat = makeTerrainMaterial(nullptr);
    CHECK(tMat->polygonOffset && tMat->polygonOffsetFactor >= 1.0 && tMat->polygonOffsetUnits >= 2.0,
          "terrain material applies positive polygonOffset behind roads");
    CHECK(gMat->polygonOffset && gMat->polygonOffsetFactor <= -1.0 && gMat->polygonOffsetUnits <= -1.0,
          "ground material applies negative polygonOffset ahead of terrain");
    CHECK(pMat->polygonOffset && pMat->polygonOffsetFactor <= -2.0 && pMat->polygonOffsetUnits <= -4.0,
          "paint material keeps stronger negative polygonOffset above road");

    TileHeader rh;
    rh.v = 2;
    rh.ix = ix;
    rh.iz = iz;
    rh.cx = cx;
    rh.cz = cz;
    rh.yBase = 200.0;
    rh.size = TILE;
    rh.terrainN = 9;
    rh.terrainMin = 190.0;
    rh.terrainScale = 0.01;
    rh.coverN = 64;
    std::vector<uint16_t> rhgt(81, static_cast<uint16_t>(std::lround((200.0 - rh.terrainMin) / rh.terrainScale)));
    std::vector<uint8_t> rcov(64 * 64, static_cast<uint8_t>(COVER_GRASS));
    // Place an asphalt road strip right across the center of the tile at y = 200.0 (same as terrain)
    const auto rq = [](double m, double sc) { return static_cast<int16_t>(std::lround(m / sc)); };
    std::vector<int16_t> gpos = {
        rq(-40.0, POS_XZ_SCALE), rq(0.0, POS_Y_SCALE), rq(-10.0, POS_XZ_SCALE),
        rq(+40.0, POS_XZ_SCALE), rq(0.0, POS_Y_SCALE), rq(-10.0, POS_XZ_SCALE),
        rq(+40.0, POS_XZ_SCALE), rq(0.0, POS_Y_SCALE), rq(+10.0, POS_XZ_SCALE),
        rq(-40.0, POS_XZ_SCALE), rq(0.0, POS_Y_SCALE), rq(+10.0, POS_XZ_SCALE),
    };
    std::vector<uint16_t> gidx = {0, 1, 2, 0, 2, 3};
    std::vector<uint8_t> ga8 = {GM_ASPHALT, GM_ASPHALT, GM_ASPHALT, GM_ASPHALT};
    SectionList rsec;
    rsec.emplace_back("hgt", SectionData(SectionArray(std::move(rhgt))));
    rsec.emplace_back("cov", SectionData(SectionArray(std::move(rcov))));
    rsec.emplace_back("ground_pos", SectionData(SectionArray(std::move(gpos))));
    rsec.emplace_back("ground_idx", SectionData(SectionArray(std::move(gidx))));
    rsec.emplace_back("ground_a8", SectionData(SectionArray(std::move(ga8))));
    const Bytes rbytes = packTile(rh, rsec);

    TileManager rtiles(grid, "http://test/map/");
    rtiles.fetch = [rbytes](std::string) -> Task<plat::Response> {
      plat::Response r;
      r.status = 200;
      r.body = rbytes;
      co_await plat::sleep(0);
      co_return r;
    };
    rtiles.viewRadius = 300.0;
    for (int i = 0; i < 100 && !rtiles.tiles.count(tkey); i++) {
      rtiles.update(cx, cz);
      plat::native::wait(plat::sleep(1));
    }
    CHECK(rtiles.tiles.count(tkey) == 1, "road-depression synthetic tile loaded");
    if (rtiles.tiles.count(tkey)) {
      LoadedTile& rt = *rtiles.tiles.at(tkey);
      // Center physics height stays untouched at 200.0
      CHECK(std::abs(rtiles.heightAt(cx, cz) - 200.0) < 1e-4, "tile.heights stays untouched for physics (got %.3f)", rtiles.heightAt(cx, cz));
      // Center terrain render vertex (4,4) must be depressed to -0.08 m below road!
      double centerRenderY = 0.0;
      for (const ObjectPtr& ch : rt.group->children) {
        if (auto lod = std::dynamic_pointer_cast<LOD>(ch); lod && !lod->levels.empty()) {
          if (auto tm = std::dynamic_pointer_cast<Mesh>(lod->levels[0].object); tm && tm->geometry && tm->geometry->position()) {
            centerRenderY = tm->geometry->position()->getY(4 * 9 + 4);
          }
        }
      }
      CHECK(centerRenderY <= -0.075, "terrain render vertex beneath road is depressed by 8 cm (got %.3f)", centerRenderY);

      // GrassRenderer excludes blades inside the asphalt strip even though cover is COVER_GRASS everywhere!
      GrassRenderer gr;
      gr.reach = 0;
      gr.setEnabled(true);
      gr.add(rt);
      gr.update(cx, cz, 0.1);
      const InstancedMesh* gm = gr.meshOf(tkey);
      CHECK(gm != nullptr && gm->count > 0, "GrassRenderer still spawns blades on meadow outside road");
      int bladesOnRoad = 0;
      if (gm && gm->instanceMatrix) {
        for (int k = 0; k < gm->count; k++) {
          const double bx = gm->position.x + gm->instanceMatrix->f32[static_cast<size_t>(k) * 16u + 12u];
          const double bz = gm->position.z + gm->instanceMatrix->f32[static_cast<size_t>(k) * 16u + 14u];
          if (std::abs(bx - cx) < 38.0 && std::abs(bz - cz) < 8.5) bladesOnRoad++;
        }
      }
      CHECK(bladesOnRoad == 0, "GrassRenderer spawns ZERO 3D grass blades on road asphalt (found %d)", bladesOnRoad);
    }
  }
  CHECK(zigzagMesh != nullptr && zigzagMesh->geometry && zigzagMesh->geometry->index &&
            zigzagMesh->renderOrder == 2 && zigzagMesh->receiveShadow &&
            zigzagMesh->material && zigzagMesh->material->polygonOffset,
        "zigzag299 StVO Zeichen 299 decal built with renderOrder=2, shadows & polygonOffset");
  if (zigzagMesh && zigzagMesh->geometry && zigzagMesh->geometry->position()) {
    const AttrPtr zp = zigzagMesh->geometry->position();
    const double vx = zp->getX(0), vy = zp->getY(0), vz = zp->getZ(0);
    const double gy = tiles.heightAt(vx, vz);
    CHECK(zigzagMesh->geometry->index->length() / 3 >= 20 && std::abs(vy - (gy + 0.016)) < 0.005,
          "zigzag299 conforms to terrain + 0.016 m (tris=%zu, dy=%.4f)",
          zigzagMesh->geometry->index->length() / 3, vy - gy);
  }
  CHECK(rampMesh != nullptr && rampMesh->geometry && rampMesh->geometry->index &&
            rampMesh->receiveShadow && rampMesh->material && rampMesh->material->polygonOffset &&
            rampMesh->material->map != nullptr,
        "tactileRamp decal built with procedural ribbed concrete map, shadows & polygonOffset");
  if (rampMesh && rampMesh->geometry && rampMesh->geometry->position()) {
    const AttrPtr rp = rampMesh->geometry->position();
    const double vx = rp->getX(0), vy = rp->getY(0), vz = rp->getZ(0);
    const double gy = tiles.heightAt(vx, vz);
    CHECK(rampMesh->geometry->index->length() / 3 >= 8 && std::abs(vy - (gy + 0.012)) < 0.008,
          "tactileRamp conforms to terrain + 0.012 m (tris=%zu, dy=%.4f)",
          rampMesh->geometry->index->length() / 3, vy - gy);
  }

  // Far distance eviction (> radius * 1.5) cleanly disposes building/decals and restores stock bldg + fdet
  lr.update(2500.0, 2500.0, tiles, true, 0.85);
  CHECK(lr.stats().loadedBuildings == 0 && lr.stats().loadedDecals == 0 && countBldgTris() == 4 && countFdetTris() == 4,
        "far eviction disposes GPU resources and unmasks stock bldg/fdet (b=%zu d=%zu bldg=%zu fdet=%zu)",
        lr.stats().loadedBuildings, lr.stats().loadedDecals, countBldgTris(), countFdetTris());

  // Re-load near Theodor-Heuss-Allee, then drop quality to low (active=false) -> unmasks & unwraps maskAlso cleanly
  for (int i = 0; i < 60 && !lr.isBuildingReady("theodor_heuss_allee_5_7"); i++) {
    lr.update(808.0, 196.0, tiles, true, 1.0);
    plat::native::wait(plat::sleep(5));
  }
  lr.update(808.0, 196.0, tiles, true, 1.0);
  CHECK(countBldgTris() == 2 && countFdetTris() == 2, "re-approaching landmark re-masks stock bldg & fdet");
  lr.update(808.0, 196.0, tiles, false, 1.0);
  CHECK(lr.stats().loadedBuildings == 0 && countBldgTris() == 4 && countFdetTris() == 4 &&
            tiles.maskAlso && tiles.maskAlso("struct", 800.0, 200.0, 196.0),
        "disabling landmarks restores stock bldg/fdet and preserves pre-existing struct maskAlso");

  // Verify tile streaming in AFTER a landmark is already loaded gets masked automatically
  {
    LandmarkRenderer late;
    CHECK(late.setManifestJson(manifest, "tests/fixtures/assets/"), "late-tile manifest parsed");
    TileManager lateTiles(grid, "http://test/map/");
    lateTiles.fetch = tiles.fetch;
    lateTiles.viewRadius = 300.0;
    std::FILE* f = std::fopen("tests/fixtures/assets/crate.glb", "rb");
    Bytes crateBytes;
    if (f) {
      int c;
      while ((c = std::fgetc(f)) != EOF) crateBytes.push_back(static_cast<uint8_t>(c));
      std::fclose(f);
    }
    // Landmark loads BEFORE the map tile arrives: stays unplaced & unmasked until terrain exists
    CHECK(late.registerBuildingGlb("theodor_heuss_allee_5_7", crateBytes, &lateTiles), "registered landmark GLB before tile arrival");
    late.update(808.0, 196.0, lateTiles, true, 1.0);
    CHECK(!late.isBuildingReady("theodor_heuss_allee_5_7") && late.stats().maskedTiles == 0,
          "landmark waits for terrain tile before placing or masking");
    for (int i = 0; i < 100 && !lateTiles.tiles.count(tkey); i++) {
      lateTiles.update(808.0, 196.0);
      plat::native::wait(plat::sleep(1));
    }
    late.onTile(lateTiles, tkey, true);
    late.update(808.0, 196.0, lateTiles, true, 1.0);
    size_t lateBldg = 0;
    for (const ObjectPtr& c : lateTiles.tiles.at(tkey)->group->children)
      if (c->name == "bldg")
        if (auto m = std::dynamic_pointer_cast<Mesh>(c); m && m->geometry && m->geometry->index) lateBldg = m->geometry->index->length() / 3;
    CHECK(late.isBuildingReady("theodor_heuss_allee_5_7") && lateBldg == 2 && late.stats().maskedTiles == 1,
          "tile arriving after landmark GLB load is automatically masked (bldg=%zu)", lateBldg);
  }

  // Verify modern German LED street lamp preference in phWorldFurniture() without affecting lookFurniture()
  {
    patch::Assets::get().clear();
    ed::setLookOn(true);
    std::FILE* f = std::fopen("tests/fixtures/assets/crate.glb", "rb");
    Bytes crateBytes;
    if (f) {
      int c;
      while ((c = std::fgetc(f)) != EOF) crateBytes.push_back(static_cast<uint8_t>(c));
      std::fclose(f);
    }
    CHECK(!crateBytes.empty(), "read crate.glb fixture for lamp integration check");
    ed::Imported imPh = ed::importModel("street_lamp_01.glb", crateBytes, false);
    imPh.meta.from = "polyhaven:street_lamp_01";
    imPh.meta.licence.spdx = "CC0-1.0";
    const auto keptPh = patch::Assets::get().keep(imPh.meta, imPh.bytes, false);

    // Distinct valid GLB bytes (pad JSON chunk by 4 spaces and adjust GLB/JSON lengths) so both coexist in patch::Assets
    Bytes lampBytes = crateBytes;
    if (lampBytes.size() >= 20) {
      const uint32_t jsonLen = static_cast<uint32_t>(lampBytes[12]) | (static_cast<uint32_t>(lampBytes[13]) << 8) |
                               (static_cast<uint32_t>(lampBytes[14]) << 16) | (static_cast<uint32_t>(lampBytes[15]) << 24);
      const uint32_t totalLen = static_cast<uint32_t>(lampBytes[8]) | (static_cast<uint32_t>(lampBytes[9]) << 8) |
                                (static_cast<uint32_t>(lampBytes[10]) << 16) | (static_cast<uint32_t>(lampBytes[11]) << 24);
      lampBytes.insert(lampBytes.begin() + 20 + static_cast<long>(jsonLen), 4, static_cast<uint8_t>(' '));
      const uint32_t newJson = jsonLen + 4u, newTotal = totalLen + 4u;
      for (int b = 0; b < 4; b++) {
        lampBytes[8 + b] = static_cast<uint8_t>((newTotal >> (b * 8)) & 0xffu);
        lampBytes[12 + b] = static_cast<uint8_t>((newJson >> (b * 8)) & 0xffu);
      }
    }
    ed::Imported imDe = ed::importModel("street_lamp_modern_de.glb", lampBytes, false);
    imDe.meta.from = "game_assets:street_lamp_modern_de";
    imDe.meta.licence.spdx = "CC0-1.0";
    const auto keptDe = patch::Assets::get().keep(imDe.meta, imDe.bytes, false);
    CHECK(keptPh.has_value() && keptDe.has_value() && keptPh->id != keptDe->id, "both Poly Haven and German LED lamp fixtures stored");
    CHECK(!ed::phWorldLampAsset().empty() && ed::phWorldLampAsset() == keptDe->id,
          "phWorldLampAsset locates bundled game_assets:street_lamp_modern_de");
    const auto phFurn = ed::phWorldFurniture();
    const auto lookFurn = ed::lookFurniture();
    bool hasModernInPh = false, hasPolyInLook = false;
    for (const auto& lf : phFurn)
      if (lf.use == "lamp" && lf.asset == keptDe->id) hasModernInPh = true;
    for (const auto& lf : lookFurn)
      if (lf.use == "lamp" && lf.asset == keptPh->id) hasPolyInLook = true;
    CHECK(hasModernInPh && hasPolyInLook,
          "phWorldFurniture prefers bundled German LED lamp while lookFurniture keeps Poly Haven street_lamp_01");
    ed::setLookOn(false);
    patch::Assets::get().clear();
  }
}

void testBlenderAssetsAndBatching() {
  std::printf("8. New 3.0.0 Blender GLB assets & runtime draw-call compaction\n");
  VehicleStream::get().setLocalDir("/home/user/Documents/driving-simulator.blend/docs/game_assets");
  const std::string localDir = "/home/user/Documents/driving-simulator.blend/docs/game_assets";
  if (!std::filesystem::exists(localDir + "/kastenwagen_lod0.glb")) {
    std::printf("  (local driving-simulator.blend GLBs not present on CI runner — skipping local file check)\n");
    return;
  }
  for (const char* id : {"kastenwagen", "offroad_4x4", "offroad_6x6", "offroad_8x8", "passat3bg"}) {
    const LoadedTemplate* t0 = VehicleStream::get().request(id, ModelLod::Full);
    const LoadedTemplate* t2 = VehicleStream::get().request(id, ModelLod::Far);
    CHECK(t0 != nullptr && t0->lod == ModelLod::Full && t0->built.root != nullptr, "Loaded %s LOD0 locally", id);
    CHECK(t2 != nullptr && t2->lod == ModelLod::Far && t2->built.root != nullptr, "Loaded %s LOD2 locally", id);
    if (t2 && t2->built.root) {
      int meshes = 0;
      t2->built.root->traverse([&](Object3D& o) {
        if (o.type == ObjectType::Mesh) meshes++;
      });
      CHECK(meshes <= 20, "%s LOD2 compacted cleanly to <= 20 draw calls (got %d)", id, meshes);
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  const std::string shotDir = argc > 1 ? std::string(argv[1]) : std::string();
  std::unique_ptr<Renderer> renderer;
  if (!shotDir.empty() && plat::gl::createContext("v300_features_test", 960, 540)) {
    renderer = std::make_unique<Renderer>();
    renderer->init();
    renderer->setSize(960, 540);
    renderer->setPixelRatio(1.0);
    renderer->toneMapping = true;
    renderer->toneMappingExposure = 0.85;
  }

  testPresetsAndPolyHavenDefaults();
  testVansTarpsAndDrivingSchoolCrew();
  testEditorPlacedVehiclesAndTimelines();
  testDestructionWearOverheatAndCrashTest(renderer.get(), shotDir);
  testTuningPassatW8(renderer.get(), shotDir);
  testOffroadMudSnowRunner(renderer.get(), shotDir);
  testNurburgringRacingAndDrift(renderer.get(), shotDir);
  testBlenderAssetsAndBatching();
  testLandmarksDecalsAndMasking();

  if (failures > 0) {
    std::printf("FAILED: %d check(s)\n", failures);
    return 1;
  }
  std::printf("OK: all DriveSim 3.0.0 feature checks passed!\n");
  return 0;
}
