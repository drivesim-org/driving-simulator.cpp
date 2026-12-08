// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4.0 (lane B, B1): buildings changed in the editor baked into a modified part (editor/bake.h, docs/BAKE.md) – on the
 * small made-up map of tests/editor_things.h (its western tile has two houses wall to wall, 240…250 and 250…260 east,
 * 150…160 south, 6 m to a flat roof):
 *
 *  - the eastern house moved 20 m east, made 9 m high under a pent roof with eaves out over its walls, and a new house
 *    with a mansard roof: baked – the old house's triangles out of the tile's index, the houses made anew in its
 *    buildings' mesh with their facade numbers (`bldg_a16`), their outlines among its collision rings; nothing of it
 *    left as an overlay, and **the proof**: the map with the part is the map with the patch;
 *  - the western house given a door and a balcony (facade details): 2.4.0's first round left all of that house's
 *    operations in the rest patch; N6 bakes them – the details into the tile's own `fdet`, which the game draws –
 *    and the proof holds again (bake_stage2_test has the rest of N6).
 */
#include <cmath>

#include "editor/bake.h"
#include "editor/pick.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor_things.h"
#include "world/mappart.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;

namespace {

std::shared_ptr<patch::PatchDoc> emptyPatch(const std::string& id) {
  auto d = std::make_shared<patch::PatchDoc>();
  std::string why;
  const std::string text = R"({"fspatch":1,"id":")" + id + R"(","title":"bake )" + id + R"(","base":[{"region":"","generated":")" + BUILD + R"("}],"ops":[]})";
  if (!patch::parsePatch(text, *d, &why)) std::printf("FAIL the patch %s: %s\n", id.c_str(), why.c_str());
  return d;
}

/** the made-up map as files of a folder: its index names both tiles, which lie beside it */
std::shared_ptr<MemoryFiles> folder() {
  built = true;
  std::shared_ptr<MemoryFiles> files = mapFiles();
  MapIndexJson index;
  jsonParse(files->files["map.json"], index);
  index.tiles = GridSet::of({{IX, IZ}, {IX + 1, IZ}}).toJSON();
  files->files["map.json"] = jsonText(index);
  for (const bool west : {true, false}) {
    const Bytes b = tileBytes(west);
    files->files[tilePath(tileKey(west ? IX : IX + 1, IZ))] = std::string(b.begin(), b.end());
  }
  return files;
}

std::string list(const std::vector<BakeOp>& ops) {
  std::string s;
  for (const BakeOp& o : ops) s += (s.empty() ? "" : " ") + std::to_string(o.op);
  return s;
}

/** the triangles of a tile's own buildings' mesh as it is drawn (its index), and how many of its corners are walls of 10 m and 9 m */
size_t ownTriangles(LoadedTile& t, int* tallWalls = nullptr) {
  for (const ObjectPtr& c : t.group->children) {
    if (c->name != "bldg") continue;
    bool overlay = false;
    for (const auto& o : t.overlays) overlay = overlay || o.second.get() == c.get();
    const auto m = std::dynamic_pointer_cast<Mesh>(c);
    if (overlay || !m || !m->geometry || !m->geometry->index) continue;
    if (tallWalls) {
      *tallWalls = 0;
      const AttrPtr st = m->geometry->getAttribute("astyle"), uvd = m->geometry->getAttribute("auvd");
      for (size_t i = 0; st && uvd && i < st->length() / 4 && i * 4 + 3 < uvd->length(); i++)
        if (st->at(i * 4) < 8 && std::abs(uvd->at(i * 4 + 2) * UV_SCALE - 10) < 0.05 && std::abs(uvd->at(i * 4 + 3) * UV_SCALE - 9) < 0.05) ++*tallWalls;
    }
    return m->geometry->index->length() / 3;
  }
  return 0;
}

}  // namespace

