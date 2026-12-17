// SPDX-License-Identifier: AGPL-3.0-only
// LINK: render engine sim world game core platform geo
/**
 * Traffic collision deformation & knockback, pedestrian sidewalk deadlock breakup,
 * and tram-track corridor lateral-exit enforcement.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "core/geom.h"
#include "render/actors.h"
#include "render/car.h"
#include "sim/pedestrians.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "tests/town.h"

using namespace fs;

namespace {

int failures = 0;
void ok(bool cond, const std::string& what) {
  std::printf("  %s %s\n", cond ? "ok  " : "FAIL", what.c_str());
  if (!cond) failures++;
}

const double DT = 1.0 / 30.0;

PlayerState offPlayer() {
  PlayerState p;
  p.x = 5000;
  p.y = 100;
  p.z = 5000;
  p.length = 0.6;
  p.width = 0.6;
  p.onFoot = true;
  return p;
}

WalkerOptions pedestrianOpts(double pace, Edge* goalEdge, int goalSide, double goalS) {
  WalkerOptions o;
  o.look = 7;
  o.age = AGE::ADULT;
  o.bold = false;
  o.pace = pace;
  o.idle = 0;
  if (goalEdge) o.goal = WalkerOptions::Goal{goalEdge, goalSide, goalS, ""};
  return o;
}

void testTrafficDamageAndRender() {
  std::printf("traffic impact deformation, knockback and localized rendering\n");
  TownOptions o;
  o.cols = 2;
  o.rows = 1;
  o.block = 300;
  o.pavement = 2;
  Town town = makeTown(o);
  SignalSystem signals(town.world->signals);
  Traffic traffic(*town.world, *town.lanes, signals);
  traffic.targetCount = 0;
  const Edge* edge = town.world->edges[town.street(0, 0, 1, 0)];
  const LaneGraph::EdgeLanes* el = town.lanes->edgeLanes[edge->id];
  ok(el != nullptr && !el->fwd.empty(), "test street has a forward lane");
  if (!el || el->fwd.empty()) return;
  TrafficCar* car = traffic.addCar(*el->fwd[0], 120.0, false);
  ok(car != nullptr, "traffic car spawned");
  if (!car) return;
  ok(car->damage.isIntact(), "new traffic car starts intact");
  ok(trafficCarMass(*car) > 800.0 && trafficCarMass(*car) < 4000.0, "car mass is plausible");

  // Direct localized front-right impact
  const uint32_t v0 = car->damage.impactVersion;
  traffic.applyVehicleImpact(*car, 0.0, 1.0, 9.5, 1500.0, car->width * 0.35, -car->length * 0.5);
  ok(car->damage.front > 0.05 && car->damage.hood > 0.02, "front/hood localized crush recorded");
  ok((car->damage.damagedPanels & TrafficCar::TDP_FRONT_BUMPER) != 0, "front bumper panel marked damaged");
  ok((car->damage.damagedPanels & TrafficCar::TDP_HOOD) != 0, "hood panel marked damaged");
  ok((car->damage.damagedPanels & TrafficCar::TDP_FRONT_LAMP_R) != 0, "right front lamp marked damaged");
  ok(car->damage.damagedPanels != 0 && car->damage.intensity > 0.05, "overall damage intensity and panels set");
  ok(car->damage.impactVersion == v0 + 1, "impact version increments");
  ok(std::abs(car->damage.impactLocalX - car->width * 0.35) < 1e-4 && std::abs(car->damage.impactLocalZ + car->length * 0.5) < 1e-4,
     "localized contact coordinates stored");
  ok(car->damage.hazardOn, "hazard lights activated after impact");
  ok(car->damage.intensity > 0.55, "severe crush reaches smoke threshold");
  // Second harder frontal impact triggers smoke & disable flags
  car->damage.hitCooldown = 0;
  traffic.applyVehicleImpact(*car, 0.0, 1.0, 14.0, 1600.0, 0.25, -car->length * 0.5);
  ok(car->damage.smoking, "smoke flag activated for severe front crush");
  ok(car->damage.disabled, "severe crush disables vehicle");
  ok(std::hypot(car->vx, car->vz) > 0.5, "world-space knockback velocity injected");
  ok(std::abs(car->knockZ) > 1e-3 || std::abs(car->knockX) > 1e-3 || std::hypot(car->vx, car->vz) > 0.5, "knockback applied");

  // Render localized damaged car
  TrafficRenderer renderer;
  renderer.update({car}, {}, 0.0);
  ok(renderer.group->children.size() >= 3, "traffic renderer created car group");
  Object3D* damageRig = renderer.group->getObjectByName("trafficDamage");
  ok(damageRig != nullptr, "damaged traffic car gets localized trafficDamage rig");
  if (damageRig) {
    Object3D* fb = damageRig->getObjectByName("dmgFrontBumper");
    Object3D* hood = damageRig->getObjectByName("dmgHood");
    ok(fb && fb->visible && fb->position.z < 0.0, "front bumper crush mesh visible and dented rearward (+Z)");
    ok(hood && hood->visible && hood->rotation.x < -0.01, "hood crush mesh visible and buckled");
    ok(renderer.group->getObjectByName("dmgSideL") && !renderer.group->getObjectByName("dmgSideL")->visible,
       "untouched left side remains clean");
    Object3D* smoke = damageRig->getObjectByName("dmgSmoke0");
    ok(smoke && smoke->visible, "engine smoke particle overlay visible");
  }

  // Hazard lights blink both indicators synchronously
  Object3D* modelGroup = nullptr;
  for (const ObjectPtr& ch : renderer.group->children) {
    if (ch && ch->getObjectByName("trafficDamage")) {
      modelGroup = ch.get();
      break;
    }
  }
  ok(modelGroup != nullptr, "located rendered damaged car model");
  if (modelGroup) {
    // ensure at time with blink on
    renderer.update({car}, {}, 0.0);
    bool foundOn = false;
    modelGroup->traverse([&](Object3D& ob) {
      if (ob.type == ObjectType::Mesh) {
        Mesh& m = static_cast<Mesh&>(ob);
        if (m.material && (m.material->color.getHex() == 0xffa010)) foundOn = true;
      }
    });
    ok(foundOn, "hazard lamps illuminate amber on blink-on frame");
  }

  // Rear-left impact stays localized to rear-left, not front
  TrafficCar rearCar;
  rearCar.length = 4.3;
  rearCar.width = 1.8;
  rearCar.damage.reset();
  traffic.applyVehicleImpact(rearCar, 0.0, -1.0, 6.0, 1400.0, -rearCar.width * 0.4, rearCar.length * 0.5);
  ok(rearCar.damage.rear > 0.05 && rearCar.damage.front < 0.01, "rear impact localized to rear only");
  ok((rearCar.damage.damagedPanels & TrafficCar::TDP_REAR_BUMPER) != 0 && (rearCar.damage.damagedPanels & TrafficCar::TDP_FRONT_BUMPER) == 0,
     "rear bumper panel bit set without front bumper");
  ok(std::abs(rearCar.yawRate) > 0.01, "off-center impact yields yaw impulse");
}

void testCrowdDeadlockBreakup() {
  std::printf("pedestrian sidewalk deadlock breakup and stationary-car passing\n");
  TownOptions o;
  o.cols = 2;
  o.rows = 1;
  o.block = 400;
  o.pavement = 1.6;  // narrow sidewalk
  Town town = makeTown(o);
  SignalSystem signals(town.world->signals);
  Traffic traffic(*town.world, *town.lanes, signals);
  traffic.targetCount = 0;
  traffic.crowd->clock = [] { return 12.0; };
  Edge* edge = town.world->edges[town.street(0, 0, 1, 0)];
  const PlayerState player = offPlayer();

  // Two pedestrians walking head-on in a narrow corridor with an obstacle forcing overlap; verify they do not freeze.
  Walker* a = traffic.crowd->add(*edge, 1, 100.0, 1, pedestrianOpts(1.35, edge, 1, 150.0));
  Walker* b = traffic.crowd->add(*edge, 1, 112.0, -1, pedestrianOpts(1.35, edge, 1, 60.0));
  double maxAx = a->x, maxBx = b->x;
  double minAx = a->x, minBx = b->x;
  for (double t = 0; t < 16.0; t += DT) {
    signals.update(DT);
    traffic.update(DT, player);
    maxAx = std::max(maxAx, a->x);
    minAx = std::min(minAx, a->x);
    maxBx = std::max(maxBx, b->x);
    minBx = std::min(minBx, b->x);
  }
  ok(maxAx - minAx > 6.0, "eastbound pedestrian broke through mutual sidewalk deadlock (moved " + std::to_string(maxAx - minAx) + " m)");
  ok(maxBx - minBx > 6.0, "westbound pedestrian broke through mutual sidewalk deadlock (moved " + std::to_string(maxBx - minBx) + " m)");

  // A parked truck/box vehicle completely blocking the narrow sidewalk: pedestrians must not freeze forever.
  traffic.clear();
  PlayerState parked;
  parked.x = 140.0;
  parked.y = 100.0;
  parked.z = -4.0;
  parked.yaw = 0.0;
  parked.speed = 0.0;
  parked.length = 5.0;
  parked.width = 2.4;
  parked.parked = true;
  traffic.obstacles = {&parked};
  Walker* c = traffic.crowd->add(*edge, 1, 125.0, 1, pedestrianOpts(1.35, edge, 1, 165.0));
  double minCx = c->x, maxCx = c->x;
  double maxLateral = 0.0;
  const double z0 = c->z;
  for (double t = 0; t < 18.0; t += DT) {
    signals.update(DT);
    traffic.update(DT, player);
    minCx = std::min(minCx, c->x);
    maxCx = std::max(maxCx, c->x);
    maxLateral = std::max(maxLateral, std::abs(c->z - z0));
  }
  ok(maxCx - minCx > 8.0, "pedestrian passed/inched past parked vehicle on narrow sidewalk (moved " + std::to_string(maxCx - minCx) + " m)");
  ok(maxLateral > 0.15 || maxCx > 148.0, "pedestrian stepped laterally aside or cleared around parked vehicle");
}

void testTramRailLateralExit() {
  std::printf("tram rail corridor lateral exit and no longitudinal walking invariant\n");
  TownOptions o;
  o.cols = 2;
  o.rows = 1;
  o.block = 400;
  o.pavement = 2.2;
  Town town = makeTown(o);
  SignalSystem signals(town.world->signals);
  Traffic traffic(*town.world, *town.lanes, signals);
  traffic.targetCount = 0;
  traffic.crowd->clock = [] { return 12.0; };
  Edge* edge = town.world->edges[town.street(0, 0, 1, 0)];
  // Put a tram track running longitudinally along the north pavement (z ≈ -4.35) like embedded Kassel streets.
  RailJson track;
  track.k = RAIL_TRAM;
  for (int i = 0; i <= 80; i++) {
    track.p.push_back(i * 5.0);
    track.p.push_back(100.0);
    track.p.push_back(-4.35);
  }
  traffic.crowd->setRailSegments({track});
  const PlayerState player = offPlayer();
  Walker* w = traffic.crowd->add(*edge, 1, 100.0, 1, pedestrianOpts(1.35, edge, 1, 250.0));
  const double startX = w->x;
  const double startZ = w->z;
  double lateralAt = 0.0;
  double longitudinalBeforeClear = 0.0;
  double exitTime = -1.0;
  double maxLongAt = startX;
  double zAfterExit = startZ;
  for (double t = 0; t < 5.0; t += DT) {
    signals.update(DT);
    traffic.update(DT, player);
    const double perp = std::abs(w->z - (-4.35));
    if (exitTime < 0.0) {
      maxLongAt = std::max(maxLongAt, w->x);
      longitudinalBeforeClear = std::max(longitudinalBeforeClear, std::abs(w->x - startX));
      lateralAt = std::max(lateralAt, perp);
      if (perp > 2.35 + 0.19) {
        exitTime = t;
        zAfterExit = w->z;
      }
    }
  }
  ok(exitTime >= 0.0 && exitTime < 2.6, "pedestrian exited tram corridor laterally promptly (t = " + std::to_string(exitTime) + " s)");
  ok(std::abs(zAfterExit - startZ) > 2.4, "lateral exit displacement clears full tram gauge + safety margin (" + std::to_string(std::abs(zAfterExit - startZ)) + " m)");
  ok(longitudinalBeforeClear < 0.65, "no longitudinal walking along rails before clear (" + std::to_string(longitudinalBeforeClear) + " m)");
  ok(std::abs(zAfterExit - (-4.35)) > 2.35, "after exit pedestrian is outside corridor half-width");

  // After clearing, pedestrian resumes longitudinal progress along pavement (outside track near x progress)
  const double xAtClear = w->x;
  for (double t = 0; t < 6.0; t += DT) {
    signals.update(DT);
    traffic.update(DT, player);
  }
  ok(w->x > xAtClear + 2.0, "pedestrian resumes longitudinal progress after lateral exit (" + std::to_string(w->x - xAtClear) + " m)");

  // Brief perpendicular crossing must remain allowed (no forced detour when walking perpendicularly across the track).
  traffic.clear();
  const double track2X = 150.0;
  RailJson crossTrack;
  crossTrack.k = RAIL_TRAM;
  for (int i = 0; i <= 80; i++) {
    crossTrack.p.push_back(track2X);
    crossTrack.p.push_back(100.0);
    crossTrack.p.push_back(-90.0 + i * 5.0);
  }
  traffic.crowd->setRailSegments({crossTrack});
  Walker* crosser = traffic.crowd->add(*edge, 1, 140.0, 1, pedestrianOpts(1.35, edge, -1, 150.0));
  int crossedTrack = 0;
  bool enteredCrossing = false;
  for (double t = 0; t < 12.0; t += DT) {
    signals.update(DT);
    traffic.update(DT, player);
    if (crosser->state == "cross") enteredCrossing = true;
    if (enteredCrossing && std::abs(crosser->x - track2X) < 0.5 && crosser->state == "cross") crossedTrack++;
  }
  ok(crossedTrack > 0, "perpendicular crossing over tram track proceeds normally");
}

}  // namespace

int main() {
  std::printf("traffic_damage_crowd_test\n");
  testTrafficDamageAndRender();
  testCrowdDeadlockBreakup();
  testTramRailLateralExit();
  if (failures) {
    std::printf("FAILED: %d\n", failures);
    return 1;
  }
  std::printf("ok\n");
  return 0;
}
