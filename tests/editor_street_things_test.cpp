// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What stands along a road follows its record (2.6.0, lane n; docs/EDITOR.md 5.11 – the audit's rows "lit", "verge:
 * trees", "median holds: hedge / trees", "build-out", "a strip's marked bays, share of cars and tree bulbs") on the
 * test town, served in a piece of the map as the real one is:
 *
 *  - "Street lighting" switched on for a road, or said by an area: lamps come into the tiles' lists along it; switched
 *    off for a lit street of the map: the map's own lamps along it go, those of the next street stay;
 *  - trees in a verge: planted every 10 m in the verge's middle; taken out of the record of a map's road: the map's
 *    own trees there go, a tree in the garden behind stays;
 *  - the median between two carriageways holds a hedge: drawn (the structures made anew), with its line in the walls,
 *    the tiles' own masked there; trees: in the tiles' lists; taken away again: gone;
 *  - a build-out: its shrub and beacon are in the structures made anew, its tree in the tiles' lists; taken away: gone,
 *    and what the tile shows on the carriageway there is masked;
 *  - a parking strip: its bays marked with lines (more paint), a tree bulb every 20 m (the beds, the trees), no car
 *    where a bulb stands, the share of cars; the three controls of the strip's sheet pressed through the in-memory DOM.
 *
 * (No "LINK" line: the editor needs every layer.)
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/geom.h"
#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/roadregen.h"
#include "editor/tools/section.h"
#include "editor/tools/streetthings.h"
#include "patch/apply.h"
#include "patch/worldrules.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "townplace.h"
#include "ui/editor/roadnet.h"
#include "ui/editor/section.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"
#include "world/grid.h"
#include "world/narrowing.h"
#include "world/tilefmt.h"
#include "world/xsection.h"
#include "worldgen/median.h"
#include "worldgen/meshacc.h"
#include "worldgen/parking.h"

using namespace fs;
using namespace fs::ed;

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

/** the lists of the tile a place lies in, as the game makes them: what the roads' records put there */
struct Lists {
  std::vector<TileObject> objects;
  std::vector<float> trees;
  std::vector<int32_t> ids;
  StreetThingsStats stats;
};

void listsOf(Place& p, double x, double z, Lists& l) {
  // (trees that are in the lists without a number are the map's own: numbered as a tile's file numbers them)
  if (l.ids.size() != l.trees.size() / 5) {
    l.ids.resize(l.trees.size() / 5);
    for (size_t i = 0; i < l.ids.size(); i++) l.ids[i] = static_cast<int32_t>(i);
  }
  // (every tile within 150 m of the place: the town may lie across the edge of two)
  l.stats = StreetThingsStats();
  for (int ix = gridIndex(x - 150, TILE); ix <= gridIndex(x + 150, TILE); ix++)
    for (int iz = gridIndex(z - 150, TILE); iz <= gridIndex(z + 150, TILE); iz++) {
      const StreetThingsStats st = streetThingsIntoTile(p.world(), *p.set, gridStart(ix, TILE) + TILE / 2, gridStart(iz, TILE) + TILE / 2, TILE, l.objects, l.trees, l.ids);
      l.stats.lampsGone += st.lampsGone;
      l.stats.lampsCame += st.lampsCame;
      l.stats.treesGone += st.treesGone;
      l.stats.treesCame += st.treesCame;
    }
}

std::array<double, 2> middleOf(const Edge& e) {
  PolySample s;
  samplePolyline(e.pl, e.len / 2, s);
  return {s.x, s.z};
}

size_t paintOf(const gen::TileSet& made) {
  size_t n = 0;
  for (const auto& t : made.tiles) n += t->mark.idx.size() / 3;
  return n;
}

size_t structOf(const gen::TileSet& made) {
  size_t n = 0;
  for (const auto& t : made.tiles) n += t->struct_.idx.size() / 3;
  return n;
}

size_t wallsOf(const gen::TileSet& made) {
  size_t n = 0;
  for (const auto& t : made.tiles) n += t->collSeg.size() / 5;
  return n;
}

/** how far the vertices of the structures made anew lie from a road's centre line: the least and the most, to its left (+) */
std::array<double, 2> structReach(const gen::TileSet& made, const Edge& e) {
  std::array<double, 2> r = {1e300, -1e300};
  PolyProjection pr;
  for (const auto& t : made.tiles)
    for (size_t i = 0; i + 2 < t->struct_.pos.size(); i += 3) {
      projectOnPolyline(e.pl, t->struct_.pos[i], t->struct_.pos[i + 2], pr);
      r[0] = std::min(r[0], pr.off);
      r[1] = std::max(r[1], pr.off);
    }
  return r;
}

// --- the lamps -------------------------------------------------------------------------------------------------------

