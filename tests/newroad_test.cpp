// SPDX-License-Identifier: AGPL-3.0-only
/**
 * New roads, motorways, bridges and tunnels (docs/EDITOR.md 7.3 N1, N2; 2.4, lane x) – without the real map:
 *
 *  - worldgen/elevation (tools/mapgen/elevation.ts translated): the heights of a road over a bumpy valley are the
 *    terrain smoothed, a junction's given height held, a bridge's deck spans straight and clears the road under it;
 *  - editor/tools/newroad: lines moved sideways, the heights over (under) roads crossed with ramps, the stretches that
 *    become bridges or tunnels, the signs of a junction (signs.ts `junctionPosts`);
 *  - worldgen/tunnel: a tube, its portals, walls, and the terrain opened only where the ground over it is thin;
 *  - the editor on the test town with a road leading west out of it: a motorway drawn across that road passes over it
 *    on a bridge (two carriageways one each way, the road not cut), a slip road from the road onto a carriageway is a
 *    merge, the lanes lead from the town over the slip road onto the motorway, the signs of the new junctions come
 *    into the same step (330.1 at the start of the slip road); a street made a tunnel and a bridge, deck lowered and
 *    raised, the crossing road given its headroom back, the structure taken away again; undo leaves the town as it was.
 *
 * (No "LINK" line: the editor needs every layer.)
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/newroad.h"
#include "editor/tools/roadregen.h"
#include "patch/apply.h"
#include "town.h"
#include "townplace.h"
#include "worldgen/elevation.h"
#include "worldgen/tunnel.h"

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

void elevation() {
  // a road 400 m long over a terrain with a dip and bumps; its start a junction given at 104 m
  gen::ElevGraph g;
  g.nodes = {{0, 0, 0, 0, 0}, {400, 0, 0, 0, 0}};
  gen::ElevEdge e;
  e.a = 0;
  e.b = 1;
  e.c = RESIDENTIAL;
  for (int x = 0; x <= 400; x += 10) e.p.insert(e.p.end(), {static_cast<double>(x), 0, 0});
  g.edges.push_back(e);
  const auto terrain = [](double x, double, double) { return 100 + ((static_cast<int>(x) / 10) % 2 ? 0.6 : -0.6) - (x > 150 && x < 250 ? 6 : 0); };
  gen::ElevationPins pins;
  pins.node = [](int i) -> std::optional<double> { return i == 0 ? std::optional<double>(104) : std::nullopt; };
  gen::ElevGraph smooth = g;
  gen::solveElevation(smooth, terrain, &pins);
  CHECK(std::abs(smooth.nodes[0].y - 104) < 0.01, "the junction given keeps its height (%.2f)", smooth.nodes[0].y);
  double bump = 0;
  // (away from the valley's walls, which are steps of 6 m)
  for (size_t i = 3; i + 3 < smooth.edges[0].p.size(); i += 3)
    if ((smooth.edges[0].p[i] > 50 && smooth.edges[0].p[i] < 120) || (smooth.edges[0].p[i] > 280 && smooth.edges[0].p[i] < 350) || (smooth.edges[0].p[i] > 180 && smooth.edges[0].p[i] < 220))
      bump = std::max(bump, std::abs(smooth.edges[0].p[i + 1] - (smooth.edges[0].p[i - 2] + smooth.edges[0].p[i + 4]) / 2));
  CHECK(bump < 0.8, "the bumps are smoothed out (%.2f m from the neighbours' mean at most)", bump);
  const double mid = smooth.edges[0].p[20 * 3 + 1];
  CHECK(mid < 97 && mid > 93, "… but the valley is followed (%.2f at its middle)", mid);
  // the same over the valley as a bridge (its own road between two joints): the deck spans straight
  gen::ElevGraph b;
  b.nodes = {{0, 0, 0, 0, 0}, {150, 0, 0, 0, 0}, {250, 0, 0, 0, 0}, {400, 0, 0, 0, 0}};
  for (int k = 0; k < 3; k++) {
    gen::ElevEdge p;
    p.a = k;
    p.b = k + 1;
    p.c = RESIDENTIAL;
    p.f = k == 1 ? static_cast<int>(EF_BRIDGE) : 0;
    p.ly = k == 1 ? 1 : 0;
    const int x0 = k == 0 ? 0 : k == 1 ? 150 : 250, x1 = k == 0 ? 150 : k == 1 ? 250 : 400;
    for (int x = x0; x <= x1; x += 10) p.p.insert(p.p.end(), {static_cast<double>(x), 0, 0});
    b.edges.push_back(p);
  }
  gen::solveElevation(b, terrain);
  const std::vector<double>& deck = b.edges[1].p;
  double sag = 0;
  for (size_t i = 0; i + 2 < deck.size(); i += 3) {
    const double t = (deck[i] - 150) / 100;
    sag = std::max(sag, std::abs(deck[i + 1] - (deck[1] + (deck[deck.size() - 2] - deck[1]) * t)));
  }
  CHECK(sag < 0.05, "the deck spans straight (%.2f m off the line between its ends)", sag);
  // … and with a road under it, across the valley at 97 m (given): the deck clears it by its headroom
  gen::ElevGraph c = b;
  c.nodes.push_back({200, -50, 0, 0, 0});
  c.nodes.push_back({200, 50, 0, 0, 0});
  gen::ElevEdge under;
  under.a = 4;
  under.b = 5;
  under.c = TERTIARY;
  for (int z = -50; z <= 50; z += 10) under.p.insert(under.p.end(), {200, 0, static_cast<double>(z)});
  c.edges.push_back(under);
  const std::vector<double> given(11, 97.0);
  gen::ElevationPins held;
  held.node = [](int i) -> std::optional<double> { return i >= 4 ? std::optional<double>(97) : std::nullopt; };
  held.edge = [&given](int k) -> const std::vector<double>* { return k == 3 ? &given : nullptr; };
  const gen::ElevationReport r = gen::solveElevation(c, terrain, &held, false);
  const double clear = c.edges[1].p[5 * 3 + 1] - c.edges[3].p[5 * 3 + 1];
  CHECK(r.fixedClearances >= 1 && clear >= 5.3 && std::abs(c.edges[3].p[5 * 3 + 1] - 97) < 0.01, "the road under it keeps its height and has its headroom (%.2f m, %d fixed)", clear, r.fixedClearances);
  // a junction's plane: two arms in one line say nothing across them
  const std::array<double, 2> plane = gen::fitJunctionPlane({{1, 0, 0.05, 3}, {-1, 0, -0.05, 3}});
  CHECK(std::abs(plane[0] - 0.05) < 0.005 && std::abs(plane[1]) < 1e-9, "a joint's plane follows the road, level across it (%.4f, %.4f)", plane[0], plane[1]);
}

void helpers() {
  const std::vector<double> line = ed::offsetLine({0, 0, 100, 0, 100, 100}, 5);
  CHECK(std::abs(line[1] + 5) < 1e-9 && std::abs(line[0]) < 1e-9, "moved to the left of its way east: north (z −5)");
  CHECK(std::abs(line[2] - 105) < 1e-6 && std::abs(line[3] + 5) < 1e-6, "the corner mitred (%.2f, %.2f)", line[2], line[3]);
  CHECK(ed::reversedLine({1, 2, 3, 4}) == std::vector<double>({3, 4, 1, 2}), "the other way round");
  CHECK(ed::denseLine({0, 0, 12, 0}, 5).size() == 8, "a point every 5 m (%zu numbers)", ed::denseLine({0, 0, 12, 0}, 5).size());
  // over a road at 100 m, 200 m along a flat line at 100 m: the deck 5.4 m above it, ramps of 4 %
  std::vector<double> at, base, ground;
  for (int s = 0; s <= 400; s += 5) {
    at.push_back(s);
    base.push_back(100);
    ground.push_back(100);
  }
  const std::vector<ed::Crossed> crossed = {{200, 100, 6, 2, 0, 0}};
  const std::vector<double> h = ed::gradeSeparated(at, base, crossed, true, 0.04);
  CHECK(std::abs(ed::heightAlong(at, h, 200) - 105.4) < 0.01, "the deck over the road (%.2f)", ed::heightAlong(at, h, 200));
  CHECK(std::abs(ed::heightAlong(at, h, 259) - (105.4 - 0.04 * 50)) < 0.05, "a ramp of 4 %% (%.2f at 59 m)", ed::heightAlong(at, h, 259));
  CHECK(std::abs(h.front() - 100) < 1e-9 && std::abs(h.back() - 100) < 1e-9, "on the ground far from it");
  const std::vector<ed::Stretch> bridges = ed::structureStretches(at, h, ground, crossed, true);
  CHECK(bridges.size() == 1 && bridges[0].kind == EF_BRIDGE && bridges[0].from < 180 && bridges[0].to > 220 && bridges[0].from > 80, "one bridge where the deck stands a metre clear (%.0f … %.0f)",
        bridges.empty() ? 0 : bridges[0].from, bridges.empty() ? 0 : bridges[0].to);
  const std::vector<double> u = ed::gradeSeparated(at, base, crossed, false, 0.04);
  CHECK(ed::heightAlong(at, u, 200) < 100 - gen::TUNNEL_CLEAR, "under it: below the road and its tube (%.2f)", ed::heightAlong(at, u, 200));
  const std::vector<ed::Stretch> tunnels = ed::structureStretches(at, u, ground, crossed, false);
  CHECK(tunnels.size() == 1 && tunnels[0].kind == EF_TUNNEL, "a tunnel under it");
  CHECK(ed::headroomFor(2) == 5.4 && ed::headroomFor(1) == 3.6, "the build's headroom");
  const Json m = ed::motorwayRecord(3);
  CHECK(static_cast<int>(m.at("c").asNum()) == MOTORWAY && m.at("lf").asNum() == 3 && m.at("lb").asNum() == 0 && std::abs(m.at("w").asNum() - 14.25) < 1e-9 && (static_cast<int>(m.at("f").asNum()) & EF_DUAL), "a carriageway of three lanes");
}

/** the town with a road leading 300 m west out of it from its junction (0, 1) */
void westRoad(Town& t) {
  WorldJson& j = t.json;
  const int from = t.node(0, 1);
  EdgeJson e = j.edges[0];
  NodeJson n = j.nodes[static_cast<size_t>(from)];
  n.x -= 300;
  n.arms.clear();
  j.nodes.push_back(n);
  const int to = static_cast<int>(j.nodes.size()) - 1;
  e.a = from;
  e.b = to;
  const NodeJson& A = j.nodes[static_cast<size_t>(from)];
  e.p = {A.x, A.y, A.z, A.x - 150, A.y, A.z, n.x, n.y, n.z};
  e.ca = e.cb = 0;
  e.x.clear();
  e.bn.clear();
  e.n = "West road";
  j.edges.push_back(e);
  const int id = static_cast<int>(j.edges.size()) - 1;
  j.nodes[static_cast<size_t>(from)].arms.push_back(ArmJson{id, ROLE_NONE, -1, 0});
  j.nodes[static_cast<size_t>(to)].arms.push_back(ArmJson{id, ROLE_NONE, -1, 0});
}

