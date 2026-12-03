// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Roads that change under whoever is on them (the editor: `MapLoader::edit` → `World::replaceBegin` /
 * `replaceEnd`) – on the test town, served as a piece of the map, with cars, cyclists, people on foot and the
 * rule monitor's vehicle on its streets.
 *
 * What the world and the lanes take out stays valid only until the next piece goes.  When a chunk leaves, far
 * behind the player, that is long enough.  The editor changes roads right under everybody, and several times
 * before the simulation takes its next step (one change of the inspector is two or three `set`s): whoever kept
 * a lane, a path through a junction or a road of the first change pointed into memory given back by the second
 * – the game crashed when the drive went on (game_roads_test, 3 runs of 4), in `Game::headlights` by the rule
 * monitor's lane the first time it was looked for.
 *
 * Here what is let go of is kept and made unusable instead (world/gonecheck.h), so that a pointer that was
 * kept is found every time: after every change nobody may hold anything that is not part of the lanes as
 * they are now, and the simulation steps on.
 *
 * And: a road made wider moves the junctions' corners and the stop lines with them (`widerJunctions`).
 *
 * (No "LINK" line: the editor needs every layer.)
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_set>
#include <vector>

#include "sim/cyclists.h"
#include "sim/pedestrians.h"
#include "town.h"
#include "townplace.h"
#include "world/gonecheck.h"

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

/** how many of the pointers the actors hold are not part of the lanes as they are now */
struct Kept {
  int cars = 0, cyclists = 0, monitor = 0;
  int all() const { return cars + cyclists + monitor; }
};

Kept kept(Place& p) {
  const LaneGraph& g = *p.lanes;
  std::unordered_set<const Connector*> paths(g.connectors.begin(), g.connectors.end());
  // (looked at by its address only: what is gone is never read)
  std::unordered_set<const Lane*> lanes;
  for (const Edge* e : p.world().allEdges) {
    const LaneGraph::EdgeLanes* el = g.edgeLanes[e->id];
    if (!el) continue;
    lanes.insert(el->fwd.begin(), el->fwd.end());
    lanes.insert(el->back.begin(), el->back.end());
  }
  const auto lane = [&](const Lane* l) { return !l || lanes.count(l) > 0; };
  const auto path = [&](const Connector* c) { return !c || paths.count(c) > 0; };
  Kept k;
  for (const TrafficCar* car : p.traffic->cars) {
    bool ok = lane(car->lane) && path(car->conn) && path(car->next) && path(car->lastConn) && lane(car->merge);
    if (car->detour)
      for (const Connector* c : *car->detour) ok = ok && path(c);
    if (!ok) k.cars++;
  }
  for (const Cyclist* c : p.traffic->cyclists->list)
    if (!(lane(c->lane) && path(c->conn) && path(c->next) && lane(c->staged))) k.cyclists++;
  if (!lane(p.rules->laneNow())) k.monitor++;
  return k;
}

