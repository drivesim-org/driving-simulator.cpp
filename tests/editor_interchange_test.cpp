// SPDX-License-Identifier: AGPL-3.0-only
/**
 * An interchange from one tap (2.5.0, lane z – docs/EDITOR.md 5.5 "as built (2.5.0, lane z)"; editor/tools/
 * interchange.h), on the test town with a road leading west out of it and a motorway drawn across that road:
 *
 *  - the plan: the crossing found from a tap near it, two sides, each a line from the carriageway before the crossing
 *    over the road west back onto the carriageway after it; none where no motorway crosses a road;
 *  - made: one step; four slip roads (one lane, one way), each side's two meeting the road west at a junction of four
 *    roads; the on-ramps end in merges, who comes on them gives way; the carriageways cut where the slip roads leave
 *    and join; the lanes lead from the town over a slip road onto the motorway, and from the motorway off it into
 *    the town; the motorway sign 330.1 at the start of each on-ramp in the same step; undone: as before.
 */
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/interchange.h"
#include "town.h"
#include "townplace.h"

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

/** a road of 300 m leading west from the town's junction (0, 1) – as newroad_test has it */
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

}  // namespace

int main() {
  Place p(westRoad);
  World& w = p.world();
  std::string why;
  // no motorway yet: nothing to make an interchange of
  CHECK(!ed::planInterchange(w, 850, 1100).ok && !p.ed->makeInterchange(850, 1100, &why) && why == "crossing", "no motorway: none (%s)", why.c_str());
  p.ed->motorwayLanes = 2;
  CHECK(p.ed->addRoadWith({850, 450, 850, 1750}, "motorway", "over", &why), "a motorway drawn across the road west (%s)", why.c_str());
  p.settle();
  const size_t before = w.allEdges.size();
  const size_t steps = p.ed->session.cursor;
  // --- the plan ---
  const ed::InterchangePlan plan = ed::planInterchange(w, 870, 1090);
  CHECK(plan.ok && plan.sides.size() == 2 && std::abs(plan.x - 850) < 1 && std::abs(plan.z - 1100) < 1, "found from a tap 22 m away: the crossing at (%.1f, %.1f), %zu sides", plan.x, plan.z, plan.sides.size());
  for (const std::vector<double>& s : plan.sides) {
    CHECK(s.size() >= 16, "a side's line");
    if (s.size() < 4) continue;
    // (from before the crossing to after it, beside the motorway, over the road west)
    const double z0 = s[1], z1 = s[s.size() - 1];
    double farthest = 0;
    for (size_t i = 0; i + 1 < s.size(); i += 2) farthest = std::max(farthest, std::abs(s[i] - 850));
    CHECK(std::abs(z1 - z0) > 400 && farthest > 40 && farthest < 160, "from %.0f to %.0f, %.0f m out at most", z0, z1, farthest);
  }
  CHECK(!ed::planInterchange(w, 1150, 1150).ok, "in the town: none");
  // --- made ---
  CHECK(p.ed->makeInterchange(870, 1090, &why), "made (%s)", why.c_str());
  p.settle();
  CHECK(p.ed->session.cursor == steps + 1, "one step");
  std::vector<const Edge*> ramps;
  for (const Edge* e : w.allEdges)
    if (e->cls == MOTORWAY_LINK) ramps.push_back(e);
  CHECK(ramps.size() == 4, "four slip roads (%zu)", ramps.size());
  int merges = 0, onWest = 0;
  std::set<int> meet;
  for (const Edge* r : ramps) {
    CHECK(r->lanesF == 1 && r->lanesB == 0 && (r->flags & EF_LINK), "one lane, one way");
    if (r->b->ctrl == CTRL_MERGE) {
      merges++;
      for (const Arm* a : r->b->arms)
        if (a->edge == r) CHECK(a->role == ROLE_YIELD, "who comes on an on-ramp gives way (%d)", a->role);
    }
    // the end on the road west: a junction of four
    for (const Node* n : {r->a, r->b})
      if (n->arms.size() == 4) {
        meet.insert(n->id);
        onWest++;
      }
  }
  CHECK(merges == 2, "two on-ramps end in merges (%d)", merges);
  CHECK(meet.size() == 2 && onWest == 4, "each side's two meet the road west at a junction of four roads (%zu junctions)", meet.size());
  CHECK(w.allEdges.size() > before + 4, "the carriageways and the road west cut (%zu → %zu roads)", before, w.allEdges.size());
  // the lanes: from the town onto the motorway, from the motorway into the town
  {
    const Edge* townSide = nullptr;
    for (const Edge* e : w.allEdges)
      if ((e->a->id == p.town.node(0, 1) && e->b->x < 990) || (e->b->id == p.town.node(0, 1) && e->a->x < 990)) townSide = e;
    const Edge* north = nullptr;
    for (const Edge* e : w.allEdges)
      if (e->cls == MOTORWAY && e->b->z < e->a->z && e->a->z < 900 && !(e->flags & EF_BRIDGE)) north = e;
    CHECK(townSide && north, "the road west at the town, a carriageway north of the crossing");
    if (townSide && north) {
      const LaneGraph::EdgeLanes* el = p.lanes->edgeLanes[townSide->id];
      const Lane* start = el ? (townSide->a->id == p.town.node(0, 1) ? (el->fwd.empty() ? nullptr : el->fwd[0]) : (el->back.empty() ? nullptr : el->back[0])) : nullptr;
      bool viaRamp = false;
      if (start)
        for (const Connector* c : p.lanes->route(*start, *north)) viaRamp = viaRamp || (c->to && c->to->edge->cls == MOTORWAY_LINK);
      CHECK(viaRamp, "from the town over a slip road onto the motorway northwards");
    }
  }
  // the signs: 330.1 at the start of the on-ramps, in the same step
  {
    const ed::Step& last = p.ed->session.steps[p.ed->session.cursor - 1];
    int signs3301 = 0;
    for (const patch::Op& o : last.ops)
      if (o.op == "add" && o.k == "sign" && o.v.at("s").isArray())
        for (const Json& c : o.v.at("s").array) signs3301 += c.asStr() == "330.1" ? 1 : 0;
    CHECK(signs3301 >= 2, "330.1 at the start of each on-ramp (%d)", signs3301);
  }
  // --- undone ---
  CHECK(p.ed->undo(), "undone");
  p.settle();
  CHECK(w.allEdges.size() == before, "as before (%zu)", w.allEdges.size());
  if (failures) {
    std::printf("editor_interchange_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_interchange_test: ok\n");
  return 0;
}