void lamps() {
  {
    Place p;
    const int mid = p.street(1, 1, 2, 1);
    const std::array<double, 2> at = middleOf(p.edge(mid));
    Lists before;
    listsOf(p, at[0], at[1], before);
    CHECK(before.objects.empty() && !(p.edge(mid).flags & EF_LIT), "the town's streets are not lit: no lamps");
    p.select(mid);
    CHECK(p.change("f&16", Json(1)), "\"Street lighting\" switched on");
    CHECK((p.edge(mid).flags & EF_LIT) != 0 && p.set->streetBase.count(mid) == 1, "the road is lit; its record of the map is kept");
    CHECK(streetLampsNow(p.edge(mid), &p.set->streetBase.at(mid)) && !streetLampsThen(p.set->streetBase.at(mid)), "lamps now, none in the map");
    Lists now;
    listsOf(p, at[0], at[1], now);
    CHECK(now.stats.lampsCame >= 1 && now.objects.size() == static_cast<size_t>(now.stats.lampsCame), "lamps came: %d", now.stats.lampsCame);
    const Edge& e = p.edge(mid);
    PolyProjection pr;
    for (const TileObject& o : now.objects) {
      projectOnPolyline(e.pl, o.x, o.z, pr);
      CHECK(o.k == "lamp" && o.ed < 0 && std::abs(pr.off) > e.width / 2 && std::abs(pr.off) < e.width / 2 + std::max(e.swL, e.swR) + 1.5 && pr.s > e.cutA && pr.s < e.len - e.cutB,
            "a lamp beside the road, between its junctions (%.1f m along, %.2f m off)", pr.s, pr.off);
    }
    // (asked again for the same lists: none twice)
    const size_t had = now.objects.size();
    listsOf(p, at[0], at[1], now);
    CHECK(now.objects.size() == had && now.stats.lampsCame == 0, "none twice");
    // the tiles along it are stale: named once
    StreetWatch watch;
    const std::vector<std::string> stale = watch.stale(p.world(), *p.set);
    CHECK(!stale.empty() && watch.stale(p.world(), *p.set).empty(), "its tiles are to be listed anew, once (%zu)", stale.size());
    // switched off again: as the map has it
    CHECK(p.change("f&16", Json(0)), "off again");
    Lists off;
    listsOf(p, at[0], at[1], off);
    CHECK(off.objects.empty() && off.stats.lampsCame == 0, "no lamps");
    CHECK(!watch.stale(p.world(), *p.set).empty(), "the tiles are listed anew");
  }
  {
    // a lit town: the map's lamps of a street go when it is not lit any more
    Place p([](Town& t) {
      for (EdgeJson& e : t.json.edges) e.f |= EF_LIT;
    });
    const int mid = p.street(1, 1, 2, 1), next = p.street(1, 2, 2, 2);
    const std::array<double, 2> at = middleOf(p.edge(mid));
    Lists l;
    size_t own = 0;
    for (const int id : {mid, next}) {
      const Edge& e = p.edge(id);
      CHECK(patch::lampsAlong(e), "a lit street in town");
      for (const auto& lamp : patch::lampPlaces(p.world(), e, patch::ruleUsual("gen.lamps", e.cls, true), e.cutA, e.cutB)) {
        TileObject o;
        o.k = "lamp";
        o.x = lamp[0];
        o.y = lamp[1];
        o.z = lamp[2];
        o.yaw = lamp[3];
        o.ed = static_cast<int32_t>(l.objects.size());
        l.objects.push_back(o);
        if (id == mid) own++;
      }
    }
    CHECK(own >= 1 && l.objects.size() > own, "the map's lamps of both streets (%zu, %zu)", own, l.objects.size());
    const size_t all = l.objects.size();
    listsOf(p, at[0], at[1], l);
    CHECK(l.objects.size() == all && l.stats.lampsGone == 0, "nothing changed: they stand");
    p.select(mid);
    CHECK(p.change("f&16", Json(0)), "not lit any more");
    listsOf(p, at[0], at[1], l);
    CHECK(static_cast<size_t>(l.stats.lampsGone) == own && l.objects.size() == all - own, "its lamps are gone (%d of %zu), the next street's stand (%zu)", l.stats.lampsGone, own, l.objects.size());
  }
  {
    // an area that says "lit": the roads in it get their lamps
    Place p;
    const int mid = p.street(1, 1, 2, 1);
    const std::array<double, 2> at = middleOf(p.edge(mid));
    Json rule = Json::makeObject();
    rule.set("lit", Json(true));
    CHECK(p.ed->addArea({at[0] - 20, at[1] - 20, at[0] + 20, at[1] - 20, at[0] + 20, at[1] + 20, at[0] - 20, at[1] + 20}, rule), "an area: lit");
    p.settle();
    CHECK((p.edge(mid).flags & EF_LIT) != 0 && p.set->streetBase.count(mid) == 1, "the road in it is lit");
    Lists l;
    listsOf(p, at[0], at[1], l);
    CHECK(l.stats.lampsCame >= 1, "its lamps came (%d)", l.stats.lampsCame);
    PolyProjection pr;
    for (const TileObject& o : l.objects) {
      projectOnPolyline(p.edge(mid).pl, o.x, o.z, pr);
      CHECK(pr.d2 < 15.0 * 15.0, "along the road of the area only (%.1f m off)", std::sqrt(pr.d2));
    }
  }
}