void actorsLetGo() {
  goneUnusable = true;
  Place p;
  Traffic& traffic = *p.traffic;
  traffic.targetCount = 40;
  traffic.cyclists->target = 14;
  traffic.cyclists->staging = false;
  traffic.crowd->clock = [] { return 12.0; };
  traffic.crowd->target = 60;

  // the player's vehicle stands on the middle street of a row, as the rule monitor sees it
  const int mine = p.street(1, 1, 2, 1);
  PlayerSnapshot snap;
  PlayerState player;
  {
    const Lane* lane = p.laneFrom(mine, 1, 1);
    PolySample s;
    lanePoint(*lane, lane->len / 2, s);
    snap.x = player.x = s.x;
    snap.y = player.y = s.y;
    snap.z = player.z = s.z;
    snap.yaw = player.yaw = std::atan2(-s.tx, -s.tz);
    snap.seatbelt = true;
    snap.length = player.length = 4.3;
    snap.front = 2.15;
    player.width = 1.8;
  }
  const auto step = [&](double seconds) {
    for (double t = 0; t < seconds; t += TDT) {
      traffic.update(TDT, player);
      p.rules->update(TDT, snap, traffic.events);
    }
  };
  step(25);
  CHECK(traffic.cars.size() > 15 && traffic.cyclists->list.size() > 1 && traffic.crowd->people().size() > 20, "the town is busy: %zu cars, %zu cyclists, %zu people", traffic.cars.size(),
        traffic.cyclists->list.size(), traffic.crowd->people().size());
  CHECK(p.rules->laneNow() && p.rules->laneNow()->edge->id == mine, "the rule monitor has the vehicle on its street");
  CHECK(kept(p).all() == 0, "before any change everybody is on the lanes as they are");

  // every street in turn: made wider and narrower again and slower, with no step of the simulation between
  // (as one change of the inspector does) – then the town goes on
  Kept sum;
  int changes = 0;
  size_t fewestCars = traffic.cars.size();
  std::vector<int> streets;
  for (const Edge* e : p.world().allEdges) streets.push_back(e->id);
  for (int round = 0; round < 2; round++) {
    for (const int id : streets) {
      p.select(id);
      const double w = p.edge(id).width;
      const bool ok = p.change("w", Json(w + 1)) && p.change("mf", Json(round ? 50 : 30)) && p.change("w", Json(w));
      CHECK(ok, "street %d changed three times", id);
      changes += 3;
      const Kept k = kept(p);
      sum.cars += k.cars;
      sum.cyclists += k.cyclists;
      sum.monitor += k.monitor;
      fewestCars = std::min(fewestCars, traffic.cars.size());
      step(1.5);
    }
  }
  CHECK(sum.all() == 0, "after %d changes: %d car(s), %d cyclist(s), %d time(s) the rule monitor kept a lane or a path that was gone", changes, sum.cars, sum.cyclists, sum.monitor);
  // (only who was on a road that changed, or in a junction at its end, goes: the others drive on)
  CHECK(fewestCars > 8, "the traffic elsewhere stays (%zu cars at the least)", fewestCars);
  step(20);
  CHECK(p.rules->laneNow() && p.rules->laneNow()->edge == &p.edge(mine), "the rule monitor has the vehicle on its street as it is now");
  CHECK(traffic.cars.size() > 15 && traffic.cyclists->list.size() > 1, "and the town is busy again: %zu cars, %zu cyclists", traffic.cars.size(), traffic.cyclists->list.size());
  for (const TrafficCar* car : traffic.cars) CHECK(std::isfinite(car->x) && std::isfinite(car->z) && std::isfinite(car->v), "a car is somewhere");
  goneUnusable = false;
}

/**
 * A road made wider moves the corners of the junctions at its ends (world/cutsanew.h, editor/tools/road.h
 * `junctionCutsFor`): the roads that meet there end where the map's build would have ended them, and the stop
 * lines follow – at the junction's rim, or where the map knows a line further out (ArmJson.sl), whichever lies
 * further out.  Narrower again, everything is where it was: the line is not left where the wider road had it.
 */
