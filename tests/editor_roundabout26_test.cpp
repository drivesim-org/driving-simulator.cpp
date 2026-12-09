// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A roundabout taken away (2.6.0, lane n – docs/EDITOR.md 5.5 "A roundabout"; editor/tools/turns_edit.cpp
 * `Editor::removeRoundabout`, ui/editor/junction.cpp) on the test town served as a piece of the map:
 *
 *  - a junction that is on no ring says so ('none');
 *  - the town's middle junction made a roundabout, then taken away from one of the ring's junctions: no road of a
 *    roundabout is left, one junction with the four roads stands where the middle was, it is an ordinary junction
 *    again (no CTRL_ROUNDABOUT, the roads coming in no longer give way to a ring), the roads' ends are there, the
 *    posts with 215 and the central island (grass inside the ring, made with it) are gone; the lanes lead across it and the traffic drives over it;
 *  - the patch as a game applies it at load (the chunk's own file): no ring, the junction in the middle;
 *  - undo brings the ring back, redo takes it away again;
 *  - the screen: the junction's sheet of a ring's junction offers "Take the roundabout away" – pressed through the
 *    in-memory DOM.
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "core/geom.h"
#include "editor/tools/junction.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "town.h"
#include "townplace.h"
#include "ui/editor/junction.h"
#include "ui/editor/texts.h"
#include "world/cover.h"
#include "world/worldjson.h"

using namespace fs;
using dom::El;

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

int ringRoads(Place& p) {
  int n = 0;
  for (const Edge* e : p.world().edges)
    if (e && (e->flags & EF_ROUNDABOUT)) n++;
  return n;
}

/** the junction nearest to (x, z) and how far it is */
const Node* nearest(Place& p, double x, double z, double* dist) {
  const Node* best = nullptr;
  double d = 1e9;
  for (const Node* n : p.world().nodes) {
    if (!n || n->stub || n->arms.empty()) continue;
    const double h = std::hypot(n->x - x, n->z - z);
    if (h < d) {
      d = h;
      best = n;
    }
  }
  *dist = d;
  return best;
}

int posts215(Place& p, double x, double z) {
  int n = 0;
  for (auto& entry : p.tiles->tiles)
    for (const SignPost& s : entry.second->header.signs) {
      if (std::hypot(s.x - x, s.z - z) > 60) continue;
      for (const std::string& plate : s.s) n += plate.substr(0, plate.find(':')) == "215" ? 1 : 0;
    }
  return n;
}

/** areas of grass round (x, z) – a roundabout's central island */
int islands(Place& p, double x, double z) {
  int n = 0;
  for (const patch::AreaRule& a : p.ed->areas()) {
    if (!a.rule.isObject() || !a.rule.at("cover").isString() || a.rule.at("cover").str != "grass" || !a.contains(x, z)) continue;
    bool near = true;
    for (size_t i = 0; i + 1 < a.ring.size(); i += 2) near = near && std::hypot(a.ring[i] - x, a.ring[i + 1] - z) < 20;
    n += near ? 1 : 0;
  }
  return n;
}

PlayerState nobody() {
  PlayerState p;
  p.x = 1150;
  p.y = 100;
  p.z = 1150;
  p.length = 0.6;
  p.width = 0.6;
  p.onFoot = true;
  return p;
}

/** a junction of the ring (the selected one after makeRoundabout) */
int ringJunction(Place& p) {
  for (const Edge* e : p.world().edges)
    if (e && (e->flags & EF_ROUNDABOUT)) return e->a->id;
  return -1;
}

void takenAway() {
  Place p;
  const int id = p.town.node(1, 1);
  const Node& mid = *p.world().nodes[id];
  const double cx = mid.x, cz = mid.z;
  const size_t roads = p.world().edges.count();
  std::string why;
  p.ed->selectJunction(id);
  CHECK(!p.ed->removeRoundabout(&why) && why == "none", "an ordinary junction is on no ring (%s)", why.c_str());
  CHECK(p.ed->makeRoundabout(&why), "a roundabout (%s)", why.c_str());
  p.settle();
  CHECK(ringRoads(p) == 4, "a ring of four roads (%d)", ringRoads(p));
  const int posts = posts215(p, cx, cz);
  CHECK(posts == 4, "four posts with 215 (%d)", posts);
  CHECK(islands(p, cx, cz) == 1, "its central island: grass inside the ring (%d)", islands(p, cx, cz));
  CHECK(p.tiles->coverAt(cx + 2, cz + 2) == COVER_GRASS, "the ground in the middle is grass (cover %d)", p.tiles->coverAt(cx + 2, cz + 2));
  const int on = ringJunction(p);
  CHECK(on >= 0 && p.ed->selectJunction(on), "a junction of the ring selected");
  why.clear();
  const size_t steps = p.ed->session.steps.size();
  CHECK(p.ed->removeRoundabout(&why), "taken away (%s)", why.c_str());
  p.settle();
  CHECK(p.ed->session.steps.size() == steps + 1, "one step");
  CHECK(ringRoads(p) == 0, "no road of a roundabout left (%d)", ringRoads(p));
  CHECK(p.world().edges.count() == roads, "the town's number of roads again (%zu → %zu)", roads, p.world().edges.count());
  double d = 0;
  const Node* n = nearest(p, cx, cz, &d);
  CHECK(n && d < 1.5, "a junction in the middle (%.2f m off)", d);
  if (n) {
    CHECK(n->arms.size() == 4, "the four roads meet there (%zu)", n->arms.size());
    CHECK(n->ctrl != CTRL_ROUNDABOUT, "an ordinary junction again (control %d)", n->ctrl);
    int ends = 0;
    for (const Arm* a : n->arms) {
      const Edge& e = *a->edge;
      PolySample s;
      samplePolyline(e.pl, a->out ? 0 : e.len, s);
      ends += std::hypot(s.x - cx, s.z - cz) < 1.5 ? 1 : 0;
      CHECK(!(e.flags & EF_ROUNDABOUT) && e.len > 20, "a road coming in, %.1f m", e.len);
      CHECK(a->role != ROLE_YIELD || n->ctrl == CTRL_SIGNS, "no road gives way to a ring that is gone");
    }
    CHECK(ends == 4, "each road's line ends at the junction (%d)", ends);
    // the lanes lead across it: from each road coming in, paths to the others
    int paths = 0;
    for (const Connector* c : p.lanes->pathsThrough(*n)) paths += c->from->edge != c->to->edge ? 1 : 0;
    CHECK(paths >= 8, "paths across the junction (%d)", paths);
    CHECK(p.ed->selected && p.ed->selected->kind == "node", "the junction in the middle selected");
  }
  CHECK(posts215(p, cx, cz) == 0, "the posts with 215 gone (%d)", posts215(p, cx, cz));
  CHECK(islands(p, cx, cz) == 0, "the island gone (%d)", islands(p, cx, cz));
  // the traffic drives over it
  {
    p.traffic->targetCount = 30;
    if (p.traffic->crowd) p.traffic->crowd->target = 0;
    const PlayerState player = nobody();
    int across = 0;
    for (double t = 0; t < 60; t += TDT) {
      p.signals->update(TDT);
      p.traffic->update(TDT, player);
      for (const TrafficCar* car : p.traffic->cars)
        if (car->conn && n && car->conn->node == n) across++;
    }
    CHECK(across > 0, "cars cross the junction (%d)", across);
  }
  // the patch as a game applies it at load
  {
    patch::PatchSet set;
    set.generated = BUILD;
    set.firstEdge = p.set->firstEdge;
    set.firstNode = p.set->firstNode;
    auto doc = std::make_shared<patch::PatchDoc>();
    doc->id = p.ed->session.id;
    for (size_t k = 0; k < static_cast<size_t>(p.ed->session.cursor); k++)
      for (const patch::Op& o : p.ed->session.steps[k].ops) doc->ops.push_back(o);
    doc->base = {{"", BUILD, ""}};
    set.add(doc);
    int ring = 0, middle = 0;
    for (const auto& [path, text] : p.files->files)
      if (path.rfind("w/", 0) == 0) {
        WorldChunkJson chunk;
        jsonParse(std::string(text), chunk);
        set.applyNet(chunk, path.substr(2, path.find(".json") - 2));
        for (const auto& [eid, e] : chunk.edges) ring += (e.f & EF_ROUNDABOUT) ? 1 : 0;
        for (const auto& [nid, rec] : chunk.nodes) middle += std::hypot(rec.x - cx, rec.z - cz) < 1.5 && rec.arms.size() == 4 && rec.t != CTRL_ROUNDABOUT ? 1 : 0;
      }
    CHECK(ring == 0 && middle == 1, "at load: no ring (%d), the junction in the middle (%d)", ring, middle);
  }
  CHECK(p.ed->undo(), "undo");
  p.settle();
  CHECK(ringRoads(p) == 4 && posts215(p, cx, cz) == 4, "undone: the ring again (%d roads, %d posts)", ringRoads(p), posts215(p, cx, cz));
  CHECK(p.ed->redo(), "redo");
  p.settle();
  CHECK(ringRoads(p) == 0, "redone: gone again (%d)", ringRoads(p));
}

void screen() {
  Place p;
  const int id = p.town.node(1, 1);
  ed::JunctionUiHost h;
  h.editor = p.ed.get();
  h.t = [](const std::string& key, const TrParams& params) { return ed::text(key, "en", params); };
  ed::JunctionUi ui(h);
  const El into = dom::el("div");
  dom::body().append(into);
  const auto draw = [&] {
    p.settle();
    into.replaceChildren();
    if (p.ed->selected && p.ed->selected->kind == "node") ui.inspector(into, *p.ed->selected);
  };
  p.ed->selectJunction(id);
  draw();
  CHECK(!into.querySelector(".ed-jn-unroundabout"), "an ordinary junction: nothing to take away");
  if (El b = into.querySelector(".ed-jn-ctl-roundabout")) b.click();
  draw();
  CHECK(ringRoads(p) == 4, "made a roundabout through the sheet (%d)", ringRoads(p));
  const El away = into.querySelector(".ed-jn-unroundabout");
  CHECK(away && dom::native::text(away).find("Take the roundabout away") != std::string::npos, "the ring's junction offers to take it away");
  if (away) away.click();
  draw();
  CHECK(ringRoads(p) == 0, "pressed: the ring gone (%d)", ringRoads(p));
  CHECK(!into.querySelector(".ed-jn-unroundabout") && !into.querySelector(".ed-jn-rbwhy"), "the sheet of the junction in the middle, no reason shown");
}

void texts() {
  for (const char* key : {"ed.n26.rb.remove", "ed.n26.rb.removeHint", "ed.n26.rb.no.none", "ed.n26.rb.no.open", "ed.n26.rb.no.chunk", "ed.n26.step.unroundabout"})
    CHECK(ed::text(key, "en") != key, "%s has its text", key);
}

}  // namespace

int main() {
  texts();
  plat::localStorage().removeItem(ed::SESSION_KEY);
  takenAway();
  plat::localStorage().removeItem(ed::SESSION_KEY);
  screen();
  if (failures) {
    std::printf("editor_roundabout26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_roundabout26_test: all passed\n");
  return 0;
}
