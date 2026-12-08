// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4.0 (N6, bake stage 2 – editor/bake.h, docs/BAKE.md): on the small made-up map of tests/editor_things.h with the
 * houses' measured facade details (`detailed`: a window on each house's northern wall, a balcony out of the eastern
 * one's southern wall, the eastern house's walls marked as having them) and a far view over its two tiles:
 *
 *  - the game draws a tile's own details (render/facadedetail, as 1.7.7 does): the triangles, the walls marked so that
 *    the shader draws no windows there, hidden with the facades and built when they are switched on;
 *  - the eastern house moved and given a door: its own details are masked (the balcony that stands 1.2 m out of its
 *    wall too), the western house's stay;
 *  - the bake of it, of the western house's collision switched off and of a new house with an imported picture on its
 *    walls and roof: everything baked – the details into the tile's `fdet` (masked and made anew), the picture into
 *    its `skin_*` with the asset in the part, the switched-off house's outline kept with its sides skipped, the far
 *    view's points round the tile worked out anew – and the proof: the map with the part is the map with the patch;
 *  - a house with a picture whose asset is not free (only its address goes with the patch): left whole in the rest.
 */
#include <cmath>

#include "editor/bake.h"
#include "editor/pick.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor_things.h"
#include "patch/assets.h"
#include "render/facadedetail.h"
#include "world/far.h"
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

/** the far view's grid: from 100 m west and north of the western tile, every 100 m over both tiles, the ground 50 m high, no buildings known */
FarGround farGrid() {
  FarGround f;
  f.minX = static_cast<int>(gridStart(IX, TILE)) - 100;
  f.minZ = static_cast<int>(gridStart(IZ, TILE)) - 100;
  f.cell = 100;
  f.w = 13;
  f.h = 8;
  f.base = 0;
  f.step = 0.05;
  f.heights.assign(static_cast<size_t>(f.w * f.h), 1000);
  f.cover.assign(static_cast<size_t>(f.w * f.h), 0);
  f.buildings = std::vector<uint8_t>(static_cast<size_t>(f.w * f.h), 0);
  return f;
}

/** the made-up map as files of a folder: its index names both tiles, which lie beside it with their details, and its far view */
std::shared_ptr<MemoryFiles> folder() {
  built = true;
  detailed = true;
  std::shared_ptr<MemoryFiles> files = mapFiles();
  MapIndexJson index;
  jsonParse(files->files["map.json"], index);
  index.tiles = GridSet::of({{IX, IZ}, {IX + 1, IZ}}).toJSON();
  files->files["map.json"] = jsonText(index);
  for (const bool west : {true, false}) {
    const Bytes b = tileBytes(west);
    files->files[tilePath(tileKey(west ? IX : IX + 1, IZ))] = std::string(b.begin(), b.end());
  }
  const Bytes far = gzipBytes(packFar(farGrid()));
  files->files["far.bin.gz"] = std::string(far.begin(), far.end());
  return files;
}

std::string list(const std::vector<BakeOp>& ops) {
  std::string s;
  for (const BakeOp& o : ops) s += (s.empty() ? "" : " ") + std::to_string(o.op);
  return s;
}

/** the triangles of a tile's own details as they are drawn */
size_t detailTriangles(const LoadedTile& t) {
  size_t n = 0;
  if (t.detail)
    t.detail->traverse([&](Object3D& o) {
      if (o.type == ObjectType::Mesh && static_cast<Mesh&>(o).geometry && static_cast<Mesh&>(o).geometry->index) n += static_cast<Mesh&>(o).geometry->index->length() / 3;
    });
  return n;
}

bool hasOverlay(const LoadedTile& t, const std::string& layer) {
  for (const auto& o : t.overlays)
    if (o.first == layer && o.second->geometry && o.second->geometry->index && o.second->geometry->index->length() > 0) return true;
  return false;
}

std::shared_ptr<Mesh> ownMeshNamed(const LoadedTile& t, const std::string& name) {
  for (const ObjectPtr& c : t.group->children) {
    if (c->name != name) continue;
    bool overlay = false;
    for (const auto& o : t.overlays) overlay = overlay || o.second.get() == c.get();
    if (!overlay) return std::dynamic_pointer_cast<Mesh>(c);
  }
  return nullptr;
}