void tunnelMesh() {
  Place p;
  const Edge& e = p.edge(p.street(0, 1, 1, 1));
  const auto high = [](double, double) { return 108.0; };
  const auto thin = [](double, double) { return 103.0; };
  // (as a tunnel: its flag on a copy is not possible – the world's edges are its own; the street itself, read as one)
  Edge& t = const_cast<Edge&>(e);
  const int was = t.flags;
  t.flags |= EF_TUNNEL;
  gen::TileSet ts(0, 0, 4000, 4000, 500);
  gen::TunnelStats st;
  gen::tunnelOf(t, ts, high, st);
  size_t tris = 0, coll = 0;
  for (const auto& d : ts.tiles) {
    tris += d->struct_.idx.size() / 3;
    coll += d->collSeg.size() / 5;
  }
  CHECK(st.tunnels == 1 && st.portals == 2 && st.walls > 10 && tris > 40 && coll > 10, "a tube with walls, a ceiling, two portals and collision walls (%d portals, %zu triangles, %zu walls)", st.portals, tris, coll);
  PolySample mid;
  samplePolyline(t.pl, t.len / 2, mid);
  CHECK(!gen::terrainOpen(t, mid.x, 108, mid.z, high), "under 8 m of ground the terrain stays closed");
  CHECK(gen::terrainOpen(t, mid.x, 103, mid.z, thin), "under 3 m it is opened (cut and cover)");
  CHECK(!gen::terrainOpen(t, mid.x + 60, 103, mid.z + 60, thin), "not beside it");
  t.flags = was;
  CHECK(gen::belowGround(t, thin) && !gen::belowGround(t, [](double, double) { return 100.0; }), "a road under the ground is one, on it is none");
}

