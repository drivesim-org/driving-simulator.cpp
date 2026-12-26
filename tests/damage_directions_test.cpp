// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The damage goes where the vehicle was hit, and the frame behind the crush zone takes its share
 * (sim/jbeam.h, game/crashtest.h, ui/hud.h):
 *
 *  1. a hit from any side of the body – a wall or a post, square on or at a corner – moves the cage near
 *     the contact and leaves the far end alone (a post backed into does not crush the nose);
 *  2. the tail crushes steadily: deeper with more speed, never thrown into the air;
 *  3. the load path: at town speeds the rails, the firewall and the A-pillars give a little, on the
 *     motorway a lot, and what gave stays bent;
 *  4. the crash test's trolley comes from the left, from the right or from behind, and the plan says
 *     how much free ground a test needs and where;
 *  5. before a crash test begins the player is told what will happen and can turn the vehicle first.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "game/crashtest.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "render/car.h"
#include "engine/engine.h"
#include "engine/geometries.h"
#include "render/damage.h"
#include "physics/pe_jbeam.h"
#include "physics/vehicle/health.h"
#include "physics/vehicle/spec.h"
#include "physics/vehicle/vehicle.h"
#include "ui/hud.h"
#include "world/world.h"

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

constexpr double LEN = 4.68, WID = 1.76, HGT = 1.46;
constexpr double HL = LEN / 2, HW = WID / 2;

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

void settle(JBeamChassis& jb) {
  for (int i = 0; i < 300; i++) jb.step(1.0 / 120.0, i / 120.0);
}

/** What a hit did: the largest displacement of the cage within `near` metres (in the ground plane) of a point, and beyond `far`. */
struct Spread {
  double nearMax = 0;
  double farMax = 0;
  double all = 0;
  bool finite = true;
};
Spread spreadAround(const JBeamChassis& jb, double x, double z, double nearR, double farR) {
  Spread s;
  for (int i = 0; i < JB_NODE_COUNT; i++) {
    const JBeamNode& nd = jb.nodes()[static_cast<size_t>(i)];
    if (!std::isfinite(nd.pos.x) || !std::isfinite(nd.pos.y) || !std::isfinite(nd.pos.z)) s.finite = false;
    const double d = jb.nodeDisplacement(i).length();
    const double r = std::hypot(nd.restPos.x - x, nd.restPos.z - z);
    s.all = std::max(s.all, d);
    if (r <= nearR) s.nearMax = std::max(s.nearMax, d);
    if (r >= farR) s.farMax = std::max(s.farMax, d);
  }
  return s;
}

/** A hit as the scenery collider tells it: the contact on the outline at `angle` (0 = nose, 90 = right flank, 180 = tail), pushed toward the middle. */
LocalImpact outlineHit(double angleDeg, double speed, bool pole) {
  const double th = angleDeg * 3.14159265358979 / 180.0;
  const double dx = std::sin(th), dz = -std::cos(th);
  const double t = std::min(HW / std::max(1e-9, std::abs(dx)), HL / std::max(1e-9, std::abs(dz)));
  LocalImpact imp;
  imp.lx = dx * t;
  imp.lz = dz * t;
  imp.ly = 0.25;
  const double n = std::hypot(imp.lx, imp.lz);
  imp.nx = -imp.lx / n;
  imp.ny = 0;
  imp.nz = -imp.lz / n;
  imp.speed = speed;
  imp.impulse = 1520.0 * speed;
  imp.pole = pole;
  return imp;
}