std::string keepPicture(const std::string& name, const std::string& spdx, uint8_t salt) {
  patch::AssetMeta m;
  m.kind = "texture";
  m.name = name;
  m.mime = "image/png";
  m.w = m.h = 4;
  m.tile = 2;
  m.licence.spdx = spdx;
  m.licence.author = "tests";
  m.licence.own = spdx == "CC0-1.0";
  m.licence.source = "https://example.org/" + name;
  std::FILE* f = std::fopen("tests/fixtures/assets/brick.png", "rb");
  Bytes bytes;
  if (f) {
    int c;
    while ((c = std::fgetc(f)) != EOF) bytes.push_back(static_cast<uint8_t>(c));
    std::fclose(f);
  }
  bytes.push_back(salt);
  std::string why;
  const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(m, bytes, true, &why);
  CHECK(kept.has_value(), "the picture %s kept (%s)", name.c_str(), why.c_str());
  return kept ? kept->id : "";
}

patch::Op newHouse(const std::string& id, double x, const std::string& picture) {
  BuildingSpec n;
  n.p = {x, 200, x + 14, 200, x + 14, 210, x, 210};
  n.h = storeysHeight(2);
  n.r = 3;
  n.roof = "gable";
  n.rs = BS_ROOF_TILES;
  n.rc = "#7a4b3a";
  patch::Op a;
  a.op = "add";
  a.id = id;
  a.k = "building";
  a.v = specRecord(n);
  a.v.set("tile", Json(tileKey(IX, IZ)));
  a.v.set("wt", Json(picture));
  a.v.set("rt", Json(picture));
  return a;
}

}  // namespace

