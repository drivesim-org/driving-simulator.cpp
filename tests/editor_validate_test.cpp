// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Validation (slice R6 of docs/EDITOR.md 4.8; editor/validate.h, ui/editor/findings.h) on the test town served as a
 * piece of the map with one tile of signs and things – for every kind of finding a town made to have it:
 *
 *  - the check finds it, on the road / junction / sign / thing it is about, with the fixes it should offer;
 *  - its one-tap fix is one step of ordinary operations through the editor (the world follows), after which the
 *    finding is gone; undo brings it back;
 *  - "fix all": one step for several findings; what was not sure is left;
 *  - the validator checks again only what changed (nothing changed: nothing new; a change: found again);
 *  - the screen: the bar's button with its number, the panel's cards, a fix pressed, the inspector of a road with
 *    "Fix all on this road"; every text in English.
 *
 * (No "LINK" line: the editor needs every layer.)
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "core/js.h"
#include "editor/editor.h"
#include "editor/validate.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "townplace.h"
#include "ui/editor/findings.h"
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

/** the town lies 1000 m east and south of where makeTown puts it (townFiles), on ground at 100 m: all in one tile */
constexpr double OFF = 1000;
const int TX = gridIndex(OFF, TILE), TZ = gridIndex(OFF, TILE);

std::map<std::string, Bytes>& served() {
  static auto* m = new std::map<std::string, Bytes>();
  return *m;
}

Bytes tileOf(const std::vector<SignPost>& signs, const std::vector<TileObject>& objects) {
  TileHeader h;
  h.v = 2;
  h.ix = TX;
  h.iz = TZ;
  h.cx = gridStart(TX, TILE) + 250;
  h.cz = gridStart(TZ, TILE) + 250;
  h.yBase = 100;
  h.size = 500;
  h.terrainN = 5;
  h.terrainMin = 100;
  h.terrainScale = 0.04;
  h.coverN = 2;
  h.signs = signs;
  h.objects = objects;
  SectionList sections;
  sections.emplace_back("hgt", SectionData(SectionArray(std::vector<uint16_t>(25, 0))));
  sections.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(4, 0))));
  return packTile(h, sections);
}

Task<plat::Response> serve(std::string url) {
  plat::Response res;
  for (const auto& [key, bytes] : served())
    if (url.find("tiles/" + key + ".fsb") != std::string::npos) res.body = bytes;
  res.status = res.body.empty() ? 404 : 200;
  co_await plat::sleep(0);
  co_return res;
}

/** A road of its own in the town (town's places, before they are moved): its ends new junctions unless given. */
int road(Town& t, const std::vector<double>& xz, double w, double lw, int lf, int lb, double sl, double sr, int a = -1, int b = -1) {
  const auto node = [&](double x, double z) {
    NodeJson n;
    n.x = x;
    n.y = 100;
    n.z = z;
    n.t = CTRL_NONE;
    t.json.nodes.push_back(n);
    return static_cast<int>(t.json.nodes.size()) - 1;
  };
  if (a < 0) a = node(xz[0], xz[1]);
  if (b < 0) b = node(xz[xz.size() - 2], xz[xz.size() - 1]);
  EdgeJson e;
  e.a = a;
  e.b = b;
  e.c = RESIDENTIAL;
  for (size_t i = 0; i + 1 < xz.size(); i += 2) e.p.insert(e.p.end(), {xz[i], 100, xz[i + 1]});
  e.lf = lf;
  e.lb = lb;
  e.lw = lw;
  e.w = w;
  e.mf = e.mb = 50;
  e.f = EF_URBAN;
  e.sl = sl;
  e.sr = sr;
  t.json.edges.push_back(e);
  const int id = static_cast<int>(t.json.edges.size()) - 1;
  // the arms of its ends, counter-clockwise
  for (int end : {a, b}) {
    NodeJson& n = t.json.nodes[static_cast<size_t>(end)];
    n.arms.push_back(ArmJson{id, ROLE_NONE, -1, 0});
    std::vector<std::pair<double, ArmJson>> by;
    for (const ArmJson& arm : n.arms) {
      const EdgeJson& r = t.json.edges[static_cast<size_t>(arm.e)];
      const bool out = &t.json.nodes[static_cast<size_t>(r.a)] == &n;
      const size_t k = out ? 3 : r.p.size() - 6;
      by.emplace_back(angleOf(r.p[k] - n.x, r.p[k + 2] - n.z), arm);
    }
    std::stable_sort(by.begin(), by.end(), [](const auto& p, const auto& q) { return p.first < q.first; });
    n.arms.clear();
    for (const auto& [ang, arm] : by) n.arms.push_back(arm);
    n.fr.assign(n.arms.size(), 0);
    if (n.arms.size() > 2 && n.t == CTRL_NONE) n.t = CTRL_RBL;
  }
  return id;
}

