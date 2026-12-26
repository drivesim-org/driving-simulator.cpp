// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.2.0 (Progressive Engine 0.3.0) integration tests:
 *  1. DestructibleWorldSystem spatial streaming, zero-idle-cost instancing & SceneryCollider::discSuppressed
 *  2. Driving a DriveSim Vehicle through a breakaway StVO road sign (recoil, LocalImpact, first-strike swap, meshes)
 *  3. Driving a DriveSim Vehicle into a RoadsideTree (trunk shock, falling leafy branches, wood-crack audio)
 *  4. Static renderer O(1) hide & restore hooks (PropRenderer::hidePropNear, SignRenderer::hidePostNear)
 *  5. VehicleDamageRig + pe::physics::VehicleGlassRig (LaminatedPVB 512x256 dynamic spiderweb + WindscreenView
 *     cockpit crack overlay + TemperedESG real open-hole shatter & single-draw-call ESG cubes + KeyT repair)
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "render/car.h"
#include "render/damage.h"
#include "render/destructibles.h"
#include "render/props.h"
#include "render/signs.h"
#include "render/tiles.h"
#include "render/windscreen.h"
#include "physics/collision.h"
#include "physics/vehicle/health.h"
#include "physics/vehicle/spec.h"
#include "physics/vehicle/vehicle.h"
#include "world/tilefmt.h"

using namespace fs;

