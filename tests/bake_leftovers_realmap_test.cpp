// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What stands along a road follows its record – on the real map, in the world with the patch and in the part baked
 * from it (2.6.0, lane n; docs/EDITOR.md 5.11, docs/BAKE.md "2.6.0, lane n"):
 *
 *  - a lit street made dark: the map's lamps along it are out of its tiles' lists, those of the other streets stay;
 *  - a verge with trees laid along a street: its trees are in the tiles' lists, a tree every 10 m;
 *  - a build-out put on a street: its shrub and beacon are in the tile's structures (the overlay beside the tile's
 *    own), its tree in the list;
 *  - the bake: every operation baked, the map with the part is the map with the patch (`proveBake`), and the tiles of
 *    the part have it all by themselves – no lamps there, the trees as the map's own, the structures in the tile's mesh.
 *
 * (Reads the real map – MAP_DIR, `realMapDir` –: CI's job "Real map".  No "LINK" line: the bake needs every layer.)
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "editor/bake.h"
#include "editor/editor.h"
#include "editor/tools/roadregen.h"
#include "editor/tools/streetthings.h"
#include "game_realmap.h"
#include "patch/format.h"
#include "patch/worldrules.h"
#include "platform/native/native.h"
#include "render/tiles.h"
#include "world/mapfiles.h"
#include "world/mappart.h"
#include "world/narrowing.h"
#include "world/tilefmt.h"
#include "world/world.h"
#include "world/xsection.h"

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

/** an edge's ref as the editor writes it: its number, its OSM ids, the anchors at a quarter, half and three quarters */
patch::Ref edgeRef(const Edge& e) {
  patch::Ref r;
  r.k = "edge";
  r.n = e.id;
  r.osm = {e.osm, e.a ? e.a->osm : 0, e.b ? e.b->osm : 0};
  const std::vector<double>& p = e.pl.pts;
  const size_t n = p.size() / 3;
  for (const double f : {0.25, 0.5, 0.75}) {
    const size_t i = std::min(n - 1, static_cast<size_t>(std::floor(f * static_cast<double>(n - 1) + 0.5)));
    r.at.push_back(p[i * 3]);
    r.at.push_back(p[i * 3 + 2]);
  }
  r.len = e.len;
  r.cls = e.cls;
  r.name = e.name;
  return r;
}

/** the tiles a road and 25 m round it reach into */
std::vector<std::string> tilesOf(const BakeWorld& w, const Edge& e) {
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  for (size_t i = 0; i + 2 < e.pl.pts.size(); i += 3) {
    x0 = std::min(x0, e.pl.pts[i]);
    x1 = std::max(x1, e.pl.pts[i]);
    z0 = std::min(z0, e.pl.pts[i + 2]);
    z1 = std::max(z1, e.pl.pts[i + 2]);
  }
  return tilesInBox(w.map->tiles, {x0 - 25, z0 - 25, x1 + 25, z1 + 25});
}

/** the lamps of the tiles' lists that stand along a road, between its junctions (one tile at a time: the bake's world holds one) */
size_t lampsAlong(BakeWorld& w, const Edge& e) {
  size_t n = 0;
  const double reach = e.width / 2 + std::max(e.swL, e.swR) + 1.6;
  PolyProjection pr;
  for (const std::string& key : tilesOf(w, e)) {
    LoadedTile* t = plat::native::wait(w.loadTile(key));
    if (!t) continue;
    for (const TileObject& o : t->header.objects) {
      if (o.k != "lamp") continue;
      projectOnPolyline(e.pl, o.x, o.z, pr);
      if (pr.s > e.cutA + 3 && pr.s < e.len - e.cutB - 3 && std::abs(pr.off) <= reach && pr.d2 <= reach * reach) n++;
    }
  }
  return n;
}

/** the trees of the tiles' lists beside a road: between `lo` and `hi` metres to its left (+) or right (−) */
size_t treesBeside(BakeWorld& w, const Edge& e, int side, double lo, double hi) {
  size_t n = 0;
  PolyProjection pr;
  for (const std::string& key : tilesOf(w, e)) {
    LoadedTile* t = plat::native::wait(w.loadTile(key));
    const SectionArray* trees = t ? t->data.get("trees") : nullptr;
    if (!trees || trees->type != SectionType::F32) continue;
    for (size_t i = 0; i + 4 < trees->f32.size(); i += 5) {
      projectOnPolyline(e.pl, trees->f32[i], trees->f32[i + 2], pr);
      if (pr.s > 0.5 && pr.s < e.len - 0.5 && pr.off * side >= lo && pr.off * side <= hi && pr.d2 < 40.0 * 40.0) n++;
    }
  }
  return n;
}

/** the triangles of a layer of the tiles along a road that the picture shows: the tile's own (as far as they are not masked) and the overlays' */
size_t trianglesOf(BakeWorld& w, const Edge& e, const std::string& layer) {
  size_t n = 0;
  for (const std::string& key : tilesOf(w, e)) {
    LoadedTile* t = plat::native::wait(w.loadTile(key));
    if (!t || !t->group) continue;
    for (const ObjectPtr& o : t->group->children) {
      if (!o || o->name != layer || o->type != ObjectType::Mesh) continue;
      const Mesh& m = static_cast<const Mesh&>(*o);
      if (m.geometry && m.geometry->index) n += static_cast<size_t>(m.geometry->index->length()) / 3;
    }
  }
  return n;
}

}  // namespace