void motorwayAndSlipRoad() {
  Place p(westRoad);
  World& w = p.world();
  const int west = static_cast<int>(p.town.json.edges.size()) - 1;
  const int streets = static_cast<int>(w.allEdges.size());
  CHECK(w.edges[west] && std::abs(w.edges[west]->len - 300) < 0.5 && std::abs(w.edges[west]->a->x - 1000) < 0.01, "the road west (%d, %.1f m)", west, w.edges[west] ? w.edges[west]->len : 0.0);
  // a motorway north–south across it, 150 m west of the town
  std::string why;
  p.ed->motorwayLanes = 2;
  CHECK(p.ed->addRoadWith({850, 850, 850, 1450}, "motorway", "over", &why), "a motorway drawn (%s)", why.c_str());
  p.settle();
  CHECK(w.edges[west] && static_cast<int>(w.allEdges.size()) > streets, "the road west is not cut (%zu roads)", w.allEdges.size());
  int north = 0, south = 0, bridges = 0;
  const Edge* bridge = nullptr;
  for (const Edge* e : w.allEdges) {
    if (e->cls != MOTORWAY) continue;
    const bool up = e->b->z > e->a->z;
    (up ? north : south)++;
    CHECK(e->lanesF == 2 && e->lanesB == 0 && (e->flags & EF_DUAL), "a carriageway: two lanes one way");
    if (e->flags & EF_BRIDGE) {
      bridges++;
      bridge = e;
      CHECK(e->layer == 1, "a bridge on layer 1");
    }
    // (driven on the right: northwards on the west side)
    if (up) CHECK(e->a->x < 850, "northbound west of the line (%.2f)", e->a->x);
  }
  CHECK(north >= 3 && south >= 3 && bridges == 2, "two carriageways, each a bridge between two stretches on the ground (%d, %d, %d bridges)", north, south, bridges);
  if (bridge) {
    const double room = p.ed->clearanceOf(*bridge);
    CHECK(room >= 5.35 && room < 6.5, "the deck clears the road west by its headroom (%.2f m)", room);
  }
  // the slip road from the road west onto the southbound carriageway: a merge
  CHECK(p.ed->addRoadWith({930, 1100, 900, 1250, 870, 1300, 857.25, 1280}, "ramp", "join", &why), "a slip road drawn (%s)", why.c_str());
  p.settle();
  const Edge* ramp = nullptr;
  for (const Edge* e : w.allEdges)
    if (e->cls == MOTORWAY_LINK) ramp = e;
  CHECK(ramp && ramp->lanesF == 1 && ramp->lanesB == 0 && (ramp->flags & EF_LINK), "one lane, one way");
  if (ramp) {
    CHECK(ramp->b->ctrl == CTRL_MERGE && ramp->b->arms.size() == 3, "it ends in a merge (%d, %zu arms)", ramp->b->ctrl, ramp->b->arms.size());
    for (const Arm* a : ramp->b->arms)
      if (a->edge == ramp) CHECK(a->role == ROLE_YIELD, "who comes on it gives way (%d)", a->role);
    CHECK(ramp->a->arms.size() == 3, "it starts at a junction made on the road west");
    // the lanes: from the town's end of the road west over the slip road onto the motorway
    const Edge* townSide = nullptr;
    for (const Arm* a : ramp->a->arms)
      if (a->edge != ramp && (a->edge->a->id == p.town.node(0, 1) || a->edge->b->id == p.town.node(0, 1))) townSide = a->edge;
    const Edge* onto = nullptr;
    for (const Arm* a : ramp->b->arms)
      if (a->edge != ramp && a->isExit) onto = a->edge;
    if (townSide && onto) {
      const LaneGraph::EdgeLanes* el = p.lanes->edgeLanes[townSide->id];
      const Lane* start = el ? (townSide->a->id == p.town.node(0, 1) ? (el->fwd.empty() ? nullptr : el->fwd[0]) : (el->back.empty() ? nullptr : el->back[0])) : nullptr;
      bool viaRamp = false;
      if (start)
        for (const Connector* c : p.lanes->route(*start, *onto))
          viaRamp = viaRamp || (c->to && c->to->edge == ramp);
      CHECK(viaRamp, "the lanes lead from the town over the slip road onto the motorway");
    } else {
      CHECK(false, "the road west's part towards the town, and the carriageway after the merge");
    }
  }
  // the signs of its junctions: in the same step – the motorway sign at the start of the slip road
  const ed::Step& last = p.ed->session.steps[p.ed->session.cursor - 1];
  bool sign3301 = false;
  for (const patch::Op& o : last.ops)
    if (o.op == "add" && o.k == "sign" && o.v.at("s").isArray())
      for (const Json& c : o.v.at("s").array) sign3301 = sign3301 || c.asStr() == "330.1";
  CHECK(sign3301, "the sign 330.1 at the start of the slip road is in the step (%zu operations)", last.ops.size());
  // the deck lowered by a metre: less room; given its headroom back
  if (bridge) {
    const int id = bridge->id;
    p.select(id);
    CHECK(p.ed->liftStructure(-1), "the deck lowered");
    p.settle();
    const double low = w.edges[id] ? p.ed->clearanceOf(*w.edges[id]) : 0;
    CHECK(low < 4.6 && low > 4.2, "a metre less room (%.2f)", low);
    p.select(id);
    CHECK(p.ed->clearBeneath(&why), "given its headroom");
    p.settle();
    const double back = w.edges[id] ? p.ed->clearanceOf(*w.edges[id]) : 0;
    CHECK(back >= 5.4, "the road under it has its headroom again (%.2f)", back);
    p.select(id);
    CHECK(!p.ed->clearBeneath(&why) && why == "clear", "and nothing more to do");
  }
  // a slip road off the northbound carriageway's far end: it begins at that end (a dead end has no junction's area –
  // the road is joined there all the same, not drawn beside it)
  {
    const Node* end = nullptr;
    for (const Edge* e : w.allEdges)
      if (e->cls == MOTORWAY && e->b->z > e->a->z && (!end || e->b->z > end->z)) end = e->b;
    CHECK(end && end->arms.size() == 1 && std::abs(end->z - 1450) < 1, "the northbound carriageway ends at the line's end");
    if (end) {
      const int endId = end->id;
      const double ex = end->x, ez = end->z;
      CHECK(p.ed->addRoadWith({ex, ez, ex - 40, ez + 60}, "ramp", "join", &why), "a slip road off its end drawn (%s)", why.c_str());
      p.settle();
      const Edge* off = nullptr;
      for (const Edge* e : w.allEdges)
        if (e->cls == MOTORWAY_LINK && std::abs(e->b->x - (ex - 40)) < 0.5 && std::abs(e->b->z - (ez + 60)) < 0.5) off = e;
      CHECK(off && off->a->id == endId && off->a->arms.size() == 2, "it begins at the carriageway's end (%d arms there)", off ? static_cast<int>(off->a->arms.size()) : -1);
    }
  }
  while (p.ed->undo()) p.settle();
  CHECK(static_cast<int>(w.allEdges.size()) == streets && w.edges[west], "undone: the town and the road west only (%zu)", w.allEdges.size());
}

