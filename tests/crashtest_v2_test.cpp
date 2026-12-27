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
#include "physics/pe_jbeam.h"
#include "physics/vehicle/health.h"
#include "physics/vehicle/spec.h"
#include "physics/vehicle/vehicle.h"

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

    // Verify longitudinal frame rails (Laengstraeger) physically buckle/fold upward & outward and NEVER spear ahead of the wall!
    const Vector3 dRailL = dmg.jbeam().nodeDisplacement(JB_F_RAIL_L);
    const Vector3 dRailR = dmg.jbeam().nodeDisplacement(JB_F_RAIL_R);
    CHECK(dRailL.y > 0.10 && dRailR.y > 0.10 && dRailL.x < -0.05 && dRailR.x > 0.05,
          "250 km/h wall: JBeam front longitudinal rails Euler-buckle upward & outward (L=[%.2f,+%.2f,+%.2f], R=[+%.2f,+%.2f,+%.2f])",
          dRailL.x, dRailL.y, dRailL.z, dRailR.x, dRailR.y, dRailR.z);

    // Inspect rendered 3D rail meshes ('damage:railL' / 'damage:railR') for real Z/V-fold geometry & zero forward protrusion!
    {
      auto findMesh = [&](const char* name) -> std::shared_ptr<Mesh> {
        std::shared_ptr<Mesh> found;
        std::function<void(const ObjectPtr&)> walk = [&](const ObjectPtr& o) {
          if (!o || found) return;
          if (o->type == ObjectType::Mesh && o->name == name) {
            found = std::static_pointer_cast<Mesh>(o);
            return;
          }
          for (const ObjectPtr& ch : o->children) walk(ch);
        };
        walk(car.root);
        return found;
      };
      auto railL = findMesh("damage:railL");
      auto railR = findMesh("damage:railR");
      double railMinZ = 1e9, railYMin = 1e9, railYMax = -1e9, railXSpan = 0.0;
      if (railL && railL->geometry) {
        if (AttrPtr p = railL->geometry->getAttribute("position")) {
          double xLo = 1e9, xHi = -1e9;
          for (size_t i = 0; i < p->count(); i++) {
            const double wx = railL->position.x + p->getX(i);
            const double wy = railL->position.y + p->getY(i);
            const double wz = railL->position.z + p->getZ(i);
            railMinZ = std::min(railMinZ, wz);
            railYMin = std::min(railYMin, wy);
            railYMax = std::max(railYMax, wy);
            xLo = std::min(xLo, wx);
            xHi = std::max(xHi, wx);
          }
          railXSpan = xHi - xLo;
        }
      }
      const double bumpLPosZ = dmg.jbeam().nodes()[JB_F_BUMP_CL].pos.z;
      const double railYSpan = railYMax - railYMin;
      CHECK(railL && railR && railYSpan > 0.24 && railXSpan > 0.16 && railMinZ >= bumpLPosZ - 0.02,
            "250 km/h wall: 3D longitudinal rails fold/buckle (ySpan=%.2f m, xSpan=%.2f m) with ZERO forward nose protrusion (railMinZ=%.2f >= bumpZ=%.2f)",
            railYSpan, railXSpan, railMinZ, bumpLPosZ);
    }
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

    // Confirm folded 3D longitudinal rails also straighten back to exact factory box dimensions on KeyT repair!
    {
      std::shared_ptr<Mesh> railL;
      std::function<void(const ObjectPtr&)> walk = [&](const ObjectPtr& o) {
        if (!o || railL) return;
        if (o->type == ObjectType::Mesh && o->name == "damage:railL") {
          railL = std::static_pointer_cast<Mesh>(o);
          return;
        }
        for (const ObjectPtr& ch : o->children) walk(ch);
      };
      walk(car.root);
      double yLo = 1e9, yHi = -1e9, xLo = 1e9, xHi = -1e9;
      if (railL && railL->geometry) {
        if (AttrPtr p = railL->geometry->getAttribute("position")) {
          for (size_t i = 0; i < p->count(); i++) {
            xLo = std::min(xLo, p->getX(i));
            xHi = std::max(xHi, p->getX(i));
            yLo = std::min(yLo, p->getY(i));
            yHi = std::max(yHi, p->getY(i));
          }
        }
      }
      CHECK(railL && std::abs((yHi - yLo) - 0.095) < 1e-5 && std::abs((xHi - xLo) - 0.080) < 1e-5,
            "250 km/h KeyT repair restores straight factory 3D longitudinal rails (xSpan=%.4f, ySpan=%.4f)",
            xHi - xLo, yHi - yLo);
    }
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

    // Verify front aluminum crash crossbeam bends into a real V-shape around the penetrating steel pole!
    {
      std::shared_ptr<Mesh> fBeam;
      std::function<void(const ObjectPtr&)> walk = [&](const ObjectPtr& o) {
        if (!o || fBeam) return;
        if (o->type == ObjectType::Mesh && o->name == "damage:frontBeam") {
          fBeam = std::static_pointer_cast<Mesh>(o);
          return;
        }
        for (const ObjectPtr& ch : o->children) walk(ch);
      };
      walk(car.root);
      double centerZ = -1e9, outerZ = 1e9;
      if (fBeam && fBeam->geometry) {
        if (AttrPtr p = fBeam->geometry->getAttribute("position")) {
          for (size_t i = 0; i < p->count(); i++) {
            const double wx = fBeam->position.x + p->getX(i);
            const double wz = fBeam->position.z + p->getZ(i);
            if (std::abs(wx) < 0.15) centerZ = std::max(centerZ, wz);
            if (std::abs(wx) > 0.35) outerZ = std::min(outerZ, wz);
          }
        }
      }
      CHECK(fBeam && (centerZ - outerZ) > 0.30,
            "220 km/h rigidPole bends 3D front crash crossbeam into V-wrap (centerZ=%.2f m, outerZ=%.2f m, bend=%.2f m)",
            centerZ, outerZ, centerZ - outerZ);
    }
  }
}