void testEveryDirection() {
  std::printf("\n1. A hit from any direction damages the side that was struck\n");
  for (const bool pole : {false, true}) {
    int ok = 0, n = 0;
    double worstNear = 1e9, worstFar = 0;
    for (int a = 0; a < 360; a += 15) {
      JBeamChassis jb;
      jb.initDimensions(LEN, WID, HGT);
      const LocalImpact imp = outlineHit(a, 15.0, pole);
      jb.injectImpact(imp);
      settle(jb);
      const Spread s = spreadAround(jb, imp.lx, imp.lz, 1.55, 3.2);
      n++;
      worstNear = std::min(worstNear, s.nearMax);
      worstFar = std::max(worstFar, s.farMax);
      // dented near the contact; the far end of the car all but untouched; nothing flung about
      if (s.finite && s.nearMax > 0.07 && s.farMax < 0.06 && s.farMax < s.nearMax * 0.5 && s.all < 0.75) ok++;
      else std::printf("    angle %d %s: near %.3f far %.3f max %.3f\n", a, pole ? "post" : "wall", s.nearMax, s.farMax, s.all);
    }
    CHECK(ok == n, "%s: %d of %d directions dent the struck side (least dent %.3f m, most at the far end %.3f m)",
          pole ? "a post" : "a wall", ok, n, worstNear, worstFar);
  }

  // a post backed into: the tail, not the nose
  {
    JBeamChassis jb;
    jb.initDimensions(LEN, WID, HGT);
    jb.injectImpact(LocalImpact{.lx = 0.1, .ly = 0.25, .lz = HL, .nx = 0, .ny = 0, .nz = -1, .speed = 8.0, .pole = true});
    settle(jb);
    const double tail = -jb.nodeDisplacement(JB_R_BUMP_C).z;
    const double nose = jb.nodeDisplacement(JB_F_BUMP_C).length();
    CHECK(tail > 0.10 && nose < 0.01, "a post backed into at 29 km/h dents the tail (%.3f m) and leaves the nose (%.3f m)", tail, nose);
  }
  // a tree slid into sideways: the door, not the nose
  {
    JBeamChassis jb;
    jb.initDimensions(LEN, WID, HGT);
    jb.injectImpact(LocalImpact{.lx = HW, .ly = 0.25, .lz = 0.2, .nx = -1, .ny = 0, .nz = 0, .speed = 12.0, .pole = true});
    settle(jb);
    const double door = -jb.nodeDisplacement(JB_MID_BELT_R).x;
    const double nose = jb.nodeDisplacement(JB_F_BUMP_C).length();
    const double otherSide = jb.nodeDisplacement(JB_MID_BELT_L).length();
    CHECK(door > 0.10 && nose < 0.04 && otherSide < door * 0.4,
          "a tree slid into sideways dents the struck door (%.3f m), not the nose (%.3f m) nor the other side (%.3f m)", door, nose, otherSide);
  }
  // a glancing blow on a door is a dent in that door
  {
    JBeamChassis jb;
    jb.initDimensions(LEN, WID, HGT);
    jb.injectImpact(LocalImpact{.lx = HW, .ly = 0.25, .lz = 0.0, .nx = -0.6, .ny = 0, .nz = 0.8, .speed = 15.0});
    settle(jb);
    const Spread s = spreadAround(jb, HW, 0.0, 1.3, 2.4);
    const double bumper = jb.nodeDisplacement(JB_F_BUMP_C).length();
    CHECK(s.nearMax > 0.10 && bumper < 0.03, "a glancing hit on the right door dents the door (%.3f m), not the front bumper (%.3f m)", s.nearMax, bumper);
  }
  // a rear corner is that corner
  {
    JBeamChassis jbL, jbR;
    jbL.initDimensions(LEN, WID, HGT);
    jbR.initDimensions(LEN, WID, HGT);
    jbL.injectImpact(LocalImpact{.lx = -HW * 0.8, .ly = 0.25, .lz = HL, .nx = 0.3, .ny = 0, .nz = -0.95, .speed = 14.0});
    jbR.injectImpact(LocalImpact{.lx = HW * 0.8, .ly = 0.25, .lz = HL, .nx = -0.3, .ny = 0, .nz = -0.95, .speed = 14.0});
    settle(jbL);
    settle(jbR);
    const double ll = jbL.nodeDisplacement(JB_R_BUMP_L).length(), lr = jbL.nodeDisplacement(JB_R_BUMP_R).length();
    const double rl = jbR.nodeDisplacement(JB_R_BUMP_L).length(), rr = jbR.nodeDisplacement(JB_R_BUMP_R).length();
    CHECK(ll > 0.10 && ll > lr * 1.8 && rr > 0.10 && rr > rl * 1.8,
          "a rear corner hit crushes that corner (left hit: L=%.3f R=%.3f; right hit: L=%.3f R=%.3f)", ll, lr, rl, rr);
  }
}