void widerJunctions() {
  // (a give-way line mapped 9 m out on the street that comes from the west into the junction (1, 1))
  int west = -1, node = -1;
  Place p([&](Town& t) {
    west = t.street(0, 1, 1, 1);
    node = t.node(1, 1);
    for (ArmJson& a : t.json.nodes[static_cast<size_t>(node)].arms)
      if (a.e == west) a.sl = 9;
  });
  World& w = p.world();
  const int road = p.street(1, 1, 2, 1);
  const auto stops = [&] {
    std::vector<double> out;
    for (const int n : {p.town.node(1, 1), p.town.node(2, 1)})
      for (const Arm* a : w.nodes[n]->arms) out.push_back(a->stopS);
    return out;
  };
  const auto armOf = [&](int n, int e) -> const Arm* {
    for (const Arm* a : w.nodes[n]->arms)
      if (a->edge->id == e) return a;
    return nullptr;
  };
  const std::vector<double> before = stops();
  const Arm* line = armOf(node, west);
  CHECK(line && std::abs(line->stopS - 9) < 1e-9 && line->cut < 9, "the mapped line stands 9 m out (%.2f; the rim at %.2f)", line ? line->stopS : -1, line ? line->cut : -1);
  const double width = p.edge(road).width;
  p.select(road);
  CHECK(p.change("w", Json(width + 6)), "the road 6 m wider");
  // the step: the road, the roads that meet it (where they end), the junctions (their corners)
  {
    const std::vector<patch::Op> ops = p.ed->session.ops();
    int cuts = 0, corners = 0;
    for (const patch::Op& o : ops) {
      if (o.t.k == "edge" && o.t.n != road && (o.v.at("ca").isNumber() || o.v.at("cb").isNumber())) cuts++;
      if (o.t.k == "node" && o.v.at("fr").isArray()) corners++;
    }
    // (the corners' radii follow the pavements, not the width: here they stay, and the step says nothing of them)
    CHECK(cuts >= 4 && corners == 0, "the patch says where the roads that meet it end (%d), and nothing of the corners (%d)", cuts, corners);
  }
  // … as the map's build would have it
  {
    WorldJson json = p.town.json;
    json.edges[static_cast<size_t>(road)].w = width + 6;
    computeAllCuts(json);
    int differ = 0;
    for (const int n : {p.town.node(1, 1), p.town.node(2, 1)}) {
      const std::vector<double>& fr = json.nodes[static_cast<size_t>(n)].fr;
      for (size_t i = 0; i < fr.size(); i++)
        if (i >= w.nodes[n]->fr.size() || std::abs(w.nodes[n]->fr[i] - fr[i]) > 0.006) differ++;
      for (const Arm* a : w.nodes[n]->arms) {
        const EdgeJson& ej = json.edges[static_cast<size_t>(a->edge->id)];
        if (std::abs(a->cut - (a->out ? ej.ca : ej.cb)) > 0.006) differ++;
      }
    }
    CHECK(differ == 0, "the roads end and the corners are round as the map's build has them (%d differ)", differ);
  }
  line = armOf(node, west);
  int off = 0;
  for (const int n : {p.town.node(1, 1), p.town.node(2, 1)})
    for (const Arm* a : w.nodes[n]->arms) {
      const double want = std::max(a == line ? 9.0 : 0.0, a->cut);
      if (std::abs(a->stopS - want) > 1e-9) off++;
    }
  CHECK(off == 0, "every stop line at the rim of the wider junction, or at the mapped line further out (%d not)", off);
  // the lanes stop there too
  {
    const Lane* in = nullptr;
    for (Lane* l : p.lanes->edgeLanes[west]->fwd)
      if (l->armTo == line) in = l;
    for (Lane* l : p.lanes->edgeLanes[west]->back)
      if (l->armTo == line) in = l;
    const Edge& e = p.edge(west);
    CHECK(in && std::abs(in->stopAt - std::max(0.0, in->len - std::max(0.0, line->stopS - (line->out ? e.cutA : e.cutB)))) < 1e-6, "the lane's stop line follows (%.2f of %.2f m)", in ? in->stopAt : -1, in ? in->len : -1);
  }
  CHECK(p.change("w", Json(width)), "as narrow as before");
  CHECK(stops() == before, "every stop line where it was");
  CHECK(p.ed->undo() && (p.settle(), true) && p.ed->undo() && (p.settle(), true) && stops() == before, "and after undo, too");
}

}  // namespace

/**
 * (R2) Roads taken away, cut, given another line, joined, junctions made one – and undone – under everybody: nobody
 * keeps a lane, a path or a road that went, and the town goes on.
 */
