// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Roads shut to kinds of vehicles (2.6.0, lane n – docs/EDITOR.md "Controls and their effect"; world/types.h NoUse,
 * EdgeJson.no: an area's rule "who may not use the roads" and a road's own switches) and the traffic that drives by
 * itself:
 *
 *  - no buses (NO_BUS): a bus of no line does not turn into such a road – the cars beside it do –, and none comes
 *    into being on one;
 *  - no lorries (NO_HGV): the traffic has no lorries (cars, city buses, the emergency vehicles on their calls) – the
 *    one lorry there is is the player's: its ways lead round such a road, a car's lead through it.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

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

Town townOf(int cols, int rows) {
  TownOptions o;
  o.cols = cols;
  o.rows = rows;
  o.pavement = 2;
  return makeTown(o);
}

/** the lane of a street that leads to a junction */
Lane* laneTo(Town& town, int edge, const Node* to) {
  const LaneGraph::EdgeLanes* el = town.lanes->edgeLanes[edge];
  if (!el) return nullptr;
  for (const std::vector<Lane*>* side : {&el->fwd, &el->back})
    for (Lane* l : *side)
      if (l->to == to) return l;
  return nullptr;
}

/** `n` vehicles put on `from` one after the other, each followed until it is on another road: how many of them took `into` */
int taking(Town& town, Lane& from, int into, bool bus, int n) {
  SignalSystem signals(town.world->signals);
  Traffic traffic(*town.world, *town.lanes, signals);
  traffic.targetCount = 0;
  traffic.taxiShare = 0;
  const PlayerState player{.x = 50, .y = 100, .z = 150, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
  int took = 0;
  for (int k = 0; k < n; k++) {
    TrafficCar* car = traffic.addCar(from, std::max(5.0, from.len - 40), bus);
    const auto alive = [&] { return std::find(traffic.cars.begin(), traffic.cars.end(), car) != traffic.cars.end(); };
    for (int step = 0; step < 30 * 40 && alive(); step++) {
      traffic.update(1.0 / 30, player);
      if (!alive()) break;
      const Edge* on = car->conn ? car->conn->to->edge : car->lane ? car->lane->edge : nullptr;
      if (on && on != from.edge) {
        if (on->id == into) took++;
        break;
      }
    }
    if (alive()) traffic.removeCar(car);
  }
  return took;
}

void buses() {
  Town town = townOf(3, 3);
  const Node* mid = town.world->nodes[town.node(1, 1)];
  const int west = town.street(0, 1, 1, 1), east = town.street(1, 1, 2, 1);
  Lane* from = laneTo(town, west, mid);
  CHECK(from != nullptr, "the lane towards the middle of the town");
  if (!from) return;
  // as the map has it: straight on is what most take – buses and cars
  const int busesBefore = taking(town, *from, east, true, 10);
  const int carsBefore = taking(town, *from, east, false, 10);
  CHECK(busesBefore > 0 && carsBefore > 0, "an open street: buses (%d of 10) and cars (%d of 10) drive on into it", busesBefore, carsBefore);
  // shut to buses: no bus of no line turns into it, the cars still do
  town.world->edges[east]->no |= NO_BUS;
  const int busesAfter = taking(town, *from, east, true, 10);
  const int carsAfter = taking(town, *from, east, false, 10);
  CHECK(busesAfter == 0, "shut to buses: no bus drives into it (%d of 10 did)", busesAfter);
  CHECK(carsAfter > 0, "… the cars still do (%d of 10)", carsAfter);
}

/** the traffic left to itself for a while round a player at the town's corner: how many buses and how many other cars came into being */
void spawned(Town& town, int& buses, int& cars) {
  SignalSystem signals(town.world->signals);
  Traffic traffic(*town.world, *town.lanes, signals);
  traffic.targetCount = 30;
  traffic.busShare = 1;
  traffic.busStops = [](const Lane&) { return std::vector<BusStopOnLane>(); };
  const PlayerState player{.x = 0, .y = 100, .z = 0, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
  std::vector<int64_t> seenBuses, seenCars;
  for (int step = 0; step < 30 * 60; step++) {
    traffic.update(1.0 / 30, player);
    for (const TrafficCar* c : traffic.cars) {
      std::vector<int64_t>& seen = c->bus ? seenBuses : seenCars;
      if (std::find(seen.begin(), seen.end(), c->id) == seen.end()) seen.push_back(c->id);
    }
  }
  buses = static_cast<int>(seenBuses.size());
  cars = static_cast<int>(seenCars.size());
}

void comingIntoBeing() {
  Town town = townOf(5, 5);
  int buses = 0, cars = 0;
  spawned(town, buses, cars);
  CHECK(buses > 0, "a town with stops: buses come into being (%d, beside %d cars)", buses, cars);
  for (Edge* e : town.world->allEdges)
    if (e) e->no |= NO_BUS;
  spawned(town, buses, cars);
  CHECK(buses == 0, "every street shut to buses: none comes into being (%d)", buses);
  CHECK(cars > 0, "… the cars do (%d)", cars);
}

void lorries() {
  Town town = townOf(3, 3);
  const Node* mid = town.world->nodes[town.node(1, 1)];
  const int west = town.street(0, 1, 1, 1), east = town.street(1, 1, 2, 1), goal = town.street(2, 1, 2, 2);
  Lane* from = laneTo(town, west, mid);
  CHECK(from != nullptr, "the lane towards the middle of the town");
  if (!from) return;
  LaneGraph& g = *town.lanes;
  const auto through = [&](int noUse) {
    g.noUse = noUse;
    const std::vector<Connector*> way = g.route(*from, *town.world->edges[goal]);
    if (way.empty()) return -1;
    int n = 0;
    for (const Connector* c : way)
      if (c->to->edge->id == east) n++;
    return n;
  };
  const int car = NO_ALL | NO_MOTOR | NO_NOT_BUS, lorry = car | NO_HGV;
  CHECK(through(car) > 0 && through(lorry) > 0, "an open street: the way of a car (%d) and of a lorry (%d) leads through it", through(car), through(lorry));
  town.world->edges[east]->no |= NO_HGV;
  CHECK(through(car) > 0, "shut to lorries: a car's way still leads through it (%d)", through(car));
  CHECK(through(lorry) == 0, "… the lorry's leads round it (%d; -1: no way found)", through(lorry));
}

}  // namespace

int main() {
  buses();
  comingIntoBeing();
  lorries();
  if (failures) {
    std::printf("traffic_nouse26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("traffic_nouse26_test: ok\n");
  return 0;
}