/** a post beside a street at a share of its length (town's places), read by who drives along it (`forward`) or against */
SignPost post(const Town& t, int edge, double share, bool forward, const std::string& plate, double side = 1.5) {
  const EdgeJson& e = t.json.edges[static_cast<size_t>(edge)];
  const size_t l = e.p.size() - 3;
  const double ax = e.p[0], az = e.p[2], bx = e.p[l], bz = e.p[l + 2];
  const double len = std::hypot(bx - ax, bz - az), tx = (bx - ax) / len, tz = (bz - az) / len;
  const double dir = forward ? 1 : -1;
  // on the right of who reads it
  const double rx = -tz * dir, rz = tx * dir;
  SignPost s;
  s.x = OFF + ax + (bx - ax) * share + rx * (e.w / 2 + side);
  s.z = OFF + az + (bz - az) * share + rz * (e.w / 2 + side);
  s.y = 100;
  s.yaw = std::atan2(dir * tx, dir * tz);
  s.h = 2.2;
  s.s = {plate};
  return s;
}

/** the test town (4 × 4 junctions, pavements of 2.2 m) as the game holds a map, with one tile of signs and things, and the editor */
struct VPlace {
  Town town;
  std::shared_ptr<MemoryFiles> files;
  std::shared_ptr<MapLoader> map;
  std::shared_ptr<patch::PatchSet> set = std::make_shared<patch::PatchSet>();
  std::unique_ptr<TileManager> tiles;
  std::unique_ptr<LaneGraph> lanes;
  std::unique_ptr<ed::Editor> ed;
  std::unique_ptr<ed::Validator> v;

  VPlace(const std::function<void(TownOptions&)>& options, const std::function<void(Town&)>& tweak, const std::function<void(const Town&, std::vector<SignPost>&, std::vector<TileObject>&)>& things = nullptr) {
    plat::localStorage().removeItem(ed::SESSION_KEY);
    TownOptions o;
    o.pavement = 2.2;
    if (options) options(o);
    town = makeTown(o);
    if (tweak) tweak(town);
    files = townFiles(town);
    std::vector<SignPost> signs;
    std::vector<TileObject> objects;
    if (things) things(town, signs, objects);
    served().clear();
    served()[tileKey(TX, TZ)] = tileOf(signs, objects);
    map = plat::native::wait(MapLoader::open(files));
    plat::native::wait(patch::attach(map, set));
    lanes = std::make_unique<LaneGraph>(map->world);
    LaneGraph* l = lanes.get();
    map->listen(MapListener{[l](const WorldChange& c) {
                              for (Edge* e : c.edges) l->addEdge(*e);
                              for (Node* n : c.nodes) l->completeNode(*n);
                            },
                            [l](const WorldChange& c) {
                              for (Node* n : c.nodes) l->removeNode(*n);
                              for (Edge* e : c.edges) l->removeEdge(*e);
                            }});
    plat::native::wait(map->loadAll());
    TileGrid grid;
    grid.x0 = -GRID_OFFSET;
    grid.z0 = -GRID_OFFSET;
    grid.size = TILE;
    grid.has = [](int ix, int iz) { return ix == TX && iz == TZ; };
    tiles = std::make_unique<TileManager>(grid, "http://test/map/");
    tiles->fetch = serve;
    tiles->viewRadius = 300;
    std::shared_ptr<patch::PatchSet> s = set;
    tiles->patchTile = [s](UnpackedTile& t) { s->applyTile(t); };
    for (int i = 0; i < 200 && tiles->tiles.empty(); i++) {
      tiles->update(OFF + 150, OFF + 150);
      plat::native::wait(plat::sleep(1));
    }
    ed::EditorHost h;
    h.tiles = tiles.get();
    h.map = map;
    h.patches = set;
    h.game = "2.3.0-test";
    ed = std::make_unique<ed::Editor>(std::move(h));
    v = std::make_unique<ed::Validator>(*ed);
    v->update();
  }
  ~VPlace() { plat::localStorage().removeItem(ed::SESSION_KEY); }

