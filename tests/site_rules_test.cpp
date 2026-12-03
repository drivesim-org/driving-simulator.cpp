// SPDX-License-Identifier: AGPL-3.0-only
// LINK: sim game world core platform geo
/**
 * 2.2.0 (issue #3 item 5; 1.7.7 has the same fault): on the ground of a fuel station or a car wash nothing is judged
 * as on the road (sim/rules `yard`, set by game/serviceworld) – but driving into the station's columns, pumps or
 * shop, or into another car there, is a collision all the same: it goes into the log like one on the road.
 * The practice yard (the lessons' `yard`) stays as it was: nothing judged there.
 *
 * The world is the motorway of tests/rules_test.cpp; the car stands on it as if on a station's ground.
 */
#include <cmath>
#include <string>
#include <vector>

#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "tests/sim_roads.h"
#include "tests/vehicle_harness.h"

using namespace fs;
using fs::harness::ok;
using fs::harness::test;
using fs::roads::Net;
using fs::roads::Road3;

namespace {

const double RDT = 1.0 / 10;
const double EAST = jsAtan2(-1, 0);  // travel +x

Net setUp() {
  return roads::makeNet3({{0, 100, 0}, {400, 100, 0}},
                         {Road3{.a = 0, .b = 1, .cls = RESIDENTIAL, .lf = 1, .lb = 1, .lw = 3, .max = 50, .name = "Tankstellenweg"}});
}

struct Monitor {
  Net net;
  SignalSystem signals;
  Traffic traffic;
  RuleMonitor rules;
  Monitor() : net(setUp()), signals(net.world->signals), traffic(*net.world, *net.lanes, signals), rules(*net.world, *net.lanes, signals, traffic) { traffic.targetCount = 0; }
};

/** a step of a car at 100, 0 heading east at `kmh`, hitting scenery at `hit` m/s */
void drive(RuleMonitor& rules, double kmh, double hit, const std::vector<TrafficEvent>& events = {}) {
  PlayerSnapshot snap;
  snap.x = 100;
  snap.y = 100;
  snap.z = 0;
  snap.yaw = EAST;
  snap.speed = kmh / 3.6;
  snap.seatbelt = true;
  snap.hitScenery = hit;
  snap.length = 4.3;
  snap.front = 2.15;
  rules.update(RDT, snap, events);
}

int count(const RuleMonitor& rules, const std::string& id, const std::string& severity) {
  int n = 0;
  for (const Violation& v : rules.log) n += v.id == id && v.severity == severity ? 1 : 0;
  return n;
}

}  // namespace

int main() {
  std::printf("site_rules_test\n");
  {
    test("on a station's ground a hit of its columns or pumps is a collision");
    Monitor m;
    m.rules.site = true;
    drive(m.rules, 30, 0);
    ok(m.rules.context.limit == -1, "no limit on the station's ground (" + jsStr(m.rules.context.limit) + ")");
    drive(m.rules, 30, 8);
    ok(count(m.rules, "crashObject", "fail") == 1, "the hit at 29 km/h is in the log as a failure");
    m.rules.time += 10;
    drive(m.rules, 10, 2.5);
    ok(count(m.rules, "crashObject", "major") == 1, "a softer one as a major fault");
    m.rules.time += 10;
    drive(m.rules, 5, 0.8);
    ok(count(m.rules, "crashObject", "major") + count(m.rules, "crashObject", "fail") == 2, "a touch below 1.2 m/s is none");
  }
  {
    test("on a station's ground a collision with another car counts");
    Monitor m;
    m.rules.site = true;
    TrafficEvent ev;
    ev.type = "collision";
    ev.speed = 5;
    drive(m.rules, 15, 0, {ev});
    ok(count(m.rules, "crash", "fail") == 1, "the collision is in the log");
  }
  {
    test("on a station's ground the road's rules are not judged");
    Monitor m;
    m.rules.site = true;
    for (int i = 0; i < 100; i++) drive(m.rules, 80, 0);
    ok(m.rules.log.empty(), "nothing in the log at 80 km/h on the station's ground (" + jsStr(static_cast<double>(m.rules.log.size())) + ")");
  }
  {
    test("the practice yard judges nothing (as before)");
    Monitor m;
    m.rules.yard = true;
    drive(m.rules, 30, 8);
    ok(m.rules.log.empty(), "nothing in the log on the practice yard");
  }
  std::printf("site_rules_test: all 4 cases passed\n");
  return 0;
}
