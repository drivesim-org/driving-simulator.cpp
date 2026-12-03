// SPDX-License-Identifier: AGPL-3.0-only
// LINK: world core platform geo
/**
 * The changes of an editor's patch in the route planner's network (world/routeoverlay.h,
 * docs/EDITOR.md 6.2): a closed road is driven round, a road opened in its other direction is
 * driven along, a way taken back is what it was to the last number, a road a patch made gets
 * a number after the map's own and is found by the planner – and a road changed in the world
 * (World::replaceBegin / replaceEnd) gives the network what a network made anew would have.
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "town.h"
#include "world/lanes.h"
#include "world/routegraph.h"
#include "world/routeoverlay.h"
#include "world/worldjson.h"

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

bool has(const std::optional<std::vector<int>>& ways, int edge) {
  if (!ways) return false;
  for (int w : *ways)
    if ((w >> 1) == edge) return true;
  return false;
}

/** everything of a graph as text */
std::string text(const RouteGraph& g) {
  std::string out;
  char buf[160];
  for (size_t w = 0; w < static_cast<size_t>(g.n); w++) {
    std::snprintf(buf, sizeof buf, "%zu len %.2f secs %.3f kind %d cls %d no %d (%.0f %.0f)-(%.0f %.0f):", w, g.len[w], g.secs[w], g.kind[w], g.cls[w], g.no.empty() ? 0 : g.no[w], g.x0[w], g.z0[w], g.x1[w],
                  g.z1[w]);
    out += buf;
    for (uint32_t k = g.first[w]; k < g.first[w + 1]; k++) {
      std::snprintf(buf, sizeof buf, " %u/%d/%.2f", g.to[k], g.turn[k], g.across[k]);
      out += buf;
    }
    out += " <-";
    for (uint32_t k = g.firstIn[w]; k < g.firstIn[w + 1]; k++) {
      std::snprintf(buf, sizeof buf, " %u@%u", g.from[k], g.inTurn[k]);
      out += buf;
    }
    out += "\n";
  }
  return out;
}

/** the record of a street of the town as a piece of the map holds it, with the junctions at its ends */
WorldChunkJson pieceOf(const Town& town, int edge, const std::function<void(EdgeJson&)>& change) {
  WorldChunkJson put;
  EdgeJson e = town.json.edges[static_cast<size_t>(edge)];
  change(e);
  put.edges.push_back({edge, e});
  for (int n : {e.a, e.b}) put.nodes.push_back({n, town.json.nodes[static_cast<size_t>(n)]});
  return put;
}

void closedAndBack() {
  Town town = makeTown();
  RouteGraph g = routeGraphOf(*town.lanes);
  const std::string before = text(g);
  RouteOverlay overlay(g);
  // along the first row: from the street (0,0)-(1,0) to the street (2,0)-(3,0), straight through (1,0)-(2,0)
  const int from = town.street(0, 0, 1, 0), mid = town.street(1, 0, 2, 0), to = town.street(2, 0, 3, 0);
  const int start = from * 2 + (town.json.edges[static_cast<size_t>(from)].a == town.node(0, 0) ? 0 : 1);
  std::optional<std::vector<int>> way = quickestToEdge(g, start, to);
  CHECK(way && has(way, mid), "the straight way leads through the street in the middle");
  overlay.closeEdge(mid);
  overlay.flush();
  CHECK(g.len[static_cast<size_t>(mid) * 2] == 0 && g.len[static_cast<size_t>(mid) * 2 + 1] == 0 && overlay.has(mid) && overlay.count() == 1, "closed: not to be driven");
  way = quickestToEdge(g, start, to);
  CHECK(way && !has(way, mid) && way->size() > 2, "the way leads round it (%zu ways)", way ? way->size() : 0);
  overlay.restore(mid * 2);
  overlay.restore(mid * 2 + 1);
  overlay.flush();
  CHECK(text(g) == before && !overlay.has(mid), "taken back: the network is what it was");

  // shut to lorries only: a car drives through, a lorry goes round
  WayRecord r = overlay.record(mid * 2);
  r.no = NO_HGV;
  overlay.put(mid * 2, r);
  r = overlay.record(mid * 2 + 1);
  r.no = NO_HGV;
  overlay.put(mid * 2 + 1, r);
  CHECK(!overlay.flush(), "no turn changed: the lists of turns are not made anew");
  routeFor.noUse = NO_ALL | NO_MOTOR;
  CHECK(has(quickestToEdge(g, start, to), mid), "a car drives through");
  routeFor.noUse = NO_ALL | NO_MOTOR | NO_HGV;
  way = quickestToEdge(g, start, to);
  CHECK(way && !has(way, mid), "a lorry goes round");
  routeFor.noUse = 0;
}