// --- the verges' trees -----------------------------------------------------------------------------------------------

void verges() {
  {
    Place p;
    const int mid = p.street(1, 1, 2, 1);
    p.select(mid);
    SectionStrip strip(RoadNetHost{p.ed.get(), nullptr, nullptr, nullptr});
    CHECK(strip.change([](Section& s) { return addBand(s, "verge", -1); }), "a verge on the left");
    p.settle();
    CHECK(streetTreesOf(p.world(), p.edge(mid)).empty(), "grass: no trees");
    CHECK(strip.change([](Section& s) { return setBandOption(s, "verge", -1, "vt", 1); }), "trees in it");
    p.settle();
    const Edge& e = p.edge(mid);
    CHECK(e.xl && e.xl->vt && *e.xl->vt == 1, "the record says so");
    const std::vector<double> trees = streetTreesOf(p.world(), e);
    CHECK(trees.size() >= 5 * 4, "a tree every 10 m: %zu", trees.size() / 5);
    const SideLayout lay = sideLayout(e.width / 2, e.swL, e.xl.get());
    PolyProjection pr;
    double last = -1e9;
    for (size_t i = 0; i + 4 < trees.size(); i += 5) {
      projectOnPolyline(e.pl, trees[i], trees[i + 2], pr);
      CHECK(lay.verge && pr.off > (*lay.verge)[0] && pr.off < (*lay.verge)[1], "in the verge (%.2f m off)", pr.off);
      CHECK(trees[i + 3] >= 5 && trees[i + 3] <= 7 && trees[i + 4] == 3, "a young tree (%.1f m)", trees[i + 3]);
      CHECK(i == 0 || std::abs(std::abs(pr.s - last) - 10) < 0.6, "10 m apart");
      last = pr.s;
    }
    const std::array<double, 2> at = middleOf(e);
    Lists l;
    listsOf(p, at[0], at[1], l);
    CHECK(static_cast<size_t>(l.stats.treesCame) == trees.size() / 5 && l.trees.size() == trees.size() && l.ids.size() == trees.size() / 5, "into the tile's list: %d", l.stats.treesCame);
    for (const int32_t id : l.ids) CHECK(id < 0, "not the map's own");
    CHECK(strip.change([](Section& s) { return setBandOption(s, "verge", -1, "vt", 0); }), "no trees again");
    p.settle();
    Lists none;
    listsOf(p, at[0], at[1], none);
    CHECK(none.trees.empty(), "gone");
  }
  {
    // a road the map has with trees in its verge: taken out of its record, the map's own trees there go
    Place p([](Town& t) {
      const int id = t.street(1, 1, 2, 1);
      EdgeJson& e = t.json.edges[static_cast<size_t>(id)];
      auto side = std::make_shared<RoadSideJson>();
      side->v = 1.5;
      side->vt = 1;
      e.xl = side;
      e.sl += 1.5;
    });
    const int mid = p.street(1, 1, 2, 1);
    const Edge& e = p.edge(mid);
    CHECK(e.xl && e.xl->vt, "the map's road has trees in its verge");
    Lists l;
    for (const double v : streetTreesOf(p.world(), e)) l.trees.push_back(static_cast<float>(v));
    const size_t own = l.trees.size() / 5;
    CHECK(own >= 4, "the map's trees (%zu)", own);
    // (one in the garden behind the pavement)
    PolySample s;
    samplePolyline(e.pl, e.len / 2, s);
    const double off = e.width / 2 + e.swL + 5;
    l.trees.insert(l.trees.end(), {static_cast<float>(s.x + s.tz * off), static_cast<float>(s.y), static_cast<float>(s.z - s.tx * off), 9.0f, 0.0f});
    const std::array<double, 2> at = middleOf(e);
    listsOf(p, at[0], at[1], l);
    CHECK(l.stats.treesGone == 0 && l.trees.size() == (own + 1) * 5, "no patch: as the map has them");
    p.select(mid);
    SectionStrip strip(RoadNetHost{p.ed.get(), nullptr, nullptr, nullptr});
    CHECK(strip.change([](Section& x) { return setBandOption(x, "verge", -1, "vt", 0); }), "no trees in the verge");
    p.settle();
    CHECK(p.set->netBase.count(mid) == 1 && !(p.edge(mid).xl && p.edge(mid).xl->vt && *p.edge(mid).xl->vt), "the record changed");
    listsOf(p, at[0], at[1], l);
    CHECK(static_cast<size_t>(l.stats.treesGone) == own && l.stats.treesCame == 0 && l.trees.size() == 5, "the verge's trees are gone (%d of %zu), the garden's stands (%zu)", l.stats.treesGone, own,
          l.trees.size() / 5);
  }
}

