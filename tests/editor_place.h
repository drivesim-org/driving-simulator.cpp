// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A small map for the editor's tests (lane C's; the same place tests/editor_test.cpp builds for itself):
 * one street of 200 m in one chunk, two level tiles – the west one with a sign, a lamp and two trees –,
 * served from memory to a real loader and a real tile manager, with the patches' set hooked in.
 */
#pragma once

#include <cassert>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "patch/attach.h"
#include "patch/store.h"
#include "platform/native/native.h"
#include "render/tiles.h"
#include "spatial/grid.h"
#include "world/lanes.h"
#include "world/loader.h"
#include "world/worldjson.h"

namespace fs::edtest {

using namespace fs::ed;

const char* const BUILD = "2026-11-12T10:00:00.000Z";

class MemoryFiles : public MapFiles {
 public:
  std::map<std::string, std::string> files;
  Task<std::optional<Bytes>> bytes(std::string path) override {
    std::optional<Bytes> data;
    auto f = files.find(path);
    if (f != files.end()) data = Bytes(f->second.begin(), f->second.end());
    Resolver<std::optional<Bytes>> r;
    plat::soon([r, data = std::move(data)]() mutable { r.resolve(std::move(data)); });
    return r.task();
  }
};

/** one street of 200 m (from 100, 300 to 300, 300, at 50 m) in the chunk whose corner is the world's origin */
std::shared_ptr<MemoryFiles> mapFiles() {
  WorldChunkJson c;
  NodeJson a, b;
  a.x = 100;
  a.z = 300;
  a.y = 50;
  a.o = 9000;
  b = a;
  b.x = 300;
  b.o = 9001;
  a.arms = {ArmJson{0, ROLE_NONE, -1, 0}};
  b.arms = {ArmJson{0, ROLE_NONE, -1, 0}};
  a.fr = {0};
  b.fr = {0};
  c.nodes = {{0, a}, {1, b}};
  EdgeJson e;
  e.a = 0;
  e.b = 1;
  e.c = RESIDENTIAL;
  e.n = "Schulstraße";
  e.q = packEdgePoints({100, 50, 300, 200, 50, 300, 300, 50, 300});
  e.lf = e.lb = 1;
  e.lw = 3;
  e.w = 6;
  e.mf = e.mb = 50;
  e.o = 700;
  c.edges = {{0, e}};
  const int cx = gridIndex(100, CHUNK), cz = gridIndex(300, CHUNK);
  MapIndexJson index;
  index.version = 2;
  index.meta.name = "test";
  index.meta.generated = BUILD;
  index.tiles = GridSet::of({}).toJSON();
  index.chunks = GridSet::of({{cx, cz}}).toJSON();
  index.nodes = 2;
  index.edges = 1;
  auto files = std::make_shared<MemoryFiles>();
  files->files["map.json"] = jsonText(index);
  files->files["w/" + std::to_string(cx) + "_" + std::to_string(cz) + ".json.gz"] = jsonText(c);
  return files;
}

const int IX = gridIndex(100, TILE), IZ = gridIndex(100, TILE);

/** a level tile at 50 m: `west` with a sign, a lamp and two trees; the one east of it bare */
Bytes tileBytes(bool west) {
  TileHeader h;
  h.v = 2;
  h.ix = west ? IX : IX + 1;
  h.iz = IZ;
  h.cx = gridStart(h.ix, TILE) + 250;
  h.cz = gridStart(h.iz, TILE) + 250;
  h.yBase = 50;
  h.size = 500;
  h.terrainN = 5;
  h.terrainMin = 50;
  h.terrainScale = 0.04;
  h.coverN = 2;
  SectionList sections;
  sections.emplace_back("hgt", SectionData(SectionArray(std::vector<uint16_t>(25, 0))));
  sections.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(4, 0))));
  if (west) {
    SignPost s;
    s.x = 100;
    s.y = 50;
    s.z = 100;
    s.s = {"274-50"};
    s.h = 2.2;
    h.signs = {s};
    TileObject lamp;
    lamp.k = "lamp";
    lamp.x = 140;
    lamp.y = 50;
    lamp.z = 100;
    h.objects = {lamp};
    const auto q = [&](double v, double c) { return static_cast<int16_t>(std::round((v - c) / TREE_SCALE)); };
    sections.emplace_back("treeXZ", SectionData(SectionArray(std::vector<int16_t>{q(180, h.cx), q(100, h.cz), q(220, h.cx), q(100, h.cz)})));
    sections.emplace_back("treeHK", SectionData(SectionArray(std::vector<uint8_t>{50, 40, 0, 1})));
  }
  return packTile(h, sections);
}

