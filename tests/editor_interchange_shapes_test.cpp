// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Interchange shapes beyond the diamond (2.6.x roads – docs/EDITOR.md 5.5 "As built (2.6.x, roads – interchange
 * shapes)"; editor/tools/interchange.h), on the test town with a road leading west out of it and a motorway drawn
 * across that road (as editor_interchange_test):
 *
 *  - the plans: a half cloverleaf has the diamond's two sides and a loop on each side, a cloverleaf two loops on each
 *    side; each loop turns right through about three quarters of a circle, starts or ends on a carriageway and on the
 *    road west; no line of a plan crosses another;
 *  - made (the cloverleaf): one step; the diamond's four slip roads and four loops (one lane, one way, 40 km/h); the
 *    road west has a junction for each loop and each side; from the town a lane leads over a loop onto the motorway;
 *    undone: as before;
 *  - the screen: the road's sheet offers "Interchange here (half cloverleaf)" and "(cloverleaf)" beside the diamond;
 *    pressed, the half cloverleaf is made.
 */
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/pick.h"
#include "editor/tools/interchange.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "town.h"
#include "townplace.h"
#include "ui/editor/roadnet.h"
#include "ui/editor/structure.h"
#include "ui/editor/texts.h"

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

/** a road of 300 m leading west from the town's junction (0, 1) – as editor_interchange_test has it */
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

/** how far a line (x, z, …) turns (radians; negative: to the right, seen from above with north up – z grows south) */
double turning(const std::vector<double>& l) {
  double sum = 0;
  for (size_t i = 0; i + 5 < l.size(); i += 2) {
    const double a = std::atan2(-(l[i + 3] - l[i + 1]), l[i + 2] - l[i]);
    const double b = std::atan2(-(l[i + 5] - l[i + 3]), l[i + 4] - l[i + 2]);
    double d = b - a;
    while (d > PI) d -= 2 * PI;
    while (d < -PI) d += 2 * PI;
    sum += d;
  }
  return sum;
}

bool crosses(const std::vector<double>& p, const std::vector<double>& q) {
  for (size_t i = 0; i + 3 < p.size(); i += 2)
    for (size_t k = 0; k + 3 < q.size(); k += 2)
      if (const LineHit h = segSeg(p[i], p[i + 1], p[i + 2], p[i + 3], q[k], q[k + 1], q[k + 2], q[k + 3]); h && h.t > 0.01 && h.t < 0.99 && h.u > 0.01 && h.u < 0.99) {
        const double x = p[i] + h.t * (p[i + 2] - p[i]), z = p[i + 1] + h.t * (p[i + 3] - p[i + 1]);
        bool end = false;
        for (const std::vector<double>* l : {&p, &q}) end = end || std::hypot(x - (*l)[0], z - (*l)[1]) < 4 || std::hypot(x - (*l)[l->size() - 2], z - (*l)[l->size() - 1]) < 4;
        if (!end) return true;
      }
  return false;
}

void plans(Place& p) {
  const World& w = p.world();
  for (const auto shape : {ed::InterchangeShape::HalfClover, ed::InterchangeShape::Clover}) {
    const bool clover = shape == ed::InterchangeShape::Clover;
    const ed::InterchangePlan plan = ed::planInterchange(w, 870, 1090, 120, shape);
    CHECK(plan.ok && plan.sides.size() == 2 && plan.loops.size() == (clover ? 4u : 2u), "%s: two sides, %zu loops (%s)", clover ? "cloverleaf" : "half cloverleaf", plan.loops.size(), plan.why.c_str());
    for (const std::vector<double>& l : plan.loops) {
      const double turn = turning(l);
      CHECK(turn < -3.5 && turn > -5.8, "a loop turns right through about three quarters of a circle (%.0f°)", turn * 180 / PI);
      // (one end on the road west – z 1100 –, the other on a carriageway – x about 850 ± its offset)
      const double z0 = l[1], z1 = l[l.size() - 1];
      CHECK(std::abs(z0 - 1100) < 1 || std::abs(z1 - 1100) < 1, "an end on the road west (%.1f, %.1f)", z0, z1);
    }
    std::vector<std::vector<double>> all = plan.sides;
    all.insert(all.end(), plan.loops.begin(), plan.loops.end());
    int crossing = 0;
    for (size_t i = 0; i < all.size(); i++)
      for (size_t k = i + 1; k < all.size(); k++) crossing += crosses(all[i], all[k]) ? 1 : 0;
    CHECK(crossing == 0, "no line crosses another (%d)", crossing);
  }
}