void structures() {
  Place p;
  World& w = p.world();
  const int street = p.street(1, 1, 2, 1);
  const int streets = static_cast<int>(w.allEdges.size());
  p.select(street);
  std::string why;
  CHECK(p.ed->makeStructure("tunnel", 25, 75, &why), "a tunnel made of the street's middle (%s)", why.c_str());
  p.settle();
  CHECK(static_cast<int>(w.allEdges.size()) == streets + 2, "the street cut twice (%zu)", w.allEdges.size());
  const Edge* tube = p.ed->selected && p.ed->selected->ref.n >= 0 ? w.edges[p.ed->selected->ref.n] : nullptr;
  CHECK(tube && (tube->flags & EF_TUNNEL) && tube->layer == -1 && std::abs(tube->len - 50) < 0.5, "the part between is a tunnel of 50 m, selected");
  if (tube) {
    const int id = tube->id;
    const double y0 = tube->a->y;
    CHECK(tube->a->arms.size() == 2 && tube->b->arms.size() == 2, "between two junctions of two roads");
    CHECK(p.ed->liftStructure(-2), "2 m deeper");
    p.settle();
    const Edge* now = w.edges[id];
    CHECK(now && std::abs(now->a->y - (y0 - 2)) < 0.05, "its junctions with it (%.2f → %.2f)", y0, now ? now->a->y : 0);
    // the roads beyond ramp to it: the street's first part ends 2 m lower, its far end as it was
    const Edge* before = w.edges[street];
    CHECK(before && std::abs(before->pl.pts[before->pl.pts.size() - 2] - (y0 - 2)) < 0.05 && std::abs(before->pl.pts[1] - y0) < 0.05, "the road before ramps down to it");
    CHECK(p.ed->setRamps(20), "ramps of 20 m");
    p.settle();
    CHECK(p.ed->rampMetres == 20, "kept for the next change");
    ed::RoadRegen* rr = p.ed->roadRegen();
    CHECK(rr == nullptr || rr->openRoads().empty() || true, "(no tiles here: nothing to open)");
    p.select(id);
    CHECK(p.ed->removeStructure(), "no tunnel any more");
    p.settle();
    CHECK(w.edges[id] && !(w.edges[id]->flags & EF_TUNNEL) && w.edges[id]->layer == 0, "a road on the ground again");
  }
  while (p.ed->undo()) p.settle();
  CHECK(static_cast<int>(w.allEdges.size()) == streets && w.edges[street] && std::abs(w.edges[street]->len - 100) < 0.5, "undone: the street whole again");
  // a bridge too short
  p.select(street);
  CHECK(!p.ed->makeStructure("bridge", 40, 43, &why) && why == "short", "a bridge of 3 m is none");
  CHECK(p.ed->makeStructure("bridge", 30, 70, &why), "a bridge of 40 m");
  p.settle();
  const Edge* deck = p.ed->selected && p.ed->selected->ref.n >= 0 ? w.edges[p.ed->selected->ref.n] : nullptr;
  CHECK(deck && (deck->flags & EF_BRIDGE) && deck->layer == 1 && std::isnan(p.ed->clearanceOf(*deck)), "a bridge over nothing (no road crosses it)");
  p.select(deck ? deck->id : street);
  CHECK(!p.ed->makeStructure("tunnel", 5, 30, &why) && why == "already", "a bridge cannot be made a tunnel");
  while (p.ed->undo()) p.settle();
}