// --- the median ------------------------------------------------------------------------------------------------------

/** the town with its first two rows 30 m apart, driven one way each: two carriageways with a median between them */
void dual(Town& t) {
  const auto z = [](double v) { return v <= 100 ? v * 0.3 : v - 70; };
  for (NodeJson& n : t.json.nodes) n.z = z(n.z);
  for (EdgeJson& e : t.json.edges) {
    for (size_t k = 0; k + 2 < e.p.size(); k += 3) e.p[k + 2] = z(e.p[k + 2]);
    const NodeJson& a = t.json.nodes[static_cast<size_t>(e.a)];
    const NodeJson& b = t.json.nodes[static_cast<size_t>(e.b)];
    if (a.z != b.z || a.z > 30.5) continue;
    const bool east = b.x > a.x;
    // (row 1 – z = 30 – is driven towards +x, row 0 towards −x: each has the other on the left of its travel)
    const bool row1 = a.z > 15;
    if (row1 == east) e.lb = 0;
    else e.lf = 0;
  }
}

void median() {
  Place p(dual);
  const int mid = p.street(1, 1, 2, 1), other = p.street(1, 0, 2, 0);
  const Edge& e = p.edge(mid);
  CHECK((e.lanesF == 0) != (e.lanesB == 0) && (p.edge(other).lanesF == 0) != (p.edge(other).lanesB == 0), "two carriageways");
  const std::optional<gen::MedianCut> cut = gen::lookAcross(p.world(), e, e.len / 2);
  CHECK(cut && cut->partner == &p.edge(other) && cut->g1 - cut->g0 > 10, "the other carriageway across the median");
  if (!cut) return;
  p.select(mid);
  SectionStrip strip(RoadNetHost{p.ed.get(), nullptr, nullptr, nullptr});
  CHECK(strip.change([](Section& s) { return setBandOption(s, "median", 0, "md", MEDIAN_GRASS); }), "the median: grass");
  p.settle();
  RoadRegen* rr = p.ed->roadRegen();
  CHECK(rr && rr->made() && p.edge(mid).median == MEDIAN_GRASS, "made anew");
  if (!rr || !rr->made()) return;
  CHECK(structOf(*rr->made()) == 0 && wallsOf(*rr->made()) == 0, "grass: nothing stands there");
  // a hedge
  CHECK(strip.change([](Section& s) { return setBandOption(s, "median", 0, "md", MEDIAN_HEDGE); }), "a hedge");
  p.settle();
  rr = p.ed->roadRegen();
  CHECK((p.edge(mid).median & MEDIAN_HEDGE) != 0 && structOf(*rr->made()) > 20 && wallsOf(*rr->made()) >= 4, "the hedge is made: %zu triangles, %zu walls", structOf(*rr->made()), wallsOf(*rr->made()));
  {
    const Edge& now = p.edge(mid);
    const int side = gen::medianSide(now);
    const std::array<double, 2> reach = structReach(*rr->made(), now);
    const double lo = side > 0 ? reach[0] : -reach[1], hi = side > 0 ? reach[1] : -reach[0];
    CHECK(lo > cut->g0 && hi < cut->g1 && hi - lo < 1.2, "in the middle of the median (%.2f … %.2f m of %.2f … %.2f)", lo, hi, cut->g0, cut->g1);
    double top = -1e9;
    for (const auto& t : rr->made()->tiles)
      for (size_t i = 1; i < t->struct_.pos.size(); i += 3) top = std::max(top, t->struct_.pos[i]);
    CHECK(top > 100 + 1.0 && top < 100 + 1.6, "1.2 m high (%.2f)", top - 100);
    // the tiles' own structures and walls there are masked: where the hedge stands, not on the carriageways
    PolySample s;
    samplePolyline(now.pl, now.len / 2, s);
    const double m = (cut->g0 + cut->g1) / 2 * side;
    CHECK(rr->hedgeMasked(s.x + s.tz * m, s.y + 0.5, s.z - s.tx * m) && rr->furnitureMasked(s.x + s.tz * m, s.y + 0.5, s.z - s.tx * m), "the tile's own hedge is masked in the median");
    CHECK(!rr->hedgeMasked(s.x, s.y + 0.5, s.z) && !rr->hedgeMasked(s.x + s.tz * m, s.y + 8, s.z - s.tx * m), "not on the carriageway, not a bridge above");
    // (3 m beside the hedge, still in the median: a tram's rails there are the tile's structures too – they stay)
    const double beside = m + 3 * side;
    CHECK(std::abs(beside) > cut->g0 && std::abs(beside) < cut->g1 && !rr->furnitureMasked(s.x + s.tz * beside, s.y + 0.1, s.z - s.tx * beside), "only where the hedge stands: not the rest of the median");
    size_t tri = 0, walls = 0;
    for (const std::string& key : rr->tilesTouched()) {
      tri += rr->furnitureTriangles(key);
      walls += rr->furnitureWalls(key);
      if (rr->furnitureWalls(key)) CHECK(rr->furnitureWallsOf(key) && rr->furnitureWallsOf(key)->size() == rr->furnitureWalls(key) * 5, "the walls of the tile");
    }
    CHECK(tri == structOf(*rr->made()) && walls == wallsOf(*rr->made()), "by the tiles: %zu triangles, %zu walls", tri, walls);
  }
  // trees beside it
  CHECK(strip.change([](Section& s) { return setBandOption(s, "median", 0, "md", MEDIAN_TREES); }), "and trees");
  p.settle();
  {
    const Edge& now = p.edge(mid);
    CHECK((now.median & (MEDIAN_HEDGE | MEDIAN_TREES)) == (MEDIAN_HEDGE | MEDIAN_TREES), "hedge and trees");
    const std::vector<double> trees = streetTreesOf(p.world(), now);
    CHECK(trees.size() >= 5 * 3, "trees along the median: %zu", trees.size() / 5);
    PolyProjection pr;
    const int side = gen::medianSide(now);
    for (size_t i = 0; i + 4 < trees.size(); i += 5) {
      projectOnPolyline(now.pl, trees[i], trees[i + 2], pr);
      CHECK(pr.off * side > cut->g0 && pr.off * side < cut->g1, "in the median (%.2f m off)", pr.off * side);
    }
    const std::array<double, 2> at = middleOf(now);
    Lists l;
    listsOf(p, at[0], at[1], l);
    CHECK(static_cast<size_t>(l.stats.treesCame) == trees.size() / 5, "in the tile's list: %d", l.stats.treesCame);
  }
  // all of it away again
  CHECK(strip.change([](Section& s) { return setBandOption(s, "median", 0, "md", MEDIAN_HEDGE) && setBandOption(s, "median", 0, "md", MEDIAN_TREES); }), "grass only");
  p.settle();
  rr = p.ed->roadRegen();
  CHECK(p.edge(mid).median == MEDIAN_GRASS && structOf(*rr->made()) == 0 && wallsOf(*rr->made()) == 0 && streetTreesOf(p.world(), p.edge(mid)).empty(), "no hedge, no walls, no trees");
}

