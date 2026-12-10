// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The roads lane of 2.6.x (docs/EDITOR.md 5.5 "As built (2.6.x, roads)") on the test town served as a piece of the map:
 *
 *  - a roundabout of two lanes with splitter islands (`Editor::makeRoundabout(2, true)`): eight roads of the ring, two
 *    lanes each and 8 m wide; each road coming in ends at a fork, its two halves one-way – the way in from the fork
 *    to the ring, the way out from the ring to it; grass between them (an area each) and 222 at the nose; the traffic
 *    drives round it, on both lanes; the patch as a game applies it at load; taken away again (`removeRoundabout`):
 *    one junction of the four roads in the middle, no half, no island left; undo / redo;
 *  - the screen: "Two lanes" and "Splitter islands" pressed before "Roundabout" in the junction's sheet.
 */
#include <cmath>
#include <cstdio>
#include <set>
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

int ringRoads(Place& p, int lanes = 0) {
  int n = 0;
  for (const Edge* e : p.world().edges)
    if (e && (e->flags & EF_ROUNDABOUT) && (lanes == 0 || e->lanesF == lanes)) n++;
  return n;
}

/** one-way roads that are not the ring's but end at one of its junctions: the splitters' halves */
int halves(Place& p, int* in = nullptr) {
  int n = 0, ins = 0;
  for (const Edge* e : p.world().edges) {
    if (!e || (e->flags & EF_ROUNDABOUT) || (e->lanesF > 0 && e->lanesB > 0)) continue;
    const auto onRing = [](const Node* x) {
      if (!x) return false;
      for (const Arm* a : x->arms)
        if (a->edge && (a->edge->flags & EF_ROUNDABOUT)) return true;
      return false;
    };
    if (onRing(e->b) && !onRing(e->a)) ins++;
    if (onRing(e->a) || onRing(e->b)) n++;
  }
  if (in) *in = ins;
  return n;
}

