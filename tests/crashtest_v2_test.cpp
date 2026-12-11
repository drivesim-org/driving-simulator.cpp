// SPDX-License-Identifier: AGPL-3.0-only
// LINK: game render sim engine world core platform geo
/**
 * DriveSim 3.0.0 — Vehicle Destruction Engine v2 (BeamNG / Wreckfest Level) Unit Tests.
 *
 * Verifies:
 *  1. 44-node, ~150-beam JBeam-Lite structural cage & progressive 150 ms slow-mo crumple wave
 *     (t=0ms == 0 < t=20ms < t=70ms < t=150ms, zero 1-frame snap, upward hood V-tent buckling);
 *  2. Distinct asymmetric deformation signatures:
 *       - rigidPole center V-wrap (center crush >> outer corners + outer fenders pulled inward),
 *       - 40% offsetBarrier (left rail & A-pillar crush >> right rail),
 *       - concreteWall (symmetric frontal crush),
 *       - rolloverRoof (asymmetric roof pillar collapse),
 *       - sideTBone & rearEnd;
 *  3. 4-stage panel damage lifecycle: Intact -> Deformed -> Dangling (hinge wobble) -> Detached
 *     (multi-bounce tumbling debris);
 *  4. Mechanical, suspension & electrical cascade: wheel camber/toe bend, steering pull/wobble,
 *     individual FL headlight kill vs intact FR headlight, and pressurized radiator rupture;
 *  5. Exact epsilon/bitwise restoration on KeyT repair (including real Passat B5 GP GLB when present).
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
#include "game/crashtest.h"
#include "platform/native/native.h"
#include "render/car.h"
#include "render/damage.h"
#include "render/expvehicle.h"
#include "render/vehiclestream.h"
#include "sim/jbeam.h"
#include "sim/vehicle/health.h"
#include "sim/vehicle/spec.h"
#include "sim/vehicle/vehicle.h"

using namespace fs;

namespace {

int gPass = 0;
int gFail = 0;

#define CHECK(cond, fmt, ...)                                         \
  do {                                                                \
    if (cond) {                                                       \
      gPass++;                                                        \
      std::printf("  [PASS] " fmt "\n", ##__VA_ARGS__);               \
    } else {                                                          \
      gFail++;                                                        \
      std::printf("  [FAIL] " fmt "\n", ##__VA_ARGS__);               \
    }                                                                 \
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

void stepSlowMo(VehicleDamageRig& rig, const VehicleHealth& h, double totalSec, double& clockSec,
                const Vector3& pos = Vector3(0, 0, 0), const Quaternion& quat = Quaternion()) {
  // Simulate 60 Hz display at F8 0.10x slow-mo -> effDt = 1/600 s (~1.667 ms per rendered frame)
  constexpr double dt = 1.0 / 600.0;
  const int steps = std::max(1, static_cast<int>(std::llround(totalSec / dt)));
  for (int i = 0; i < steps; i++) {
    clockSec += dt;
    rig.step(h, pos, quat, dt, clockSec, [](double, double) { return 0.0; });
  }
}

void testProgressiveSlowMoCrumpleWave() {
  std::printf("\n1. Progressive 150 ms slow-mo crumple wave & Euler hood V-tent buckling\n");
  PlayerCar car;
  VehicleHealth h;
  VehicleDamageRig dmg;
  dmg.attachTo(&car, 4.68, 1.76, 1.46);

  CHECK(dmg.jbeam().nodes().size() == JB_NODE_COUNT && dmg.jbeam().beams().size() >= 120 && dmg.jbeam().beams().size() <= 170,
        "JBeam chassis initialized with %zu nodes and %zu structural beams",
        dmg.jbeam().nodes().size(), dmg.jbeam().beams().size());

  LocalImpact wallHit;
  wallHit.lx = 0.0;
  wallHit.ly = 0.52;
  wallHit.lz = -2.30;
  wallHit.nx = 0.0;
  wallHit.ny = 0.0;
  wallHit.nz = 1.0;
  wallHit.speed = 18.06;  // 65 km/h
  wallHit.impulse = 1480.0 * 18.06;
  wallHit.geometry = ImpactGeometry::FlatWall;

  h.applyImpact(wallHit, 4.68, 1.76, 1.46);
  dmg.onImpact(wallHit, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -18.06), 0xf4f4f0);

  // Immediately after onImpact() (t = 0 ms): ZERO 1-frame snap!
  const double disp0 = dmg.totalVertexDisplacement();
  CHECK(disp0 == 0.0 && dmg.jbeam().cascade().maxNodeDisp == 0.0,
        "Zero 1-frame snap at t=0 ms (mesh disp=%.4f, cage max=%.4f)", disp0, dmg.jbeam().cascade().maxNodeDisp);

  double now = 0.0;
  stepSlowMo(dmg, h, 0.020, now);
  const double disp20 = dmg.totalVertexDisplacement();
  const double cage20 = dmg.jbeam().cascade().maxNodeDisp;

  stepSlowMo(dmg, h, 0.050, now);  // cumulative 70 ms
  const double disp70 = dmg.totalVertexDisplacement();
  const double cage70 = dmg.jbeam().cascade().maxNodeDisp;

  stepSlowMo(dmg, h, 0.080, now);  // cumulative 150 ms
  const double disp150 = dmg.totalVertexDisplacement();
  const double cage150 = dmg.jbeam().cascade().maxNodeDisp;

  CHECK(disp20 > 0.05 && disp70 > disp20 * 1.35 && disp150 > disp70 * 1.08,
        "Smooth progressive 0.10x slow-mo wave: disp(20ms)=%.2f < disp(70ms)=%.2f < disp(150ms)=%.2f",
        disp20, disp70, disp150);
  CHECK(cage20 > 0.02 && cage70 > cage20 * 1.35 && cage150 > cage70 * 1.08,
        "JBeam cage progressive depth: cage(20ms)=%.3f m < cage(70ms)=%.3f m < cage(150ms)=%.3f m",
        cage20, cage70, cage150);

  const double hoodLift = dmg.jbeam().cascade().hoodTentLift;
  CHECK(hoodLift > 0.05 && dmg.jbeam().cascade().buckledBeams >= 4,
        "Euler compression buckling folds hood upward into V-tent (lift=%.3f m, buckledBeams=%d)",
        hoodLift, dmg.jbeam().cascade().buckledBeams);
}

void testAsymmetricDeformationSignatures() {
  std::printf("\n2. Distinct asymmetric impact signatures (wall, 40%% offset, rigid pole, rollover, side, rear)\n");

  // (a) Concrete wall: symmetric crush
  {
    JBeamChassis jb;
    jb.initDimensions(4.68, 1.76, 1.46);
    LocalImpact imp{.lx = 0.0, .ly = 0.50, .lz = -2.30, .nx = 0, .ny = 0, .nz = 1,
                    .speed = 18.5, .geometry = ImpactGeometry::FlatWall};
    jb.injectImpact(imp);
    for (int i = 0; i < 60; i++) jb.step(0.005, i * 0.005);
    const double cL = jb.nodeDisplacement(JB_F_BUMP_CL).z;
    const double cR = jb.nodeDisplacement(JB_F_BUMP_CR).z;
    const double rL = jb.nodeDisplacement(JB_F_RAIL_L).z;
    const double rR = jb.nodeDisplacement(JB_F_RAIL_R).z;
    CHECK(cL > 0.30 && cR > 0.30 && std::abs(cL - cR) < 0.025 && std::abs(rL - rR) < 0.025,
          "concreteWall produces symmetric frontal crush (bumper L=%.3f R=%.3f, rail L=%.3f R=%.3f)", cL, cR, rL, rR);
  }

  // (b) 40% Offset barrier (left overlap): left rail & A-pillar crush >> right rail
  {
    JBeamChassis jb;
    jb.initDimensions(4.68, 1.76, 1.46);
    LocalImpact imp{.lx = -0.62, .ly = 0.52, .lz = -2.30, .nx = 0, .ny = 0, .nz = 1,
                    .speed = 19.0, .geometry = ImpactGeometry::OffsetBarrier, .contactWidth = 0.80};
    jb.injectImpact(imp);
    for (int i = 0; i < 60; i++) jb.step(0.005, i * 0.005);
    const double bumpL = jb.nodeDisplacement(JB_F_BUMP_L).z;
    const double bumpR = jb.nodeDisplacement(JB_F_BUMP_R).z;
    const double railL = jb.nodeDisplacement(JB_F_RAIL_L).z;
    const double railR = jb.nodeDisplacement(JB_F_RAIL_R).z;
    const double cowlL = jb.nodeDisplacement(JB_COWL_L).z;
    const double cowlR = jb.nodeDisplacement(JB_COWL_R).z;
    CHECK(bumpL > 0.35 && bumpL > bumpR * 2.2 && railL > railR * 2.2,
          "offsetBarrier crushes left rail/bumper >> right (bump L=%.3f R=%.3f, rail L=%.3f R=%.3f)", bumpL, bumpR, railL, railR);
    CHECK(cowlL > cowlR + 0.015,
          "offsetBarrier pushes back left A-pillar cowl more than right (cowl L=%.3f R=%.3f)", cowlL, cowlR);
  }

  // (c) Rigid pole (center): deep center V-wrap >> corners + outer fenders pulled inward!
  {
    JBeamChassis jb;
    jb.initDimensions(4.68, 1.76, 1.46);
    LocalImpact imp{.lx = 0.0, .ly = 0.54, .lz = -2.32, .nx = 0, .ny = 0, .nz = 1,
                    .speed = 18.5, .pole = true, .geometry = ImpactGeometry::RigidPole, .contactWidth = 0.145};
    jb.injectImpact(imp);
    for (int i = 0; i < 60; i++) jb.step(0.005, i * 0.005);
    const double centerZ = jb.nodeDisplacement(JB_F_BUMP_C).z;
    const double cornerLZ = jb.nodeDisplacement(JB_F_BUMP_L).z;
    const double cornerRZ = jb.nodeDisplacement(JB_F_BUMP_R).z;
    const double pullInL = jb.nodeDisplacement(JB_F_BUMP_L).x;   // positive = pulled inward toward x=0
    const double pullInR = -jb.nodeDisplacement(JB_F_BUMP_R).x;  // positive = pulled inward toward x=0
    CHECK(centerZ > 0.45 && centerZ > std::max(cornerLZ, cornerRZ) * 1.45,
          "rigidPole center V-wrap plunges deeper than outer corners (C=%.3f m, L=%.3f m, R=%.3f m)", centerZ, cornerLZ, cornerRZ);
    CHECK(pullInL > 0.04 && pullInR > 0.04,
          "rigidPole pulls outer left/right corners inward around pole (pullL=%.3f m, pullR=%.3f m)", pullInL, pullInR);
  }

  // (d) Rollover roof crush: asymmetric roof pillar drop on struck side
  {
    JBeamChassis jb;
    jb.initDimensions(4.68, 1.76, 1.46);
    LocalImpact imp{.lx = -0.58, .ly = 1.44, .lz = 0.10, .nx = 0, .ny = -1, .nz = 0,
                    .speed = 15.0, .roof = true, .geometry = ImpactGeometry::RolloverRoof};
    jb.injectImpact(imp);
    for (int i = 0; i < 60; i++) jb.step(0.005, i * 0.005);
    const double dropL = -(jb.nodeDisplacement(JB_ROOF_A_L).y + jb.nodeDisplacement(JB_ROOF_B_L).y + jb.nodeDisplacement(JB_ROOF_C_L).y) / 3.0;
    const double dropR = -(jb.nodeDisplacement(JB_ROOF_A_R).y + jb.nodeDisplacement(JB_ROOF_B_R).y + jb.nodeDisplacement(JB_ROOF_C_R).y) / 3.0;
    CHECK(dropL > 0.14 && dropL > dropR * 1.45,
          "rolloverRoof produces asymmetric roof pillar drop (left drop=%.3f m >> right drop=%.3f m)", dropL, dropR);
  }

  // (e) Side T-bone & Rear-end
  {
    JBeamChassis jbSide;
    jbSide.initDimensions(4.68, 1.76, 1.46);
    LocalImpact sImp{.lx = -0.88, .ly = 0.68, .lz = 0.15, .nx = 1, .ny = 0, .nz = 0,
                     .speed = 16.0, .geometry = ImpactGeometry::SideTBone};
    jbSide.injectImpact(sImp);
    for (int i = 0; i < 60; i++) jbSide.step(0.005, i * 0.005);
    CHECK(jbSide.nodeDisplacement(JB_MID_BELT_L).x > 0.18 && jbSide.nodeDisplacement(JB_MID_BELT_L).x > std::abs(jbSide.nodeDisplacement(JB_MID_BELT_R).x) * 2.5,
          "sideTBone intrudes left B-pillar beltline (%.3f m vs right %.3f m)",
          jbSide.nodeDisplacement(JB_MID_BELT_L).x, jbSide.nodeDisplacement(JB_MID_BELT_R).x);

    JBeamChassis jbRear;
    jbRear.initDimensions(4.68, 1.76, 1.46);
    LocalImpact rImp{.lx = 0.0, .ly = 0.52, .lz = 2.30, .nx = 0, .ny = 0, .nz = -1,
                     .speed = 17.5, .geometry = ImpactGeometry::RearEnd};
    jbRear.injectImpact(rImp);
    for (int i = 0; i < 60; i++) jbRear.step(0.005, i * 0.005);
    CHECK(-jbRear.nodeDisplacement(JB_R_BUMP_C).z > 0.28 && jbRear.nodeDisplacement(JB_TRUNK_C).y > 0.03,
          "rearEnd crushes rear bumper (%.3f m) and buckles trunk upward (%.3f m)",
          -jbRear.nodeDisplacement(JB_R_BUMP_C).z, jbRear.nodeDisplacement(JB_TRUNK_C).y);
  }
}

void testPanelLifecycleAndMechanicalCascade() {
  std::printf("\n3. 4-stage panel lifecycle (Intact -> Deformed -> Dangling -> Detached) & mechanical/lamp cascade\n");

  // (a) Moderate impact enters Dangling (NOT yet Detached!), then secondary severe hit promotes to Detached tumbling debris
  PlayerCar car;
  VehicleHealth h;
  VehicleDamageRig dmg;
  dmg.attachTo(&car, 4.68, 1.76, 1.46);

  CHECK(dmg.panelStage(PanelSlot::Hood) == PanelStage::Intact && dmg.panelStage(PanelSlot::FrontBumper) == PanelStage::Intact,
        "Panels start Intact before collision");

  // Moderate 40% front-left offset impact (50 km/h) -> enters Dangling!
  LocalImpact offsetHit{.lx = -0.62, .ly = 0.50, .lz = -2.30, .nx = 0, .ny = 0, .nz = 1,
                        .speed = 14.5, .impulse = 1480.0 * 14.5,
                        .geometry = ImpactGeometry::OffsetBarrier, .contactWidth = 0.80};
  h.applyImpact(offsetHit, 4.68, 1.76, 1.46);
  dmg.onImpact(offsetHit, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -14.5), 0xf4f4f0);

  bool sawHoodDangling = false;
  bool sawBumperDangling = false;
  double maxBumperHinge = 0.0;
  double now = 0.0;
  for (int i = 0; i < 120; i++) {
    now += 0.005;
    dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
    dmg.syncToHealth(h);
    if (dmg.panelStage(PanelSlot::Hood) == PanelStage::Dangling) sawHoodDangling = true;
    if (dmg.panelStage(PanelSlot::FrontBumper) == PanelStage::Dangling) {
      sawBumperDangling = true;
      maxBumperHinge = std::max(maxBumperHinge, dmg.panelHingeAngle(PanelSlot::FrontBumper));
    }
  }
  CHECK(sawHoodDangling && sawBumperDangling && maxBumperHinge > 0.08,
        "Panels enter intermediate Dangling state with active hinge droop/wobble (hoodDangle=%d, bumperDangle=%d, maxAngle=%.2f rad)",
        sawHoodDangling ? 1 : 0, sawBumperDangling ? 1 : 0, maxBumperHinge);

  // Verify asymmetric wheel camber/toe bend AND individual FL headlight kill vs intact FR headlight!
  const JBeamCascade& cas = dmg.jbeam().cascade();
  CHECK(std::abs(cas.wheelCamberRad[0]) > 0.12 && std::abs(cas.wheelToeRad[0]) > 0.06 &&
            std::abs(cas.wheelCamberRad[0]) > std::abs(cas.wheelCamberRad[1]) * 2.5,
        "40%% offset bends FL wheel camber/toe strongly vs intact FR (FL cam=%.2f toe=%.2f vs FR cam=%.2f)",
        cas.wheelCamberRad[0], cas.wheelToeRad[0], cas.wheelCamberRad[1]);
  CHECK(cas.lampState[0] == LampDamageState::Killed && cas.lampIntensity[0] == 0.0 &&
            cas.lampState[1] == LampDamageState::Intact && cas.lampIntensity[1] > 0.95,
        "Individual corner headlight kill: FL lamp KILLED (%.2f) while FR lamp stays INTACT (%.2f)",
        cas.lampIntensity[0], cas.lampIntensity[1]);
  CHECK(h.lampKilled[0] && !h.lampKilled[1] && std::abs(h.modifiers().steerPull) > 0.02,
        "JBeam cascade feeds lampKilled and steering pull (%.3f rad) into VehicleHealth", h.modifiers().steerPull);

  // Escalate with heavy 95 km/h frontal wall hit -> promotes dangling panels to Detached tumbling debris + radiator rupture!
  LocalImpact heavyHit{.lx = 0.0, .ly = 0.52, .lz = -2.30, .nx = 0, .ny = 0, .nz = 1,
                       .speed = 26.5, .impulse = 1480.0 * 26.5, .geometry = ImpactGeometry::FlatWall};
  h.applyImpact(heavyHit, 4.68, 1.76, 1.46);
  dmg.onImpact(heavyHit, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -26.5), 0xf4f4f0);
  for (int i = 0; i < 120; i++) {
    now += 0.005;
    dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
    dmg.syncToHealth(h);
  }
  CHECK(dmg.panelStage(PanelSlot::FrontBumper) == PanelStage::Detached && dmg.panelStage(PanelSlot::Hood) == PanelStage::Detached,
        "Severe impact promotes Dangling panels to Detached (bumper=%d, hood=%d)",
        static_cast<int>(dmg.panelStage(PanelSlot::FrontBumper)), static_cast<int>(dmg.panelStage(PanelSlot::Hood)));
  CHECK(dmg.activeDebrisCount() > 0 && dmg.radiatorRuptured() && dmg.activePuddleCount() > 0 && h.radiatorHealth < 0.60,
        "Severe impact spawns tumbling debris (%zu), ruptures radiator (health=%.2f), and spills puddles (%zu)",
        dmg.activeDebrisCount(), h.radiatorHealth, dmg.activePuddleCount());
}

void testExactRepairAndGlbPassatSkinning() {
  std::printf("\n4. Exact KeyT repair restoration & real Passat B5 GP GLB cage skinning\n");

  const std::string assetDir = "/home/user/Documents/driving-simulator.blend/docs/game_assets";
  const bool hasPassat = std::filesystem::exists(assetDir + "/passat3bg_lod0.glb");

  PlayerCar car;
  if (hasPassat) {
    expvehicle::setEnabled(true);
    VehicleStream::setLodBias(0);
    VehicleStream::get().setLocalDir(assetDir);
    car.exterior.syncExperimental("passat3bg", ModelLod::Full, 0xf4f4f0);
    for (int i = 0; i < 6; i++) plat::native::pump();
    car.exterior.syncExperimental("passat3bg", ModelLod::Full, 0xf4f4f0);
    if (car.exterior.expRig()) car.exterior.expRig()->setLamps(true, false, false, false, false, false);
  }

  VehicleHealth h;
  VehicleDamageRig dmg;
  dmg.attachTo(&car, 4.70, 1.75, 1.46);

  // Trigger a tiny impact or capture rest positions of every mesh BEFORE damage
  struct MeshSnap {
    std::weak_ptr<Mesh> mesh;
    std::vector<float> pos;
    std::vector<float> nor;
  };
  std::vector<MeshSnap> beforeSnap;
  auto snapAll = [&](ObjectPtr root) {
    beforeSnap.clear();
    std::function<void(const ObjectPtr&)> walk = [&](const ObjectPtr& o) {
      if (!o || !o->visible) return;
      if (o->type == ObjectType::Mesh) {
        auto m = std::static_pointer_cast<Mesh>(o);
        if (m && m->geometry) {
          if (AttrPtr p = m->geometry->getAttribute("position")) {
            MeshSnap ms;
            ms.mesh = m;
            ms.pos.resize(p->length());
            for (size_t i = 0; i < p->length(); i++) ms.pos[i] = static_cast<float>(p->at(i));
            if (AttrPtr nr = m->geometry->getAttribute("normal")) {
              ms.nor.resize(nr->length());
              for (size_t i = 0; i < nr->length(); i++) ms.nor[i] = static_cast<float>(nr->at(i));
            }
            beforeSnap.push_back(std::move(ms));
          }
        }
      }
      for (const ObjectPtr& ch : o->children) walk(ch);
    };
    walk(root);
  };
  ObjectPtr rootNode = (hasPassat && car.exterior.expRig() && car.exterior.expRig()->active())
                           ? ObjectPtr(car.exterior.expRig()->holder)
                           : ObjectPtr(car.root);
  snapAll(rootNode);

  // Heavy 40% offset crash on real Passat B5 GP GLB!
  LocalImpact hit{.lx = -0.60, .ly = 0.52, .lz = -2.30, .nx = 0, .ny = 0, .nz = 1,
                  .speed = 21.0, .impulse = 1520.0 * 21.0,
                  .geometry = ImpactGeometry::OffsetBarrier, .contactWidth = 0.82};
  h.applyImpact(hit, 4.70, 1.75, 1.46);
  dmg.onImpact(hit, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -21.0), 0xf4f4f0);
  double now = 0.0;
  for (int i = 0; i < 80; i++) {
    now += 0.005;
    dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
    dmg.syncToHealth(h);
  }

  CHECK(dmg.deformedMeshCount() > 0 && dmg.totalVertexDisplacement() > 5.0 && dmg.maxVertexDisplacement() < 1.15,
        "GLB/car smooth cage skinning deforms %zu meshes cleanly (totalDisp=%.1f m, maxVertDisp=%.3f m, zero explosions)",
        dmg.deformedMeshCount(), dmg.totalVertexDisplacement(), dmg.maxVertexDisplacement());
  if (hasPassat && car.exterior.expRig() && car.exterior.expRig()->active()) {
    ExpVehicleRig* rig = car.exterior.expRig();
    CHECK(rig->cornerLampKilled(0) && !rig->cornerLampKilled(1),
          "Passat B5 GP GLB ExpVehicleRig kills FL headlight while keeping FR headlight lit");
    CHECK(std::abs(rig->wheelCamber(0)) > 0.10 && std::abs(rig->wheelToe(0)) > 0.05,
          "Passat B5 GP GLB bends FL wheel (camber=%.2f rad, toe=%.2f rad)", rig->wheelCamber(0), rig->wheelToe(0));
  }

  // Instant KeyT repair!
  h.repairAll();
  dmg.repair();

  // Verify exact bitwise / epsilon restoration of every JBeam node, mesh vertex, normal, panel, wheel & lamp!
  double maxNodeErr = 0.0;
  for (const JBeamNode& nd : dmg.jbeam().nodes()) {
    maxNodeErr = std::max(maxNodeErr, nd.pos.distanceTo(nd.restPos));
  }
  double maxVertErr = 0.0;
  double maxNorErr = 0.0;
  for (const MeshSnap& ms : beforeSnap) {
    auto m = ms.mesh.lock();
    if (!m || !m->geometry) continue;
    if (AttrPtr p = m->geometry->getAttribute("position"); p && p->length() == ms.pos.size()) {
      for (size_t i = 0; i < ms.pos.size(); i++) {
        maxVertErr = std::max(maxVertErr, std::abs(static_cast<double>(p->at(i)) - static_cast<double>(ms.pos[i])));
      }
    }
    if (AttrPtr nr = m->geometry->getAttribute("normal"); nr && nr->length() == ms.nor.size()) {
      for (size_t i = 0; i < ms.nor.size(); i++) {
        maxNorErr = std::max(maxNorErr, std::abs(static_cast<double>(nr->at(i)) - static_cast<double>(ms.nor[i])));
      }
    }
  }
  bool allPanelsIntact = true;
  for (int s = 0; s < static_cast<int>(PanelSlot::Count); s++) {
    if (dmg.panelStage(static_cast<PanelSlot>(s)) != PanelStage::Intact) allPanelsIntact = false;
  }
  bool glbRestored = true;
  if (hasPassat && car.exterior.expRig() && car.exterior.expRig()->active()) {
    ExpVehicleRig* rig = car.exterior.expRig();
    if (rig->cornerLampKilled(0) || rig->cornerLampKilled(1) || std::abs(rig->wheelCamber(0)) > 1e-9 || std::abs(rig->wheelToe(0)) > 1e-9) {
      glbRestored = false;
    }
  }

  CHECK(maxNodeErr < 1e-12 && maxVertErr < 1e-6 && maxNorErr < 1e-6,
        "KeyT repair restores exact factory geometry (nodeErr=%.1e, vertErr=%.1e, norErr=%.1e)",
        maxNodeErr, maxVertErr, maxNorErr);
  CHECK(allPanelsIntact && glbRestored && dmg.activeDebrisCount() == 0 && dmg.activePuddleCount() == 0 &&
            dmg.totalVertexDisplacement() == 0.0 && h.totalDamage == 0.0,
        "KeyT repair restores all 10 panels, GLB wheels/lamps, debris, puddles, and health cleanly");
}

void testCrashTestSessionIntegration() {
  std::printf("\n5. CrashTestSession integration with v2 ImpactGeometry dispatch\n");
  FlatGround flat;
  for (const char* obs : {"concreteWall", "offsetBarrier", "rigidPole"}) {
    Vehicle v(COMPACT_CAR_AUTOCLUTCH, flat);
    CrashTestSession ct;
    CrashTestConfig cfg;
    cfg.obstacle = obs;
    cfg.vehicleSpeedKmh = 72.0;
    ct.setup(0, 0, 0, 0, cfg);
    ct.launch(v);
    std::vector<LocalImpact> got;
    for (int i = 0; i < 240 && got.empty(); i++) {
      v.step(0.02, {.throttle = 0.15, .gear = 3});
      got = ct.step(v, 0.02);
    }
    const ImpactGeometry expected =
        (std::string(obs) == "rigidPole")
            ? ImpactGeometry::RigidPole
            : ((std::string(obs) == "offsetBarrier") ? ImpactGeometry::OffsetBarrier : ImpactGeometry::FlatWall);
    CHECK(!got.empty() && got[0].geometry == expected,
          "CrashTestSession '%s' dispatches exact ImpactGeometry=%d on impact (speed=%.1f m/s)",
          obs, got.empty() ? -1 : static_cast<int>(got[0].geometry), got.empty() ? 0.0 : got[0].speed);
  }

  // Hyper-velocity 300 km/h concrete wall launch with coarse dt=0.03s (2.5 m/tick) must NEVER tunnel past the wall!
  {
    Vehicle v(COMPACT_CAR_AUTOCLUTCH, flat);
    CrashTestSession ct;
    CrashTestConfig cfg;
    cfg.obstacle = "concreteWall";
    cfg.vehicleSpeedKmh = 300.0;
    ct.setup(0, 0, 0, 0, cfg);
    ct.launch(v);
    CHECK(ct.config.vehicleSpeedKmh >= 299.9, "CrashTestSession accepts 300 km/h hyper-velocity ceiling (%.1f km/h)",
          ct.config.vehicleSpeedKmh);
    std::vector<LocalImpact> got;
    for (int i = 0; i < 120 && got.empty(); i++) {
      v.step(0.03, {.throttle = 0.0, .gear = 5});
      got = ct.step(v, 0.03);
    }
    const double vDistAfter = -v.pos[2];
    CHECK(!got.empty() && got[0].speed > 65.0 && vDistAfter < 92.0,
          "300 km/h swept anti-tunneling wall impact hits cleanly without skipping past wall (speed=%.1f m/s, vDist=%.1f m)",
          got.empty() ? 0.0 : got[0].speed, vDistAfter);
  }
}

void testHyperVelocityCatastrophicDestruction() {
  std::printf("\n6. Hyper-Velocity Catastrophic Destruction v3 (250 km/h Wall & 220 km/h Rigid Pole)\n");

  // Reference 70 km/h vs 150 km/h vs 250 km/h continuous scaling telemetry
  auto runWallSpeed = [](double kmh) {
    JBeamChassis jb;
    jb.initDimensions(4.70, 1.75, 1.46);
    const double ms = kmh / 3.6;
    LocalImpact imp{.lx = 0.0, .ly = 0.52, .lz = -2.32, .nx = 0, .ny = 0, .nz = 1,
                    .speed = ms, .impulse = 1520.0 * ms, .geometry = ImpactGeometry::FlatWall};
    jb.injectImpact(imp);
    for (int i = 0; i < 100; i++) jb.step(0.005, i * 0.005);
    return jb;
  };
  const JBeamChassis jb70 = runWallSpeed(70.0);
  const JBeamChassis jb150 = runWallSpeed(150.0);
  const JBeamChassis jb250 = runWallSpeed(250.0);
  CHECK(jb70.cascade().maxCrushCm >= 32.0 && jb70.cascade().maxCrushCm <= 75.0 &&
            jb150.cascade().maxCrushCm >= 110.0 && jb150.cascade().maxCrushCm <= 185.0 &&
            jb250.cascade().maxCrushCm >= 195.0 && jb250.cascade().maxCrushCm <= 275.0 &&
            jb150.cascade().maxCrushCm > jb70.cascade().maxCrushCm * 2.0 &&
            jb250.cascade().maxCrushCm > jb150.cascade().maxCrushCm * 1.25,
        "Continuous wall crush curve: 70 km/h=%.1f cm < 150 km/h=%.1f cm < 250 km/h=%.1f cm",
        jb70.cascade().maxCrushCm, jb150.cascade().maxCrushCm, jb250.cascade().maxCrushCm);

  // Full 250 km/h Concrete Wall obliteration on real Passat B5 GP GLB + exact KeyT 0.000 mm repair!
  {
    const std::string assetDir = "/home/user/Documents/driving-simulator.blend/docs/game_assets";
    const bool hasPassat = std::filesystem::exists(assetDir + "/passat3bg_lod0.glb");
    PlayerCar car;
    if (hasPassat) {
      expvehicle::setEnabled(true);
      VehicleStream::setLodBias(0);
      VehicleStream::get().setLocalDir(assetDir);
      car.exterior.syncExperimental("passat3bg", ModelLod::Full, 0xf4f4f0);
      for (int i = 0; i < 6; i++) plat::native::pump();
      car.exterior.syncExperimental("passat3bg", ModelLod::Full, 0xf4f4f0);
    }

    VehicleHealth h;
    VehicleDamageRig dmg;
    dmg.attachTo(&car, 4.70, 1.75, 1.46);

    struct MeshSnap {
      std::weak_ptr<Mesh> mesh;
      std::vector<float> pos;
      std::vector<float> nor;
    };
    std::vector<MeshSnap> beforeSnap;
    ObjectPtr rootNode = (hasPassat && car.exterior.expRig() && car.exterior.expRig()->active())
                             ? ObjectPtr(car.exterior.expRig()->holder)
                             : ObjectPtr(car.root);
    {
      std::function<void(const ObjectPtr&)> walk = [&](const ObjectPtr& o) {
        if (!o || !o->visible) return;
        if (o->type == ObjectType::Mesh) {
          auto m = std::static_pointer_cast<Mesh>(o);
          if (m && m->geometry) {
            if (AttrPtr p = m->geometry->getAttribute("position")) {
              MeshSnap ms;
              ms.mesh = m;
              ms.pos.resize(p->length());
              for (size_t i = 0; i < p->length(); i++) ms.pos[i] = static_cast<float>(p->at(i));
              if (AttrPtr nr = m->geometry->getAttribute("normal")) {
                ms.nor.resize(nr->length());
                for (size_t i = 0; i < nr->length(); i++) ms.nor[i] = static_cast<float>(nr->at(i));
              }
              beforeSnap.push_back(std::move(ms));
            }
          }
        }
        for (const ObjectPtr& ch : o->children) walk(ch);
      };
      walk(rootNode);
    }

    const double v250 = 250.0 / 3.6;  // 69.444 m/s
    LocalImpact wall250{.lx = 0.0, .ly = 0.52, .lz = -2.32, .nx = 0, .ny = 0, .nz = 1,
                        .speed = v250, .impulse = 1520.0 * v250, .geometry = ImpactGeometry::FlatWall};
    h.applyImpact(wall250, 4.70, 1.75, 1.46);
    dmg.onImpact(wall250, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -v250), 0xf4f4f0);

    double now = 0.0;
    for (int i = 0; i < 120; i++) {
      now += 0.005;
      dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
      dmg.syncToHealth(h);
    }

    const JBeamCascade& cas = dmg.jbeam().cascade();
    const Vector3 dRoofAC = dmg.jbeam().nodeDisplacement(JB_ROOF_A_C);
    const Vector3 dFwTunnel = dmg.jbeam().nodeDisplacement(JB_FW_TUNNEL);
    const Vector3 dRearFloor = dmg.jbeam().nodeDisplacement(JB_R_FLOOR_C);

    CHECK(cas.maxCrushCm >= 180.0 && dFwTunnel.z > 0.15 && dRearFloor.length() < 0.08,
          "250 km/h wall: deep firewall intrusion (maxCrush=%.1f cm, fwTunnelZ=+%.2f m, rearFloor=%.3f m, brokenBeams=%d)",
          cas.maxCrushCm, dFwTunnel.z, dRearFloor.length(), cas.brokenBeams);
    CHECK(dRoofAC.y < -0.14 && dRoofAC.z > 0.16 && cas.brokenBeams >= 4,
          "250 km/h wall: A-pillar/roof collapse (JB_ROOF_A_C dY=%.3f m, dZ=+%.3f m, brokenBeams=%d)",
          dRoofAC.y, dRoofAC.z, cas.brokenBeams);
    CHECK(dmg.activeDebrisCount() >= 4 && dmg.detachedWheelCount() >= 2 &&
              dmg.panelStage(PanelSlot::FrontBumper) == PanelStage::Detached &&
              dmg.panelStage(PanelSlot::Hood) == PanelStage::Detached && dmg.radiatorRuptured() &&
              dmg.activePuddleCount() >= 2,
          "250 km/h wall: violent multi-part & wheel detachment (debris=%zu, wheels=%zu, puddles=%zu)",
          dmg.activeDebrisCount(), dmg.detachedWheelCount(), dmg.activePuddleCount());

    // Zero NaN/Inf vertices & zero vertices escaping vehicle safety envelope!
    bool allFiniteInBounds = true;
    rootNode->updateMatrixWorld(true);
    Matrix4 invCar = car.root->matrixWorld.clone().invert();
    for (const MeshSnap& ms : beforeSnap) {
      auto m = ms.mesh.lock();
      if (!m || !m->geometry) continue;
      AttrPtr p = m->geometry->getAttribute("position");
      if (!p) continue;
      Matrix4 toCar;
      toCar.multiplyMatrices(invCar, m->matrixWorld);
      Vector3 v;
      for (size_t i = 0; i < p->count(); i++) {
        const double x = p->getX(i), y = p->getY(i), z = p->getZ(i);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
          allFiniteInBounds = false;
          break;
        }
        v.set(x, y, z).applyMatrix4(toCar);
        if (std::abs(v.x) > 2.2 || v.y < -0.25 || v.y > 2.6 || v.z < -3.2 || v.z > 3.2) {
          allFiniteInBounds = false;
          break;
        }
      }
      if (!allFiniteInBounds) break;
    }
    CHECK(allFiniteInBounds, "250 km/h wall: ZERO NaN/Inf vertices & ZERO vertices escaping bounding box");

    // Exact KeyT repair back to 0.000 mm after 250 km/h obliteration!
    h.repairAll();
    dmg.repair();
    double maxNodeErr = 0.0, maxVertErr = 0.0, maxNorErr = 0.0;
    for (const JBeamNode& nd : dmg.jbeam().nodes()) {
      maxNodeErr = std::max(maxNodeErr, nd.pos.distanceTo(nd.restPos));
    }
    for (const MeshSnap& ms : beforeSnap) {
      auto m = ms.mesh.lock();
      if (!m || !m->geometry) continue;
      if (AttrPtr p = m->geometry->getAttribute("position"); p && p->length() == ms.pos.size()) {
        for (size_t i = 0; i < ms.pos.size(); i++) {
          maxVertErr = std::max(maxVertErr, std::abs(static_cast<double>(p->at(i)) - static_cast<double>(ms.pos[i])));
        }
      }
      if (AttrPtr nr = m->geometry->getAttribute("normal"); nr && nr->length() == ms.nor.size()) {
        for (size_t i = 0; i < ms.nor.size(); i++) {
          maxNorErr = std::max(maxNorErr, std::abs(static_cast<double>(nr->at(i)) - static_cast<double>(ms.nor[i])));
        }
      }
    }
    CHECK(maxNodeErr < 1e-12 && maxVertErr < 1e-6 && maxNorErr < 1e-6 &&
              dmg.activeDebrisCount() == 0 && dmg.detachedWheelCount() == 0 && dmg.activePuddleCount() == 0,
          "250 km/h KeyT repair restores exact 0.000 mm factory state (nodeErr=%.1e, vertErr=%.1e, norErr=%.1e)",
          maxNodeErr, maxVertErr, maxNorErr);
  }

  // 220 km/h Rigid Pole catastrophic V-wrap & wheel shear
  {
    PlayerCar car;
    VehicleHealth h;
    VehicleDamageRig dmg;
    dmg.attachTo(&car, 4.70, 1.75, 1.46);

    const double v220 = 220.0 / 3.6;  // 61.111 m/s
    LocalImpact pole220{.lx = 0.0, .ly = 0.54, .lz = -2.32, .nx = 0, .ny = 0, .nz = 1,
                        .speed = v220, .impulse = 1520.0 * v220, .pole = true,
                        .geometry = ImpactGeometry::RigidPole, .contactWidth = 0.145};
    h.applyImpact(pole220, 4.70, 1.75, 1.46);
    dmg.onImpact(pole220, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -v220), 0xf4f4f0);

    double now = 0.0;
    for (int i = 0; i < 120; i++) {
      now += 0.005;
      dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
      dmg.syncToHealth(h);
    }
    const JBeamCascade& cas = dmg.jbeam().cascade();
    const double centerZ = dmg.jbeam().nodeDisplacement(JB_F_BUMP_C).z;
    const double pullInL = dmg.jbeam().nodeDisplacement(JB_F_BUMP_L).x;
    const double pullInR = -dmg.jbeam().nodeDisplacement(JB_F_BUMP_R).x;
    CHECK(cas.maxCrushCm >= 180.0 && centerZ > 1.65 && pullInL > 0.10 && pullInR > 0.10,
          "220 km/h rigidPole slices deep into engine bay/firewall (maxCrush=%.1f cm, centerZ=%.2f m, wrapL=%.2f m, wrapR=%.2f m)",
          cas.maxCrushCm, centerZ, pullInL, pullInR);
    CHECK(dmg.detachedWheelCount() >= 2 && dmg.activeDebrisCount() >= 4,
          "220 km/h rigidPole rips off front wheels (%zu) & scatters tumbling debris (%zu)",
          dmg.detachedWheelCount(), dmg.activeDebrisCount());
  }
}

}  // namespace

int main() {
  std::printf("=== DriveSim 3.0.0 Destruction Engine v2 (BeamNG / Wreckfest) Test Suite ===\n");
  testProgressiveSlowMoCrumpleWave();
  testAsymmetricDeformationSignatures();
  testPanelLifecycleAndMechanicalCascade();
  testExactRepairAndGlbPassatSkinning();
  testCrashTestSessionIntegration();
  testHyperVelocityCatastrophicDestruction();

  std::printf("\nSummary: %d passed, %d failed\n", gPass, gFail);
  return gFail == 0 ? 0 : 1;
}