// --- a build-out -----------------------------------------------------------------------------------------------------

void buildOut() {
  Place p;
  const int mid = p.street(1, 1, 2, 1);
  p.select(mid);
  const double s = p.edge(mid).len / 2;
  CHECK(p.ed->addRoadFeature("buildout", s, 1), "a build-out on the left");
  p.settle();
  const Edge& e = p.edge(mid);
  CHECK(e.narrow && e.narrow->size() == 1, "the road has it");
  RoadRegen* rr = p.ed->roadRegen();
  CHECK(rr && rr->made(), "made anew");
  if (!rr || !rr->made() || !e.narrow || e.narrow->empty()) return;
  const Narrowing& nb = (*e.narrow)[0];
  const bool planted = nb.depth >= 0.9 && nb.s1 - nb.s0 >= 2.5 && !(nb.flags & BO_BARE);
  const bool beacon = (nb.flags & BO_BEACON) != 0;
  CHECK(planted || beacon, "a bed with something on it (depth %.2f, %.1f m long, flags %d)", nb.depth, nb.s1 - nb.s0, nb.flags);
  // its shrub and its beacon are structures made anew: on the bed
  const size_t tri = structOf(*rr->made());
  CHECK(tri >= (planted ? 10u : 0u) + (beacon ? 40u : 0u), "the shrub and the beacon are drawn: %zu triangles", tri);
  PolyProjection pr;
  for (const auto& t : rr->made()->tiles)
    for (size_t i = 0; i + 2 < t->struct_.pos.size(); i += 3) {
      projectOnPolyline(e.pl, t->struct_.pos[i], t->struct_.pos[i + 2], pr);
      CHECK(pr.s > nb.s0 - 0.1 && pr.s < nb.s1 + 0.1 && pr.off * nb.side > e.width / 2 - nb.depth - 0.1 && pr.off * nb.side < e.width / 2 + 0.1, "on the bed (%.1f m along, %.2f m off)", pr.s, pr.off);
    }
  // its tree is in the tile's list
  const std::vector<double> trees = streetTreesOf(p.world(), e);
  CHECK(trees.size() == (planted && !(nb.flags & BO_NO_TREE) ? 5u : 0u), "its tree: %zu", trees.size() / 5);
  const std::array<double, 2> at = middleOf(e);
  Lists l;
  listsOf(p, at[0], at[1], l);
  CHECK(l.trees.size() == trees.size(), "in the tile's list");
  // (the map had no bed there: nothing of the tile's structures is masked on the carriageway – a tram's rails stay)
  PolySample on;
  samplePolyline(e.pl, s, on);
  const double off = (e.width / 2 - nb.depth / 2) * nb.side;
  CHECK(!rr->furnitureMasked(on.x + on.tz * off, on.y + 0.4, on.z - on.tx * off), "nothing of the map stood there: nothing masked");
  // taken away
  CHECK(p.ed->removeRoadFeature("buildout", 0), "taken away");
  p.settle();
  rr = p.ed->roadRegen();
  CHECK(rr && rr->made() && structOf(*rr->made()) == 0 && streetTreesOf(p.world(), p.edge(mid)).empty(), "no shrub, no beacon, no tree");
  Lists none;
  listsOf(p, at[0], at[1], none);
  CHECK(none.trees.empty(), "none in the list");

  // a build-out of the map taken away: what the tile shows on its bed is masked – there only
  Place q([](Town& t) {
    EdgeJson& street = t.json.edges[static_cast<size_t>(t.street(1, 1, 2, 1))];
    street.bo = std::vector<double>{50, 1, 5, 0, static_cast<double>(BO_BEACON)};
  });
  const int qmid = q.street(1, 1, 2, 1);
  CHECK(q.edge(qmid).narrow && q.edge(qmid).narrow->size() == 1, "the map's street has a build-out");
  if (!q.edge(qmid).narrow || q.edge(qmid).narrow->empty()) return;
  const Narrowing was = (*q.edge(qmid).narrow)[0];
  q.select(qmid);
  CHECK(q.ed->removeRoadFeature("buildout", 0), "the map's build-out taken away");
  q.settle();
  RoadRegen* qr = q.ed->roadRegen();
  CHECK(qr && qr->made() && structOf(*qr->made()) == 0 && !(q.edge(qmid).narrow && !q.edge(qmid).narrow->empty()), "gone from the road, nothing made for it");
  if (!qr) return;
  const Edge& qe = q.edge(qmid);
  const auto place = [&](double along, double across, double up) {
    PolySample o;
    samplePolyline(qe.pl, along, o);
    return std::array<double, 3>{o.x + o.tz * across, o.y + up, o.z - o.tx * across};
  };
  const double mid0 = (was.s0 + was.s1) / 2, in = (qe.width / 2 - was.depth / 2) * was.side;
  const std::array<double, 3> bed = place(mid0, in, 0.4), above = place(mid0, in, 6), across = place(mid0, -in, 0.4), along = place(mid0 + 20, in, 0.4),
                              garden = place(mid0, (qe.width / 2 + qe.swL + 4) * was.side, 0.4);
  CHECK(qr->furnitureMasked(bed[0], bed[1], bed[2]), "the tile's own shrub and beacon on the bed are masked");
  CHECK(!qr->furnitureMasked(above[0], above[1], above[2]), "a bridge over the road is not");
  CHECK(!qr->furnitureMasked(across[0], across[1], across[2]) && !qr->furnitureMasked(along[0], along[1], along[2]), "nor the carriageway's other side, nor 20 m further along (a tram's rails stay)");
  CHECK(!qr->furnitureMasked(garden[0], garden[1], garden[2]), "nor a garden wall beside the road");
}