void testDestructionV4CockpitDebrisAndMultiVehicle() {
  std::printf("\n7. Destruction v4: Cockpit SRS Airbag, Rolling Debris, Expanding Puddles & Multi-Vehicle Support\n");

  // (a) Driver SRS steering-wheel airbag threshold (<35 km/h stays stowed; >35 km/h deploys + hood tent; KeyT stows)
  {
    PlayerCar car;
    VehicleHealth h;
    VehicleDamageRig dmg;
    dmg.attachTo(&car, 4.70, 1.75, 1.46, 1520.0);

    LocalImpact lowHit{.lx = 0.0, .ly = 0.50, .lz = -2.30, .nx = 0, .ny = 0, .nz = 1,
                       .speed = 6.9, .impulse = 1520.0 * 6.9, .geometry = ImpactGeometry::FlatWall};  // 25 km/h
    h.applyImpact(lowHit, 4.70, 1.75, 1.46);
    dmg.onImpact(lowHit, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -6.9), 0xf4f4f0);
    double now = 0.0;
    for (int i = 0; i < 40; i++) {
      now += 0.005;
      dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
    }
    CHECK(!dmg.airbagDeployed() && !h.airbagDeployed,
          "25 km/h bumper bump keeps SRS airbag stowed (rig=%d, health=%d)",
          dmg.airbagDeployed() ? 1 : 0, h.airbagDeployed ? 1 : 0);

    // 68 km/h frontal wall crash -> deploys airbag, cracks multi-ring windshield & folds hood into lower POV
    LocalImpact hiHit{.lx = 0.0, .ly = 0.52, .lz = -2.30, .nx = 0, .ny = 0, .nz = 1,
                      .speed = 18.9, .impulse = 1520.0 * 18.9, .geometry = ImpactGeometry::FlatWall};
    h.applyImpact(hiHit, 4.70, 1.75, 1.46);
    dmg.onImpact(hiHit, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -18.9), 0xf4f4f0);
    for (int i = 0; i < 80; i++) {
      now += 0.005;
      dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
    }
    CHECK(dmg.airbagDeployed() && h.airbagDeployed && dmg.airbagInflation() > 0.85 &&
              h.windscreenCrack > 0.40 && dmg.jbeam().cascade().hoodTentLift > 0.10,
          "68 km/h crash deploys SRS airbag (inflate=%.2f), shatters windscreen (%.2f) & tents hood (+%.2f m)",
          dmg.airbagInflation(), h.windscreenCrack, dmg.jbeam().cascade().hoodTentLift);

    h.repairAll();
    dmg.repair();
    CHECK(!dmg.airbagDeployed() && !h.airbagDeployed && dmg.airbagInflation() == 0.0,
          "KeyT repair stows SRS airbag cleanly");
  }

  // (b) Physics-driven rolling wheels & expanding glossy coolant/oil puddles at 165 km/h
  {
    PlayerCar car;
    VehicleHealth h;
    VehicleDamageRig dmg;
    dmg.attachTo(&car, 4.70, 1.75, 1.46, 1520.0);

    const double v165 = 165.0 / 3.6;
    LocalImpact imp{.lx = 0.0, .ly = 0.52, .lz = -2.32, .nx = 0, .ny = 0, .nz = 1,
                    .speed = v165, .impulse = 1520.0 * v165, .geometry = ImpactGeometry::FlatWall};
    h.applyImpact(imp, 4.70, 1.75, 1.46);
    dmg.onImpact(imp, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, 1.2), 0xf4f4f0);

    double now = 0.0;
    double puddleEarly = 0.0;
    for (int i = 0; i < 240; i++) {
      now += 0.005;
      dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
      dmg.syncToHealth(h);
      if (i == 18 && dmg.activePuddleCount() > 0) puddleEarly = dmg.maxPuddleScale();
    }
    const double puddleLate = dmg.maxPuddleScale();
    const double rollDist = dmg.maxDebrisDistanceFrom(Vector3(0, 0, 0));
    CHECK(rollDist > 2.5 && dmg.detachedWheelCount() >= 2,
          "Rolling wheel & tumbling debris scatter realistically across asphalt (maxDist=%.2f m, wheels=%zu)",
          rollDist, dmg.detachedWheelCount());
    CHECK(puddleEarly > 0.30 && puddleLate > puddleEarly + 0.25 && puddleLate > 0.72,
          "Glossy fluid puddles expand smoothly over time (early=%.2f -> late=%.2f)", puddleEarly, puddleLate);
  }

  // (c) Multi-vehicle JBeam mass/stiffness scaling (Polo III, Passat, Sprinter Kastenwagen, Actros Truck, Citaro Bus)
  {
    struct VehDef { const char* name; double L, W, H, mass; bool expectCabOver; };
    const VehDef fleet[5] = {
        {"VW Polo III", 3.74, 1.65, 1.42, 980.0, false},
        {"VW Passat B5 GP", 4.70, 1.75, 1.46, 1520.0, false},
        {"Sprinter Kastenwagen", 5.93, 2.02, 2.55, 2350.0, false},
        {"MB Actros Truck", 7.80, 2.55, 3.45, 8200.0, true},
        {"MB Citaro Bus", 12.00, 2.55, 3.12, 11800.0, true},
    };
    double prevStiff = 0.0;
    bool allStable = true;
    for (const VehDef& vd : fleet) {
      JBeamChassis jb;
      jb.initDimensions(vd.L, vd.W, vd.H, vd.mass);
      if (jb.stiffnessScale() <= prevStiff || jb.cabOver() != vd.expectCabOver) allStable = false;
      prevStiff = jb.stiffnessScale();
      LocalImpact hit{.lx = 0.0, .ly = vd.H * 0.36, .lz = -vd.L * 0.48, .nx = 0, .ny = 0, .nz = 1,
                      .speed = 22.0, .impulse = vd.mass * 22.0, .geometry = ImpactGeometry::FlatWall};
      jb.injectImpact(hit);
      for (int i = 0; i < 80; i++) jb.step(0.005, i * 0.005);
      if (!(jb.cascade().maxCrushCm > 20.0 && jb.cascade().maxCrushCm < vd.L * 60.0)) allStable = false;
      for (const JBeamNode& nd : jb.nodes()) {
        if (!std::isfinite(nd.pos.x) || !std::isfinite(nd.pos.y) || !std::isfinite(nd.pos.z)) allStable = false;
      }
      jb.reset();
      if (jb.cascade().maxCrushCm != 0.0) allStable = false;
    }
    CHECK(allStable, "All 5 vehicle classes (Polo/Passat/Kastenwagen/Actros/Citaro) scale JBeam stiffness/cabOver & reset cleanly");
  }

  // (d) CrashTestSession sideTBone AE-MDB moving trolley + real Sprinter Kastenwagen GLB Side T-Bone + exact KeyT restore!
  {
    FlatGround flat;
    Vehicle v(COMPACT_CAR_AUTOCLUTCH, flat);
    CrashTestSession ct;
    CrashTestConfig cfg;
    cfg.obstacle = "sideTBone";
    cfg.obstacleSpeedKmh = 65.0;
    ct.setup(0, 0, 0, 0, cfg);
    ct.launch(v);
    std::vector<LocalImpact> got;
    for (int i = 0; i < 120 && got.empty(); i++) {
      v.step(0.02, {});
      got = ct.step(v, 0.02);
    }
    CHECK(!got.empty() && got[0].geometry == ImpactGeometry::SideTBone && got[0].speed > 15.0,
          "CrashTestSession 'sideTBone' AE-MDB trolley impacts broadside cleanly (geom=%d, speed=%.1f m/s)",
          got.empty() ? -1 : static_cast<int>(got[0].geometry), got.empty() ? 0.0 : got[0].speed);

    const std::string assetDir = "/home/user/Documents/driving-simulator.blend/docs/game_assets";
    if (std::filesystem::exists(assetDir + "/kastenwagen_lod0.glb")) {
      expvehicle::setEnabled(true);
      VehicleStream::setLodBias(0);
      VehicleStream::get().setLocalDir(assetDir);
      auto vanRoot = make<Group>();
      ExpVehicleRig vanRig;
      vanRoot->add(vanRig.holder);
      const std::array<double, 3> target{5.93, 2.02, 2.55};
      vanRig.sync("kastenwagen", ModelLod::Full, -1, &target);
      for (int i = 0; i < 6; i++) plat::native::pump();
      vanRig.sync("kastenwagen", ModelLod::Full, -1, &target);

      VehicleHealth vh;
      VehicleDamageRig vdmg;
      vdmg.attachToGroup(vanRoot, &vanRig, 5.93, 2.02, 2.55, 2350.0);
      LocalImpact tbone{.lx = -1.01, .ly = 0.95, .lz = 0.05, .nx = 1.0, .ny = 0.0, .nz = 0.0,
                        .speed = 24.0, .impulse = 2350.0 * 16.0, .geometry = ImpactGeometry::SideTBone, .contactWidth = 1.55};
      vh.applyImpact(tbone, 5.93, 2.02, 2.55);
      vdmg.onImpact(tbone, vh, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, 0), 0xf4f4f0);
      double t = 0.0;
      for (int i = 0; i < 90; i++) {
        t += 0.005;
        vdmg.step(vh, Vector3(0, 0, 0), Quaternion(), 0.005, t, [](double, double) { return 0.0; });
        vdmg.syncToHealth(vh);
      }
      const double intrudeX = vdmg.jbeam().nodeDisplacement(JB_MID_BELT_L).x;
      const double roofDropL = -vdmg.jbeam().nodeDisplacement(JB_ROOF_B_L).y;
      CHECK(vdmg.deformedMeshCount() > 0 && intrudeX > 0.35 && roofDropL > 0.03,
            "Sprinter Kastenwagen GLB SideTBone crushes left wall (+%.2f m) & tilts roof (-%.2f m) across %zu meshes",
            intrudeX, roofDropL, vdmg.deformedMeshCount());

      vh.repairAll();
      vdmg.repair();
      double maxErr = 0.0;
      for (const JBeamNode& nd : vdmg.jbeam().nodes()) maxErr = std::max(maxErr, nd.pos.distanceTo(nd.restPos));
      CHECK(maxErr < 1e-12 && vdmg.totalVertexDisplacement() == 0.0 && vdmg.activeDebrisCount() == 0,
            "Sprinter Kastenwagen KeyT repair restores exact 0.000 mm factory state (err=%.1e)", maxErr);
    }
  }

  // (e) User visual audit invariants: zero pole ghosting, zero oval wheels on LOD2, zero hood windshield stab,
  // immediate dead headlights on pole smash, and continuous post-impact rigid-body pole stop!
  {
    const std::string assetDir = "/home/user/Documents/driving-simulator.blend/docs/game_assets";
    if (std::filesystem::exists(assetDir + "/passat3bg_lod0.glb")) {
      expvehicle::setEnabled(true);
      VehicleStream::setLodBias(0);
      VehicleStream::get().setLocalDir(assetDir);

      PlayerCar car;
      car.exterior.syncExperimental("passat3bg", ModelLod::Full, -1);
      for (int i = 0; i < 6; i++) plat::native::pump();
      car.exterior.syncExperimental("passat3bg", ModelLod::Full, -1);

      VehicleHealth h;
      VehicleDamageRig dmg;
      dmg.attachTo(&car, 4.70, 1.75, 1.46, 1520.0);

      // Measure hood rear hinge Z before impact
      car.root->updateMatrixWorld(true);
      Matrix4 invRoot = car.root->matrixWorld.clone().invert();
      double hoodHingeZ = -0.90;
      std::shared_ptr<Mesh> hoodMesh;
      {
        std::function<void(const ObjectPtr&)> findHood = [&](const ObjectPtr& o) {
          if (!o || hoodMesh) return;
          if (o->type == ObjectType::Mesh && o->parent && o->parent->name == "Hood_Outer_Skin") {
            hoodMesh = std::static_pointer_cast<Mesh>(o);
            if (hoodMesh->geometry) {
              if (AttrPtr p = hoodMesh->geometry->getAttribute("position")) {
                Matrix4 m2r;
                m2r.multiplyMatrices(invRoot, hoodMesh->matrixWorld);
                double zHi = -1e9;
                for (size_t i = 0; i < p->count(); i++) {
                  Vector3 v(p->getX(i), p->getY(i), p->getZ(i));
                  v.applyMatrix4(m2r);
                  zHi = std::max(zHi, v.z);
                }
                hoodHingeZ = zHi;
              }
            }
            return;
          }
          for (const ObjectPtr& ch : o->children) findHood(ch);
        };
        findHood(car.exterior.expRig()->holder);
      }

      const double v65 = 65.0 / 3.6;
      LocalImpact pole65{.lx = 0.0, .ly = 0.54, .lz = -2.32, .nx = 0, .ny = 0, .nz = 1,
                         .speed = v65, .impulse = 1520.0 * v65, .pole = true,
                         .geometry = ImpactGeometry::RigidPole, .contactWidth = 0.145};
      h.applyImpact(pole65, 4.70, 1.75, 1.46);
      dmg.onImpact(pole65, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -v65), 0xf4f4f0);
      double t = 0.0;
      for (int i = 0; i < 100; i++) {
        t += 0.005;
        dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, t, [](double, double) { return 0.0; });
        dmg.syncToHealth(h);
      }

      const JBeamChassis::PoleEnvelope& pole = dmg.jbeam().poleEnvelope();
      int poleViolations = 0;
      double maxHoodZ = -1e9;
      car.root->updateMatrixWorld(true);
      invRoot = car.root->matrixWorld.clone().invert();
      {
        std::function<void(const ObjectPtr&)> audit = [&](const ObjectPtr& o) {
          if (!o || !o->visible) return;
          if (o->type == ObjectType::Mesh) {
            auto m = std::static_pointer_cast<Mesh>(o);
            if (m && m->geometry && m->parent) {
              const std::string pName = m->parent->name;
              const bool isFrontBody = (pName == "Merged_VW_Passat_B5_GP_Root" || pName == "Hood_Outer_Skin" ||
                                        pName == "Merged_Front_License_Plate_Pivot" || pName == "Merged_Grille_VW_Emblem_Pivot");
              if (isFrontBody) {
                if (AttrPtr p = m->geometry->getAttribute("position")) {
                  Matrix4 m2r;
                  m2r.multiplyMatrices(invRoot, m->matrixWorld);
                  for (size_t i = 0; i < p->count(); i++) {
                    Vector3 v(p->getX(i), p->getY(i), p->getZ(i));
                    v.applyMatrix4(m2r);
                    if (pName == "Hood_Outer_Skin") maxHoodZ = std::max(maxHoodZ, v.z);
                    if (v.z < pole.z + pole.radius + 0.10) {
                      const double dxP = v.x - pole.x;
                      if (std::abs(dxP) < pole.radius + 0.020) {
                        const double zReq = pole.z + std::sqrt(std::max(0.0, (pole.radius + 0.025) * (pole.radius + 0.025) - dxP * dxP));
                        if (v.z < zReq - 0.012) poleViolations++;
                      }
                    }
                  }
                }
              }
            }
          }
          for (const ObjectPtr& ch : o->children) audit(ch);
        };
        audit(car.exterior.expRig()->holder);
      }
      auto* rig = car.exterior.expRig();
      CHECK(pole.active && poleViolations == 0,
            "65 km/h rigidPole: ZERO bumper/grille/hood vertices penetrate or sit in front of pole (violations=%d, poleZ=%.2f)",
            poleViolations, pole.z);
      CHECK(maxHoodZ <= hoodHingeZ - 0.015,
            "65 km/h rigidPole: hinge-pinned hood NEVER stabs windshield (maxHoodZ=%.3f <= hingeZ=%.3f)",
            maxHoodZ, hoodHingeZ);
      CHECK(rig && rig->cornerLampKilled(0) && rig->cornerLampKilled(1),
            "65 km/h rigidPole: smashed front headlights immediately extinguished (FL=%d, FR=%d)",
            rig && rig->cornerLampKilled(0) ? 1 : 0, rig && rig->cornerLampKilled(1) ? 1 : 0);
    }

    // Continuous post-impact rigid-body pole stop: even flooring full throttle after pole hit NEVER drives past the pole!
    {
      FlatGround flat;
      Vehicle v(COMPACT_CAR_AUTOCLUTCH, flat);
      CrashTestSession ct;
      CrashTestConfig cfg;
      cfg.obstacle = "rigidPole";
      cfg.vehicleSpeedKmh = 68.0;
      ct.setup(0, 0, 0, 0, cfg);
      ct.launch(v);
      double maxDist = 0.0;
      for (int i = 0; i < 240; i++) {
        v.step(0.02, {.throttle = 1.0, .gear = 3});
        ct.step(v, 0.02);
        maxDist = std::max(maxDist, -v.pos[2]);
      }
      // Obstacle sits at z=-44 m; car nose (halfL=2.35) must NEVER pass beyond ~44 + 0.70 m (COM <= 42.6 m)!
      CHECK(ct.impacted && maxDist < 42.6,
            "Continuous post-impact rigid-body pole stop prevents driving through pole (maxDist=%.2f m < 42.6 m)", maxDist);
    }

    // Zero squashed oval wheels even on merged LOD2_Silhouette (tire_rubber / alloy_silver skipped by material name!)
    if (std::filesystem::exists(assetDir + "/passat3bg_lod2.glb")) {
      expvehicle::setEnabled(true);
      VehicleStream::setLodBias(2);
      VehicleStream::get().setLocalDir(assetDir);
      auto lod2Root = make<Group>();
      ExpVehicleRig lod2Rig;
      lod2Root->add(lod2Rig.holder);
      lod2Rig.sync("passat3bg", ModelLod::Far, -1);
      for (int i = 0; i < 6; i++) plat::native::pump();
      lod2Rig.sync("passat3bg", ModelLod::Far, -1);

      struct WheelSnap { std::weak_ptr<Mesh> m; std::vector<float> pos; };
      std::vector<WheelSnap> wSnaps;
      std::function<void(const ObjectPtr&)> grabWheels = [&](const ObjectPtr& o) {
        if (!o) return;
        if (o->type == ObjectType::Mesh) {
          auto m = std::static_pointer_cast<Mesh>(o);
          if (m && m->material && (m->material->name.find("tire") != std::string::npos || m->material->name.find("alloy") != std::string::npos)) {
            if (AttrPtr p = m->geometry ? m->geometry->getAttribute("position") : nullptr) {
              WheelSnap ws;
              ws.m = m;
              ws.pos.resize(p->length());
              for (size_t k = 0; k < ws.pos.size(); k++) ws.pos[k] = static_cast<float>(p->at(k));
              wSnaps.push_back(std::move(ws));
            }
          }
        }
        for (const ObjectPtr& ch : o->children) grabWheels(ch);
      };
      grabWheels(lod2Rig.holder);

      VehicleHealth h2;
      VehicleDamageRig d2;
      d2.attachToGroup(lod2Root, &lod2Rig, 4.70, 1.75, 1.46, 1520.0);
      LocalImpact wallImp{.lx = 0, .ly = 0.52, .lz = -2.32, .nx = 0, .ny = 0, .nz = 1,
                          .speed = 24.0, .impulse = 1520.0 * 24.0, .geometry = ImpactGeometry::FlatWall};
      h2.applyImpact(wallImp, 4.70, 1.75, 1.46);
      d2.onImpact(wallImp, h2, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -24.0), 0xf4f4f0);
      for (int i = 0; i < 60; i++) d2.step(h2, Vector3(0, 0, 0), Quaternion(), 0.005, i * 0.005, [](double, double) { return 0.0; });

      double maxWheelVertMove = 0.0;
      for (const WheelSnap& ws : wSnaps) {
        if (auto m = ws.m.lock(); m && m->geometry) {
          if (AttrPtr p = m->geometry->getAttribute("position"); p && p->length() == ws.pos.size()) {
            for (size_t k = 0; k < ws.pos.size(); k++) {
              maxWheelVertMove = std::max(maxWheelVertMove, std::abs(p->at(k) - static_cast<double>(ws.pos[k])));
            }
          }
        }
      }
      CHECK(!wSnaps.empty() && maxWheelVertMove == 0.0,
            "LOD2_Silhouette tire/alloy wheel sub-meshes stay 100%% circular (wheels=%zu, maxVertMove=%.1e)",
            wSnaps.size(), maxWheelVertMove);
      VehicleStream::setLodBias(0);
    }
  }

  // 7. 3.3.2 (Issue #15): DriveSim.org hood & front lettering decals must deform flush with the crushed
  //    procedural car body — NEVER floating in mid-air above the crumpled hood or detaching independently!
  {
    PlayerCar car;
    car.root->updateMatrixWorld(true);
    std::shared_ptr<Mesh> hoodDecal;
    std::shared_ptr<Mesh> frontDecal;
    std::shared_ptr<Mesh> bodyMesh;
    std::function<void(const ObjectPtr&)> findParts = [&](const ObjectPtr& o) {
      if (!o) return;
      if (o->type == ObjectType::Mesh) {
        auto m = std::static_pointer_cast<Mesh>(o);
        if (m->name == "lettering hood") hoodDecal = m;
        else if (m->name == "lettering front") frontDecal = m;
        else if (!bodyMesh && m->geometry && m->geometry->getAttribute("position") &&
                 m->geometry->getAttribute("position")->count() > 200 && m->material && !m->material->transparent) {
          bodyMesh = m;
        }
      }
      for (const ObjectPtr& ch : o->children) findParts(ch);
    };
    findParts(car.root);
    CHECK(hoodDecal && frontDecal && bodyMesh, "Issue #15: procedural PlayerCar has lettering hood, front, and body meshes");
    if (hoodDecal && frontDecal && bodyMesh) {
      // Pre-crash check: conformed hood decal sits flush (< 2 cm) against the curved procedural hood at rest
      auto minDistToBodySurface = [&](const Vector3& pt, const std::vector<Vector3>& verts, const AttrPtr& idx) -> double {
        double bestD2 = 1e9;
        if (!idx) return bestD2;
        for (size_t t = 0; t + 2 < idx->count(); t += 3) {
          const Vector3& a = verts[static_cast<size_t>(idx->at(t))];
          const Vector3& b = verts[static_cast<size_t>(idx->at(t + 1))];
          const Vector3& c = verts[static_cast<size_t>(idx->at(t + 2))];
          if (std::max({a.y, b.y, c.y}) < 0.45) continue;
          // Closest point on triangle (a, b, c) in 3D (Ericson, Real-Time Collision Detection)
          const Vector3 ab = b.clone().sub(a);
          const Vector3 ac = c.clone().sub(a);
          const Vector3 ap = pt.clone().sub(a);
          const double d1 = ab.dot(ap), d2 = ac.dot(ap);
          Vector3 q;
          if (d1 <= 0.0 && d2 <= 0.0) {
            q = a;
          } else {
            const Vector3 bp = pt.clone().sub(b);
            const double d3 = ab.dot(bp), d4 = ac.dot(bp);
            if (d3 >= 0.0 && d4 <= d3) {
              q = b;
            } else {
              const double vc = d1 * d4 - d3 * d2;
              if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) {
                q = a.clone().addScaledVector(ab, d1 / (d1 - d3));
              } else {
                const Vector3 cp = pt.clone().sub(c);
                const double d5 = ab.dot(cp), d6 = ac.dot(cp);
                if (d6 >= 0.0 && d5 <= d6) {
                  q = c;
                } else {
                  const double vb = d5 * d2 - d1 * d6;
                  if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) {
                    q = a.clone().addScaledVector(ac, d2 / (d2 - d6));
                  } else {
                    const double va = d3 * d6 - d5 * d4;
                    if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0) {
                      q = b.clone().addScaledVector(c.clone().sub(b), (d4 - d3) / ((d4 - d3) + (d5 - d6)));
                    } else {
                      const double denom = 1.0 / (va + vb + vc);
                      q = a.clone().addScaledVector(ab, vb * denom).addScaledVector(ac, vc * denom);
                    }
                  }
                }
              }
            }
          }
          bestD2 = std::min(bestD2, pt.distanceToSquared(q));
        }
        return std::sqrt(bestD2);
      };

      {
        AttrPtr hRest = hoodDecal->geometry->getAttribute("position");
        AttrPtr bRest = bodyMesh->geometry->getAttribute("position");
        AttrPtr bIdxRest = bodyMesh->geometry->index;
        std::vector<Vector3> bRestV(bRest->count());
        for (size_t j = 0; j < bRest->count(); ++j) {
          bRestV[j].set(bRest->getX(j), bRest->getY(j), bRest->getZ(j)).applyMatrix4(bodyMesh->matrixWorld);
        }
        double maxRestGap = 0.0;
        for (size_t i = 0; i < hRest->count(); ++i) {
          Vector3 hp(hRest->getX(i), hRest->getY(i), hRest->getZ(i));
          hp.applyMatrix4(hoodDecal->matrixWorld);
          maxRestGap = std::max(maxRestGap, minDistToBodySurface(hp, bRestV, bIdxRest));
        }
        CHECK(maxRestGap < 0.025, "Issue #15: lettering hood sits flush on curved hood at rest (maxRestGap=%.3f m)", maxRestGap);
      }

      VehicleHealth h;
      VehicleDamageRig dmg;
      dmg.attachTo(&car, 4.28, 1.79, 1.48, 1380.0);
      LocalImpact wallImp{.lx = 0.0, .ly = 0.55, .lz = -2.14, .nx = 0.0, .ny = 0.0, .nz = 1.0,
                          .speed = 32.0, .impulse = 1380.0 * 32.0, .geometry = ImpactGeometry::FlatWall};
      h.applyImpact(wallImp, 4.28, 1.79, 1.48);
      dmg.onImpact(wallImp, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, -32.0), 0xf4f4f0);
      for (int i = 0; i < 80; ++i) {
        dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, i * 0.005, [](double, double) { return 0.0; });
      }
      car.root->updateMatrixWorld(true);
      AttrPtr hPos = hoodDecal->geometry->getAttribute("position");
      AttrPtr bPos = bodyMesh->geometry->getAttribute("position");
      CHECK(hPos && bPos && hPos->count() >= 12, "Issue #15: lettering hood is subdivided for conformal crush");
      // Measure true 3D surface clearance from every deformed hood decal vertex to the deformed body shell
      AttrPtr bIdx = bodyMesh->geometry->index;
      std::vector<Vector3> bVerts(bPos->count());
      for (size_t j = 0; j < bPos->count(); ++j) {
        bVerts[j].set(bPos->getX(j), bPos->getY(j), bPos->getZ(j)).applyMatrix4(bodyMesh->matrixWorld);
      }
      double maxDist3d = 0.0;
      double maxHoodY = -1e9;
      for (size_t i = 0; i < hPos->count(); ++i) {
        Vector3 hp(hPos->getX(i), hPos->getY(i), hPos->getZ(i));
        hp.applyMatrix4(hoodDecal->matrixWorld);
        maxHoodY = std::max(maxHoodY, hp.y);
        maxDist3d = std::max(maxDist3d, minDistToBodySurface(hp, bVerts, bIdx));
      }
      CHECK(maxDist3d < 0.065 && maxHoodY < 1.15,
            "Issue #15: lettering hood stays flush on crumpled hood after 115 km/h crash (maxDist3d=%.3f m, maxY=%.3f m)",
            maxDist3d, maxHoodY);
      // Verify front lettering did not get collapsed to chassis center or dropped onto the ground
      AttrPtr fPos = frontDecal->geometry->getAttribute("position");
      double minFrontY = 1e9, maxFrontY = -1e9;
      for (size_t i = 0; i < fPos->count(); ++i) {
        Vector3 fp(fPos->getX(i), fPos->getY(i), fPos->getZ(i));
        fp.applyMatrix4(frontDecal->matrixWorld);
        minFrontY = std::min(minFrontY, fp.y);
        maxFrontY = std::max(maxFrontY, fp.y);
      }
      CHECK(minFrontY > 0.25 && maxFrontY < 0.90,
            "Issue #15: lettering front remains attached cleanly to deformed front nose (y=%.3f..%.3f m)",
            minFrontY, maxFrontY);
    }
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
  testDestructionV4CockpitDebrisAndMultiVehicle();

  std::printf("\nSummary: %d passed, %d failed\n", gPass, gFail);
  return gFail == 0 ? 0 : 1;
}