int main() {
  const std::string dir = realMapDir();
  if (dir.empty()) {
    std::puts("bake_leftovers_realmap_test: SKIP (no map)");
    return 0;
  }
  std::shared_ptr<MapFiles> files = diskFiles(dir);
  auto doc = std::make_shared<patch::PatchDoc>();
  doc->id = "p-bakelane26n";
  doc->title = "what stands along a road";
  int dark = -1, other = -1, green = -1, narrow = -1;
  size_t lampsThen = 0, lampsOther = 0, vergeThen = 0, structThen = 0, bedTreesThen = 0;
  double gx = 0, gz = 0;
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, {}));
    World& world = w->map->world;
    doc->base.push_back(patch::Base{"", world.json.meta.generated, world.json.meta.patched});
    double x = 0, z = 0;
    if (!world.json.spawns.empty()) {
      x = world.json.spawns[0].x;
      z = world.json.spawns[0].z;
    } else if (!world.json.places.empty()) {
      x = world.json.places[0].x;
      z = world.json.places[0].z;
    }
    plat::native::wait(w->loadAround(x, z, 900));
    std::vector<std::pair<double, const Edge*>> near;
    for (const Edge* e : world.allEdges) {
      if (e->lanesF != 1 || e->lanesB != 1 || e->len < 80 || e->len > 260 || e->pl.pts.size() < 6 || e->layer != 0 || (e->flags & (EF_BRIDGE | EF_TUNNEL))) continue;
      if (!e->a || !e->b || e->a->stub || e->b->stub || e->swL < 1.5 || e->swR < 1.5 || e->narrow || e->xl || e->xr) continue;
      const size_t m = e->pl.pts.size() / 6 * 3;
      const double d = std::hypot(e->pl.pts[m] - x, e->pl.pts[m + 2] - z);
      if (d < 800) near.push_back({d, e});
    }
    std::sort(near.begin(), near.end(), [](const auto& a, const auto& b) { return a.first < b.first || (a.first == b.first && a.second->id < b.second->id); });
    std::printf("  %zu plain streets with pavements within 800 m of %.0f, %.0f\n", near.size(), x, z);
    // a lit street with the map's lamps along it, and another one; a street for the verge; one for the build-out
    for (const auto& [d, e] : near) {
      if (!patch::lampsAlong(*e)) continue;
      const size_t lamps = lampsAlong(*w, *e);
      if (lamps < 2) continue;
      if (dark < 0) {
        dark = e->id;
        lampsThen = lamps;
      } else if (other < 0 && e->a != world.edges[dark]->a && e->a != world.edges[dark]->b && e->b != world.edges[dark]->a && e->b != world.edges[dark]->b) {
        other = e->id;
        lampsOther = lamps;
      }
      if (dark >= 0 && other >= 0) break;
    }
    for (const auto& [d, e] : near) {
      if (e->id == dark || e->id == other) continue;
      if (green < 0) green = e->id;
      else if (narrow < 0 && e->width >= 5 && e->len >= 100) narrow = e->id;
      if (green >= 0 && narrow >= 0) break;
    }
    CHECK(dark >= 0 && other >= 0 && green >= 0 && narrow >= 0, "streets for it all (lit %d, lit %d, for a verge %d, for a build-out %d)", dark, other, green, narrow);
    if (dark < 0 || other < 0 || green < 0 || narrow < 0) return 1;
    const Edge& a = *world.edges[dark];
    const Edge& g = *world.edges[green];
    const Edge& b = *world.edges[narrow];
    std::printf("  lit: %d '%s' (%zu lamps), %d '%s' (%zu lamps); a verge for %d '%s' (%.0f m); a build-out on %d '%s'\n", dark, a.name.c_str(), lampsThen, other, world.edges[other]->name.c_str(), lampsOther,
                green, g.name.c_str(), g.len, narrow, b.name.c_str());
    vergeThen = treesBeside(*w, g, 1, g.width / 2, g.width / 2 + 1.5);
    structThen = trianglesOf(*w, b, "struct");
    bedTreesThen = treesBeside(*w, b, 1, 0, b.width / 2);
    // the patch: the street dark; a verge of 1.5 m with trees on the left of the other; a build-out with a beacon
    {
      patch::Op o;
      o.op = "set";
      o.t = edgeRef(a);
      o.v = Json::makeObject();
      o.v.set("f&16", 0.0);
      o.was = Json::makeObject();
      o.was.set("f&16", 1.0);
      doc->ops.push_back(o);
    }
    {
      patch::Op o;
      o.op = "set";
      o.t = edgeRef(g);
      o.v = Json::makeObject();
      o.v.set("xl.v", 1.5);
      o.v.set("xl.vt", 1.0);
      o.v.set("sl", g.swL + 1.5);
      o.was = Json::makeObject();
      o.was.set("sl", g.swL);
      doc->ops.push_back(o);
      PolySample s;
      samplePolyline(g.pl, g.len / 2, s);
      gx = s.x;
      gz = s.z;
    }
    {
      patch::Op o;
      o.op = "set";
      o.t = edgeRef(b);
      o.v = Json::makeObject();
      Json bo = Json::makeArray();
      for (const double v : {b.len / 2, 1.0, 5.0, 0.0, static_cast<double>(BO_BEACON)}) bo.push(Json(v));
      o.v.set("bo", bo);
      doc->ops.push_back(o);
    }
    patch::describe(*doc);
  }
  std::vector<std::shared_ptr<const patch::PatchDoc>> patches{doc};

  // --- the world with the patch -------------------------------------------------------------------------------------
  size_t vergeNow = 0, bedTreesNow = 0, structNow = 0;
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, patches));
    World& world = w->map->world;
    plat::native::wait(w->loadAround(gx, gz, 1200));
    const Edge* a = world.edges[dark];
    const Edge* o = world.edges[other];
    const Edge* g = world.edges[green];
    const Edge* b = world.edges[narrow];
    CHECK(a && o && g && b, "the streets are there");
    if (!a || !o || !g || !b) return 1;
    std::printf("%s", w->set->reportText().c_str());
    CHECK(!(a->flags & EF_LIT) && w->set->streetBase.count(dark) == 1, "the street is dark; its record of the map is kept");
    CHECK(lampsAlong(*w, *a) == 0, "its lamps are out of the tiles' lists (%zu left of %zu)", lampsAlong(*w, *a), lampsThen);
    CHECK(lampsAlong(*w, *o) == lampsOther, "the other street's stand: %zu of %zu", lampsAlong(*w, *o), lampsOther);
    CHECK(g->xl && g->xl->vt && *g->xl->vt == 1 && g->xl->v, "the verge with trees is in the record");
    const std::vector<double> planted = streetTreesOf(world, *g);
    vergeNow = treesBeside(*w, *g, 1, g->width / 2, g->width / 2 + 1.5);
    CHECK(planted.size() >= 5 * 3 && vergeNow >= vergeThen + planted.size() / 5, "its trees are in the tiles' lists: %zu there (%zu before), %zu planted", vergeNow, vergeThen, planted.size() / 5);
    CHECK(b->narrow && b->narrow->size() == 1, "the build-out is in the record");
    RoadRegen* rr = w->editor->roadRegen();
    // (a road is made anew when one of its tiles comes: the tiles first)
    structNow = trianglesOf(*w, *b, "struct");
    rr = w->editor->roadRegen();
    size_t furniture = 0;
    if (rr)
      for (const std::string& key : rr->tilesTouched()) furniture += rr->furnitureTriangles(key);
    CHECK(rr && rr->made(), "the roads are made anew");
    CHECK(furniture >= 40, "the build-out's shrub and beacon are made: %zu triangles", furniture);
    CHECK(structNow >= structThen + 40, "… and drawn with the tile's structures: %zu triangles (%zu before)", structNow, structThen);
    bedTreesNow = treesBeside(*w, *b, 1, 0, b->width / 2);
    const bool tree = b->narrow && !b->narrow->empty() && (*b->narrow)[0].depth >= 0.9 && !((*b->narrow)[0].flags & (BO_BARE | BO_NO_TREE));
    CHECK(bedTreesNow == bedTreesThen + (tree ? 1 : 0), "its tree is in the list: %zu on the carriageway's left half (%zu before)", bedTreesNow, bedTreesThen);
  }

  // --- the bake -----------------------------------------------------------------------------------------------------
  BakeOptions options;
  options.n = 1;
  const BakeResult r = plat::native::wait(bake(files, patches, options));
  CHECK(r.ok, "baked (%s)", r.error.c_str());
  for (const BakeOp& o : r.left) std::printf("  left %s op %zu %s: %s\n", o.patch.c_str(), o.op, o.what.c_str(), o.why.c_str());
  for (const std::string& n : r.notes) std::printf("  note: %s\n", n.c_str());
  CHECK(r.left.empty() && r.rest.empty() && r.baked.size() == doc->ops.size(), "every operation baked (%zu of %zu)", r.baked.size(), doc->ops.size());
  CHECK(!r.tilesWritten.empty() && !r.chunksWritten.empty(), "tiles (%zu) and chunks (%zu) written", r.tilesWritten.size(), r.chunksWritten.size());
  if (!r.ok) return 1;
  size_t shots = 0;
  const std::string diff = plat::native::wait(proveBake(files, patches, r, &shots));
  CHECK(diff.empty() && shots > 0, "the map with the part is the map with the patch (%zu tiles):\n%s", shots, diff.c_str());
  {
    // the part by itself: no patch, the same streets
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(filesWithPart(files, r), {}));
    World& world = w->map->world;
    plat::native::wait(w->loadAround(gx, gz, 1200));
    const Edge* a = world.edges[dark];
    const Edge* o = world.edges[other];
    const Edge* g = world.edges[green];
    const Edge* b = world.edges[narrow];
    CHECK(a && o && g && b && w->set->netBase.empty() && w->set->streetBase.empty(), "the map with the part, no patch");
    if (!a || !o || !g || !b) return 1;
    CHECK(!(a->flags & EF_LIT) && lampsAlong(*w, *a) == 0, "baked: the street is dark and has no lamps (%zu)", lampsAlong(*w, *a));
    CHECK(lampsAlong(*w, *o) == lampsOther, "baked: the other street's lamps stand (%zu of %zu)", lampsAlong(*w, *o), lampsOther);
    CHECK(g->xl && g->xl->vt && treesBeside(*w, *g, 1, g->width / 2, g->width / 2 + 1.5) == vergeNow, "baked: the verge's trees are the map's own (%zu of %zu)",
          treesBeside(*w, *g, 1, g->width / 2, g->width / 2 + 1.5), vergeNow);
    CHECK(b->narrow && trianglesOf(*w, *b, "struct") >= structThen + 40, "baked: the shrub and the beacon are in the tile's structures (%zu triangles, %zu before the patch)",
          trianglesOf(*w, *b, "struct"), structThen);
    CHECK(treesBeside(*w, *b, 1, 0, b->width / 2) == bedTreesNow, "baked: the bed's tree");
  }
  if (failures) {
    std::printf("bake_leftovers_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("bake_leftovers_realmap_test: ok");
  return 0;
}