Task<plat::Response> serveTile(std::string url) {
  plat::Response res;
  const std::string west = "tiles/" + tileKey(IX, IZ) + ".fsb", east = "tiles/" + tileKey(IX + 1, IZ) + ".fsb";
  if (url.find(west) != std::string::npos) res.body = tileBytes(true);
  else if (url.find(east) != std::string::npos) res.body = tileBytes(false);
  res.status = res.body.empty() ? 404 : 200;
  co_await plat::sleep(0);
  co_return res;
}

/** a map as the game holds it: the loader with its patches, the tiles, the lanes that follow the roads */
struct Place {
  std::shared_ptr<MemoryFiles> files = mapFiles();
  std::shared_ptr<MapLoader> map;
  std::shared_ptr<patch::PatchSet> set = std::make_shared<patch::PatchSet>();
  std::unique_ptr<TileManager> tiles;
  std::unique_ptr<LaneGraph> lanes;
  /** what the tiles' listeners were told: "+key" came, "-key" went */
  std::vector<std::string> told;

  explicit Place(const patch::PatchStore* store = nullptr) {
    map = plat::native::wait(MapLoader::open(files));
    if (store) store->addTo(*set, "");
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
    grid.has = [](int ix, int iz) { return iz == IZ && (ix == IX || ix == IX + 1); };
    tiles = std::make_unique<TileManager>(grid, "http://test/map/");
    tiles->fetch = serveTile;
    tiles->viewRadius = 300;
    std::shared_ptr<patch::PatchSet> s = set;
    tiles->patchTile = [s](UnpackedTile& t) { s->applyTile(t); };
    tiles->onTile([this](LoadedTile& t, bool loaded) { told.push_back((loaded ? "+" : "-") + t.key); });
    for (int i = 0; i < 200 && tiles->tiles.size() < 2; i++) {
      tiles->update(250, 100);
      plat::native::wait(plat::sleep(1));
    }
    assert(tiles->tiles.size() == 2);
    told.clear();
  }

  LoadedTile& west() { return *tiles->tiles.at(tileKey(IX, IZ)); }
  LoadedTile& east() { return *tiles->tiles.at(tileKey(IX + 1, IZ)); }
  size_t trees(LoadedTile& t) {
    const SectionArray* a = t.data.get("trees");
    return a ? a->f32.size() / 5 : 0;
  }
  /** the west tile's lists as text (to see that they are what they were) */
  std::string lists() {
    LoadedTile& t = west();
    std::string out = jsonText(t.header.signs) + jsonText(t.header.objects);
    if (const SectionArray* a = t.data.get("trees"))
      for (float v : a->f32) out += " " + jsNumberText(static_cast<double>(v));
    return out;
  }
  EditorHost host(patch::PatchStore* store) {
    EditorHost h;
    h.tiles = tiles.get();
    h.map = map;
    h.patches = set;
    h.store = store;
    h.game = "2.2.0-test";
    return h;
  }
};

inline void forgetDevice() {
  plat::localStorage().removeItem(SESSION_KEY);
  for (const patch::StoredPatch& p : patch::PatchStore().list) plat::localStorage().removeItem(patch::STORE_PATCH_KEY + p.id);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
}

}  // namespace fs::edtest