  World& world() { return map->world; }
  void settle() {
    plat::native::wait(ed->settled());
    for (int i = 0; i < 4; i++) plat::native::wait(plat::sleep(1));
    v->update();
  }
  /** the findings of a kind (on a road: that road's own) */
  std::vector<const ed::Finding*> of(const std::string& kind, int edge = -1) const {
    std::vector<const ed::Finding*> out;
    for (const ed::Finding& f : v->all())
      if (f.kind == kind && (edge < 0 || f.edge == edge)) out.push_back(&f);
    return out;
  }
  std::string kinds() const {
    std::string out;
    for (const ed::Finding& f : v->all()) out += f.kind + "(" + f.road + ") ";
    return out;
  }
  /** fix the first finding of a kind by a fix (its first: ''), wait for the world; false: there was none or it failed */
  bool fix(const std::string& kind, const std::string& which = "", int edge = -1) {
    const std::vector<const ed::Finding*> list = of(kind, edge);
    if (list.empty()) return false;
    const ed::Finding f = *list[0];
    const bool ok = ed::fixFinding(*ed, f, which);
    settle();
    return ok;
  }
  /** undo the last step and wait */
  void undo() {
    ed->undo();
    settle();
  }
};

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  plat::native::setLanguages({"en"});

  // --- a pavement on another road's carriageway (two roads 8 m apart), and on another's pavement (10.5 m) ---
  {
    int p = -1, q = -1;
    VPlace place(nullptr, [&](Town& t) {
      p = road(t, {20, 145, 80, 145}, 6, 3, 1, 1, 2.5, 2.5);
      q = road(t, {20, 153, 80, 153}, 6, 3, 1, 1, 2.5, 2.5);
    });
    const auto list = place.of("walkOverRoad", p);
    CHECK(!list.empty(), "a pavement on a carriageway found (%s)", place.kinds().c_str());
    const ed::Finding* onP = nullptr;
    for (const ed::Finding* f : list)
      if (f->edge == p) onP = f;
    CHECK(onP && onP->other == q && onP->side == -1, "P's right pavement lies on Q");
    if (onP) {
      CHECK(onP->fixes.size() == 2 && onP->fixes[0] == "narrowWalk" && onP->sure, "narrow first, or none on that side");
      CHECK(std::abs(onP->m - 2.0) < 0.01 && std::abs(onP->n - 2.5) < 0.01, "2.5 m narrowed to 2 m (%.2f → %.2f)", onP->n, onP->m);
      const size_t steps = place.ed->session.cursor;
      const ed::Finding f = *onP;
      CHECK(ed::fixFinding(*place.ed, f), "fixed");
      place.settle();
      CHECK(place.ed->session.cursor == steps + 1, "one step");
      CHECK(std::abs(place.world().edges[p]->swR - 2.0) < 0.01, "the world's road has 2 m on its right (%.2f)", place.world().edges[p]->swR);
      bool gone = true;
      for (const ed::Finding* g : place.of("walkOverRoad", p))
        if (g->edge == p) gone = false;
      CHECK(gone, "P's finding is gone");
      place.undo();
      CHECK(std::abs(place.world().edges[p]->swR - 2.5) < 0.01, "undone: 2.5 m again");
      bool back = false;
      for (const ed::Finding* g : place.of("walkOverRoad", p))
        if (g->edge == p) back = true;
      CHECK(back, "and the finding is back");
    }
    // "none on that side"
    CHECK(place.fix("walkOverRoad", "dropWalk", q), "Q's pavement towards P taken away");
    CHECK(place.world().edges[q]->swL < 0.01 || place.world().edges[q]->swR < 0.01, "Q has no pavement on one side");
  }
  {
    int p = -1, q = -1;
    VPlace place(nullptr, [&](Town& t) {
      p = road(t, {20, 145, 80, 145}, 6, 3, 1, 1, 2.5, 2.5);
      q = road(t, {20, 155.5, 80, 155.5}, 6, 3, 1, 1, 2.5, 2.5);
    });
    CHECK(place.of("walkOverRoad").empty(), "no pavement on a carriageway at 10.5 m (%s)", place.kinds().c_str());
    const auto list = place.of("walkOverWalk");
    CHECK(list.size() == 1 && list[0]->sure && list[0]->fixes[0] == "shareWalks", "the pavements overlap (%s)", place.kinds().c_str());
    if (!list.empty()) CHECK(std::abs(list[0]->n - 2.0) < 0.01 && std::abs(list[0]->m - 2.0) < 0.01, "each 2 m (%.2f, %.2f)", list[0]->n, list[0]->m);
    CHECK(place.fix("walkOverWalk"), "shared");
    CHECK(place.of("walkOverWalk").empty(), "gone (%s)", place.kinds().c_str());
    CHECK(std::abs(place.world().edges[p]->swR - 2.0) < 0.01 && std::abs(place.world().edges[q]->swL - 2.0) < 0.01, "both 2 m on the sides facing (%.2f %.2f)", place.world().edges[p]->swR, place.world().edges[q]->swL);
  }

  // --- two roads on top of each other ---
  {
    int p = -1, q = -1;
    VPlace place(nullptr, [&](Town& t) {
      p = road(t, {20, 150, 80, 150}, 6, 3, 1, 1, 0, 0);
      q = road(t, {30, 150, 90, 150}, 6, 3, 1, 1, 0, 0);
    });
    const auto list = place.of("roadsOnTop");
    CHECK(list.size() == 1, "found (%s)", place.kinds().c_str());
    if (!list.empty()) {
      CHECK(list[0]->edge == q && list[0]->other == p && !list[0]->sure && list[0]->fixes[0] == "delRoad", "the later of two alike goes; not sure");
      CHECK(place.fix("roadsOnTop"), "deleted");
      CHECK(!place.world().edges[q], "the road is gone");
      CHECK(place.of("roadsOnTop").empty(), "and the finding");
    }
  }

  // --- where a road goes on: kerbs that do not meet, a pavement that stops ---
  {
    int l = -1, r = -1;
    VPlace place(nullptr, [&](Town& t) {
      l = road(t, {20, 150, 50, 150}, 5.5, 2.75, 1, 1, 2.2, 2.2);
      r = road(t, {50, 150, 80, 150}, 8.5, 4.25, 1, 1, 0, 2.2, t.json.edges[static_cast<size_t>(l)].b);
    });
    const auto jump = place.of("kerbJump");
    CHECK(jump.size() == 1 && jump[0]->edge == r && jump[0]->other == l && jump[0]->sure, "kerbs that do not meet: the later of two alike to change (%s)", place.kinds().c_str());
    const auto gap = place.of("walkGap");
    CHECK(gap.size() == 1 && gap[0]->edge == r && gap[0]->side == 1, "the pavement on the left stops (%s)", place.kinds().c_str());
    CHECK(place.fix("kerbJump"), "as wide as the road before it");
    CHECK(std::abs(place.world().edges[r]->width - 5.5) < 0.01 && std::abs(place.world().edges[r]->laneW - 2.75) < 0.01, "5.5 m, lanes 2.75 m (%.2f, %.2f)", place.world().edges[r]->width, place.world().edges[r]->laneW);
    CHECK(place.of("kerbJump").empty(), "gone");
    CHECK(place.fix("walkGap"), "the pavement carried on");
    CHECK(std::abs(place.world().edges[r]->swL - 2.2) < 0.01, "2.2 m on its left (%.2f)", place.world().edges[r]->swL);
    CHECK(place.of("walkGap").empty(), "gone");
  }

  // --- lanes that do not fit, lanes that do not fill ---
  {
    int narrow = -1, wide = -1;
    VPlace place(nullptr, [&](Town& t) {
      narrow = t.street(0, 1, 1, 1);
      wide = t.street(0, 2, 1, 2);
      t.json.edges[static_cast<size_t>(narrow)].lw = 4;
      t.json.edges[static_cast<size_t>(wide)].lw = 1.5;
    });
    CHECK(place.of("roadNarrow", narrow).size() == 1 && place.of("roadNarrow").size() == 1, "narrower than its lanes (%s)", place.kinds().c_str());
    CHECK(place.of("lanesWide", wide).size() == 1 && place.of("lanesWide").size() == 1, "lanes that do not fill it");
    CHECK(!place.of("roadNarrow").empty() && place.of("roadNarrow")[0]->fixes[0] == "shareLanes", "share first: 2.75 m lanes are fine");
    CHECK(place.fix("roadNarrow"), "shared");
    CHECK(std::abs(place.world().edges[narrow]->laneW - 2.75) < 0.01, "2.75 m lanes (%.2f)", place.world().edges[narrow]->laneW);
    CHECK(place.of("roadNarrow").empty(), "gone");
    CHECK(place.fix("lanesWide", "shareLanes"), "shared");
    CHECK(place.of("lanesWide").empty(), "gone");
  }
  {
    int narrow = -1;
    VPlace place(nullptr, [&](Town& t) {
      narrow = t.street(0, 1, 1, 1);
      t.json.edges[static_cast<size_t>(narrow)].lw = 3.25;
      t.json.edges[static_cast<size_t>(narrow)].w = 4;
    });
    const auto list = place.of("roadNarrow", narrow);
    CHECK(list.size() == 1 && list[0]->fixes[0] == "widen", "lanes of 2 m: widen first");
    CHECK(place.fix("roadNarrow"), "widened");
    CHECK(std::abs(place.world().edges[narrow]->width - 6.5) < 0.01, "6.5 m (%.2f)", place.world().edges[narrow]->width);
  }

  // --- signs that contradict the road: a limit, a zone, no entry, a one-way arrow ---
  {
    int zone30 = -1, col = -1, one = -1;
    VPlace place(
        [&](TownOptions& o) { o.oneWay = {{3, 1, 3, 2}}; },
        [&](Town& t) {
          zone30 = t.street(1, 1, 2, 1);
          col = t.street(2, 0, 2, 1);
          one = t.street(3, 1, 3, 2);
          EdgeJson& e = t.json.edges[static_cast<size_t>(zone30)];
          e.mf = e.mb = 30;
          e.z = 30;
        },
        [&](const Town& t, std::vector<SignPost>& signs, std::vector<TileObject>&) {
          signs.push_back(post(t, zone30, 0.4, true, "274-50"));
          signs.push_back(post(t, col, 0.4, false, "274-70"));
          // (a limit for the road after this one: no finding)
          signs.push_back(post(t, col, 0.95, true, "274-70"));
          // no entry read by who may drive in; an arrow the wrong way
          signs.push_back(post(t, one, 0.1, true, "267"));
          SignPost arrow = post(t, one, 0.5, true, "220-10");
          const EdgeJson& e = t.json.edges[static_cast<size_t>(one)];
          const double tx = e.p[e.p.size() - 3] - e.p[0], tz = e.p[e.p.size() - 1] - e.p[2], len = std::hypot(tx, tz);
          // (facing across the road, to its left: the arrow of 220-10 points against the way it is driven)
          arrow.yaw = std::atan2(tz / len, -tx / len);
          signs.push_back(arrow);
        });
    const auto limit = place.of("limitSign");
    CHECK(limit.size() == 2, "two limits that contradict (%s)", place.kinds().c_str());
    const ed::Finding* fifty = nullptr;
    const ed::Finding* seventy = nullptr;
    for (const ed::Finding* f : limit) (f->edge == zone30 ? fifty : seventy) = f;
    CHECK(fifty && fifty->n == 50 && fifty->m == 30 && fifty->fixes[0] == "signToRoad" && fifty->sure, "a 50 on a 30 zone road: the sign is to say 30");
    CHECK(seventy && seventy->edge == col && seventy->n == 70 && seventy->m == 50, "a 70 on a road of 50");
    CHECK(place.of("noEntrySign").size() == 1 && place.of("noEntrySign")[0]->edge == one, "no entry read by who may drive in (%s)", place.kinds().c_str());
    CHECK(place.of("arrowSign").size() == 1, "the one-way arrow points the wrong way");
    // the fixes
    CHECK(place.fix("limitSign", "", zone30), "the sign says 30");
    {
      bool thirty = false;
      for (const SignPost& s : place.tiles->tiles.begin()->second->header.signs)
        if (!s.s.empty() && s.s[0] == "274-30") thirty = true;
      CHECK(thirty, "a 274-30 stands there now");
    }
    CHECK(place.of("limitSign", zone30).empty(), "gone");
    CHECK(place.fix("limitSign", "roadToSign", col), "the road takes the sign's 70");
    {
      const Edge& e = *place.world().edges[col];
      CHECK(e.maxB == 70 && e.maxF == 50, "70 against the road's course, 50 along it (%.0f, %.0f)", e.maxB, e.maxF);
    }
    CHECK(place.of("limitSign").empty(), "no limit contradicts any more (%s)", place.kinds().c_str());
    CHECK(place.fix("noEntrySign"), "turned round");
    CHECK(place.of("noEntrySign").empty(), "gone (%s)", place.kinds().c_str());
    CHECK(place.fix("arrowSign"), "the arrow the other way");
    CHECK(place.of("arrowSign").empty(), "gone");
    bool arrow = false;
    for (const SignPost& s : place.tiles->tiles.begin()->second->header.signs)
      if (!s.s.empty() && s.s[0] == "220-20") arrow = true;
    CHECK(arrow, "a 220-20 now");
  }

  // --- a junction's right of way without its signs ---
  {
    int node = -1;
    VPlace place(nullptr, [&](Town& t) {
      node = t.node(1, 2);
      NodeJson& n = t.json.nodes[static_cast<size_t>(node)];
      n.t = CTRL_SIGNS;
      for (ArmJson& arm : n.arms) {
        const EdgeJson& e = t.json.edges[static_cast<size_t>(arm.e)];
        const bool row = std::abs(e.p[2] - e.p[e.p.size() - 1]) < 1;
        arm.r = row ? ROLE_PRIORITY : ROLE_YIELD;
      }
    });
    const auto list = place.of("priorityMissing");
    CHECK(list.size() == 2, "both arms that give way have no 205 (%s)", place.kinds().c_str());
    CHECK(place.of("priorityWrong").empty(), "nothing says otherwise");
    CHECK(place.fix("priorityMissing"), "the sign put up");
    CHECK(place.of("priorityMissing").size() == 1, "one is left");
    const size_t steps = place.ed->session.cursor;
    CHECK(ed::fixAll(*place.ed, place.of("priorityMissing")) == 1, "fix all: the other one");
    place.settle();
    CHECK(place.ed->session.cursor == steps + 1 && place.of("priorityMissing").empty(), "one step, none left");
    int posts = 0;
    for (const SignPost& s : place.tiles->tiles.begin()->second->header.signs)
      if (!s.s.empty() && s.s[0] == "205") posts++;
    CHECK(posts == 2, "two posts with 205 (%d)", posts);
    place.undo();
    CHECK(place.of("priorityMissing").size() == 1, "undone: one missing again");
  }

  // --- a road that ends just short of another; a junction that cannot be left; turns all forbidden ---
  {
    int stub = -1;
    VPlace place(nullptr, [&](Town& t) { stub = road(t, {150, 240, 150, 205}, 5.5, 2.75, 1, 1, 0, 0); });
    const auto list = place.of("dangling");
    CHECK(list.size() == 1 && list[0]->edge == stub && list[0]->fixes[0] == "joinRoad" && list[0]->sure, "it ends 2.25 m short of Row 2 (%s)", place.kinds().c_str());
    CHECK(place.fix("dangling"), "joined");
    CHECK(place.of("dangling").empty(), "gone (%s)", place.kinds().c_str());
    // the road it ended short of is cut there, and the end is a junction of three now
    const Edge* e = place.world().edges[stub];
    CHECK(e && ((e->b && e->b->arms.size() == 3) || (e->a && e->a->arms.size() == 3)), "a junction of three where it met the road");
  }
  {
    VPlace place(
        [](TownOptions& o) {
          // (both streets of the corner lead into it: no way out)
          o.oneWay = {{1, 0, 0, 0}, {0, 1, 0, 0}};
        },
        [](Town& t) {
          // (every way on from Row 2 at its east end forbidden – in the road's record, as chunks carry them)
          EdgeJson& e = t.json.edges[static_cast<size_t>(t.street(0, 2, 1, 2))];
          const int via = t.node(1, 2);
          e.bn = {via, t.street(1, 2, 2, 2), via, t.street(1, 1, 1, 2), via, t.street(1, 2, 1, 3)};
        });
    const auto out = place.of("noWayOut");
    CHECK(out.size() == 1 && out[0]->node == place.town.node(0, 0) && !out[0]->sure, "the corner cannot be left (%s)", place.kinds().c_str());
    const auto turn = place.of("noTurn");
    CHECK(turn.size() == 1 && turn[0]->edge == place.town.street(0, 2, 1, 2) && turn[0]->sure, "every way on from Row 2 forbidden");
    CHECK(place.fix("noWayOut"), "made two-way");
    CHECK(place.of("noWayOut").empty(), "gone");
    CHECK(place.fix("noTurn"), "the turns allowed");
    CHECK(place.of("noTurn").empty(), "gone (%s)", place.kinds().c_str());
  }

  // --- a bus stop off its road, things standing in a lane; "fix all"; the validator's memory; the screen ---
  {
    int row1 = -1, row3 = -1, col1 = -1;
    VPlace place(nullptr,
                 [&](Town& t) {
                   row1 = t.street(0, 1, 1, 1);
                   row3 = t.street(0, 3, 1, 3);
                   col1 = t.street(1, 1, 1, 2);
                 },
                 [&](const Town& t, std::vector<SignPost>& signs, std::vector<TileObject>& objects) {
                   TileObject stop;
                   stop.k = "bus_stop";
                   stop.p = "Rathaus";
                   stop.x = OFF + 50;
                   stop.z = OFF + 125;
                   stop.y = 100;
                   objects.push_back(stop);
                   TileObject bench;
                   bench.k = "bench";
                   bench.x = OFF + 50;
                   bench.z = OFF + 300.5;
                   bench.y = 100;
                   objects.push_back(bench);
                   SignPost s = post(t, col1, 0.5, true, "101", -2.75 - 0.5);
                   signs.push_back(s);
                 });
    const auto stop = place.of("stopOff");
    CHECK(stop.size() == 1 && stop[0]->edge == row1 && stop[0]->code == "Rathaus" && stop[0]->sure, "the stop 22 m off Row 1 (%s)", place.kinds().c_str());
    const auto lane = place.of("inLane");
    CHECK(lane.size() == 2, "a bench and a post in a lane (%s)", place.kinds().c_str());
    bool bench = false, sign = false;
    for (const ed::Finding* f : lane) {
      if (f->thing == "object" && f->edge == row3) bench = true;
      if (f->thing == "sign" && f->edge == col1) sign = true;
    }
    CHECK(bench && sign, "on Row 3 and Column 1");
    // the validator's memory: nothing changed, nothing new; checked in slices
    {
      const uint64_t v0 = place.v->version();
      place.v->update();
      CHECK(place.v->version() == v0 && !place.v->busy(), "nothing changed: nothing new");
      ed::Validator slow(*place.ed);
      slow.update(-1);
      CHECK(slow.busy(), "a slice of no time leaves work");
      for (int i = 0; i < 1000 && slow.busy(); i++) slow.update(-1, false);
      CHECK(!slow.busy() && slow.all().size() == place.v->all().size(), "in slices, the same findings (%zu / %zu)", slow.all().size(), place.v->all().size());
    }
    // the screen
    std::vector<std::string> said;
    int redrawn = 0;
    ed::FindingsHost fh;
    fh.editor = place.ed.get();
    fh.t = [](const std::string& key, const TrParams& params) { return ed::text(key, "en", params); };
    fh.redraw = [&] { redrawn++; };
    fh.center = [] { return std::array<double, 2>{OFF + 100, OFF + 150}; };
    fh.goTo = [&](double x, double z) { said.push_back(jsStr(x) + "," + jsStr(z)); };
    ed::FindingsUi ui(std::move(fh));
    ui.validator.update();
    {
      const dom::El b = ui.barButton();
      const dom::El badge = b.querySelector(".ed-badge");
      CHECK(badge && badge.textContent() == "3", "the bar's number: 3 (%s)", badge ? badge.textContent().c_str() : "none");
      const dom::El into = dom::el("div");
      ui.panel(into);
      CHECK(into.querySelectorAll(".ed-finding").size() == 3, "three cards");
      const std::string text = into.textContent();
      CHECK(text.find("ed.") == std::string::npos, "every text in English: %s", text.c_str());
      CHECK(text.find("Rathaus") != std::string::npos, "the stop is named");
      // "go there": the view goes, the thing is selected
      const dom::El stopCard = into.querySelector(".ed-finding[data-kind='stopOff']");
      CHECK(stopCard, "the stop's card");
      if (stopCard) {
        stopCard.querySelector(".ed-finding-goto").click();
        CHECK(!said.empty() && place.ed->selected && place.ed->selected->kind == "object", "went there, the stop selected");
      }
    }
    // "fix all here": one step, all three
    {
      const size_t steps = place.ed->session.cursor;
      const dom::El into = dom::el("div");
      ui.panel(into);
      const dom::El all = into.querySelector(".ed-find-fixall");
      CHECK(all, "\"Fix all here\"");
      if (all) all.click();
      place.settle();
      ui.validator.update();
      CHECK(place.ed->session.cursor == steps + 1, "one step");
      CHECK(ui.validator.all().empty() && place.v->all().empty(), "nothing left (%s)", place.kinds().c_str());
      place.undo();
      ui.validator.update();
      CHECK(ui.validator.all().size() == 3, "undone: all three again");
    }
    // a card's own fix, pressed
    {
      const dom::El into = dom::el("div");
      ui.panel(into);
      const dom::El fixBtn = into.querySelector(".ed-finding[data-kind='stopOff'] .ed-finding-fix");
      CHECK(fixBtn, "the stop's fix");
      if (fixBtn) fixBtn.click();
      place.settle();
      ui.validator.update();
      CHECK(place.of("stopOff").empty() && ui.validator.all().size() == 2, "the stop moved to the kerb");
    }
    // the inspector of a road: its findings and "Fix all on this road"
    {
      const std::optional<ed::Thing> t = ed::findingThing(*place.ed, *place.of("inLane", row3)[0]);
      CHECK(t && t->kind == "object", "the bench as a thing");
      PolySample s;
      samplePolyline(place.world().edges[row3]->pl, 50, s);
      const ed::Thing roadThing = ed::edgeThing(*place.world().edges[row3], s.x, s.y, s.z);
      const dom::El into = dom::el("div");
      ui.inspector(into, roadThing);
      CHECK(into.querySelectorAll(".ed-finding").size() == 1, "the road's finding in its inspector");
      CHECK(!ui.describe(*place.of("inLane", row3)[0]).empty(), "described");
    }
  }

  if (failures) {
    std::printf("%d failures\n", failures);
    return 1;
  }
  std::printf("editor_validate_test: all passed\n");
  return 0;
}