int main() {
  forgetDevice();
  const std::string WEST = tileKey(IX, IZ);
  std::shared_ptr<MemoryFiles> files = folder();
  patch::Ref east, west;
  // --- the game draws the tile's own details ---
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, {}));
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t && buildingCount(*t) == 2, "the tile with its houses");
    if (!t) return 1;
    west = buildingThing(*t, 0, 245, 56, 155).ref;
    east = buildingThing(*t, 1, 255, 56, 155).ref;
    CHECK(detailTriangles(*t) == 6 && t->detail && t->detail->visible, "its details drawn: two windows and a balcony (%zu triangles)", detailTriangles(*t));
    const std::shared_ptr<Mesh> b = ownMeshNamed(*t, "bldg");
    const AttrPtr st = b && b->geometry ? b->geometry->getAttribute("astyle") : nullptr;
    CHECK(st && st->at(24 * 4) >= OBSERVED && st->at(39 * 4) >= OBSERVED && st->at(4 * 4) < OBSERVED && st->at(20 * 4) < OBSERVED,
          "the eastern house's walls marked as having their details (no windows of the shader's), not the western's nor the roofs");
    w->tiles->setFacades(false);
    CHECK(!t->detail->visible, "plain buildings: no details");
  }
  {
    // a tile that comes while the facades are off has none built – until they are switched on
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, {}));
    w->tiles->setFacades(false);
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t && !t->detailBuilt && !t->detail, "the tile with plain buildings: no details built");
    w->tiles->setFacades(true);
    CHECK(t && t->detailBuilt && detailTriangles(*t) == 6 && t->detail->visible, "facades on: built and drawn (%zu)", t ? detailTriangles(*t) : 0);
  }
  // --- the patch: the eastern house moved and given a door, the western house's collision off, a new house with a picture ---
  const std::string brick = keepPicture("brick", "CC0-1.0", 1);
  std::shared_ptr<patch::PatchDoc> p = emptyPatch("p-stage2a");
  {
    BuildingSpec s;
    s.p = {270, 150, 280, 150, 280, 160, 270, 160};
    s.h = 9;
    s.roof = "flat";
    s.st = BS_WALL_HOUSE;
    s.wc = "#e9e1cf";
    s.rs = BS_ROOF_FLAT;
    s.rc = "#808080";
    s.door = std::array<double, 4>{0, 5, 1, 2.1};
    patch::Op o;
    o.op = "set";
    o.t = east;
    o.v = specRecord(s);
    p->ops.push_back(o);
    patch::Op c;
    c.op = "set";
    c.t = west;
    c.v = Json::makeObject();
    c.v.set("col", Json(0));
    c.was = Json::makeObject();
    c.was.set("col", Json(1));
    p->ops.push_back(c);
    p->ops.push_back(newHouse("1", 300, brick));
    patch::listAssets(*p);
  }
  CHECK(p->assets.isArray() && p->assets.array.size() == 1 && p->assets.array[0].at("in").asStr() == "asset:" + brick, "the patch carries the picture");
  std::vector<std::shared_ptr<const patch::PatchDoc>> one{p};
  {
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(files, one));
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t && detailTriangles(*t) == 2, "the moved house's own details masked, the balcony too – the western house's window stays (%zu)", t ? detailTriangles(*t) : 0);
    CHECK(t && hasOverlay(*t, "fdet") && hasOverlay(*t, "skin:" + brick), "the moved house's door and the new house's picture made anew");
  }
  // --- the bake ---
  BakeOptions o1;
  o1.n = 1;
  const BakeResult r = plat::native::wait(bake(files, one, o1));
  CHECK(r.ok, "baked (%s)", r.error.c_str());
  for (const BakeOp& o : r.left) std::printf("  left %zu %s: %s\n", o.op, o.what.c_str(), o.why.c_str());
  CHECK(list(r.baked) == "0 1 2" && r.left.empty() && r.rest.empty(), "all three baked, nothing left (%s | %s)", list(r.baked).c_str(), list(r.left).c_str());
  CHECK(r.farChanged > 0 && std::find(r.entry.maps.begin(), r.entry.maps.end(), "far.bin.gz") != r.entry.maps.end(), "the far view in the part (%zu values)", r.farChanged);
  bool assetIn = false;
  for (const TarFile& f : r.files) assetIn = assetIn || f.path == "assets/" + brick;
  CHECK(assetIn, "the picture beside the tiles");
  {
    size_t shots = 0;
    const std::string diff = plat::native::wait(proveBake(files, one, r, &shots));
    CHECK(diff.empty() && shots == 2, "the map with the part is the map with the patch (%zu tiles):\n%s", shots, diff.c_str());
  }
  {
    std::shared_ptr<MapFiles> withPart = filesWithPart(files, r);
    std::shared_ptr<BakeWorld> w = plat::native::wait(BakeWorld::open(withPart, {}));
    LoadedTile* t = plat::native::wait(w->loadTile(WEST));
    CHECK(t, "the west tile of the part");
    if (t) {
      CHECK(t->overlays.empty() && t->fullIndex.empty(), "nothing made anew, nothing masked: it is all in the tile (%zu, %zu)", t->overlays.size(), t->fullIndex.size());
      CHECK(detailTriangles(*t) > 2, "the western window and the moved house's door are the tile's own details (%zu)", detailTriangles(*t));
      CHECK(t->header.skins && t->header.skins->size() == 1 && (*t->header.skins)[0] == brick && ownMeshNamed(*t, "skin:" + brick), "the picture is the tile's own");
      CHECK(buildingCount(*t) == 3, "three outlines: the western house's kept, the moved one, the new one (%zu)", buildingCount(*t));
      const SectionArray* skip = t->data.get("collSkip");
      CHECK(skip && skip->size() >= 1 && (static_cast<int>(skip->at(0)) & 15) == 15, "the western house's sides skipped: out of the collisions, still known by its outline");
    }
    // (read as the game reads it: through the part – world/mappart.h PartFiles)
    const std::optional<Bytes> farBytes = plat::native::wait(w->map->files()->bytes("far.bin.gz"));
    const std::optional<FarGround> far = farBytes ? parseFar(plat::isGzip(*farBytes) ? plat::gunzip(*farBytes) : *farBytes) : std::nullopt;
    size_t built = 0;
    if (far && far->buildings)
      for (const uint8_t v : *far->buildings) built += v > 0 ? 1 : 0;
    CHECK(far && far->w == 13 && far->h == 8 && built > 0, "the part's far view knows the houses now (%zu points)", built);
  }
  // --- a picture that cannot go into the part: that house stays an overlay ---
  const std::string closed = keepPicture("shop", "LicenseRef-not-free", 2);
  std::shared_ptr<patch::PatchDoc> q = emptyPatch("p-stage2b");
  q->ops.push_back(p->ops[1]);
  q->ops.push_back(newHouse("1", 330, closed));
  patch::listAssets(*q);
  std::vector<std::shared_ptr<const patch::PatchDoc>> two{q};
  const BakeResult r2 = plat::native::wait(bake(files, two, o1));
  CHECK(r2.ok && list(r2.baked) == "0" && list(r2.left) == "1", "the house with the closed picture left (%s | %s)", list(r2.baked).c_str(), list(r2.left).c_str());
  CHECK(!r2.left.empty() && r2.left[0].why.find("picture") != std::string::npos, "and why: %s", r2.left.empty() ? "" : r2.left[0].why.c_str());
  {
    const std::string diff = plat::native::wait(proveBake(files, two, r2));
    CHECK(diff.empty(), "the map with the part and the rest is the map with the patch:\n%s", diff.c_str());
  }
  if (tmap::failures) {
    std::printf("bake_stage2_test: %d failure(s)\n", tmap::failures);
    return 1;
  }
  std::puts("bake_stage2_test: ok");
  return 0;
}