void testRearIsSteady() {
  std::printf("\n2. The tail crushes steadily\n");
  double prev = 0;
  bool rising = true, grounded = true, inBounds = true;
  std::string line;
  for (const double kmh : {25.0, 35.0, 45.0, 55.0, 65.0, 80.0, 100.0}) {
    JBeamChassis jb;
    jb.initDimensions(LEN, WID, HGT);
    jb.injectImpact(LocalImpact{.lx = 0, .ly = 0.5, .lz = HL - 0.04, .nx = 0, .ny = 0, .nz = -1, .speed = kmh / 3.6,
                                .geometry = ImpactGeometry::RearEnd});
    settle(jb);
    const Vector3 c = jb.nodeDisplacement(JB_R_BUMP_C);
    const double crush = -c.z;
    if (crush < prev - 0.01) rising = false;
    prev = crush;
    // the bumper bar is pushed in, not thrown up; the corners are not dragged across the car
    for (const int id : {JB_R_BUMP_L, JB_R_BUMP_C, JB_R_BUMP_R}) {
      const Vector3 d = jb.nodeDisplacement(id);
      if (d.y > 0.05 + 0.32 * std::hypot(d.x, d.z)) grounded = false;
      if (std::abs(d.x) > 0.20) inBounds = false;
    }
    char buf[48];
    std::snprintf(buf, sizeof buf, " %.0f:%.2f", kmh, crush);
    line += buf;
  }
  CHECK(rising && prev > 0.40, "rear crush grows with the speed (km/h:m%s)", line.c_str());
  CHECK(grounded && inBounds, "the rear bumper bar is pushed in, neither thrown up nor pulled across");
}

void testFrameTakesLoad() {
  std::printf("\n3. The frame behind the crush zone takes its share\n");
  struct Frame {
    double bumper, rail, sill, pillar, mid, floor;
  };
  const auto offset = [](double kmh) {
    JBeamChassis jb;
    jb.initDimensions(LEN, WID, HGT);
    jb.injectImpact(LocalImpact{.lx = -0.6, .ly = 0.55, .lz = -HL + 0.1, .nx = 0, .ny = 0, .nz = 1, .speed = kmh / 3.6,
                                .geometry = ImpactGeometry::OffsetBarrier});
    settle(jb);
    return Frame{jb.nodeDisplacement(JB_F_BUMP_CL).z, jb.nodeDisplacement(JB_F_RAIL_L).z, jb.nodeDisplacement(JB_FW_SILL_L).z,
                 jb.nodeDisplacement(JB_COWL_L).z, jb.nodeDisplacement(JB_MID_SILL_L).z, jb.nodeDisplacement(JB_MID_FLOOR_C).length()};
  };
  const Frame f25 = offset(25), f64 = offset(64), f100 = offset(100);
  CHECK(f25.sill < 0.012 && f25.pillar < 0.012, "a 25 km/h bump leaves the cabin alone (sill %.1f cm, A-pillar %.1f cm)", f25.sill * 100, f25.pillar * 100);
  CHECK(f64.rail > 0.08 && f64.sill > 0.025 && f64.pillar > 0.025 && f64.sill < 0.10,
        "64 km/h offset: the rail folds %.1f cm, the footwell sill gives %.1f cm, the A-pillar %.1f cm (bumper %.1f cm)",
        f64.rail * 100, f64.sill * 100, f64.pillar * 100, f64.bumper * 100);
  CHECK(f100.rail > f64.rail * 1.4 && f100.sill > f64.sill * 1.5 && f100.mid > 0.01,
        "100 km/h offset: more of each (rail %.1f cm, sill %.1f cm, A-pillar %.1f cm, B-pillar sill %.1f cm)",
        f100.rail * 100, f100.sill * 100, f100.pillar * 100, f100.mid * 100);
  CHECK(f64.bumper > f64.rail && f64.rail > f64.sill && f64.sill >= f64.mid - 0.01 && f64.floor < f64.sill,
        "the crush lessens along the load path: bumper > rail > firewall > B-pillar, the floor's spine least (%.1f cm)", f64.floor * 100);

  // the struck side gives, the other one hardly
  {
    JBeamChassis jb;
    jb.initDimensions(LEN, WID, HGT);
    jb.injectImpact(LocalImpact{.lx = -0.6, .ly = 0.55, .lz = -HL + 0.1, .nx = 0, .ny = 0, .nz = 1, .speed = 64 / 3.6,
                                .geometry = ImpactGeometry::OffsetBarrier});
    settle(jb);
    const double l = jb.nodeDisplacement(JB_COWL_L).z, r = jb.nodeDisplacement(JB_COWL_R).z;
    CHECK(l > r * 2.0, "the A-pillar of the struck side is pushed back, the other hardly (L %.1f cm, R %.1f cm)", l * 100, r * 100);
  }
  // bent steel stays bent: long after the hit the frame has not sprung back
  {
    JBeamChassis jb;
    jb.initDimensions(LEN, WID, HGT);
    jb.injectImpact(LocalImpact{.lx = 0, .ly = 0.55, .lz = -HL + 0.1, .nx = 0, .ny = 0, .nz = 1, .speed = 80 / 3.6,
                                .geometry = ImpactGeometry::FlatWall});
    for (int i = 0; i < 40; i++) jb.step(1.0 / 120.0, i / 120.0);
    settle(jb);
    const double early = jb.nodeDisplacement(JB_FW_SILL_L).z;
    for (int i = 0; i < 1200; i++) jb.step(1.0 / 120.0, 3.0 + i / 120.0);
    const double late = jb.nodeDisplacement(JB_FW_SILL_L).z;
    CHECK(early > 0.03 && late > early * 0.85, "the firewall stays where an 80 km/h wall put it (%.1f cm, ten seconds later %.1f cm)", early * 100, late * 100);
  }
  // from behind: the rear rails and the parcel shelf
  {
    JBeamChassis jb;
    jb.initDimensions(LEN, WID, HGT);
    jb.injectImpact(LocalImpact{.lx = 0, .ly = 0.5, .lz = HL - 0.04, .nx = 0, .ny = 0, .nz = -1, .speed = 90 / 3.6,
                                .geometry = ImpactGeometry::RearEnd});
    settle(jb);
    const double rail = -jb.nodeDisplacement(JB_R_RAIL_L).z, front = jb.nodeDisplacement(JB_F_BUMP_C).length();
    const double tail = -jb.nodeDisplacement(JB_R_BUMP_C).z;
    CHECK(rail > 0.05 && front < rail && front < tail * 0.2,
          "a 90 km/h shunt crushes the tail (%.1f cm) and pushes the rear rails in (%.1f cm); the nose keeps its shape (%.1f cm)",
          tail * 100, rail * 100, front * 100);
  }
}