void newRoad() {
  // a town whose street in the middle of the first row is missing: the overlay adds it as a road of a patch
  TownOptions o;
  o.missing = {{1, 0, 2, 0}};
  Town town = makeTown(o);
  RouteGraph g = routeGraphOf(*town.lanes);
  RouteOverlay overlay(g);
  const int from = town.street(0, 0, 1, 0), to = town.street(2, 0, 3, 0);
  const int start = from * 2 + (town.json.edges[static_cast<size_t>(from)].a == town.node(0, 0) ? 0 : 1);
  const int goal = to * 2 + (town.json.edges[static_cast<size_t>(to)].a == town.node(2, 0) ? 0 : 1);
  const std::optional<TimedRoute> round = quickestTimed(g, start, goal);
  CHECK(round && round->ways.size() >= 3, "without the street: a way round");
  const int base = overlay.baseWays();
  const int made = overlay.appendEdge();
  CHECK(made * 2 == base && g.n == base + 2 && overlay.baseWays() == base, "the new road has the first number after the map's own (%d)", made);
  WayRecord r;
  r.len = 100;
  r.secs = 100 / (50 / 3.6);
  r.cls = RESIDENTIAL;
  r.x0 = 100;
  r.x1 = 200;
  r.turnsKnown = true;
  r.turns = {WayTurn{static_cast<uint32_t>(goal), TURN_STRAIGHT, 8}};
  overlay.put(made * 2, r);
  // (and the street before it turns into it)
  WayRecord in = overlay.record(start);
  in.turns.push_back(WayTurn{static_cast<uint32_t>(made * 2), TURN_STRAIGHT, 8});
  overlay.put(start, in);
  CHECK(overlay.flush(), "the turns were made anew");
  const std::optional<TimedRoute> over = quickestTimed(g, start, goal);
  CHECK(over && over->ways.size() == 2 && over->ways[0] == made * 2 && over->secs < round->secs, "the way leads over the new road (%zu ways, %.0f s against %.0f s)", over ? over->ways.size() : 0,
        over ? over->secs : 0, round ? round->secs : 0);
  CHECK(g.firstIn.size() == static_cast<size_t>(g.n) + 1 && g.first.size() == static_cast<size_t>(g.n) + 1 && g.from.size() == g.to.size(), "the lists hold together");
}