void made(Place& p) {
  World& w = p.world();
  std::string why;
  const size_t steps = p.ed->session.cursor;
  const size_t before = w.allEdges.size();
  CHECK(p.ed->makeInterchange(870, 1090, 2, &why), "a cloverleaf made (%s)", why.c_str());
  p.settle();
  CHECK(p.ed->session.cursor == steps + 1, "one step");
  int ramps = 0, loops = 0;
  for (const Edge* e : w.allEdges) {
    if (e->cls != MOTORWAY_LINK) continue;
    ramps++;
    CHECK(e->lanesF == 1 && e->lanesB == 0, "one lane, one way");
    loops += std::abs(e->maxF - 40) < 0.5 ? 1 : 0;
  }
  CHECK(ramps >= 8 && loops >= 4, "the diamond's slip roads and four loops (%d slip roads, %d at 40 km/h)", ramps, loops);
  // the road west: a junction for each loop and each side
  int onWest = 0;
  for (const Node* n : w.allNodes)
    if (n && !n->stub && std::abs(n->z - 1100) < 1 && n->x > 690 && n->x < 990) {
      bool link = false;
      for (const Arm* a : n->arms) link = link || a->edge->cls == MOTORWAY_LINK;
      onWest += link ? 1 : 0;
    }
  CHECK(onWest == 6, "six junctions on the road west (%d)", onWest);
  // from the town over a loop onto the motorway
  {
    const Edge* townSide = nullptr;
    for (const Edge* e : w.allEdges)
      if ((e->a->id == p.town.node(0, 1) && e->b->x < 990) || (e->b->id == p.town.node(0, 1) && e->a->x < 990)) townSide = e;
    bool viaLoop = false;
    if (townSide) {
      const LaneGraph::EdgeLanes* el = p.lanes->edgeLanes[townSide->id];
      const Lane* start = el ? (townSide->a->id == p.town.node(0, 1) ? (el->fwd.empty() ? nullptr : el->fwd[0]) : (el->back.empty() ? nullptr : el->back[0])) : nullptr;
      for (const Edge* m : w.allEdges)
        if (start && m->cls == MOTORWAY && !(m->flags & EF_BRIDGE))
          for (const Connector* c : p.lanes->route(*start, *m)) viaLoop = viaLoop || (c->to && c->to->edge->cls == MOTORWAY_LINK && std::abs(c->to->edge->maxF - 40) < 0.5);
    }
    CHECK(viaLoop, "a lane from the town over a loop onto the motorway");
  }
  CHECK(p.ed->undo(), "undo");
  p.settle();
  CHECK(w.allEdges.size() == before, "undone: as before (%zu → %zu)", before, w.allEdges.size());
}

void screen(Place& p) {
  World& w = p.world();
  const Edge* west = nullptr;
  // (the road west where it passes under the motorway's eastern side)
  for (const Edge* e : w.allEdges) {
    if (e->cls == MOTORWAY || e->cls == MOTORWAY_LINK) continue;
    PolyProjection pr;
    projectOnPolyline(e->pl, 870, 1100, pr);
    if (pr.d2 < 16) west = e;
  }
  CHECK(west, "the road west");
  if (!west) return;
  ed::RoadNetHost h;
  h.editor = p.ed.get();
  h.t = [](const std::string& key, const TrParams& params) { return ed::text(key, "en", params); };
  const dom::El into = dom::el("div");
  dom::body().append(into);
  std::string message;
  PolyProjection q;
  projectOnPolyline(west->pl, 870, 1100, q);
  PolySample s;
  samplePolyline(west->pl, q.s, s);
  const ed::Thing thing = ed::edgeThing(*west, s.x, s.y, s.z);
  ed::structureRows(into, h, thing, message);
  const dom::El half = into.querySelector(".ed-structure-interchange-half");
  CHECK(into.querySelector(".ed-structure-interchange") && half && into.querySelector(".ed-structure-interchange-clover"), "the three shapes offered");
  CHECK(half && dom::native::text(half).find("half cloverleaf") != std::string::npos, "named");
  const size_t before = w.allEdges.size();
  if (half) half.click();
  p.settle();
  int loops = 0;
  for (const Edge* e : w.allEdges) loops += e->cls == MOTORWAY_LINK && std::abs(e->maxF - 40) < 0.5 ? 1 : 0;
  CHECK(w.allEdges.size() > before && loops >= 2 && message.empty(), "pressed: a half cloverleaf (%d loops) %s", loops, message.c_str());
}

}  // namespace

int main() {
  Place p(westRoad);
  std::string why;
  p.ed->motorwayLanes = 2;
  CHECK(p.ed->addRoadWith({850, 450, 850, 1750}, "motorway", "over", &why), "a motorway drawn across the road west (%s)", why.c_str());
  p.settle();
  for (const char* key : {"ed.roads.ic.half", "ed.roads.ic.clover", "ed.roads.ic.hint", "ed.roads.ic.room"})
    for (const char* lang : {"en", "de", "fa"}) CHECK(ed::text(key, lang) != key, "%s has its text in %s", key, lang);
  plans(p);
  made(p);
  screen(p);
  if (failures) {
    std::printf("editor_interchange_shapes_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_interchange_shapes_test: all passed\n");
  return 0;
}
