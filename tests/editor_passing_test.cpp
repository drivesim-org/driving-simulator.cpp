// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2+1 roads (2.5.0, lane z – docs/EDITOR.md 5.5 "as built (2.5.0, lane z)"; world/types.h EF_PASSING), on the test
 * town with its junctions 600 m apart:
 *
 *  - the section model: the preset "twoPlusOne" (three lanes, two forwards), its flags (marked, edge lines, the double
 *    line, EF_PASSING – and another preset takes EF_PASSING away), offered;
 *  - the editor: `makeTwoPlusOne` on a street of 600 m – one step, two stretches of 300 m, the passing lane forwards on
 *    the first and backwards on the second; at the cut both lanes of the first lead into the one of the second; the
 *    records say EF_PASSING; undone: the street whole again; too short a street: refused;
 *  - the mesher: the arrows before the passing lane's end (Zeichen 297.1) and the double centre line;
 *  - the traffic: a car behind a slow one goes over onto the passing lane, past it, and back to the right before the
 *    passing lane ends; without someone slower ahead it stays on the right.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/section.h"
#include "editor_place.h"
#include "editor_townmap.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "town.h"
#include "world/lanes.h"
#include "worldgen/roadmesh.h"

using namespace fs;
using namespace fs::ed;
using edtest::TownMap;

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

void settle(Editor& ed) { plat::native::wait(ed.settled()); }

void model() {
  Json record = Json::makeObject();
  record.set("lf", Json(1));
  record.set("lb", Json(1));
  record.set("w", Json(6));
  record.set("lw", Json(3));
  const Section p = presetSection("twoPlusOne", sectionOf(record));
  CHECK(p.lf == 2 && p.lb == 1 && std::abs(p.laneRoom - 10.5) < 1e-9 && p.mg == 0.5, "three lanes of 3.5 m, two forwards: %d %d %.2f", p.lf, p.lb, p.laneRoom);
  const Json f = presetFlags("twoPlusOne");
  CHECK(f.at("f&8192").asNum() == 1 && f.at("f&32").asNum() == 1 && f.at("f&64").asNum() == 1 && f.at("f&128").asNum() == 1, "passing, the double line, marked, edge lines");
  CHECK(presetFlags("rural").at("f&8192").asNum() == 0, "another preset: no longer 2+1");
  const std::vector<std::string>& list = sectionPresets();
  CHECK(std::find(list.begin(), list.end(), "twoPlusOne") != list.end(), "offered");
}

/** the roads of the world with EF_PASSING, from west to east */
std::vector<Edge*> passingRoads(World& w) {
  std::vector<Edge*> out;
  for (Edge* e : w.edges)
    if (e && (e->flags & EF_PASSING)) out.push_back(e);
  std::sort(out.begin(), out.end(), [](const Edge* a, const Edge* b) { return a->pl.pts[0] + a->pl.pts[a->pl.pts.size() - 3] < b->pl.pts[0] + b->pl.pts[b->pl.pts.size() - 3]; });
  return out;
}

Lane* laneOf(LaneGraph& g, const Edge& e, int dir, int idx) {
  const LaneGraph::EdgeLanes* el = g.edgeLanes[e.id];
  if (!el) return nullptr;
  for (Lane* l : dir > 0 ? el->fwd : el->back)
    if (l->idx == idx) return l;
  return nullptr;
}

int paintOf(World& w, const Edge& e) {
  gen::TileSet ts(-200, -200, 1600, 1600, TILE);
  gen::RoadMesher mesher(w, ts, {});
  mesher.markings(e);
  return mesher.stats.paintQuads;
}