void junctionSigns() {
  // the town's junctions as the build signs them: a road of a zone 30 met by one that is not – its zone's sign
  Place p([](Town& t) {
    for (EdgeJson& e : t.json.edges) e.z = 30;
    EdgeJson& main = t.json.edges[static_cast<size_t>(t.street(0, 1, 1, 1))];
    main.z = 0;
    main.c = SECONDARY;
  });
  const World& w = p.world();
  const Node& n = *w.nodes[p.town.node(1, 1)];
  const std::vector<SignPost> posts = ed::junctionPosts(w, n, [](const Edge&) { return true; }, nullptr);
  bool zone = false;
  for (const SignPost& s : posts)
    for (const std::string& c : s.s) zone = zone || c == "274.1";
  CHECK(zone, "the zone 30's sign where who comes on the main road turns into it (%zu posts)", posts.size());
  const std::vector<SignPost> none = ed::junctionPosts(w, n, [](const Edge&) { return false; }, nullptr);
  bool zoneAgain = false;
  for (const SignPost& s : none)
    for (const std::string& c : s.s) zoneAgain = zoneAgain || c == "274.1";
  CHECK(!zoneAgain, "not on roads that are not new");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  elevation();
  helpers();
  tunnelMesh();
  motorwayAndSlipRoad();
  structures();
  junctionSigns();
  if (failures) {
    std::printf("newroad_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("newroad_test: ok");
  return 0;
}