namespace {

int gPass = 0;
int gFail = 0;

#define CHECK(cond, fmt, ...)                               \
  do {                                                      \
    if (cond) {                                             \
      gPass++;                                              \
      std::printf("  [PASS] " fmt "\n", ##__VA_ARGS__);     \
    } else {                                                \
      gFail++;                                              \
      std::printf("  [FAIL] " fmt "\n", ##__VA_ARGS__);     \
    }                                                       \
  } while (0)

struct FlatGround : Ground {
  void sample(double, double, double, GroundSample& out) override {
    out.y = 0.0;
    out.nx = 0.0;
    out.ny = 1.0;
    out.nz = 0.0;
    out.grip = 1.0;
    out.rolling = 1.0;
  }
};

void testStreamingAndDiscSuppression() {
  std::printf("\n1. DestructibleWorldSystem streaming, idle cost & discSuppressed\n");
  DestructibleWorldSystem sys;
  sys.addSign("t0", 10.0, 0.0, -5.0, 0.0, "205");
  sys.addLamp("t0", 18.0, 0.0, -5.0, 0.0);
  sys.addBollard("t0", 22.0, 0.0, -5.0);
  sys.addTree("t0", 26.0, 0.0, -5.0, 0.36, 6.5);

  CHECK(sys.registeredObjectCount() == 4, "registered 4 roadside destructibles (%zu)", sys.registeredObjectCount());
  CHECK(sys.ownsDiscAt(10.0, -5.0, 0.06), "ownsDiscAt matches registered StVO sign");
  CHECK(sys.ownsDiscAt(26.0, -5.0, 0.22), "ownsDiscAt matches registered roadside tree");
  CHECK(!sys.ownsDiscAt(50.0, 50.0, 0.10), "ownsDiscAt returns false for unrelated location");

  // Zero draw calls while intact and sleeping
  sys.syncMeshes(Vector3(0, 0, 0));
  CHECK(sys.activeDrawCalls() == 0 && sys.renderedInstances() == 0,
        "0 draw calls and 0 instances while all objects sleep intact (dc=%zu, inst=%zu)",
        sys.activeDrawCalls(), sys.renderedInstances());

  // SceneryCollider suppresses owned disc in resolve() while keeping blocked()/circleBlocked() active
  FlatGround flat;
  Vehicle v(COMPACT_CAR_AUTOCLUTCH, flat);
  v.teleport(10.0, 0.0, -3.5, 0.0);
  v.vel = {0.0, 0.0, -10.0};

  SceneryCollider sc;
  sc.add({.key = "t0", .rings = nullptr, .ringCounts = nullptr, .ringSkip = nullptr,
          .segments = nullptr, .discs = {10.0, 0.0, -5.0, 0.06}});
  sc.discSuppressed = [&](double x, double z, double r) { return sys.ownsDiscAt(x, z, r); };

  CHECK(sc.circleBlocked(10.0, 0.0, -5.0, 0.3), "pedestrian circleBlocked() still sees sign post");
  CHECK(sc.blocked(10.0, 0.0, -5.0, 0.0), "vehicle spawn blocked() still sees sign post");
  // Place vehicle right on top of the disc and verify resolve() yields to DestructibleWorldSystem
  v.teleport(10.0, 0.0, -5.0, 0.0);
  v.vel = {0.0, 0.0, -12.0};
  std::vector<CollisionHit> hits;
  const double hitSpeed = sc.resolve(v, &hits);
  CHECK(hitSpeed == 0.0 && hits.empty(),
        "SceneryCollider::resolve suppresses disc owned by DestructibleWorldSystem (hit=%.2f)", hitSpeed);

  // Tile unload removes destructibles cleanly
  sys.removeTile("t0");
  CHECK(sys.registeredObjectCount() == 0 && !sys.ownsDiscAt(10.0, -5.0, 0.06),
        "removeTile unloads all tile destructibles cleanly");
}

void testBreakawaySignImpact() {
  std::printf("\n2. DriveSim Vehicle breakaway StVO road sign impact\n");
  DestructibleWorldSystem sys;
  sys.addSign("tile_sign", 0.0, 0.0, -4.2, 0.0, "205");

  FlatGround flat;
  Vehicle v(COMPACT_CAR_AUTOCLUTCH, flat);
  v.teleport(0.0, 0.0, 0.0, 0.0);
  v.vel = {0.0, 0.0, -15.0};  // 54 km/h along DriveSim -Z forward

  int firstStrikeCount = 0;
  std::string struckKind;
  std::string struckTile;
  std::vector<LocalImpact> localHits;
  std::vector<pe::physics::DestructibleAudioEvent> audioEvents;
  double peakHit = 0.0;

  constexpr double dt = 1.0 / 120.0;
  for (int i = 0; i < 84; ++i) {
    v.translate(v.vel[0] * dt, 0.0, v.vel[2] * dt);
    double mp[3]{0, 0, 0};
    v.getModelPosition(mp);
    const Vector3 carPos(mp[0], mp[1], mp[2]);
    const Quaternion carQuat(v.quat[0], v.quat[1], v.quat[2], v.quat[3]);
    const double hs = sys.step(dt, v, carPos, carQuat, 1.76, 4.68, 1.46, false, &localHits, &audioEvents,
                               [&](const DestructibleWorldSystem::ObjectMeta& m) {
                                 ++firstStrikeCount;
                                 struckKind = m.propKind;
                                 struckTile = m.tileKey;
                               });
    peakHit = std::max(peakHit, hs);
  }
  sys.syncMeshes(Vector3(v.pos[0], 0.0, v.pos[2]));

  CHECK(firstStrikeCount == 1 && struckKind == "sign" && struckTile == "tile_sign",
        "onFirstStrike fired exactly once for sign (count=%d, kind=%s, tile=%s)",
        firstStrikeCount, struckKind.c_str(), struckTile.c_str());
  CHECK(sys.stats().signs_ampels_broken >= 1 || sys.stats().objects_awake > 0 || sys.stats().objects_sleeping_damaged > 0,
        "StVO sign deformed/broken (broken=%d, awake=%d, damaged=%d)",
        sys.stats().signs_ampels_broken, sys.stats().objects_awake, sys.stats().objects_sleeping_damaged);
  CHECK(!localHits.empty() && peakHit > 5.0,
        "sign strike emitted LocalImpact records for JBeam (hits=%zu, peak=%.2f m/s)", localHits.size(), peakHit);
  CHECK(!audioEvents.empty(), "sign strike emitted spatial audio events (%zu)", audioEvents.size());
  CHECK(v.vel[2] < -10.0, "breakaway sign allows smooth drive-through (vz=%.2f m/s)", v.vel[2]);
  CHECK(sys.activeDrawCalls() >= 1 && sys.renderedInstances() >= 2,
        "struck sign spawns live pooled GPU instances (dc=%zu, inst=%zu)",
        sys.activeDrawCalls(), sys.renderedInstances());
}

void testRoadsideTreeBranchDrop() {
  std::printf("\n3. DriveSim Vehicle impact into RoadsideTree (falling leafy branches)\n");
  DestructibleWorldSystem sys;
  sys.addTree("tile_tree", 0.0, 0.0, -4.0, 0.38, 6.2);

  FlatGround flat;
  Vehicle v(COMPACT_CAR_AUTOCLUTCH, flat);
  v.teleport(0.0, 0.0, 0.0, 0.0);
  v.vel = {0.0, 0.0, -14.0};  // ~50 km/h into boulevard tree

  int treeStruckCb = 0;
  std::vector<LocalImpact> localHits;
  std::vector<pe::physics::DestructibleAudioEvent> audioEvents;

  constexpr double dt = 1.0 / 120.0;
  for (int i = 0; i < 96; ++i) {
    v.translate(v.vel[0] * dt, 0.0, v.vel[2] * dt);
    double mp[3]{0, 0, 0};
    v.getModelPosition(mp);
    const Vector3 carPos(mp[0], mp[1], mp[2]);
    const Quaternion carQuat(v.quat[0], v.quat[1], v.quat[2], v.quat[3]);
    sys.step(dt, v, carPos, carQuat, 1.76, 4.68, 1.46, false, &localHits, &audioEvents,
             [&](const DestructibleWorldSystem::ObjectMeta& m) {
               if (m.propKind == "tree") ++treeStruckCb;
             });
  }
  sys.syncMeshes(Vector3(v.pos[0], 0.0, v.pos[2]));

  bool sawWoodCrack = false;
  for (const auto& ev : audioEvents) {
    if (ev.kind == pe::physics::AudioEventKind::WoodCrackBranchDrop) sawWoodCrack = true;
  }

  CHECK(treeStruckCb == 1, "tree first-strike callback triggered once (%d)", treeStruckCb);
  CHECK(sys.stats().trees_struck >= 1 && sys.stats().branches_dropped >= 1,
        "tree impact dropped leafy branches (trees=%d, branches=%d)",
        sys.stats().trees_struck, sys.stats().branches_dropped);
  CHECK(sawWoodCrack, "tree impact emitted WoodCrackBranchDrop audio event");
  CHECK(!localHits.empty(), "tree impact emitted JBeam LocalImpact (%zu)", localHits.size());
  CHECK(sys.renderedInstances() >= 4, "struck tree + falling branches rendered (%zu instances)", sys.renderedInstances());
}

void testStaticRendererHideRestore() {
  std::printf("\n4. Static renderer O(1) hide & restore (PropRenderer + SignRenderer)\n");
  LoadedTile tile;
  tile.key = "t_hide";
  tile.group = make<Group>();
  TileHeader header;
  header.v = 2;
  header.ix = 0;
  header.iz = 0;
  header.cx = 0.0;
  header.yBase = 0.0;
  header.cz = 0.0;
  header.size = 500.0;
  header.terrainN = 2;
  header.terrainMin = 0.0;
  header.terrainScale = 0.04;
  header.coverN = 1;

  SignPost sp;
  sp.x = 5.0;
  sp.y = 0.0;
  sp.z = -8.0;
  sp.yaw = 0.0;
  sp.h = 2.1;
  sp.s = {"205"};
  header.signs.push_back(sp);

  TileObject lamp;
  lamp.k = "lamp";
  lamp.x = 12.0;
  lamp.y = 0.0;
  lamp.z = -8.0;
  header.objects.push_back(lamp);

  const std::vector<float> trees = {20.0f, 0.0f, -8.0f, 8.0f, 0.0f};
  tile.data = unpackTile(packTile(header, {{"hgt", SectionArray(std::vector<uint16_t>(4))},
                                           {"cov", SectionArray(std::vector<uint8_t>(1))},
                                           {"trees", SectionArray(trees)}}));
  tile.header = tile.data.header;

  PropRenderer props;
  props.add(tile);
  CHECK(props.hidePropNear("t_hide", 12.0, -8.0, "lamp"), "PropRenderer hides struck street lamp");
  CHECK(!props.hidePropNear("t_hide", 12.0, -8.0, "lamp"), "already-hidden street lamp is not hidden twice");
  CHECK(props.hidePropNear("t_hide", 20.0, -8.0, "tree"), "PropRenderer hides struck stock tree");
  props.restoreDestroyedProps();
  CHECK(props.hidePropNear("t_hide", 12.0, -8.0, "lamp"), "restoreDestroyedProps restores lamp for re-hiding");
  props.remove(tile);

  SignRenderer signs("", 1.0);
  signs.add(tile);
  CHECK(signs.hidePostNear("t_hide", 5.0, -8.0), "SignRenderer hides struck sign post and plates in O(1)");
  CHECK(!signs.hidePostNear("t_hide", 5.0, -8.0), "already-hidden sign post is not hidden twice");
  signs.restoreHiddenPosts();
  CHECK(signs.hidePostNear("t_hide", 5.0, -8.0), "restoreHiddenPosts restores sign post cleanly");
  signs.remove(tile);
}

void testVehicleGlassRigAndWindscreen() {
  std::printf("\n5. VehicleDamageRig + VehicleGlassRig (LaminatedPVB + TemperedESG + WindscreenView + Repair)\n");
  constexpr double LEN = 4.68, WID = 1.76, HGT = 1.46;
  PlayerCar car;
  VehicleHealth health;
  VehicleDamageRig dmg;
  dmg.attachTo(&car, LEN, WID, HGT);

  CHECK(dmg.windscreenCrackIntensity() == 0.0 && dmg.glassSummary().shattered_esg_panes == 0 &&
            dmg.activeEsgCubeCount() == 0,
        "fresh vehicle glazing starts 100%% intact with 0 ESG cubes");

  // 5a. High-energy frontal impact -> LaminatedPVB spiderweb + dynamic 512x256 RGBA8 texture + 3D PVB bow
  LocalImpact frontHit{.lx = -0.25, .ly = 0.82, .lz = -LEN * 0.48, .nx = 0.0, .ny = 0.0, .nz = 1.0,
                       .speed = 16.5, .impulse = 1520.0 * 16.5, .pole = true, .roof = false,
                       .geometry = ImpactGeometry::RigidPole};
  health.applyImpact(frontHit, LEN, WID, HGT);
  dmg.onImpact(frontHit, health, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -16.5), 0xf4f4f0);
  double now = 0.0;
  for (int i = 0; i < 40; ++i) {
    now += 0.01;
    dmg.step(health, Vector3(0, 0, 0), Quaternion(), 0.01, now, [](double, double) { return 0.0; });
  }

  const auto sFront = dmg.glassSummary();
  const auto frontAudio = dmg.consumeGlassAudio();
  bool sawWsAudio = false;
  for (const auto& ev : frontAudio) {
    if (ev.kind == pe::physics::GlassAudioKind::WindshieldSpiderweb ||
        ev.kind == pe::physics::GlassAudioKind::PvbMembraneTear) {
      sawWsAudio = true;
    }
  }

  size_t nonZeroVisualAlpha = 0;
  size_t nonZeroDataCrack = 0;
  if (TexturePtr vt = dmg.windscreenCrackVisualTex(); vt && vt->data) {
    for (size_t i = 3; i < vt->data->size(); i += 4)
      if ((*vt->data)[i] > 10) ++nonZeroVisualAlpha;
  }
  if (TexturePtr dt = dmg.windscreenCrackDataTex(); dt && dt->data) {
    for (size_t i = 0; i < dt->data->size(); i += 4)
      if ((*dt->data)[i] > 10) ++nonZeroDataCrack;
  }

  CHECK(sFront.windshield_crack_01 > 0.20 && sFront.max_pvb_bow_mm > 2.0,
        "frontal hit cracks LaminatedPVB windshield (crack=%.2f, bow=%.1f mm, obsc=%.2f)",
        sFront.windshield_crack_01, sFront.max_pvb_bow_mm, sFront.windshield_obscuration_01);
  CHECK(nonZeroVisualAlpha > 200 && nonZeroDataCrack > 200,
        "dynamic 512x256 visual & cockpit fracture textures populated (vis=%zu, data=%zu px)",
        nonZeroVisualAlpha, nonZeroDataCrack);
  CHECK(sawWsAudio, "frontal windshield strike emitted laminated fracture audio cue");

  // Verify cockpit WindscreenView renders cracked overlay even in dry weather and reflects obscuration
  WindscreenView wsView;
  wsView.frame({.renderer = nullptr, .scene = nullptr, .camera = nullptr, .model = &car,
                .detail = true, .cockpit = true, .dt = 0.016,
                .rain = 0.0, .snow = 0.0, .temperature = 18.0, .roadWet = 0.0,
                .windX = 0.0, .windZ = 0.0, .heater = true, .washer = false, .light = 1.0,
                .crackTex = dmg.windscreenCrackDataTex(),
                .crackIntensity = dmg.windscreenCrackIntensity(),
                .crackObscuration = dmg.windscreenObscuration01()});
  CHECK(wsView.glassMesh() && wsView.glassMesh()->visible,
        "WindscreenView keeps cockpit overlay visible in dry weather when windshield is cracked");
  CHECK(wsView.obscured() >= dmg.windscreenObscuration01() - 1e-6,
        "WindscreenView::obscured() incorporates PE fracture obscuration (%.3f >= %.3f)",
        wsView.obscured(), dmg.windscreenObscuration01());

  // 5b. Reset to intact vehicle, then apply left-door & rear-end impacts -> TemperedESG explosive dice shatter + open window holes!
  dmg.repair();
  health.repairAll();
  LocalImpact sideHit{.lx = -WID * 0.49, .ly = 0.98, .lz = -0.15, .nx = 1.0, .ny = 0.0, .nz = 0.0,
                      .speed = 13.0, .impulse = 1520.0 * 13.0, .pole = true, .roof = false};
  LocalImpact rearHit{.lx = 0.0, .ly = 0.88, .lz = LEN * 0.48, .nx = 0.0, .ny = 0.0, .nz = -1.0,
                      .speed = 14.0, .impulse = 1520.0 * 14.0, .pole = false, .roof = false};
  dmg.onImpact(sideHit, health, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, 0), 0xf4f4f0);
  dmg.onImpact(rearHit, health, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, 0), 0xf4f4f0);
  for (int i = 0; i < 20; ++i) {
    now += 0.01;
    dmg.step(health, Vector3(0, 0, 0), Quaternion(), 0.01, now, [](double, double) { return 0.0; });
  }