void editorAndTraffic() {
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m(nullptr, 600);
  Editor ed(m.host(&store));
  World& w = m.map->world;
  const int id = m.town.street(0, 0, 1, 0);
  Edge* e = w.edges[id];
  CHECK(e && std::abs(e->len - 600) < 1 && e->lanesF == 1 && e->lanesB == 1, "a street of 600 m, one lane a way");
  if (!e) return;
  // --- too short: a street of the town of 100 m ---
  {
    TownMap small(nullptr, 100);
    Editor e2(small.host(&store));
    e2.select(edgeThing(*small.map->world.edges[small.town.street(0, 0, 1, 0)], 50, 100, 0));
    CHECK(!e2.makeTwoPlusOne(true) && e2.session.steps.empty(), "100 m: too short");
  }
  ed.select(edgeThing(*e, 300, 100, 0));
  const size_t before = ed.session.steps.size();
  CHECK(ed.makeTwoPlusOne(true), "made 2+1");
  CHECK(ed.session.steps.size() == before + 1 && ed.session.steps.back().label == "ed.step.passing", "one step");
  settle(ed);
  std::vector<Edge*> parts = passingRoads(w);
  CHECK(parts.size() == 2, "two stretches: %zu", parts.size());
  if (parts.size() != 2) return;
  Edge& a = *parts[0];
  Edge& b = *parts[1];
  std::printf("stretches: %.1f m (%d/%d), %.1f m (%d/%d)\n", a.len, a.lanesF, a.lanesB, b.len, b.lanesF, b.lanesB);
  CHECK(std::abs(a.len - 300) < 2 && std::abs(b.len - 300) < 2, "300 m each");
  CHECK(a.lanesF == 2 && a.lanesB == 1 && b.lanesF == 1 && b.lanesB == 2, "the passing lane forwards, then backwards");
  CHECK((a.flags & EF_SOLID_CENTER) && (a.flags & EF_MARKED) && (b.flags & EF_EDGE_LINES), "the flags of the preset");
  // (the town map has no tiles: once the roads are made anew the editor cannot show them again – the record of the
  // world's road is looked at; game_passing_test sees the stretch selected)
  CHECK(edgeThing(a, 150, 100, 0).record.at("f&8192").asNum() == 1 && edgeThing(b, 450, 100, 0).record.at("f&8192").asNum() == 1, "their records say 2+1");
  // (at the cut: both forward lanes of the first lead into the one of the second, and the one backwards of the first
  // comes from the lane at the kerb of the second's two)
  LaneGraph& g = *m.lanes;
  Lane* a0 = laneOf(g, a, 1, 0);
  Lane* a1 = laneOf(g, a, 1, 1);
  Lane* b0 = laneOf(g, b, 1, 0);
  CHECK(a0 && a1 && b0, "the lanes");
  if (!a0 || !a1 || !b0) return;
  const auto leadsTo = [](const Lane* from, const Lane* to) {
    for (const Connector* c : from->out)
      if (c->to == to) return true;
    return false;
  };
  CHECK(leadsTo(a0, b0) && leadsTo(a1, b0), "two lanes into one at the cut");
  Lane* bb0 = laneOf(g, b, -1, 0);
  Lane* bb1 = laneOf(g, b, -1, 1);
  Lane* ab0 = laneOf(g, a, -1, 0);
  CHECK(bb0 && bb1 && ab0 && leadsTo(bb0, ab0) && leadsTo(bb1, ab0), "and backwards the same");
  // --- the paint: arrows before the passing lane ends ---
  {
    const int with = paintOf(w, a);
    a.flags &= ~EF_PASSING;
    const int without = paintOf(w, a);
    a.flags |= EF_PASSING;
    std::printf("paint: %d with, %d without\n", with, without);
    CHECK(with >= without + 9, "the arrows and the double line (%d against %d)", with, without);
  }
  // --- the traffic ---
  {
    Traffic traffic(w, g, *m.signals);
    traffic.targetCount = 0;
    const PlayerState player{.x = 300, .y = 100, .z = 40, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
    const auto alive = [&](const TrafficCar* c) { return c && std::find(traffic.cars.begin(), traffic.cars.end(), c) != traffic.cars.end(); };
    TrafficCar* slow = traffic.addCar(*a0, 45);
    TrafficCar* fast = traffic.addCar(*a0, 6);
    CHECK(slow && fast, "two cars on the lane at the kerb");
    if (!slow || !fast) return;
    slow->temper = 0.3;
    slow->v = 4;
    fast->temper = 1;
    fast->v = 11;
    bool onPassing = false, passed = false, rightBeforeEnd = false;
    double closest = 1e9;
    for (int step = 0; step < 30 * 60 && alive(fast) && alive(slow); step++) {
      traffic.update(1.0 / 30, player);
      if (!alive(fast) || !alive(slow)) break;
      if (fast->lane == a1) onPassing = true;
      if (fast->lane == a0 && slow->lane == a0 && fast->s > slow->s) passed = true;
      if (fast->lane == a0 && onPassing && fast->s > a0->len - 120) rightBeforeEnd = true;
      if (fast->lane && slow->lane && fast->lane == slow->lane) closest = std::min(closest, std::abs(fast->s - slow->s));
      if (fast->lane && fast->lane->edge == &b) break;
    }
    std::printf("overtaking: on the passing lane %d, ahead on the right %d, back before the end %d, closest %.1f m in one lane\n", onPassing, passed, rightBeforeEnd, closest);
    CHECK(onPassing, "the fast car went over onto the passing lane");
    CHECK(passed, "and came back in ahead of the slow one");
    CHECK(rightBeforeEnd, "before the passing lane ended");
    CHECK(closest > 4.3, "never into it (%.1f m)", closest);
  }
  {
    Traffic traffic(w, g, *m.signals);
    traffic.targetCount = 0;
    const PlayerState player{.x = 300, .y = 100, .z = 40, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
    TrafficCar* alone = traffic.addCar(*a0, 6);
    bool left = false;
    for (int step = 0; step < 30 * 25 && alone && std::find(traffic.cars.begin(), traffic.cars.end(), alone) != traffic.cars.end(); step++) {
      traffic.update(1.0 / 30, player);
      if (std::find(traffic.cars.begin(), traffic.cars.end(), alone) == traffic.cars.end()) break;
      if (alone->lane == a1) left = true;
      if (alone->lane && alone->lane->edge == &b) break;
    }
    CHECK(!left, "nobody slower ahead: it stays on the right");
  }
  // --- undone ---
  CHECK(ed.undo(), "undone");
  settle(ed);
  CHECK(passingRoads(w).empty(), "no 2+1 left");
  e = w.edges[id];
  CHECK(e && std::abs(e->len - 600) < 1 && e->lanesF == 1 && e->lanesB == 1, "the street whole again");
  edtest::forgetDevice();
}

}  // namespace

int main() {
  model();
  editorAndTraffic();
  edtest::forgetDevice();
  if (failures) {
    std::printf("editor_passing_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_passing_test: ok\n");
  return 0;
}