// --- a parking strip -------------------------------------------------------------------------------------------------

void strips() {
  // the model: the three members of a strip
  {
    Section s;
    s.lf = s.lb = 1;
    s.laneRoom = 5.5;
    s.l.walk = s.r.walk = 2.2;
    CHECK(!setBandOption(s, "park", 1, "pm", 1), "no strip: nothing to mark");
    CHECK(addBand(s, "park", 1), "a strip on the right");
    CHECK(bandOption(s, "park", 1, "pm") == 0 && bandOption(s, "park", 1, "pq") == -1 && bandOption(s, "park", 1, "pt") == 0, "not marked, the usual share of cars, no trees");
    CHECK(setBandOption(s, "park", 1, "pm", 1) && !setBandOption(s, "park", 1, "pm", 1) && bandOption(s, "park", 1, "pm") == 1, "marked, once");
    CHECK(setBandOption(s, "park", 1, "pq", 40) && bandOption(s, "park", 1, "pq") == 40 && std::abs(s.side(1).x.at("pq").number - 0.4) < 1e-9, "four bays in ten taken");
    CHECK(setBandOption(s, "park", 1, "pq", -1) && bandOption(s, "park", 1, "pq") == -1 && s.side(1).x.at("pq").isNull(), "as usual again");
    CHECK(setBandOption(s, "park", 1, "pt", 20) && bandOption(s, "park", 1, "pt") == 20 && setBandOption(s, "park", 1, "pt", 0) && s.side(1).x.at("pt").isNull(), "a tree every 20 m, none again");
    CHECK(setBandOption(s, "park", 1, "pm", 0) && s.side(1).x.at("pm").isNull(), "not marked again");
  }
  Place p;
  const int mid = p.street(1, 1, 2, 1);
  p.select(mid);
  SectionStrip strip(RoadNetHost{p.ed.get(), nullptr, nullptr, nullptr});
  CHECK(strip.change([](Section& s) { return addBand(s, "park", 1); }), "a parking strip on the right");
  p.settle();
  RoadRegen* rr = p.ed->roadRegen();
  CHECK(rr && rr->made() && p.edge(mid).xr && p.edge(mid).xr->p, "made anew");
  if (!rr || !rr->made()) return;
  const size_t plain = paintOf(*rr->made());
  // its bays marked
  CHECK(strip.change([](Section& s) { return setBandOption(s, "park", 1, "pm", 1); }), "the bays marked with lines");
  p.settle();
  rr = p.ed->roadRegen();
  {
    const Edge& e = p.edge(mid);
    const std::optional<gen::SideParking> sp = gen::sideParking(e, -1);
    CHECK(e.xr && e.xr->pm && *e.xr->pm == 1 && sp && sp->bays.size() >= 6, "the record says so; %zu bays", sp ? sp->bays.size() : 0);
    // (a line along the lanes' side and one between every two bays: two triangles each at least)
    CHECK(sp && paintOf(*rr->made()) >= plain + 2 * sp->bays.size(), "the lines are painted: %zu triangles of paint, %zu before", paintOf(*rr->made()), plain);
  }
  // a tree bulb every 20 m
  size_t bays = 0;
  {
    const std::optional<gen::SideParking> sp = gen::sideParking(p.edge(mid), -1);
    bays = sp ? sp->bays.size() : 0;
    CHECK(sp && gen::carsOf(p.world(), p.edge(mid), *sp).size() <= bays, "cars in some of the bays");
  }
  CHECK(strip.change([](Section& s) { return setBandOption(s, "park", 1, "pt", 20); }), "a tree every 20 m");
  p.settle();
  rr = p.ed->roadRegen();
  {
    const Edge& e = p.edge(mid);
    const std::optional<gen::SideParking> sp = gen::sideParking(e, -1);
    size_t bulbs = 0;
    for (const gen::Bay& b : sp ? sp->bays : std::vector<gen::Bay>()) bulbs += b.tree ? 1 : 0;
    CHECK(e.xr && e.xr->pt && *e.xr->pt == 20 && bulbs >= 2, "bulbs in place of bays: %zu of %zu", bulbs, bays);
    const std::vector<double> trees = streetTreesOf(p.world(), e);
    CHECK(trees.size() == bulbs * 5, "a tree in each: %zu", trees.size() / 5);
    PolyProjection pr;
    for (size_t i = 0; i + 4 < trees.size(); i += 5) {
      projectOnPolyline(e.pl, trees[i], trees[i + 2], pr);
      CHECK(sp && -pr.off > sp->inner - 0.05 && -pr.off < sp->outer + 0.05 && trees[i + 3] >= 8, "in the strip (%.2f m off), a street tree", -pr.off);
    }
    // the beds: grass on the carriageway where the strip is
    size_t grass = 0;
    for (const auto& t : rr->made()->tiles)
      for (size_t i = 0; i < t->ground.a8.size(); i++) {
        if (static_cast<int>(t->ground.a8[i]) != GM_VERGE) continue;
        projectOnPolyline(e.pl, t->ground.pos[i * 3], t->ground.pos[i * 3 + 2], pr);
        if (-pr.off < e.width / 2 + 0.05 && -pr.off > e.width / 2 - 3) grass++;
      }
    CHECK(grass >= bulbs * 4, "the beds are made: %zu corners of grass on the carriageway", grass);
    // no car where a tree stands; every other bay taken when all are
    CHECK(strip.change([](Section& s) { return setBandOption(s, "park", 1, "pq", 100); }), "every bay taken");
    p.settle();
    const std::optional<gen::SideParking> full = gen::sideParking(p.edge(mid), -1);
    size_t free = 0;
    for (const gen::Bay& b : full ? full->bays : std::vector<gen::Bay>()) free += b.tree ? 0 : 1;
    const std::vector<ParkedCar> cars = full ? gen::carsOf(p.world(), p.edge(mid), *full) : std::vector<ParkedCar>();
    CHECK(full && cars.size() == free && free + bulbs == full->bays.size(), "a car in every bay but the bulbs: %zu cars, %zu bays, %zu bulbs", cars.size(), full ? full->bays.size() : 0, bulbs);
    CHECK(strip.change([](Section& s) { return setBandOption(s, "park", 1, "pq", 0); }), "no cars");
    p.settle();
    const std::optional<gen::SideParking> empty = gen::sideParking(p.edge(mid), -1);
    CHECK(empty && gen::carsOf(p.world(), p.edge(mid), *empty).empty(), "none");
  }
}