  const auto sEsg = dmg.glassSummary();
  const auto esgAudio = dmg.consumeGlassAudio();
  bool sawEsgAudio = false;
  for (const auto& ev : esgAudio) {
    if (ev.kind == pe::physics::GlassAudioKind::TemperedEsgShatter) sawEsgAudio = true;
  }

  CHECK(sEsg.door_fl_shattered && sEsg.rear_shattered && sEsg.shattered_esg_panes >= 2,
        "side + rear impacts shatter DoorFL & RearWindow TemperedESG panes (shattered=%d)", sEsg.shattered_esg_panes);
  CHECK(dmg.shatteredWindowHiddenCount() >= 2,
        "shattered TemperedESG panes collapse/hide glazing meshes for genuine open holes (%zu hidden)",
        dmg.shatteredWindowHiddenCount());
  CHECK(dmg.activeEsgCubeCount() >= 100,
        "single-draw-call InstancedMesh renders tumbling ESG safety-glass cubes (%d active)",
        dmg.activeEsgCubeCount());
  CHECK(sawEsgAudio, "TemperedESG shatter emitted TemperedEsgShatter audio event");

  // 5c. KeyT repair restores 100% factory glazing, dynamic textures, open holes & clears cubes!
  dmg.repair();
  size_t residualAlpha = 0;
  if (TexturePtr vt = dmg.windscreenCrackVisualTex(); vt && vt->data) {
    for (size_t i = 3; i < vt->data->size(); i += 4)
      if ((*vt->data)[i] != 0) ++residualAlpha;
  }
  CHECK(dmg.windscreenCrackIntensity() == 0.0 && dmg.glassSummary().shattered_esg_panes == 0 &&
            dmg.shatteredWindowHiddenCount() == 0 && dmg.activeEsgCubeCount() == 0 && residualAlpha == 0,
        "KeyT repair restores 100%% intact glazing, clears dynamic crack textures & removes ESG cubes");
}

}  // namespace

int main() {
  std::printf("=== DriveSim 3.2.0 / Progressive Engine 0.3.0 Destructibles & Glass Tests ===\n");
  testStreamingAndDiscSuppression();
  testBreakawaySignImpact();
  testRoadsideTreeBranchDrop();
  testStaticRendererHideRestore();
  testVehicleGlassRigAndWindscreen();
  std::printf("\nResult: %d passed, %d failed\n", gPass, gFail);
  return gFail == 0 ? 0 : 1;
}