void actorsStructure() {
  goneUnusable = true;
  Place p;
  Traffic& traffic = *p.traffic;
  traffic.targetCount = 40;
  traffic.cyclists->target = 14;
  traffic.cyclists->staging = false;
  traffic.crowd->clock = [] { return 12.0; };
  traffic.crowd->target = 60;
  // (the player's vehicle on a street the changes leave alone, as in actorsLetGo)
  PlayerState player;
  {
    const Lane* lane = p.laneFrom(p.street(2, 2, 3, 2), 2, 2);
    PolySample s;
    lanePoint(*lane, lane->len / 2, s);
    player.x = s.x;
    player.y = s.y;
    player.z = s.z;
    player.yaw = std::atan2(-s.tx, -s.tz);
    player.length = 4.3;
    player.width = 1.8;
  }
  const auto step = [&](double seconds) {
    for (double t = 0; t < seconds; t += TDT) traffic.update(TDT, player);
  };
  step(25);
  CHECK(traffic.cars.size() > 15, "the town is busy: %zu cars", traffic.cars.size());
  Kept sum;
  const auto look = [&] {
    const Kept k = kept(p);
    sum.cars += k.cars;
    sum.cyclists += k.cyclists;
    sum.monitor += k.monitor;
  };
  int done = 0;
  const std::vector<int> streets = {p.street(1, 1, 2, 1), p.street(0, 2, 1, 2), p.street(2, 0, 2, 1), p.street(1, 2, 1, 3)};
  for (const int id : streets) {
    // taken away, back
    p.select(id);
    done += p.ed->deleteRoads() ? 1 : 0;
    p.settle();
    look();
    step(1);
    look();
    done += p.ed->undo() ? 1 : 0;
    p.settle();
    look();
    step(1);
    // cut in the middle, the second part given a limit, joined again – no step of the simulation between
    p.select(id);
    PolySample s;
    samplePolyline(p.edge(id).pl, p.edge(id).len / 2, s);
    done += p.ed->splitRoad(s.x, s.z) ? 1 : 0;
    p.settle();
    look();
    const Node* cut = p.world().nodes[p.set->firstNode];
    if (cut && cut->arms.size() == 2) done += p.ed->joinAt(cut->id) ? 1 : 0;
    p.settle();
    look();
    step(1);
    // its middle 4 m to the side
    p.select(id);
    std::vector<double> line = p.edge(id).pl.pts;
    std::vector<double> bent = {line[0], line[1], line[2], s.x + s.tz * 4, s.y, s.z - s.tx * 4, line[line.size() - 3], line[line.size() - 2], line[line.size() - 1]};
    done += p.ed->reshapeRoad(bent) ? 1 : 0;
    p.settle();
    look();
    step(1);
    while (p.ed->undo()) p.settle();
    look();
    step(1);
  }
  // two junctions made one, and back
  done += p.ed->weldNodes(p.town.node(1, 1), p.town.node(1, 2)) ? 1 : 0;
  p.settle();
  look();
  step(2);
  look();
  done += p.ed->undo() ? 1 : 0;
  p.settle();
  look();
  step(2);
  CHECK(done == 4 * 5 + 2, "every change was made (%d)", done);
  CHECK(sum.all() == 0, "%d car(s), %d cyclist(s), %d time(s) the rule monitor kept a lane or a path that was gone", sum.cars, sum.cyclists, sum.monitor);
  step(15);
  CHECK(traffic.cars.size() > 15, "and the town is busy again: %zu cars", traffic.cars.size());
  for (const TrafficCar* car : traffic.cars) CHECK(std::isfinite(car->x) && std::isfinite(car->z) && std::isfinite(car->v), "a car is somewhere");
  CHECK(static_cast<int>(p.world().allEdges.size()) == static_cast<int>(p.town.json.edges.size()), "all undone: the town's roads (%zu)", p.world().allEdges.size());
  goneUnusable = false;
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  widerJunctions();
  actorsLetGo();
  actorsStructure();
  if (failures) {
    std::printf("road_actors_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("road_actors_test: ok");
  return 0;
}