void testBodyFollowsTheCage() {
  std::printf("\n3b. The body on the cage\n");
  const char* stageName[] = {"intact", "deformed", "dangling", "detached"};
  const auto run = [&](const LocalImpact& imp, VehicleDamageRig& dmg, VehicleHealth& h) {
    h.applyImpact(imp, LEN, WID, HGT);
    dmg.onImpact(imp, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, 0), 0xf4f4f0);
    double now = 0;
    for (int i = 0; i < 400; i++) {
      now += 0.005;
      dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
      dmg.syncToHealth(h);
    }
  };
  // a 64 km/h offset crash bends the frame – and does not throw the doors off, open the boot or drop the rear bumper
  // (a panel that shifted in its gaps counts as deformed: nothing is drawn for that)
  {
    PlayerCar car;
    VehicleHealth h;
    VehicleDamageRig dmg;
    dmg.attachTo(&car, LEN, WID, HGT);
    run(LocalImpact{.lx = -0.6, .ly = 0.55, .lz = -HL + 0.1, .nx = 0, .ny = 0, .nz = 1, .speed = 64 / 3.6, .impulse = 1520 * 64 / 3.6,
                    .geometry = ImpactGeometry::OffsetBarrier},
        dmg, h);
    const PanelStage rl = dmg.panelStage(PanelSlot::DoorRL), rr = dmg.panelStage(PanelSlot::DoorRR), fr = dmg.panelStage(PanelSlot::DoorFR);
    const PanelStage trunk = dmg.panelStage(PanelSlot::Trunk);
    CHECK(rl != PanelStage::Detached && rr != PanelStage::Detached && fr != PanelStage::Detached && trunk != PanelStage::Dangling &&
              trunk != PanelStage::Detached && dmg.panelStage(PanelSlot::RearBumper) != PanelStage::Dangling &&
              dmg.panelStage(PanelSlot::RearBumper) != PanelStage::Detached &&
              dmg.detachedWheelCount() <= 1 && std::isfinite(dmg.maxVertexDisplacement()) && dmg.maxVertexDisplacement() < 1.0,
          "64 km/h offset: the doors stay on (FR %s, RL %s, RR %s), the boot lid stays shut (%s) and the rear bumper on (%s), %zu wheel(s) off; the body moved up to %.2f m",
          stageName[static_cast<int>(fr)], stageName[static_cast<int>(rl)], stageName[static_cast<int>(rr)],
          stageName[static_cast<int>(trunk)], stageName[static_cast<int>(dmg.panelStage(PanelSlot::RearBumper))], dmg.detachedWheelCount(),
          dmg.maxVertexDisplacement());
    dmg.repair();
    CHECK(dmg.jbeam().cascade().maxNodeDisp == 0.0 && dmg.maxVertexDisplacement() < 1e-9, "a repair brings the cage and the body back to the factory shape");
  }
  // a crash that folds the cabin up takes the people out of the picture (and the airbag); a repair brings them back.
  // One that only bends the frame leaves them in their seats.
  {
    PlayerCar car;
    VehicleHealth h;
    VehicleDamageRig dmg;
    dmg.attachTo(&car, LEN, WID, HGT);
    run(LocalImpact{.lx = -0.6, .ly = 0.55, .lz = -HL + 0.1, .nx = 0, .ny = 0, .nz = 1, .speed = 64 / 3.6, .impulse = 1520 * 64 / 3.6,
                    .geometry = ImpactGeometry::OffsetBarrier},
        dmg, h);
    const bool at64 = dmg.cabinCrushed() || car.crewCrushed();
    run(LocalImpact{.lx = 0, .ly = 0.55, .lz = -HL + 0.1, .nx = 0, .ny = 0, .nz = 1, .speed = 300 / 3.6, .impulse = 1520 * 300 / 3.6,
                    .geometry = ImpactGeometry::FlatWall},
        dmg, h);
    const bool at300 = dmg.cabinCrushed() && car.crewCrushed();
    dmg.repair();
    CHECK(!at64 && at300 && !dmg.cabinCrushed() && !car.crewCrushed(),
          "the people stay in their seats at 64 km/h (%d), are taken out of the picture at 300 km/h (%d), and are back after the repair",
          at64 ? 0 : 1, at300 ? 1 : 0);
  }
  // a post backed into: the body is dented at the tail, the bonnet and the front bumper stay as they were
  {
    PlayerCar car;
    VehicleHealth h;
    VehicleDamageRig dmg;
    dmg.attachTo(&car, LEN, WID, HGT);
    run(LocalImpact{.lx = 0.0, .ly = 0.25, .lz = HL, .nx = 0, .ny = 0, .nz = -1, .speed = 9.0, .impulse = 1520 * 9.0, .pole = true}, dmg, h);
    CHECK(dmg.panelStage(PanelSlot::Hood) == PanelStage::Intact && dmg.panelStage(PanelSlot::FrontBumper) == PanelStage::Intact &&
              !dmg.airbagDeployed() && !dmg.radiatorRuptured() && dmg.maxVertexDisplacement() > 0.08,
          "a post backed into at 32 km/h: bonnet and front bumper intact, no airbag, radiator whole; the tail dented %.2f m",
          dmg.maxVertexDisplacement());
  }
}

