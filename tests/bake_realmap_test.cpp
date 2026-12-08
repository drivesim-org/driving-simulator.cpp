// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.3 (T1) on the real map: a patch baked into a part (editor/bake.h – what tools/dev/fs_bake does) is the same world
 * as the patch applied as an overlay (docs/BAKE.md "the proof").
 *
 * Round the first place the game starts at: a street's limit and pavement (its picture made anew: ground and paint
 * masked and meshed again), another street's limit, a sign put up and one of the tile's taken away, a tree planted,
 * the ground of a square made bare, a house deleted; (N6) a house made anew with a door and a balcony, another's collision
 * switched off, the far view round the tiles worked out anew.  Baked in memory (the map's folder is only read); then the map
 * with the patch as the overlay and the map with the part are compared – the network round the place, and the lists,
 * triangles of every layer, collisions and rasters of every tile the part holds and round it.  The net diff carries the
 * new limits for the planner.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/bake.h"
#include "editor/pick.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "game_realmap.h"
#include "patch/format.h"
#include "patch/terrain.h"
#include "platform/native/native.h"
#include "render/tiles.h"
#include "world/mapfiles.h"
#include "world/mappart.h"
#include "world/netdiff.h"
#include "world/world.h"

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

patch::Op setOp(const patch::Ref& t, const char* key, double v, double was) {
  patch::Op o;
  o.op = "set";
  o.t = t;
  o.v = Json::makeObject();
  o.v.set(key, v);
  o.was = Json::makeObject();
  o.was.set(key, was);
  return o;
}

}  // namespace

