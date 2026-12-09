// SPDX-License-Identifier: AGPL-3.0-only
/**
 * "Taxis too" on a bus lane (2.6.0, lane n – docs/EDITOR.md "Controls and their effect"; world/types.h BL_TAXI, the
 * section panel's "bus lane also: taxis"): the bit is read by the traffic and by the rule monitor, not only by the sign.
 *
 *  - the traffic has taxis (sim/traffic.h TrafficCar::taxi: by the car's number, in town, in their own paint): on the
 *    lane beside a bus lane whose plate lets taxis on, a taxi moves over into it; beside one without the plate it
 *    stays out, as every other car does on both;
 *  - the rule monitor: a taxi (one of the traffic's, taken over – RuleMonitor::taxi) along such a lane is no fault;
 *    along a bus lane without the plate it is, and so is any other car on both; another vehicle (`setVehicle`) is no
 *    taxi any more.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "town.h"
#include "world/lanes.h"
#include "world/types.h"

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

/** the test town with the street west of the middle two lanes a way, the outer ones bus lanes */
Town busTown(int bl) {
  TownOptions o;
  o.cols = 3;
  o.rows = 3;
  o.wide = {{0, 1, 1, 1}, {1, 1, 2, 1}};
  o.pavement = 2;
  Town town = makeTown(o);
  town.world->edges[town.street(0, 1, 1, 1)]->busLanes = bl;
  town.lanes = std::make_unique<LaneGraph>(*town.world);
  return town;
}

Lane* laneOf(Town& town, int edge, int dir, int idx) {
  const LaneGraph::EdgeLanes* el = town.lanes->edgeLanes[edge];
  if (!el) return nullptr;
  const std::vector<Lane*>& list = dir > 0 ? el->fwd : el->back;
  return idx < static_cast<int>(list.size()) ? list[static_cast<size_t>(idx)] : nullptr;
}

/** six cars put on the lane beside the bus lane one after the other: how many of them were in the bus lane at some time; `taxis`: how many of the six were taxis */
int inBusLane(int bl, double taxiShare, int& taxis) {
  Town town = busTown(bl);
  const int id = town.street(0, 1, 1, 1);
  Lane* other = laneOf(town, id, 1, 1);
  Lane* bus = laneOf(town, id, 1, 0);
  taxis = 0;
  CHECK(other && bus && bus->bus, "the two lanes");
  if (!other || !bus) return -1;
  SignalSystem signals(town.world->signals);
  Traffic traffic(*town.world, *town.lanes, signals);
  traffic.targetCount = 0;
  traffic.taxiShare = taxiShare;
  const PlayerState player{.x = 50, .y = 100, .z = 150, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
  int went = 0;
  for (int k = 0; k < 6; k++) {
    TrafficCar* car = traffic.addCar(*other, 5);
    if (car->taxi) {
      taxis++;
      CHECK(car->color == TAXI_COLOR, "a taxi in its paint: %06x", static_cast<unsigned>(car->color));
    }
    const auto alive = [&] { return std::find(traffic.cars.begin(), traffic.cars.end(), car) != traffic.cars.end(); };
    bool in = false;
    for (int step = 0; step < 30 * 25 && alive() && car->lane && !in; step++) {
      traffic.update(1.0 / 30, player);
      if (!alive()) break;
      in = (car->lane && car->lane->bus) || (car->conn && car->conn->to->bus);
    }
    if (in) went++;
    if (alive()) traffic.removeCar(car);
  }
  return went;
}

void traffic() {
  const int plain = BL_FORWARD | BL_BACKWARD, withTaxis = plain | BL_TAXI;
  int taxis = 0;
  // every car a taxi
  int went = inBusLane(withTaxis, 1, taxis);
  CHECK(taxis == 6, "a share of 1: every car in town is a taxi (%d of 6)", taxis);
  CHECK(went == 6, "\"taxis too\": the taxis beside the bus lane move over into it (%d of 6)", went);
  went = inBusLane(plain, 1, taxis);
  CHECK(taxis == 6 && went == 0, "a bus lane without the plate: the taxis stay out of it (%d of %d in it)", went, taxis);
  // no car a taxi
  went = inBusLane(withTaxis, 0, taxis);
  CHECK(taxis == 0 && went == 0, "\"taxis too\" is for taxis only: the other cars stay out of it (%d in it, %d taxis)", went, taxis);
}

std::vector<std::string> drive(Town& town, const Lane& lane, double from, double to, bool taxi, bool changed = false) {
  SignalSystem signals(town.world->signals);
  Traffic traffic(*town.world, *town.lanes, signals);
  traffic.targetCount = 0;
  RuleMonitor rules(*town.world, *town.lanes, signals, traffic);
  rules.noUse = NO_ALL | NO_MOTOR | NO_NOT_BUS;
  rules.taxi = taxi;
  // (another vehicle chosen: it is no taxi any more)
  if (changed) rules.setVehicle(std::nullopt, "", false, false);
  const double DT = 1.0 / 30, speed = 7;
  for (double d = from; d < to; d += speed * DT) {
    PolySample p;
    lanePoint(lane, d, p);
    PlayerSnapshot snap;
    snap.x = p.x;
    snap.y = p.y;
    snap.z = p.z;
    snap.yaw = std::atan2(-p.tx, -p.tz);
    snap.speed = speed;
    snap.seatbelt = true;
    snap.length = 4.3;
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

void rules() {
  const int plain = BL_FORWARD | BL_BACKWARD, withTaxis = plain | BL_TAXI;
  {
    Town town = busTown(withTaxis);
    Lane& bus = *laneOf(town, town.street(0, 1, 1, 1), 1, 0);
    const std::vector<std::string> car = drive(town, bus, 2, bus.len - 2, false);
    CHECK(has(car, "busLane"), "\"taxis too\": a car along the bus lane is reported all the same (%s)", joined(car).c_str());
    const std::vector<std::string> taxi = drive(town, bus, 2, bus.len - 2, true);
    CHECK(!has(taxi, "busLane"), "… a taxi is not (%s)", joined(taxi).c_str());
    const std::vector<std::string> changed = drive(town, bus, 2, bus.len - 2, true, true);
    CHECK(has(changed, "busLane"), "another vehicle chosen: no taxi any more (%s)", joined(changed).c_str());
  }
  {
    Town town = busTown(plain);
    Lane& bus = *laneOf(town, town.street(0, 1, 1, 1), 1, 0);
    const std::vector<std::string> taxi = drive(town, bus, 2, bus.len - 2, true);
    CHECK(has(taxi, "busLane"), "a bus lane without the plate: a taxi along it is reported (%s)", joined(taxi).c_str());
  }
}

}  // namespace

int main() {
  traffic();
  rules();
  if (failures) {
    std::printf("taxi_buslane26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("taxi_buslane26_test: ok\n");
  return 0;
}