/** The furthest any vertex of a mesh is from where `rest` has it. */
double movedMost(const Mesh& m, const std::vector<float>& rest) {
  const AttrPtr p = m.geometry->getAttribute("position");
  double most = 0;
  for (size_t i = 0; i < p->count() && i * 3 + 2 < rest.size(); i++) {
    most = std::max(most, std::sqrt(std::pow(p->getX(i) - rest[i * 3], 2) + std::pow(p->getY(i) - rest[i * 3 + 1], 2) + std::pow(p->getZ(i) - rest[i * 3 + 2], 2)));
  }
  return most;
}

void testTrimIsNotAWheel() {
  std::printf("\n3c. Every part of the nose is crushed with it\n");
  // The parts of a car by the names of their materials, as the Blender models have them: the black trim of grille
  // and bumper (trim_black_matte) was once taken for a wheel – "t-rim" – and stood factory-new before a crushed nose.
  struct Part {
    const char* material;
    bool wheel;
    std::shared_ptr<Mesh> mesh;
    std::vector<float> rest;
  };
  std::vector<Part> parts = {
      {"Paint", false, nullptr, {}},       {"trim_black_matte", false, nullptr, {}}, {"trim_chrome", false, nullptr, {}},
      {"chrome", false, nullptr, {}},      {"plastic_primer", false, nullptr, {}},   {"rim_silver", true, nullptr, {}},
      {"alloy_rim", true, nullptr, {}},    {"tire_rubber", true, nullptr, {}},       {"brake_rotor_steel", true, nullptr, {}},
  };
  auto root = make<Group>();
  for (size_t i = 0; i < parts.size(); i++) {
    MaterialPtr mat = lambert({.color = Color(0x202020)});
    mat->name = parts[i].material;
    // a bar across the nose, each a little higher than the last
    auto mesh = make<Mesh>(boxGeometry(1.4, 0.05, 0.08, 8, 1, 1), mat);
    mesh->position.set(0.0, 0.30 + 0.06 * static_cast<double>(i), -HL + 0.10);
    root->add(mesh);
    parts[i].mesh = mesh;
  }
  VehicleHealth h;
  VehicleDamageRig dmg;
  dmg.attachToGroup(root, nullptr, LEN, WID, HGT);
  const LocalImpact imp{.lx = 0, .ly = 0.55, .lz = -HL + 0.05, .nx = 0, .ny = 0, .nz = 1, .speed = 18.0, .impulse = 1520 * 18.0,
                        .geometry = ImpactGeometry::FlatWall};
  h.applyImpact(imp, LEN, WID, HGT);
  dmg.onImpact(imp, h, Vector3(0, 0, 0), Quaternion(), Vector3(0, 0, 0), 0xf4f4f0);
  // (the rig takes its own copy of a mesh's geometry at the first hit: what it has then is the factory shape)
  for (Part& part : parts) {
    const AttrPtr p = part.mesh->geometry->getAttribute("position");
    for (size_t i = 0; i < p->count(); i++) {
      part.rest.push_back(static_cast<float>(p->getX(i)));
      part.rest.push_back(static_cast<float>(p->getY(i)));
      part.rest.push_back(static_cast<float>(p->getZ(i)));
    }
  }
  double now = 0;
  for (int i = 0; i < 300; i++) {
    now += 0.005;
    dmg.step(h, Vector3(0, 0, 0), Quaternion(), 0.005, now, [](double, double) { return 0.0; });
  }
  bool ok = true;
  std::string line;
  for (const Part& part : parts) {
    const double moved = movedMost(*part.mesh, part.rest);
    if (part.wheel ? moved > 1e-6 : moved < 0.15) ok = false;
    char buf[64];
    std::snprintf(buf, sizeof buf, " %s %.2f", part.material, moved);
    line += buf;
  }
  CHECK(ok, "trim, chrome and paint at the nose are crushed with it; rims, tyres and brakes keep their shape (m:%s)", line.c_str());
}