int grass(Place& p, double x, double z, double within) {
  int n = 0;
  for (const patch::AreaRule& a : p.ed->areas()) {
    if (!a.rule.isObject() || !a.rule.at("cover").isString() || a.rule.at("cover").str != "grass") continue;
    bool near = a.ring.size() >= 6;
    for (size_t i = 0; i + 1 < a.ring.size(); i += 2) near = near && std::hypot(a.ring[i] - x, a.ring[i + 1] - z) < within;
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

int ringJunction(Place& p) {
  for (const Edge* e : p.world().edges)
    if (e && (e->flags & EF_ROUNDABOUT)) return e->a->id;
  return -1;
}

void twoLanesAndSplitters() {
  Place p;
  const int id = p.town.node(1, 1);
  const Node& mid = *p.world().nodes[id];
  const double cx = mid.x, cz = mid.z;
  const size_t roads = p.world().edges.count();
  std::string why;
  p.ed->selectJunction(id);
  CHECK(p.ed->makeRoundabout(2, true, &why), "a roundabout of two lanes with splitter islands (%s)", why.c_str());
  p.settle();
  CHECK(ringRoads(p) == 8 && ringRoads(p, 2) == 8, "a ring of eight roads, two lanes each (%d, %d of two)", ringRoads(p), ringRoads(p, 2));
  for (const Edge* e : p.world().edges)
    if (e && (e->flags & EF_ROUNDABOUT)) CHECK(std::abs(e->width - 8) < 0.01 && e->lanesB == 0, "8 m wide, one-way (%.2f)", e->width);
  int ins = 0;
  CHECK(halves(p, &ins) == 8 && ins == 4, "each road comes in by two halves (%d halves, %d ways in)", halves(p), ins);
  // the forks: where each road coming in now ends, 16 m and more out from the ring's outer edge
  int forks = 0;
  for (const Node* n : p.world().nodes) {
    if (!n || n->arms.size() != 3) continue;
    int one = 0, two = 0;
    for (const Arm* a : n->arms) (a->edge->lanesB > 0 && a->edge->lanesF > 0 ? two : one)++;
    if (one == 2 && two == 1 && std::hypot(n->x - cx, n->z - cz) > 30) forks++;
  }
  CHECK(forks == 4, "four forks (%d)", forks);
  CHECK(grass(p, cx, cz, 45) == 5, "the central island and four splitter islands (%d)", grass(p, cx, cz, 45));
  int nose = 0, posts = 0;
  for (const patch::Op& o : p.ed->session.steps.back().ops)
    if (o.op == "add" && o.k == "sign") {
      const auto& s = o.v.at("s").array;
      nose += s.size() == 1 && s[0].str == "222" ? 1 : 0;
      posts += s.size() == 2 && s[1].str == "215" ? 1 : 0;
    }
  CHECK(nose == 4 && posts == 4, "222 at each nose (%d), 205 / 215 at each way in (%d)", nose, posts);
  // the islands lie clear of the roads: no island's corner on a carriageway
  {
    int onRoad = 0;
    for (const patch::AreaRule& a : p.ed->areas())
      for (size_t i = 0; i + 1 < a.ring.size(); i += 2)
        for (const Edge* e : p.world().edges) {
          if (!e) continue;
          PolyProjection q;
          projectOnPolyline(e->pl, a.ring[i], a.ring[i + 1], q);
          onRoad += std::sqrt(q.d2) < e->width / 2 - 0.05 ? 1 : 0;
        }
    CHECK(onRoad == 0, "no island's corner on a carriageway (%d)", onRoad);
  }
  // the traffic drives round it, on both lanes
  {
    p.traffic->targetCount = 40;
    if (p.traffic->crowd) p.traffic->crowd->target = 0;
    const PlayerState player = nobody();
    std::set<int> laneIdx;
    int onHalf = 0;
    for (double t = 0; t < 120; t += TDT) {
      p.signals->update(TDT);
      p.traffic->update(TDT, player);
      for (const TrafficCar* car : p.traffic->cars) {
        if (!car->lane || !car->lane->edge) continue;
        const Edge* e = car->lane->edge;
        if (e->flags & EF_ROUNDABOUT) laneIdx.insert(car->lane->idx);
        else if (e->lanesB == 0 && std::hypot(e->pl.pts[0] - cx, e->pl.pts[2] - cz) < 45) onHalf++;
      }
    }
    CHECK(laneIdx.size() == 2, "cars on both lanes of the ring (%zu)", laneIdx.size());
    CHECK(onHalf > 0, "cars on the splitters' halves (%d)", onHalf);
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
    int ring = 0, oneWay = 0;
    for (const auto& [path, text] : p.files->files)
      if (path.rfind("w/", 0) == 0) {
        WorldChunkJson chunk;
        jsonParse(std::string(text), chunk);
        set.applyNet(chunk, path.substr(2, path.find(".json") - 2));
        for (const auto& [eid, e] : chunk.edges) {
          ring += (e.f & EF_ROUNDABOUT) && e.lf == 2 ? 1 : 0;
          oneWay += !(e.f & EF_ROUNDABOUT) && e.lb == 0 && e.lf >= 1 ? 1 : 0;
        }
      }
    CHECK(ring == 8 && oneWay >= 8, "at load: the ring of two lanes (%d), the halves (%d)", ring, oneWay);
  }
  // taken away: one junction again, the islands and halves with it
  const int on = ringJunction(p);
  CHECK(on >= 0 && p.ed->selectJunction(on), "a junction of the ring selected");
  why.clear();
  CHECK(p.ed->removeRoundabout(&why), "taken away (%s)", why.c_str());
  p.settle();
  CHECK(ringRoads(p) == 0 && halves(p) == 0, "no ring, no half left (%d, %d)", ringRoads(p), halves(p));
  CHECK(p.world().edges.count() == roads, "the town's number of roads again (%zu → %zu)", roads, p.world().edges.count());
  CHECK(grass(p, cx, cz, 45) == 0, "no island left (%d)", grass(p, cx, cz, 45));
  const Node* n = nullptr;
  for (const Node* x : p.world().nodes)
    if (x && !x->stub && std::hypot(x->x - cx, x->z - cz) < 1.5) n = x;
  CHECK(n && n->arms.size() == 4 && n->ctrl != CTRL_ROUNDABOUT, "one junction of the four roads in the middle (%zu)", n ? n->arms.size() : 0);
  CHECK(p.ed->undo(), "undo");
  p.settle();
  CHECK(ringRoads(p, 2) == 8 && halves(p) == 8 && grass(p, cx, cz, 45) == 5, "undone: ring, halves, islands again (%d, %d, %d)", ringRoads(p, 2), halves(p), grass(p, cx, cz, 45));
  CHECK(p.ed->redo(), "redo");
  p.settle();
  CHECK(ringRoads(p) == 0 && halves(p) == 0, "redone: gone again");
}

void oneLaneStill() {
  Place p;
  std::string why;
  p.ed->selectJunction(p.town.node(1, 1));
  CHECK(p.ed->makeRoundabout(1, false, &why), "the ring as before (%s)", why.c_str());
  p.settle();
  CHECK(ringRoads(p, 1) == 4 && halves(p) == 0, "four roads of one lane, no halves (%d, %d)", ringRoads(p, 1), halves(p));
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
  const El two = into.querySelector(".ed-jn-ring2");
  CHECK(two && dom::native::text(two).find("Two lanes") != std::string::npos, "the sheet offers a ring of two lanes");
  if (two) two.click();
  draw();
  if (El b = into.querySelector(".ed-jn-splitters")) b.click();
  draw();
  CHECK(into.querySelector(".ed-jn-ring2.on") && into.querySelector(".ed-jn-splitters.on"), "both chosen");
  if (El b = into.querySelector(".ed-jn-ctl-roundabout")) b.click();
  draw();
  CHECK(ringRoads(p, 2) == 8 && halves(p) == 8, "made through the sheet (%d ring roads of two lanes, %d halves)", ringRoads(p, 2), halves(p));
  CHECK(!into.querySelector(".ed-jn-ring2"), "a ring's junction: the choice is gone");
}

void texts() {
  for (const char* key : {"ed.roads.rb.ring", "ed.roads.rb.oneLane", "ed.roads.rb.twoLanes", "ed.roads.rb.splitters", "ed.roads.rb.splittersHint"})
    for (const char* lang : {"en", "de", "ja", "ar"}) CHECK(ed::text(key, lang) != key, "%s has its text in %s", key, lang);
}

}  // namespace

int main() {
  texts();
  plat::localStorage().removeItem(ed::SESSION_KEY);
  twoLanesAndSplitters();
  plat::localStorage().removeItem(ed::SESSION_KEY);
  oneLaneStill();
  plat::localStorage().removeItem(ed::SESSION_KEY);
  screen();
  if (failures) {
    std::printf("editor_roads26x_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_roads26x_test: all passed\n");
  return 0;
}