void followsTheWorld() {
  // a one-way street opened in both directions, a limit, a closure: the network after the change of the
  // world is the network of a town made that way at once
  TownOptions o;
  o.oneWay = {{1, 0, 2, 0}};
  Town town = makeTown(o);
  RouteGraph g = routeGraphOf(*town.lanes);
  RouteOverlay overlay(g);
  const int mid = town.street(1, 0, 2, 0);
  const int back = mid * 2 + (town.json.edges[static_cast<size_t>(mid)].lf > 0 ? 1 : 0);
  CHECK(g.len[static_cast<size_t>(back)] == 0, "one way: not to be driven the other way");
  const auto change = [&](const std::function<void(EdgeJson&)>& how) {
    const WorldChunkJson put = pieceOf(town, mid, how);
    const WorldChange gone = town.world->replaceBegin(put);
    for (Node* n : gone.nodes) town.lanes->removeNode(*n);
    for (Edge* e : gone.edges) town.lanes->removeEdge(*e);
    const WorldChange came = town.world->replaceEnd();
    for (Edge* e : came.edges) town.lanes->addEdge(*e);
    for (Node* n : came.nodes) town.lanes->completeNode(*n);
    for (Edge* e : came.edges) overlay.follow(*town.lanes, *e);
    overlay.flush();
  };
  change([](EdgeJson& e) {
    e.lf = e.lb = 1;
    e.mf = e.mb = 30;
  });
  Town both = makeTown();
  both.json.edges[static_cast<size_t>(mid)].mf = both.json.edges[static_cast<size_t>(mid)].mb = 30;
  World world2(both.json);
  LaneGraph lanes2(world2);
  const RouteGraph want = routeGraphOf(lanes2);
  CHECK(g.len[static_cast<size_t>(back)] > 0, "both ways now");
  CHECK(std::abs(g.secs[static_cast<size_t>(back)] - want.secs[static_cast<size_t>(back)]) < 1e-3 && std::abs(g.secs[static_cast<size_t>(back)] - 100 / (30 / 3.6)) < 0.5, "at its new limit (%.2f s)",
        g.secs[static_cast<size_t>(back)]);
  // (the same turns, whatever their order in the lists)
  const auto turns = [](const RouteGraph& graph) {
    std::vector<std::string> out;
    for (size_t w = 0; w < static_cast<size_t>(graph.n); w++)
      for (uint32_t k = graph.first[w]; k < graph.first[w + 1]; k++) out.push_back(std::to_string(w) + ">" + std::to_string(graph.to[k]) + ":" + std::to_string(graph.turn[k]));
    std::sort(out.begin(), out.end());
    return out;
  };
  CHECK(turns(g) == turns(want), "the turns are those of a town made that way (%zu, %zu)", turns(g).size(), turns(want).size());
  for (size_t w = 0; w < static_cast<size_t>(g.n); w++)
    if (std::abs(g.len[w] - want.len[w]) > 1e-3 || g.kind[w] != want.kind[w]) CHECK(false, "way %zu: len %.2f / %.2f kind %d / %d", w, g.len[w], want.len[w], g.kind[w], want.kind[w]);

  // closed by a patch: no way through, but it can be the goal
  change([](EdgeJson& e) {
    e.lf = e.lb = 1;
    e.no = NO_ALL;
  });
  const int from = town.street(0, 0, 1, 0), to = town.street(2, 0, 3, 0);
  const int start = from * 2 + (town.json.edges[static_cast<size_t>(from)].a == town.node(0, 0) ? 0 : 1);
  std::optional<std::vector<int>> way = quickestToEdge(g, start, to);
  CHECK(way && !has(way, mid), "closed: the way leads round");
  CHECK((g.kind[static_cast<size_t>(mid) * 2] & RG_NO_ENTRY) != 0 && g.no[static_cast<size_t>(mid) * 2] == NO_ALL, "the network says why");
  CHECK(quickestToEdge(g, start, mid).has_value(), "the closed road itself can still be driven to");
  // … and the lanes' own planner does not lead through it either
  const Lane* lane = town.lanes->edgeLanes[from]->fwd.empty() ? town.lanes->edgeLanes[from]->back[0] : town.lanes->edgeLanes[from]->fwd[0];
  if ((lane->dir > 0 ? 0 : 1) != (start & 1)) lane = town.lanes->edgeLanes[from]->back[0];
  const std::vector<Connector*> path = town.lanes->route(*lane, *town.world->edges[to]);
  bool through = false;
  for (const Connector* c : path) through = through || c->to->edge->id == mid;
  CHECK(!path.empty() && !through, "the lanes' planner leads round it too (%zu junctions)", path.size());
  CHECK(!LaneGraph::drivable(*town.world->edges[mid], true), "no traffic on it");
}

}  // namespace

int main() {
  closedAndBack();
  newRoad();
  followsTheWorld();
  if (failures) {
    std::printf("routeoverlay_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("routeoverlay_test: ok");
  return 0;
}