int main() {
  const std::string WEST = tileKey(IX, IZ);
  std::shared_ptr<MemoryFiles> files = folder();
  patch::Ref east, west;
  size_t before = 0;
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, {}));
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t && buildingCount(*t) == 2, "the tile with its houses");
    if (!t) return 1;
    west = buildingThing(*t, 0, 245, 56, 155).ref;
    east = buildingThing(*t, 1, 255, 56, 155).ref;
    before = ownTriangles(*t);
  }
  // --- the eastern house moved, higher, a pent roof with eaves; a new house with a mansard roof ---
  std::shared_ptr<patch::PatchDoc> p = emptyPatch("p-bldgbake1");
  {
    BuildingSpec s;
    s.p = {270, 150, 280, 150, 280, 160, 270, 160};
    s.h = 9;
    s.r = 2.5;
    s.roof = "pent";
    s.dir = 0;
    s.st = BS_WALL_HOUSE;
    s.wc = "#e9e1cf";
    s.rs = BS_ROOF_TILES;
    s.rc = "#a0522d";
    s.ov = 0.5;
    patch::Op o;
    o.op = "set";
    o.t = east;
    o.v = specRecord(s);
    p->ops.push_back(o);
    BuildingSpec n;
    n.p = {300, 200, 314, 200, 314, 210, 300, 210};
    n.h = storeysHeight(3);
    n.r = 3;
    n.roof = "mansard";
    n.rs = BS_ROOF_TILES;
    n.rc = "#7a4b3a";
    patch::Op a;
    a.op = "add";
    a.id = "1";
    a.k = "building";
    a.v = specRecord(n);
    a.v.set("tile", Json(WEST));
    p->ops.push_back(a);
  }
  std::vector<std::shared_ptr<const patch::PatchDoc>> one{p};
  BakeOptions o1;
  o1.n = 1;
  const BakeResult r1 = plat::native::wait(bake(files, one, o1));
  CHECK(r1.ok, "baked (%s)", r1.error.c_str());
  CHECK(list(r1.baked) == "0 1" && r1.left.empty() && r1.rest.empty(), "both baked, nothing left (%s | %s)", list(r1.baked).c_str(), list(r1.left).c_str());
  for (const BakeOp& o : r1.left) std::printf("  left %zu %s: %s\n", o.op, o.what.c_str(), o.why.c_str());
  CHECK(r1.tilesWritten == std::vector<std::string>{WEST}, "the west tile written (%zu)", r1.tilesWritten.size());
  {
    const std::string diff = plat::native::wait(proveBake(files, one, r1));
    CHECK(diff.empty(), "the map with the part is the map with the patch:\n%s", diff.c_str());
  }
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(filesWithPart(files, r1), {}));
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t, "the west tile of the part");
    if (t) {
      CHECK(t->overlays.empty() && t->fullIndex.empty(), "nothing made anew, nothing masked: it is all in the tile (%zu, %zu)", t->overlays.size(), t->fullIndex.size());
      int tall = 0;
      const size_t now = ownTriangles(*t, &tall);
      CHECK(now > before, "the houses made anew in the tile's mesh (%zu triangles, before %zu)", now, before);
      CHECK(tall >= 8, "the moved house's walls carry their facade numbers – 10 m long, 9 m to the eaves (%d corners)", tall);
      CHECK(buildingCount(*t) == 3, "three outlines: the western house, the moved one, the new one (%zu)", buildingCount(*t));
      bool moved = false, gone = true;
      for (size_t i = 0; i < buildingCount(*t); i++) {
        const std::vector<double> r = buildingRing(*t, i);
        double x0 = 1e300, x1 = -1e300;
        for (size_t k = 0; k + 1 < r.size(); k += 2) {
          x0 = std::min(x0, r[k]);
          x1 = std::max(x1, r[k]);
        }
        moved = moved || (std::abs(x0 - 270) < 0.1 && std::abs(x1 - 280) < 0.1);
        gone = gone && !(std::abs(x0 - 250) < 0.1 && std::abs(x1 - 260) < 0.1);
      }
      CHECK(moved && gone, "its outline where it stands now, not where it stood");
    }
  }
  // --- the western house with a door and balconies: baked too (N6), its details in the tile's `fdet` ---
  std::shared_ptr<patch::PatchDoc> q = emptyPatch("p-bldgbake2");
  {
    q->ops = p->ops;
    patch::Op o;
    o.op = "set";
    o.t = west;
    BuildingSpec s;
    s.p = {240, 150, 250, 150, 250, 160, 240, 160};
    s.h = 9;
    s.door = std::array<double, 4>{0, 5, 1, 2.1};
    s.balc = std::array<double, 4>{2, 5, 2.5, 1.2};
    o.v = specRecord(s);
    q->ops.push_back(o);
    patch::Op h;
    h.op = "set";
    h.t = west;
    h.v = Json::makeObject();
    h.v.set("r", Json(2));
    h.v.set("roof", Json("gable"));
    q->ops.push_back(h);
  }
  std::vector<std::shared_ptr<const patch::PatchDoc>> two{q};
  const BakeResult r2 = plat::native::wait(bake(files, two, o1));
  CHECK(r2.ok, "baked (%s)", r2.error.c_str());
  CHECK(list(r2.baked) == "0 1 2 3" && r2.left.empty() && r2.rest.empty(), "the western house's two operations baked too (%s | %s)", list(r2.baked).c_str(), list(r2.left).c_str());
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(filesWithPart(files, r2), {}));
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    size_t details = 0;
    if (t && t->detail)
      t->detail->traverse([&](Object3D& o) {
        if (o.type == ObjectType::Mesh && static_cast<Mesh&>(o).geometry && static_cast<Mesh&>(o).geometry->index) details += static_cast<Mesh&>(o).geometry->index->length() / 3;
      });
    CHECK(t && t->overlays.empty() && details > 0, "its door and balcony are the tile's own details, drawn by the game (%zu triangles)", details);
  }
  {
    const std::string diff = plat::native::wait(proveBake(files, two, r2));
    CHECK(diff.empty(), "the map with the part and the rest is the map with the patch:\n%s", diff.c_str());
  }
  if (tmap::failures) {
    std::printf("bake_buildings_test: %d failure(s)\n", tmap::failures);
    return 1;
  }
  std::puts("bake_buildings_test: ok");
  return 0;
}
