// SPDX-License-Identifier: AGPL-3.0-only
// LINK: sim world core platform geo i18n game
/**
 * Autopilot safety, StVO emergency yielding, low-grip weather adaptation,
 * and step-by-step multi-lane change verification with the real Vehicle model.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/geom.h"
#include "core/js.h"
#include "i18n/index.h"
#include "sim/autodriver.h"
#include "sim/emergency.h"
#include "sim/ground.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "tests/sim_roads.h"
#include "tests/town.h"
#include "tests/vehicle_harness.h"
#include "world/lanes.h"
#include "world/types.h"
#include "world/world.h"

using namespace fs;
using fs::harness::ok;
using fs::harness::test;

namespace {

constexpr double H = 1.0 / 60.0;
constexpr double FRONT = 2.2;
constexpr double CAR_LEN = 4.28;
constexpr double CAR_WID = 1.79;

class FlatTerrain : public TerrainSource {
 public:
  double y = 100.0;
  explicit FlatTerrain(double y_ = 100.0) : y(y_) {}
  double heightAt(double, double) override { return y; }
  int coverAt(double, double) override { return 0; }
};

Lane* laneBetween(Town& town, int i0, int j0, int i1, int j1, int idx = 0) {
  const LaneGraph::EdgeLanes& el = *town.lanes->edgeLanes[town.street(i0, j0, i1, j1)];
  const Node* to = town.world->nodes[town.node(i1, j1)];
  for (const std::vector<Lane*>* side : {&el.fwd, &el.back})
    for (Lane* l : *side)
      if (l->to == to && l->idx == idx) return l;
  return nullptr;
}

struct Way {
  Lane* start = nullptr;
  std::vector<Connector*> route;
};

Way wayAlong(Town& town, const std::vector<std::array<int, 2>>& pts, int idx = 0) {
  std::vector<Lane*> lanes;
  for (size_t k = 0; k + 1 < pts.size(); k++) lanes.push_back(laneBetween(town, pts[k][0], pts[k][1], pts[k + 1][0], pts[k + 1][1], idx));
  Way w;
  for (size_t k = 0; k + 1 < lanes.size(); k++) {
    Connector* c = nullptr;
    for (Connector* q : lanes[k]->out) {
      if (q->to->edge == lanes[k + 1]->edge && q->to->idx == idx) {
        c = q;
        break;
      }
    }
    if (!c) {
      for (Connector* q : lanes[k]->out) {
        if (q->to->edge == lanes[k + 1]->edge) {
          c = q;
          break;
        }
      }
    }
    ok(c != nullptr, "connector from segment " + std::to_string(k));
    w.route.push_back(c);
  }
  w.start = lanes[0];
  return w;
}

bool carOverlapsVehicle(const TrafficCar& c, const double* mpos, double yaw) {
  return std::abs(c.y - mpos[1]) < 2.5 &&
         boxesOverlap(c.x, c.z, c.yaw, c.length / 2 - 0.15, c.width / 2 - 0.1, mpos[0], mpos[2], yaw, CAR_LEN / 2 - 0.15, CAR_WID / 2 - 0.1);
}

double lateralOnLane(const Lane& lane, double s, double x, double z) {
  PolySample smp = newPolySample();
  smp = lanePoint(lane, clamp(s, 0.0, lane.len), smp);
  return (x - smp.x) * smp.tz - (z - smp.z) * smp.tx;
}

std::string formatFaults(const RuleMonitor& rules) {
  std::string out;
  for (const Violation& v : rules.log) out += v.id + "(" + v.severity + ") ";
  return out;
}

bool hasFault(const RuleMonitor& rules, const std::string& id) {
  for (const Violation& v : rules.log)
    if (v.id == id) return true;
  return false;
}

struct AutoEnv {
  World& world;
  LaneGraph& lanes;
  SignalSystem signals;
  Traffic traffic;
  Emergencies em;
  RuleMonitor rules;
  FlatTerrain terrain;
  WorldGround ground;
  Vehicle v;
  AutoDriver driver;

  AutoEnv(World& w, LaneGraph& g, double terrainY)
      : world(w),
        lanes(g),
        signals(w.signals, w.lightsOut),
        traffic(w, g, signals),
        em(traffic),
        rules(w, g, signals, traffic),
        terrain(terrainY),
        ground(w, terrain),
        v(COMPACT_CAR_AUTOMATIC, ground),
        driver(w, signals, rules, &traffic, AutoDriverOptions{.spec = COMPACT_CAR_AUTOMATIC, .front = FRONT}) {
    traffic.targetCount = 0;
    em.autoCalls = false;
    em.patrolShare = 0;
    em.judging = true;
    traffic.emergency = &em;
  }

  void placeOn(const Lane& lane, double s) {
    PolySample smp = newPolySample();
    smp = lanePoint(lane, s, smp);
    const double yaw = std::atan2(-smp.tx, -smp.tz);
    v.teleport(smp.x, smp.y + 0.02, smp.z, yaw);
    v.resetDrivetrain(true);
    driver.reset();
    rules.placed();
    // Prime rules with current position so laneNow() is immediately valid.
    double mpos[3] = {0, 0, 0};
    v.getModelPosition(mpos);
    PlayerSnapshot snap;
    snap.x = mpos[0];
    snap.y = mpos[1];
    snap.z = mpos[2];
    snap.yaw = v.yaw;
    snap.speed = 0;
    snap.seatbelt = true;
    snap.length = CAR_LEN;
    snap.front = FRONT;
    rules.update(H, snap, {});
  }

  AutoCommand stepOne(const std::vector<Connector*>& route, double* outMpos) {
    v.getModelPosition(outMpos);
    const AutoCommand cmd = driver.step(H, v, outMpos, route);
    v.step(H, DriverInput{.steer = cmd.steer, .throttle = cmd.throttle, .brake = cmd.brake, .clutch = 0, .handbrake = 0, .gear = 1, .ignition = true, .starter = false});
    signals.update(H);
    v.getModelPosition(outMpos);
    Lane* lane = rules.laneNow();
    PlayerState me{.x = outMpos[0], .y = outMpos[1], .z = outMpos[2], .yaw = v.yaw, .speed = v.speed, .length = CAR_LEN, .width = CAR_WID};
    me.lane = lane;
    me.s = lane ? rules.laneFront() - CAR_LEN / 2 : 0;
    traffic.update(H, me);
    PlayerSnapshot snap;
    snap.x = outMpos[0];
    snap.y = outMpos[1];
    snap.z = outMpos[2];
    snap.yaw = v.yaw;
    snap.speed = v.speed;
    snap.indicator = cmd.indicator;
    snap.lookYaw = cmd.look;
    snap.seatbelt = true;
    snap.length = CAR_LEN;
    snap.front = FRONT;
    rules.update(H, snap, traffic.events);
    return cmd;
  }
};

TownOptions rowTown(int cols, double block) {
  TownOptions o;
  o.cols = cols;
  o.rows = 1;
  o.block = block;
  return o;
}

std::vector<std::array<int, 4>> rowStreets(int n) {
  std::vector<std::array<int, 4>> s;
  for (int i = 0; i < n; i++) s.push_back({i, 0, i + 1, 0});
  return s;
}

void emergencyPullOverAndPass() {
  test("autopilot yields to an ambulance from behind: pulls right, stops safely, lets it pass with zero faults, then resumes");
  Town town = makeTown(rowTown(6, 150));
  const Way w = wayAlong(town, {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}});
  AutoEnv env(*town.world, *town.lanes, town.world->nodes[0]->y);
  // Start autopilot on segment 1 so ambulance can approach cleanly from segment 0.
  env.placeOn(*w.route[0]->to, 50);

  // Let autopilot accelerate to normal cruising speed first.
  double mpos[3] = {0, 0, 0};
  for (double t = 0; t < 4.0; t += H) env.stepOne(w.route, mpos);
  ok(env.v.speed > 6.0, "autopilot cruising before siren (" + toFixed(env.v.speed * 3.6, 1) + " km/h)");

  TrafficCar* amb = env.em.dispatch(EM_AMBULANCE, *w.start, 60, w.route);
  ok(amb != nullptr, "ambulance dispatched");

  double minRight = 0;
  double minSpeedDuring = 100;
  bool sawRemark = false;
  bool passed = false;
  double passedAt = -1;
  double resumedSpeed = 0;
  bool overlapped = false;

  for (double t = 0; t < 45.0; t += H) {
    const AutoCommand cmd = env.stepOne(w.route, mpos);
    if (carOverlapsVehicle(*amb, mpos, env.v.yaw)) overlapped = true;
    if (cmd.remark == "emergency") sawRemark = true;
    if (Lane* l = env.rules.laneNow()) {
      const double lat = lateralOnLane(*l, env.rules.laneFront() - FRONT, mpos[0], mpos[2]);
      if (!passed) minRight = std::min(minRight, lat);
    }
    if (!passed && amb->x > mpos[0] - 80) minSpeedDuring = std::min(minSpeedDuring, env.v.speed);
    if (!passed && amb->x - mpos[0] > 18.0) {
      passed = true;
      passedAt = t;
    }
    if (passed && t - passedAt > 3.5) {
      resumedSpeed = std::max(resumedSpeed, env.v.speed);
      if (t - passedAt > 8.0) break;
    }
  }

  ok(!overlapped, "zero collision/overlap with ambulance");
  ok(sawRemark, "autopilot emitted 'emergency' remark");
  ok(minRight < -0.5, "autopilot pulled right (" + toFixed(minRight, 2) + " m)");
  ok(minSpeedDuring < 2.0, "autopilot slowed/stopped for ambulance (" + toFixed(minSpeedDuring * 3.6, 1) + " km/h)");
  ok(passed, "ambulance cleanly overtook autopilot (ambX=" + toFixed(amb->x, 1) + " carX=" + toFixed(mpos[0], 1) +
                 " ambV=" + toFixed(amb->v, 2) + " ambSide=" + toFixed(amb->side, 2) + " ambTgt=" +
                 toFixed(amb->em ? amb->em->target : 0.0, 2) + " held=" + amb->held + " carLat=" + toFixed(minRight, 2) + ")");
  ok(resumedSpeed > 6.0, "autopilot resumed cruising after ambulance passed (" + toFixed(resumedSpeed * 3.6, 1) + " km/h)");
  ok(!hasFault(env.rules, "emergencyBlock"), "no emergencyBlock fault (" + formatFaults(env.rules) + ")");
  ok(!hasFault(env.rules, "sidewalk"), "no sidewalk fault while pulling over (" + formatFaults(env.rules) + ")");
  ok(!hasFault(env.rules, "keepRight"), "no keepRight fault (" + formatFaults(env.rules) + ")");
}

void emergencyCorridorRettungsgasse() {
  test("autopilot forms Rettungsgasse on a 2-lane road: left lane moves left, right lane moves right, fire engine passes cleanly");
  TownOptions o = rowTown(6, 150);
  o.wide = rowStreets(5);

  for (const int laneIdx : {1, 0}) {
    Town town = makeTown(o);
    const Way w = wayAlong(town, {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}}, laneIdx);
    const Way wFire = wayAlong(town, {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}}, 0);
    AutoEnv env(*town.world, *town.lanes, town.world->nodes[0]->y);
    env.placeOn(*w.route[0]->to, 55);

    double mpos[3] = {0, 0, 0};
    for (double t = 0; t < 3.0; t += H) env.stepOne(w.route, mpos);

    TrafficCar* fire = env.em.dispatch(EM_FIRE, *wFire.start, 60, wFire.route);
    ok(fire != nullptr, "fire engine dispatched (lane " + std::to_string(laneIdx) + ")");

    double extremeLat = 0;
    bool sawCorridor = false;
    bool passed = false;
    bool overlapped = false;

    for (double t = 0; t < 40.0 && !passed; t += H) {
      const AutoCommand cmd = env.stepOne(w.route, mpos);
      if (carOverlapsVehicle(*fire, mpos, env.v.yaw)) overlapped = true;
      if (cmd.remark == "corridor") sawCorridor = true;
      if (Lane* l = env.rules.laneNow()) {
        const double lat = lateralOnLane(*l, env.rules.laneFront() - FRONT, mpos[0], mpos[2]);
        extremeLat = laneIdx == 1 ? std::max(extremeLat, lat) : std::min(extremeLat, lat);
      }
      if (fire->x - mpos[0] > 18.0) passed = true;
    }

    ok(!overlapped, "zero overlap in Rettungsgasse (lane " + std::to_string(laneIdx) + ")");
    ok(sawCorridor, "autopilot emitted 'corridor' remark (lane " + std::to_string(laneIdx) + ")");
    if (laneIdx == 1) ok(extremeLat > 0.45, "left lane shifted LEFT (" + toFixed(extremeLat, 2) + " m)");
    else ok(extremeLat < -0.45, "right lane shifted RIGHT (" + toFixed(extremeLat, 2) + " m)");
    ok(passed, "fire engine passed through corridor (lane " + std::to_string(laneIdx) + ")");
    ok(!hasFault(env.rules, "emergencyCorridor"), "no emergencyCorridor fault (" + formatFaults(env.rules) + ")");
    ok(!hasFault(env.rules, "emergencyBlock"), "no emergencyBlock fault (" + formatFaults(env.rules) + ")");
    ok(!hasFault(env.rules, "sidewalk"), "no sidewalk fault (" + formatFaults(env.rules) + ")");
    ok(!hasFault(env.rules, "keepRight"), "no keepRight fault (" + formatFaults(env.rules) + ")");
  }
}

void emergencyJunctionHoldOnGreen() {
  test("autopilot stops before a junction on green when a police car crosses on red with siren, then drives through after it clears");
  TownOptions o;
  o.cols = 3;
  o.rows = 3;
  o.block = 160;
  o.lights = {{1, 1}};
  Town town = makeTown(o);
  const Node* junc = town.world->nodes[town.node(1, 1)];

  // Police approaches from north (1,0)->(1,1)->(1,2) on RED; autopilot approaches from west (0,1)->(1,1)->(2,1) on GREEN.
  const Way wPolice = wayAlong(town, {{1, 0}, {1, 1}, {1, 2}});
  const Way wAuto = wayAlong(town, {{0, 1}, {1, 1}, {2, 1}});
  AutoEnv env(*town.world, *town.lanes, town.world->nodes[0]->y);
  env.placeOn(*wAuto.start, wAuto.start->len - 75);

  // Confirm autopilot's light is GREEN and police's light is RED.
  ok(env.signals.get(junc->sc, wAuto.start->armTo->sg) == SIG_GREEN, "autopilot has green");
  ok(env.signals.get(junc->sc, wPolice.start->armTo->sg) == SIG_RED, "police has red");

  TrafficCar* police = env.em.dispatch(EM_POLICE, *wPolice.start, 45, wPolice.route);
  ok(police != nullptr, "police dispatched");

  double mpos[3] = {0, 0, 0};
  bool policeCrossed = false;
  bool autoOverEarly = false;
  bool autoCrossedAfter = false;
  bool sawEmergency = false;
  bool overlapped = false;

  for (double t = 0; t < 35.0; t += H) {
    const AutoCommand cmd = env.stepOne(wAuto.route, mpos);
    if (carOverlapsVehicle(*police, mpos, env.v.yaw)) overlapped = true;
    if (cmd.remark == "emergency") sawEmergency = true;
    if (!policeCrossed) {
      if (env.rules.laneNow() == wAuto.start && env.rules.laneFront() > wAuto.start->stopAt + 0.6) autoOverEarly = true;
      if (police->lane == wPolice.route[0]->to) policeCrossed = true;
    } else if (env.rules.laneNow() == wAuto.route[0]->to) {
      autoCrossedAfter = true;
      break;
    }
  }

  ok(!overlapped, "zero overlap at junction");
  ok(sawEmergency, "autopilot emitted 'emergency' remark at junction");
  ok(policeCrossed, "police car crossed junction safely on red");
  ok(!autoOverEarly, "autopilot held before stop line while police crossed");
  ok(autoCrossedAfter, "autopilot drove through junction once police cleared");
  ok(!hasFault(env.rules, "emergencyJunction"), "no emergencyJunction fault (" + formatFaults(env.rules) + ")");
}

void emergencyNarrowOneWayNoDeadlock() {
  test("narrow one-way street: autopilot clears the way smoothly when a fire engine behind cannot squeeze past");
  TownOptions o = rowTown(6, 150);
  o.oneWay = rowStreets(5);
  Town town = makeTown(o);
  const Way w = wayAlong(town, {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {5, 0}});
  ok(w.start->edge->width < 4.0, "narrow one-way street (< 4 m)");

  AutoEnv env(*town.world, *town.lanes, town.world->nodes[0]->y);
  env.placeOn(*w.route[0]->to, 45);
  const std::vector<Connector*> three(w.route.begin(), w.route.begin() + 3);
  TrafficCar* fire = env.em.dispatch(EM_FIRE, *w.start, 60, three);

  double mpos[3] = {0, 0, 0};
  const double x0 = fire->x;
  double fireStopped = 0;
  bool overlapped = false;
  for (double t = 0; t < 40.0; t += H) {
    env.stepOne(w.route, mpos);
    if (carOverlapsVehicle(*fire, mpos, env.v.yaw)) overlapped = true;
    if (fire->v < 0.3) fireStopped += H;
  }

  ok(!overlapped, "zero overlap in narrow one-way street");
  ok(fire->x - x0 > 200.0, "fire engine progressed down narrow street (" + toFixed(fire->x - x0, 0) + " m)");
  ok(fireStopped < 12.0, "no deadlock (" + toFixed(fireStopped, 1) + " s standing)");
}

void lowGripIceAndSnowSafety() {
  test("low-grip adaptation: autopilot stops before red light on glaze ice, slows safely in snow bend, and stays unchanged on dry asphalt");

  // 1) Red light braking on glaze ice (weatherGrip = 0.30) from 50 km/h
  {
    TownOptions o;
    o.cols = 3;
    o.rows = 3;
    o.block = 200;
    o.lights = {{1, 1}};
    Town town = makeTown(o);
    const Way w = wayAlong(town, {{1, 0}, {1, 1}, {1, 2}});
    AutoEnv env(*town.world, *town.lanes, town.world->nodes[0]->y);
    env.ground.weatherGrip = 0.30;
    env.placeOn(*w.start, 20);
    // Start rolling near 45 km/h on ice well before the red light at ~185 m.
    env.v.vel = {0, 0, 12.0};  // facing south (+Z)

    const Node* junc = town.world->nodes[town.node(1, 1)];
    ok(env.signals.get(junc->sc, w.start->armTo->sg) == SIG_RED, "approaching red light on ice");

    double mpos[3] = {0, 0, 0};
    bool sawSlippery = false;
    bool stoppedBeforeLine = false;
    bool crossedOnRed = false;
    for (double t = 0; t < 45.0; t += H) {
      const AutoCommand cmd = env.stepOne(w.route, mpos);
      if (cmd.remark == "slippery") sawSlippery = true;
      const int sig = env.signals.get(junc->sc, w.start->armTo->sg);
      if (sig != SIG_RED && sig != SIG_RED_AMBER) break;
      if (env.rules.laneNow() == w.start) {
        const double front = env.rules.laneFront();
        if (front > w.start->stopAt + 0.6) crossedOnRed = true;
        if (env.v.speed < 0.25 && front > w.start->stopAt - 12.0 && front <= w.start->stopAt + 0.5) {
          stoppedBeforeLine = true;
          break;
        }
      }
    }

    ok(sawSlippery, "autopilot emitted 'slippery' remark on ice");
    ok(!crossedOnRed, "did not slide past stop line on glaze ice");
    ok(stoppedBeforeLine, "came to a clean stop before red light on glaze ice");
    ok(!hasFault(env.rules, "redLight") && !hasFault(env.rules, "stopLine"), "zero red-light/stop-line faults on ice (" + formatFaults(env.rules) + ")");
  }

  // 2) Sharp 90-degree bend comparison: dry asphalt (1.0) vs snow (0.45)
  auto runBend = [](double grip) {
    TownOptions o;
    o.cols = 2;
    o.rows = 2;
    o.block = 150;
    Town town = makeTown(o);
    // (0,0) -> (1,0) -> (1,1): straight east then 90-degree right turn south
    const Way w = wayAlong(town, {{0, 0}, {1, 0}, {1, 1}});
    AutoEnv env(*town.world, *town.lanes, town.world->nodes[0]->y);
    env.ground.weatherGrip = grip;
    env.placeOn(*w.start, 20);

    double mpos[3] = {0, 0, 0};
    double maxSpeed = 0;
    double turnEntryV = 100;
    bool sawSlippery = false;
    bool reachedNext = false;
    for (double t = 0; t < 45.0; t += H) {
      const AutoCommand cmd = env.stepOne(w.route, mpos);
      if (cmd.remark == "slippery") sawSlippery = true;
      maxSpeed = std::max(maxSpeed, env.v.speed);
      if (env.rules.laneNow() == w.start && w.start->len - env.rules.laneFront() < 8.0) {
        turnEntryV = std::min(turnEntryV, env.v.speed);
      }
      if (env.rules.laneNow() == w.route[0]->to && env.rules.laneFront() > 40.0) {
        reachedNext = true;
        break;
      }
    }
    struct Result {
      bool reached = false;
      bool sawSlippery = false;
      double maxSpeed = 0;
      double turnEntryV = 0;
      bool laneFault = false;
      std::string faults;
    };
    return Result{
        .reached = reachedNext,
        .sawSlippery = sawSlippery,
        .maxSpeed = maxSpeed,
        .turnEntryV = turnEntryV,
        .laneFault = hasFault(env.rules, "sidewalk") || hasFault(env.rules, "keepRight") || hasFault(env.rules, "offRoad"),
        .faults = formatFaults(env.rules),
    };
  };

  const auto dry = runBend(1.0);
  const auto snow = runBend(0.45);
  ok(dry.reached, "completed 90-degree turn on dry asphalt");
  ok(!dry.sawSlippery, "no spurious 'slippery' remark on dry asphalt");
  ok(snow.reached, "completed 90-degree turn on snow");
  ok(snow.sawSlippery, "emitted 'slippery' remark on snow");
  ok(!snow.laneFault, "stayed in lane on snow (" + snow.faults + ")");
  ok(snow.turnEntryV < dry.turnEntryV, "snow turn entry (" + toFixed(snow.turnEntryV * 3.6, 1) + " km/h) slower than dry (" + toFixed(dry.turnEntryV * 3.6, 1) + " km/h)");
}

void multiLaneStepByStepChange() {
  test("3-lane road: autopilot steps one lane at a time and yields to a car in the middle lane instead of cutting across it");
  // Build a custom 3-lane eastbound road (0 -> 1) turning left north (1 -> 2), plus straight continuation (1 -> 3).
  std::vector<NodeJson> nodes(4);
  nodes[0].x = 0;
  nodes[0].y = 100;
  nodes[0].z = 0;
  nodes[1].x = 220;
  nodes[1].y = 100;
  nodes[1].z = 0;
  nodes[2].x = 220;
  nodes[2].y = 100;
  nodes[2].z = -140;
  nodes[3].x = 360;
  nodes[3].y = 100;
  nodes[3].z = 0;

  std::vector<EdgeJson> edges(3);
  auto setupEdge = [&](size_t idx, int a, int b, int lf, int lb) {
    EdgeJson& e = edges[idx];
    e.a = a;
    e.b = b;
    e.c = PRIMARY;
    e.n = "Arterial " + std::to_string(idx);
    e.p = roads::straightPoints(nodes[a], nodes[b]);
    e.lf = lf;
    e.lb = lb;
    e.lw = 3.25;
    e.w = (lf + lb) * 3.25;
    e.mf = 50;
    e.mb = 50;
    e.f = EF_URBAN;
    e.ca = 0;
    e.cb = 0;
  };
  setupEdge(0, 0, 1, 3, 0);  // 3 lanes eastbound: idx 0 (right), 1 (middle), 2 (left)
  setupEdge(1, 1, 2, 1, 1);  // north exit (left turn from lane 2)
  setupEdge(2, 1, 3, 3, 0);  // straight continuation
  roads::linkArms(nodes, edges, [](size_t arms) { return arms > 2 ? ROLE_PRIORITY : ROLE_NONE; }, true);

  WorldJson json;
  json.version = 1;
  json.meta.name = "ThreeLaneTest";
  json.meta.minX = -500;
  json.meta.maxX = 800;
  json.meta.minZ = -500;
  json.meta.maxZ = 500;
  json.meta.tileSize = 500;
  json.nodes = nodes;
  json.edges = edges;
  computeAllCuts(json);

  World world(json);
  LaneGraph graph(world);
  const LaneGraph::EdgeLanes& el0 = *graph.edgeLanes[0];
  ok(el0.fwd.size() == 3, "main road has 3 forward lanes");
  Lane* lane0 = el0.fwd[0];
  Lane* lane1 = el0.fwd[1];
  Lane* lane2 = el0.fwd[2];

  // Find left-turn connector from lane2 -> edge 1 (north).
  Connector* leftTurn = nullptr;
  for (Connector* c : lane2->out)
    if (c->to->edge->id == 1) leftTurn = c;
  ok(leftTurn != nullptr, "left turn connector from lane 2 exists");
  std::vector<Connector*> route = {leftTurn};

  AutoEnv env(world, graph, 100.0);
  env.placeOn(*lane0, 35);

  // Place a traffic car right beside the autopilot in the MIDDLE lane (lane 1), leaving lane 2 empty!
  TrafficCar* midCar = env.traffic.addCar(*lane1, 33);
  ok(midCar != nullptr, "middle-lane traffic car spawned");
  midCar->v = 8.0;

  double mpos[3] = {0, 0, 0};
  bool overlapped = false;
  bool steppedThroughMid = false;
  bool reachedLeftLane = false;
  bool completedLeftTurn = false;
  // Verify on the very first step while midCar is beside us in lane 1, autopilot does NOT target lane 2 directly!
  {
    const AutoCommand firstCmd = env.stepOne(route, mpos);
    ok(firstCmd.indicator == -1, "signals left for lane change (" + std::to_string(firstCmd.indicator) + ")");
    // Target point should stay near lane0 while midCar blocks lane1 (not jump 6.5 m across into lane2).
    const double latTarget = lateralOnLane(*lane0, env.rules.laneFront() - FRONT + 5.0, env.driver.seen.tx, env.driver.seen.tz);
    ok(std::abs(latTarget) < 1.2, "holds in lane 0 while middle lane is occupied (aim lat=" + toFixed(latTarget, 2) + " m)");
  }

  for (double t = 0; t < 35.0; t += H) {
    env.stepOne(route, mpos);
    for (const TrafficCar* c : env.traffic.cars)
      if (carOverlapsVehicle(*c, mpos, env.v.yaw)) overlapped = true;
    if (env.rules.laneNow() == lane1) steppedThroughMid = true;
    if (env.rules.laneNow() == lane2) reachedLeftLane = true;
    if (env.rules.laneNow() && env.rules.laneNow()->edge->id == 1) {
      completedLeftTurn = true;
      break;
    }
  }

  ok(!overlapped, "zero collision with middle-lane car");
  ok(steppedThroughMid, "stepped safely through middle lane (lane 1)");
  ok(reachedLeftLane, "reached left turn lane (lane 2)");
  ok(completedLeftTurn, "completed left turn cleanly onto north road");
}

void i18nRemarksPresent() {
  test("all new autopilot HUD remark keys exist in built-in English and German dictionaries");
  for (const char* key : {"demo.emergency", "demo.corridor", "demo.slippery"}) {
    const std::string en = tr(key, "en");
    const std::string de = tr(key, "de");
    ok(!en.empty() && en != key, std::string("EN has ") + key);
    ok(!de.empty() && de != key, std::string("DE has ") + key);
  }
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("autopilot_safety_test\n");
  i18nRemarksPresent();
  emergencyPullOverAndPass();
  emergencyCorridorRettungsgasse();
  emergencyJunctionHoldOnGreen();
  emergencyNarrowOneWayNoDeadlock();
  lowGripIceAndSnowSafety();
  multiLaneStepByStepChange();
  std::printf("autopilot_safety_test: ok\n");
  return 0;
}
