// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The zigzag line along a kerb (Zeichen 299; 2.6.0, lane n – docs/EDITOR.md "Controls and their effect"; the junction
 * panel's "zigzag": EdgeJson.zs, all along a side: zz) is a rule, not only paint:
 *
 *  - the rule monitor: who stands on it – at the kerb of that side, for longer than RuleMonitor::ZIGZAG_STAND – is
 *    reported (`zigzag`); beside the stretch, on the other side, in the lane beside it, for a moment only, or as a
 *    bus (its stop) not;
 *  - the parked cars of a road's parking strip (worldgen/parking.h carsOf) leave the zigzag's stretch free.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/geom.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "town.h"
#include "world/lanes.h"
#include "world/parked.h"
#include "world/xsection.h"
#include "worldgen/parking.h"

using namespace fs;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

Town townOf() {
  TownOptions o;
  o.cols = 3;
  o.rows = 3;
  o.pavement = 2;
  return makeTown(o);
}

/**
 * The vehicle standing for `seconds` at station `s` of a road, its middle `fromMiddle` metres from the road's middle on
 * the side `side` (+1 left of a → b, −1 right), facing along a → b: the faults reported.
 */
std::vector<std::string> stand(Town& town, const Edge& e, double s, int side, double fromMiddle, double seconds, int noUse) {
  SignalSystem signals(town.world->signals);
  Traffic traffic(*town.world, *town.lanes, signals);
  traffic.targetCount = 0;
  RuleMonitor rules(*town.world, *town.lanes, signals, traffic);
  rules.noUse = noUse;
  PolySample p;
  samplePolyline(e.pl, s, p);
  PlayerSnapshot snap;
  // (the left of a → b is (tz, −tx): world/world.h SurfaceHit::off)
  snap.x = p.x + p.tz * fromMiddle * side;
  snap.y = p.y;
  snap.z = p.z - p.tx * fromMiddle * side;
  snap.yaw = std::atan2(-p.tx, -p.tz);
  snap.speed = 0;
  snap.seatbelt = true;
  snap.handbrake = 1;
  snap.length = 4.3;
  const double DT = 1.0 / 30;
  for (double t = 0; t < seconds; t += DT) {
    rules.update(DT, snap, {});
    signals.update(DT);
  }
  std::vector<std::string> out;
  for (const Violation& v : rules.log) out.push_back(v.id);
  return out;
}

bool has(const std::vector<std::string>& list, const std::string& id) { return std::find(list.begin(), list.end(), id) != list.end(); }

std::string joined(const std::vector<std::string>& list) {
  std::string out;
  for (const std::string& s : list) out += (out.empty() ? "" : ", ") + s;
  return out;
}