int main() {
  const std::string dir = realMapDir();
  if (dir.empty()) {
    std::puts("bake_realmap_test: SKIP (no map)");
    return 0;
  }
  std::shared_ptr<MapFiles> files = diskFiles(dir);
  // the map as it is: the place, a street there with pavements, another one, the tile of the first
  auto doc = std::make_shared<patch::PatchDoc>();
  doc->id = "p-bakereal01";
  doc->title = "bake on the real map";
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, {}));
    const World& world = w->map->world;
    doc->base.push_back(patch::Base{"", world.json.meta.generated, world.json.meta.patched});
    double x = 0, z = 0;
    if (!world.json.spawns.empty()) {
      x = world.json.spawns[0].x;
      z = world.json.spawns[0].z;
    } else if (!world.json.places.empty()) {
      x = world.json.places[0].x;
      z = world.json.places[0].z;
    }
    plat::native::wait(w->loadAround(x, z, 800));
    // the nearest streets of a town with a lane each way
    std::vector<std::pair<double, const Edge*>> near;
    for (const Edge* e : world.allEdges) {
      if (e->cls != RESIDENTIAL || e->lanesF != 1 || e->lanesB != 1 || e->len < 60 || e->len > 300 || e->pl.pts.size() < 6 || e->layer != 0) continue;
      const size_t m = e->pl.pts.size() / 6 * 3;
      near.push_back({std::hypot(e->pl.pts[m] - x, e->pl.pts[m + 2] - z), e});
    }
    std::sort(near.begin(), near.end(), [](const auto& a, const auto& b) { return a.first < b.first || (a.first == b.first && a.second->id < b.second->id); });
    CHECK(near.size() >= 2, "two streets near the place (%zu)", near.size());
    if (near.size() < 2) return 1;
    const Edge& e = *near[0].second;
    const Edge& f = *near[1].second;
    std::printf("  streets %d '%s' (%.0f m) and %d '%s', at %.0f, %.0f\n", e.id, e.name.c_str(), e.len, f.id, f.name.c_str(), x, z);
    const patch::Ref re = edgeRef(e);
    patch::Op a = setOp(re, "mf", e.maxF == 30 ? 20 : 30, e.maxF);
    a.v.set("sl", e.swL + 1.5);
    a.was.set("sl", e.swL);
    doc->ops.push_back(a);
    doc->ops.push_back(setOp(edgeRef(f), "mf", f.maxF == 20 ? 10 : 20, f.maxF));
    // the middle of the first street, and its tile
    const double mx = re.at[2], mz = re.at[3];
    const std::string key = tileKey(tileIndex(mx, w->map->tiles.x0, w->map->tiles.size), tileIndex(mz, w->map->tiles.z0, w->map->tiles.size));
    LoadedTile* t = plat::native::wait(w->loadTile(key));
    CHECK(t, "the tile %s", key.c_str());
    if (!t) return 1;
    patch::Op sign;
    sign.op = "add";
    sign.id = "1";
    sign.k = "sign";
    sign.v = Json::makeObject();
    sign.v.set("x", std::round((mx + 9) * 100) / 100);
    sign.v.set("z", std::round((mz + 9) * 100) / 100);
    sign.v.set("yaw", 0.5);
    Json plates = Json::makeArray();
    plates.push("274-30");
    sign.v.set("s", std::move(plates));
    sign.v.set("h", 2.2);
    doc->ops.push_back(sign);
    if (!t->header.signs.empty()) {
      const SignPost& s = t->header.signs[0];
      patch::Op del;
      del.op = "del";
      del.t.k = "sign";
      del.t.tile = key;
      del.t.n = 0;
      del.t.at = {s.x, s.z};
      del.t.code = s.s.empty() ? "" : s.s[0];
      doc->ops.push_back(del);
    }
    patch::Op tree;
    tree.op = "add";
    tree.id = "2";
    tree.k = "tree";
    tree.v = Json::makeObject();
    tree.v.set("x", std::round((mx - 12) * 100) / 100);
    tree.v.set("z", std::round((mz + 14) * 100) / 100);
    tree.v.set("h", 11);
    tree.v.set("kind", 1);
    doc->ops.push_back(tree);
    patch::Op area;
    area.op = "area";
    area.id = "3";
    area.p = {mx + 20, mz + 20, mx + 50, mz + 20, mx + 50, mz + 50, mx + 20, mz + 50};
    for (double& v : area.p) v = std::round(v * 100) / 100;
    area.rule = Json::makeObject();
    area.rule.set("cover", "bare");
    doc->ops.push_back(area);
    if (buildingCount(*t) > 0) {
      const std::vector<double> ring = buildingRing(*t, 0);
      patch::Op del;
      del.op = "del";
      del.t = buildingThing(*t, 0, ring[0], 0, ring[1]).ref;
      doc->ops.push_back(del);
    }
    // (N6) a house made anew higher with a door and a balcony, another's collision switched off: baked whole
    if (buildingCount(*t) > 2) {
      const std::vector<double> ring = buildingRing(*t, 1);
      BuildingSpec s;
      s.p = plainRing(ring);
      for (double& v : s.p) v = std::round(v * 100) / 100;
      s.h = storeysHeight(3);
      s.door = std::array<double, 4>{0, 1.5, 1, 2.1};
      s.balc = std::array<double, 4>{0, 2.5, 1.5, 1};
      patch::Op set;
      set.op = "set";
      set.t = buildingThing(*t, 1, ring[0], 0, ring[1]).ref;
      set.v = specRecord(s);
      if (s.p.size() >= 6) doc->ops.push_back(set);
      const std::vector<double> other = buildingRing(*t, 2);
      patch::Op col;
      col.op = "set";
      col.t = buildingThing(*t, 2, other[0], 0, other[1]).ref;
      col.v = Json::makeObject();
      col.v.set("col", 0);
      col.was = Json::makeObject();
      col.was.set("col", 1);
      doc->ops.push_back(col);
    }
    // (R5) a hollow in the ground beside the street: a metre and a half down
    {
      const TileHeader& h = t->header;
      const double step = h.size / (h.terrainN - 1);
      patch::HeightPatch hp;
      hp.tile = key;
      hp.i = std::clamp(static_cast<int>(std::floor((mx + 35 - (h.cx - h.size / 2)) / step)), 0, h.terrainN - 4);
      hp.j = std::clamp(static_cast<int>(std::floor((mz + 35 - (h.cz - h.size / 2)) / step)), 0, h.terrainN - 4);
      hp.w = hp.h = 3;
      hp.cm = {-50, -100, -50, -100, -150, -100, -50, -100, -50};
      doc->ops.push_back(patch::heightOp(hp));
    }
    std::printf("  %zu operations in tile %s (%zu signs, %zu houses)\n", doc->ops.size(), key.c_str(), t->header.signs.size(), buildingCount(*t));
  }
  patch::describe(*doc);
  std::vector<std::shared_ptr<const patch::PatchDoc>> patches{doc};
  BakeOptions options;
  options.n = 1;
  const BakeResult r = plat::native::wait(bake(files, patches, options));
  CHECK(r.ok, "baked (%s)", r.error.c_str());
  for (const BakeOp& o : r.left) std::printf("  left %s op %zu %s: %s\n", o.patch.c_str(), o.op, o.what.c_str(), o.why.c_str());
  for (const std::string& n : r.notes) std::printf("  note: %s\n", n.c_str());
  CHECK(r.left.empty() && r.rest.empty() && r.baked.size() == doc->ops.size(), "every operation baked (%zu of %zu)", r.baked.size(), doc->ops.size());
  CHECK(!r.tilesWritten.empty() && !r.chunksWritten.empty(), "tiles (%zu) and chunks (%zu) written", r.tilesWritten.size(), r.chunksWritten.size());
  CHECK(r.netDiff, "the new limits as a diff over the net");
  CHECK(r.info.edges.size() >= 2 && !r.info.structure && r.info.gone.empty(), "the roads changed, no structure (%zu changed, %zu gone, %d roads, %d junctions)", r.info.edges.size(),
        r.info.gone.size(), r.info.edgesCount, r.info.nodes);
  std::printf("  the part: %zu tiles, %zu map files, %zu bytes; %zu values of the far view\n", r.entry.tiles.size(), r.entry.maps.size(), r.tar().size(), r.farChanged);
  CHECK(r.farChanged > 0 && std::find(r.entry.maps.begin(), r.entry.maps.end(), "far.bin.gz") != r.entry.maps.end(), "(N6) the far view round the tiles written, in the part");
  // the net the game reads with the part: the limits
  {
    std::shared_ptr<MapLoader> map = plat::native::wait(MapLoader::open(filesWithPart(files, r)));
    CHECK(map->part && map->part->n == 1, "the part chosen");
    std::shared_ptr<const NetData> net = plat::native::wait(map->net());
    const int e = doc->ops[0].t.n;
    CHECK(net && net->waySpeed[static_cast<size_t>(e) * 2] == static_cast<uint8_t>(doc->ops[0].v.at("mf").number), "the planner's speed of the first street");
  }
  size_t shots = 0;
  const std::string diff = plat::native::wait(proveBake(files, patches, r, &shots));
  CHECK(diff.empty() && shots > 0, "the map with the part is the map with the patch (%zu tiles):\n%s", shots, diff.c_str());
  if (failures) {
    std::printf("bake_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("bake_realmap_test: ok (%zu tiles compared)\n", shots);
  return 0;
}