// --- the screen ------------------------------------------------------------------------------------------------------

void screen() {
  Place p;
  const dom::El ui = dom::el("div");
  const dom::El canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 450});
  RoadNetHost rh;
  rh.editor = p.ed.get();
  rh.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  std::shared_ptr<Shell> shellPtr;
  rh.redraw = [&] {
    if (shellPtr) shellPtr->refresh();
  };
  RoadNetTool roads(rh);
  ShellHost h;
  h.ui = ui;
  h.canvas = canvas;
  const std::shared_ptr<Camera> camera = perspectiveCamera(50, 16.0 / 9, 0.5, 4000);
  h.camera = camera;
  h.editor = p.ed.get();
  h.lang = [] { return std::string("en"); };
  h.heightAt = [](double, double) { return 100.0; };
  h.inspectorExtra = [&](const dom::El& into, const Thing& thing) { roads.inspector(into, thing); };
  shellPtr = std::make_shared<Shell>(std::move(h));
  Shell& shell = *shellPtr;
  p.ed->onChange = [&] { shell.refresh(); };
  shell.open(1150, 100, 1100);
  const int mid = p.street(1, 1, 2, 1);
  p.select(mid);
  shell.refresh();
  const auto q = [&](const std::string& sel) { return shell.inspector.querySelector(sel); };
  // a parking strip on the right, its sheet
  q(".ed-sec-addR").click();
  q(".ed-sec-add-park").click();
  p.settle();
  CHECK(p.edge(mid).xr && p.edge(mid).xr->p && static_cast<bool>(q(".ed-sec-detail")), "a parking strip, its sheet open");
  const auto row = [&](const std::string& text) {
    for (const dom::El& r : shell.inspector.querySelectorAll(".ed-sec-detail .ed-row"))
      if (static_cast<bool>(r.querySelector("label")) && r.querySelector("label").textContent() == text) return r;
    return dom::El();
  };
  CHECK(static_cast<bool>(row("Bays")) && static_cast<bool>(row("Cars parked")) && static_cast<bool>(row("A tree every")), "its rows: the bays' lines, the cars, the trees");
  if (!row("Bays") || !row("Cars parked") || !row("A tree every")) return;
  CHECK(row("Bays").querySelector(".ed-choice").textContent().find("Marked with lines") != std::string::npos && !row("Bays").querySelector(".ed-choice").hasClass("on"), "not marked yet");
  row("Bays").querySelector(".ed-choice").click();
  p.settle();
  CHECK(p.edge(mid).xr && p.edge(mid).xr->pm && *p.edge(mid).xr->pm == 1 && row("Bays").querySelector(".ed-choice").hasClass("on"), "marked");
  CHECK(row("Cars parked").querySelector("output").textContent() == "as usual", "the cars: %s", row("Cars parked").querySelector("output").textContent().c_str());
  row("Cars parked").querySelectorAll(".ed-step")[1].click();
  p.settle();
  CHECK(p.edge(mid).xr->pq && std::abs(*p.edge(mid).xr->pq - 0.9) < 1e-9 && row("Cars parked").querySelector("output").textContent() == "90 %", "nine bays in ten: %s",
        row("Cars parked").querySelector("output").textContent().c_str());
  row("Cars parked").querySelectorAll(".ed-step")[0].click();
  p.settle();
  CHECK(std::abs(*p.edge(mid).xr->pq - 0.8) < 1e-9, "one step fewer");
  CHECK(row("A tree every").querySelector("output").textContent() == "none", "no trees: %s", row("A tree every").querySelector("output").textContent().c_str());
  row("A tree every").querySelectorAll(".ed-step")[1].click();
  p.settle();
  CHECK(p.edge(mid).xr->pt && *p.edge(mid).xr->pt == 20 && row("A tree every").querySelector("output").textContent() == "20 m", "a tree every 20 m: %s",
        row("A tree every").querySelector("output").textContent().c_str());
  // (every text of the lane in English)
  for (const char* key : {"ed.n26.park.bays", "ed.n26.park.marked", "ed.n26.park.cars", "ed.n26.park.usual", "ed.n26.park.trees", "ed.n26.park.noTrees", "ed.n26.ter.houses"})
    CHECK(text(key, "en") != key && !text(key, "en").empty(), "%s has its text", key);
  shell.close();
}

}  // namespace

int main() {
  lamps();
  plat::localStorage().removeItem(SESSION_KEY);
  verges();
  plat::localStorage().removeItem(SESSION_KEY);
  median();
  plat::localStorage().removeItem(SESSION_KEY);
  buildOut();
  plat::localStorage().removeItem(SESSION_KEY);
  strips();
  plat::localStorage().removeItem(SESSION_KEY);
  screen();
  plat::localStorage().removeItem(SESSION_KEY);
  if (failures) {
    std::printf("editor_street_things_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_street_things_test: ok");
  return 0;
}