void rule() {
  Town town = townOf();
  Edge& e = *town.world->edges[town.street(0, 1, 1, 1)];
  const int car = NO_ALL | NO_MOTOR | NO_NOT_BUS, bus = NO_ALL | NO_MOTOR | NO_BUS;
  const double atKerb = e.width / 2 - 1.0, inLane = e.width / 4, longer = RuleMonitor::ZIGZAG_STAND + 3;
  // no zigzag: standing at the kerb is nobody's fault
  const std::vector<std::string> none = stand(town, e, 45, -1, atKerb, longer, car);
  CHECK(!has(none, "zigzag"), "no zigzag line: nothing (%s)", joined(none).c_str());
  // a zigzag over 30 … 60 m along the right kerb
  e.zigzagRuns = {30, 60, 2};
  CHECK(RuleMonitor::zigzagAt(e, 45, -1) && !RuleMonitor::zigzagAt(e, 45, 1) && !RuleMonitor::zigzagAt(e, 70, -1), "where the line lies");
  const std::vector<std::string> on = stand(town, e, 45, -1, atKerb, longer, car);
  CHECK(has(on, "zigzag"), "standing on it, at the kerb: reported (%s)", joined(on).c_str());
  const std::vector<std::string> moment = stand(town, e, 45, -1, atKerb, RuleMonitor::ZIGZAG_STAND - 2, car);
  CHECK(!has(moment, "zigzag"), "for a moment only: nothing (%s)", joined(moment).c_str());
  const std::vector<std::string> beyond = stand(town, e, 75, -1, atKerb, longer, car);
  CHECK(!has(beyond, "zigzag"), "beyond its end: nothing (%s)", joined(beyond).c_str());
  const std::vector<std::string> across = stand(town, e, 45, 1, atKerb, longer, car);
  CHECK(!has(across, "zigzag"), "at the other kerb: nothing (%s)", joined(across).c_str());
  const std::vector<std::string> waiting = stand(town, e, 45, -1, inLane, longer, car);
  CHECK(!has(waiting, "zigzag"), "in the middle of the lane beside it (waiting in the traffic): nothing (%s)", joined(waiting).c_str());
  const std::vector<std::string> asBus = stand(town, e, 45, -1, atKerb, longer, bus);
  CHECK(!has(asBus, "zigzag"), "a bus at its stop: nothing (%s)", joined(asBus).c_str());
  // all along the left kerb (EdgeJson.zz)
  e.zigzagRuns.clear();
  e.zigzag = 1;
  const std::vector<std::string> left = stand(town, e, 50, 1, atKerb, longer, car);
  const std::vector<std::string> right = stand(town, e, 50, -1, atKerb, longer, car);
  CHECK(has(left, "zigzag") && !has(right, "zigzag"), "all along the left kerb: there (%s), not at the right one (%s)", joined(left).c_str(), joined(right).c_str());
  e.zigzag = 0;
}

/** the stations of the cars standing in the strip on the right of a road */
std::vector<double> carStations(const World& w, const Edge& e) {
  std::vector<double> out;
  const std::optional<gen::SideParking> strip = gen::sideParking(e, -1);
  if (!strip) return out;
  for (const ParkedCar& c : gen::carsOf(w, e, *strip)) {
    PolyProjection pr;
    projectOnPolyline(e.pl, c.x, c.z, pr);
    out.push_back(pr.s);
  }
  return out;
}

void parkedCars() {
  Town town = townOf();
  Edge& e = *town.world->edges[town.street(0, 1, 1, 1)];
  // a strip along the right kerb, every bay taken
  RoadSideJson side;
  side.p = PARK_LANE;
  side.po = ORIENT_PARALLEL;
  side.pq = 1.0;
  e.xr = std::make_shared<const RoadSideJson>(side);
  const std::vector<double> before = carStations(*town.world, e);
  const auto within = [](const std::vector<double>& list, double a, double b) {
    int n = 0;
    for (const double s : list)
      if (s > a && s < b) n++;
    return n;
  };
  const int all = static_cast<int>(before.size());
  CHECK(all >= 6 && within(before, 32, 58) >= 2, "a full strip: cars all along it (%d, %d of them between 32 and 58 m)", all, within(before, 32, 58));
  // a zigzag over 30 … 60 m of that kerb: the bays it runs along stay free, the others are as they were
  e.zigzagRuns = {30, 60, 2};
  const std::vector<double> after = carStations(*town.world, e);
  CHECK(within(after, 30, 60) == 0, "on the zigzag: no car (%d)", within(after, 30, 60));
  CHECK(within(after, -1e9, 22) == within(before, -1e9, 22) && within(after, 68, 1e9) == within(before, 68, 1e9), "before and behind it: as they were (%d + %d of %d + %d)",
        within(after, -1e9, 22), within(after, 68, 1e9), within(before, -1e9, 22), within(before, 68, 1e9));
  CHECK(static_cast<int>(after.size()) < all && !after.empty(), "fewer cars, not none (%d of %d)", static_cast<int>(after.size()), all);
  // a zigzag along the other kerb says nothing of this strip
  e.zigzagRuns = {30, 60, 1};
  CHECK(carStations(*town.world, e).size() == before.size(), "a zigzag at the other kerb: the strip is full");
  e.zigzagRuns.clear();
  e.xr = nullptr;
}

}  // namespace

int main() {
  rule();
  parkedCars();
  if (failures) {
    std::printf("zigzag_rule26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("zigzag_rule26_test: ok\n");
  return 0;
}