void testTrolleyFromEverySide() {
  std::printf("\n4. The crash test's trolley: from the left, from the right, from behind\n");
  struct Case {
    const char* obstacle;
    ImpactGeometry geometry;
    int side;
  };
  for (const Case& c : {Case{"sideTBone", ImpactGeometry::SideTBone, 1}, Case{"sideTBoneRight", ImpactGeometry::SideTBone, 2},
                        Case{"rearEnd", ImpactGeometry::RearEnd, 3}}) {
    FlatGround flat;
    Vehicle v(COMPACT_CAR_AUTOCLUTCH, flat);
    CrashTestSession ct;
    CrashTestConfig cfg;
    cfg.obstacle = c.obstacle;
    cfg.obstacleSpeedKmh = 60.0;
    ct.setup(0, 0, 0, 0.4, cfg);
    ct.launch(v);
    const double x0 = v.pos[0], z0 = v.pos[2];
    std::vector<LocalImpact> got;
    for (int i = 0; i < 200 && got.empty(); i++) {
      v.step(0.01, {});
      got = ct.step(v, 0.01);
    }
    for (int i = 0; i < 20; i++) v.step(0.01, {});
    bool ok = !got.empty() && got[0].geometry == c.geometry && got[0].speed > 14.0;
    // the vehicle is pushed away from where the trolley came from, and is struck on that face
    const double yaw = 0.4;
    const double fx = -std::sin(yaw), fz = -std::cos(yaw), rx = std::cos(yaw), rz = -std::sin(yaw);
    const double mx = v.pos[0] - x0, mz = v.pos[2] - z0;
    double pushed = 0;
    if (ok) {
      if (c.side == 1) ok = got[0].lx < -0.5 && got[0].nx > 0.9, pushed = mx * rx + mz * rz;
      else if (c.side == 2) ok = got[0].lx > 0.5 && got[0].nx < -0.9, pushed = -(mx * rx + mz * rz);
      else ok = got[0].lz > 1.5 && got[0].nz < -0.9, pushed = mx * fx + mz * fz;
    }
    const CrashTestPlan plan = crashTestPlan(cfg);
    CHECK(ok && pushed > 0.02 && !plan.vehicleMoves && plan.side == c.side && plan.space >= 14.0 && std::abs(plan.speedKmh - 60.0) < 1e-9,
          "'%s': struck on the right face at %.1f m/s, pushed %.2f m away from the trolley; the plan asks for %.0f m on side %d",
          c.obstacle, got.empty() ? 0.0 : got[0].speed, pushed, plan.space, plan.side);
  }

  // the launched tests: the obstacle ahead, further away the faster
  CrashTestConfig wall;
  wall.obstacle = "concreteWall";
  wall.vehicleSpeedKmh = 70;
  CrashTestConfig fast = wall;
  fast.vehicleSpeedKmh = 300;
  CrashTestConfig car = wall;
  car.obstacle = "oncomingCar";
  const CrashTestPlan pw = crashTestPlan(wall), pf = crashTestPlan(fast), pc = crashTestPlan(car);
  CHECK(pw.vehicleMoves && pw.side == 0 && std::abs(pw.obstacleDist - 44.0) < 1e-9 && pw.space > pw.obstacleDist &&
            std::abs(pf.obstacleDist - 90.0) < 1e-9 && std::abs(pc.obstacleDist - 68.0) < 1e-9 && pc.space >= 76.0,
        "the plan of a launched test: wall %.0f m ahead (%.0f m needed), at 300 km/h %.0f m, an oncoming car %.0f m (%.0f m needed)",
        pw.obstacleDist, pw.space, pf.obstacleDist, pc.obstacleDist, pc.space);
  // … and it is where setup() puts it
  {
    FlatGround flat;
    Vehicle v(COMPACT_CAR_AUTOCLUTCH, flat);
    CrashTestSession ct;
    ct.setup(0, 0, 0, 0, wall);
    ct.launch(v);
    std::vector<LocalImpact> got;
    for (int i = 0; i < 600 && got.empty(); i++) {
      v.step(0.005, {});
      got = ct.step(v, 0.005);
    }
    const double travelled = -v.pos[2];
    CHECK(!got.empty() && travelled > pw.obstacleDist - 4.0 && travelled < pw.space,
          "a launched car meets the wall inside the ground the plan asked for (%.1f m of %.0f m)", travelled, pw.space);
  }
  const std::vector<std::string>& all = crashTestObstacles();
  CHECK(std::find(all.begin(), all.end(), "sideTBoneRight") != all.end() && std::find(all.begin(), all.end(), "rearEnd") != all.end() && all.size() == 10,
        "%zu obstacles are offered", all.size());
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

void testAskedBeforeTheStart() {
  std::printf("\n5. Asked before a crash test begins\n");
  plat::native::manualClock(true);
  WorldJson json;
  json.version = 1;
  json.meta.name = "Baunatal";
  json.meta.minX = -500;
  json.meta.minZ = -500;
  json.meta.maxX = 500;
  json.meta.maxZ = 500;
  json.meta.tileSize = 500;
  World world(std::move(json));
  Settings settings;
  settings.lang = "en";
  const dom::El root = dom::el("div");
  dom::body().append(root);
  Hud hud(root, settings, world);
  const auto t = [&settings](const std::string& key, const TrParams& p = {}) { return tr(key, settings.lang, p); };
  const auto button = [&](const std::string& label) {
    for (const dom::El& b : root.querySelectorAll(".overlay button"))
      if (has(dom::native::text(b), label)) return b;
    return dom::El();
  };

  // the dialog offers every obstacle, and its start button asks instead of starting
  std::string askedObstacle;
  int launches = 0;
  hud.showCrashTest("concreteWall", 70, 50, false, [&](std::string o, double, double) { askedObstacle = std::move(o); launches++; }, [] {}, [] {});
  size_t options = 0;
  bool allNamed = true;
  for (const dom::El& op : root.querySelectorAll(".overlay select option")) {
    options++;
    const std::string label = dom::native::text(op);
    if (label.empty() || has(label, "ctObs")) allNamed = false;
  }
  CHECK(options == crashTestObstacles().size() && allNamed, "the dialog offers all %zu obstacles by name", options);
  if (dom::El go = button(t("ctLaunch"))) go.click();
  CHECK(launches == 1 && askedObstacle == "concreteWall", "its start button hands the choice on (%s)", askedObstacle.c_str());

  // the question: what happens, how much room, nothing in the way
  int went = 0, moved = 0, backed = 0;
  Hud::CrashTestBrief brief;
  brief.obstacle = "concreteWall";
  brief.vehicleMoves = true;
  brief.speedKmh = 70;
  brief.obstacleDist = 44;
  brief.space = 48;
  hud.showCrashTestConfirm(brief, [&] { went++; }, [&] { moved++; }, [&] { backed++; });
  std::string all = dom::native::text(root.querySelector(".overlay"));
  CHECK(has(all, t("ctConfirmTitle")) && has(all, t("ctObsWall")) && has(all, t("ctConfirmDrive", {{"speed", 70}, {"dist", 44}})) &&
            has(all, t("ctConfirmSpaceAhead", {{"dist", 48}})) && has(all, t("ctConfirmClear")) && has(all, t("ctConfirmKeys")) &&
            !has(all, "{") && has(all, "70 km/h") && has(all, "48 m"),
        "the question says what will happen: launched at 70 km/h, 48 m of free ground, the way is clear");
  CHECK(static_cast<bool>(button(t("ctConfirmGo"))) && static_cast<bool>(button(t("ctConfirmMove"))) && !root.querySelector(".overlay .warn"),
        "it offers to start or to put the vehicle another way round");
  if (dom::El b = button(t("ctConfirmMove"))) b.click();
  CHECK(moved == 1 && went == 0, "'%s' does not start the test", t("ctConfirmMove").c_str());

  // something in the way: said, with a warning
  brief.blockedAt = 17.4;
  hud.showCrashTestConfirm(brief, [&] { went++; }, [&] { moved++; }, [&] { backed++; });
  all = dom::native::text(root.querySelector(".overlay"));
  const dom::El warn = root.querySelector(".overlay .warn");
  CHECK(warn && has(dom::native::text(warn), t("ctConfirmBlocked", {{"dist", 17}})) && !has(all, t("ctConfirmClear")),
        "an obstacle in the way is warned of, with its distance (17 m)");
  if (dom::El b = button(t("ctConfirmGo"))) b.click();
  CHECK(went == 1, "the player may start all the same");

  // a trolley test: the vehicle stays, the trolley comes
  brief = Hud::CrashTestBrief{};
  brief.obstacle = "rearEnd";
  brief.vehicleMoves = false;
  brief.speedKmh = 50;
  brief.space = 17;
  hud.showCrashTestConfirm(brief, [&] { went++; }, [&] { moved++; }, [&] { backed++; });
  all = dom::native::text(root.querySelector(".overlay"));
  CHECK(has(all, t("ctObsRear")) && has(all, t("ctConfirmStruck", {{"speed", 50}})) && has(all, t("ctConfirmSpaceSide", {{"dist", 17}})) &&
            !has(all, t("ctConfirmSpaceAhead", {{"dist", 17}})),
        "a trolley test says that the vehicle stays where it is and is rammed at 50 km/h");

  // every language has the words
  bool every = true;
  for (const char* lang : {"de", "en"}) {
    for (const char* key : {"ctObsSideL", "ctObsSideR", "ctObsRear", "ctConfirmTitle", "ctConfirmDrive", "ctConfirmStruck", "ctConfirmSpaceAhead",
                            "ctConfirmSpaceSide", "ctConfirmBlocked", "ctConfirmClear", "ctConfirmKeys", "ctConfirmGo", "ctConfirmMove"}) {
      const std::string text = tr(key, lang, {{"speed", 1}, {"dist", 1}});
      if (text.empty() || text == key) every = false;
    }
  }
  CHECK(every, "the built-in languages have every text of the question");
}

}  // namespace

int main() {
  std::printf("=== Damage where the vehicle was hit, a frame that gives, and the question before a crash test ===\n");
  testEveryDirection();
  testRearIsSteady();
  testFrameTakesLoad();
  testBodyFollowsTheCage();
  testTrimIsNotAWheel();
  testTrolleyFromEverySide();
  testAskedBeforeTheStart();
  std::printf("\nSummary: %d passed, %d failed\n", gPass, gFail);
  return gFail == 0 ? 0 : 1;
}
