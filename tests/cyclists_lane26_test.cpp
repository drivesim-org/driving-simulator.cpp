// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A road's cycle lane and cycle track (2.6.0, lane n – docs/EDITOR.md "Controls and their effect"; the section panel's
 * "cycle lane" / "cycle track": world/xsection.h `c`, `cw`) and the people on bicycles (sim/cyclists.h):
 *
 *  - without either they ride on the pavement, as before;
 *  - with a cycle lane they ride along its middle – on the carriageway, inside the kerb;
 *  - with a cycle track along its middle – beyond the kerb, before the pavement proper;
 *  - a street without a pavement is none of theirs – with a cycle lane it is;
 *  - a track the side has no room for (no pavement beyond the kerb) is none.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "sim/cyclists.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "town.h"
#include "world/lanes.h"
#include "world/xsection.h"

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

const double DT = 1.0 / 30;
const double BLOCK = 220;

Town townOf(double pavement) {
  TownOptions o;
  o.cols = 3;
  o.rows = 3;
  o.block = BLOCK;
  o.pavement = pavement;
  return makeTown(o);
}

Lane* laneTo(Town& town, int edge, const Node* to) {
  const LaneGraph::EdgeLanes* el = town.lanes->edgeLanes[edge];
  if (!el) return nullptr;
  for (const std::vector<Lane*>* side : {&el->fwd, &el->back})
    for (Lane* l : *side)
      if (l->to == to) return l;
  return nullptr;
}

/** both sides of a road given a cycle lane (CYCLE_LANE) or track (CYCLE_TRACK) of this width; CYCLE_NONE: taken away */
void cycleWay(Edge& e, int kind, double width) {
  if (kind == CYCLE_NONE) {
    e.xl = nullptr;
    e.xr = nullptr;
    return;
  }
  RoadSideJson side;
  side.c = kind;
  side.cw = width;
  e.xl = std::make_shared<const RoadSideJson>(side);
  e.xr = std::make_shared<const RoadSideJson>(side);
}

struct Ride {
  double least = std::numeric_limits<double>::infinity();
  double most = -std::numeric_limits<double>::infinity();
  int steps = 0;
};

/** a cyclist put beside `lane` and ridden for a while: how far to the right of the road's middle they were while on it */
Ride ride(Town& town, Lane& lane) {
  SignalSystem signals(town.world->signals, town.world->lightsOut);
  Cyclists cyclists(*town.world, *town.lanes, signals);
  // (in the middle of a block: far from every street, near enough for the cyclist to stay)
  PlayerState nowhere;
  nowhere.x = 110;
  nowhere.z = 110;
  nowhere.length = 4.3;
  nowhere.width = 1.8;
  Cyclist* c = cyclists.add(lane, 20, 5.5);
  Ride r;
  std::vector<TrafficEvent> events;
  static const std::vector<TrafficCar*> noCars;
  const Edge& e = *lane.edge;
  for (double t = 0; t < 20; t += DT) {
    signals.update(DT);
    cyclists.update(DT, nowhere, {}, noCars, events);
    if (std::find(cyclists.list.begin(), cyclists.list.end(), c) == cyclists.list.end() || c->lane != &lane) break;
    // (their place across the road: + left of a → b – turned to "to the right of who rides along the lane")
    PolyProjection pr;
    projectOnPolyline(e.pl, c->x, c->z, pr);
    const double right = -pr.off * lane.dir;
    r.least = std::min(r.least, right);
    r.most = std::max(r.most, right);
    r.steps++;
  }
  return r;
}

void rides() {
  Town town = townOf(2);
  const Node* mid = town.world->nodes[town.node(1, 1)];
  Lane* east = laneTo(town, town.street(0, 1, 1, 1), mid);
  CHECK(east != nullptr, "the lane towards the middle of the town");
  if (!east) return;
  Edge& e = *east->edge;
  const double kerb = e.width / 2;

  // as before: on the pavement
  CHECK(!cycleWayOf(e, east->dir), "no cycle lane, no track");
  const Ride plain = ride(town, *east);
  CHECK(plain.steps > 100 && plain.least > kerb + 0.9 && plain.most < kerb + 1.4, "without either: on the pavement (%.2f … %.2f m beyond the kerb, %d steps)", plain.least - kerb,
        plain.most - kerb, plain.steps);

  // a cycle lane of 1.5 m: on the carriageway, along its middle
  cycleWay(e, CYCLE_LANE, 1.5);
  const std::optional<std::array<double, 2>> lane = cycleWayOf(e, east->dir);
  CHECK(lane && std::abs((*lane)[0] - (kerb - 1.5)) < 1e-9 && std::abs((*lane)[1] - kerb) < 1e-9, "the cycle lane: the last 1.5 m before the kerb");
  CHECK(std::abs(cycleStrip(*east) - (kerb - 0.75 - std::abs(east->off))) < 1e-9, "its middle, from the lane's (%.2f)", cycleStrip(*east));
  const Ride onLane = ride(town, *east);
  CHECK(onLane.steps > 100 && onLane.least > kerb - 1.5 + 0.3 && onLane.most < kerb - 0.3, "with a cycle lane: on it, inside the kerb (%.2f … %.2f m from the kerb, %d steps)",
        onLane.least - kerb, onLane.most - kerb, onLane.steps);

  // a cycle track of 1.6 m: beyond the kerb, along its middle
  cycleWay(e, CYCLE_TRACK, 1.6);
  const std::optional<std::array<double, 2>> track = cycleWayOf(e, east->dir);
  CHECK(track && std::abs((*track)[0] - kerb) < 1e-9 && std::abs((*track)[1] - (kerb + 1.6)) < 1e-9, "the cycle track: the first 1.6 m beyond the kerb");
  const Ride onTrack = ride(town, *east);
  CHECK(onTrack.steps > 100 && onTrack.least > kerb + 0.6 && onTrack.most < kerb + 1.0, "with a cycle track: along its middle (%.2f … %.2f m beyond the kerb, %d steps)",
        onTrack.least - kerb, onTrack.most - kerb, onTrack.steps);

  // taken away again: back on the pavement
  cycleWay(e, CYCLE_NONE, 0);
  const Ride again = ride(town, *east);
  CHECK(again.steps > 100 && again.least > kerb + 0.9, "taken away: on the pavement again (%.2f m beyond the kerb)", again.least - kerb);
}

void whereTheyTurnUp() {
  Town town = townOf(0);
  const Node* mid = town.world->nodes[town.node(1, 1)];
  Lane* east = laneTo(town, town.street(0, 1, 1, 1), mid);
  CHECK(east != nullptr, "the lane towards the middle of the town");
  if (!east) return;
  Edge& e = *east->edge;
  CHECK(!rideable(*east), "a street without a pavement: none of theirs");
  cycleWay(e, CYCLE_LANE, 1.5);
  CHECK(rideable(*east), "… with a cycle lane it is");
  // a track needs room beyond the kerb: here there is none
  cycleWay(e, CYCLE_TRACK, 1.6);
  CHECK(!cycleWayOf(e, east->dir) && !rideable(*east), "a track the side has no room for is none");
  cycleWay(e, CYCLE_NONE, 0);
}

}  // namespace

int main() {
  rides();
  whereTheyTurnUp();
  if (failures) {
    std::printf("cyclists_lane26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("cyclists_lane26_test: ok\n");
  return 0;
}
