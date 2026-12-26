// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A small made-up map for the tests of the world editor's signs and things (editor_signs_test,
 * editor_things_test): two level tiles at 50 m – the western one with a speed limit far from any
 * road, a give-way sign beside the one street, a lamp, two trees and two cars parked at the
 * kerb (with the walls of their outlines, as the map build writes them) – and one street of
 * 200 m in a chunk of the road network; with the real tile manager and loader, as the game
 * holds them.
 */
#pragma once

#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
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
#include "world/parked.h"
#include "world/worldjson.h"

namespace tmap {

using namespace fs;

inline int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      tmap::failures++;              \
    }                                  \
  } while (0)

inline const char* const BUILD = "2026-11-12T10:00:00.000Z";
inline const double HALF_PI = 1.5707963267948966;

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

/** one street of 200 m (from 100, 300 to 300, 300, at 50 m; 50 km/h both ways) in the chunk whose corner is the world's origin */
inline std::shared_ptr<MemoryFiles> mapFiles() {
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

inline const int IX = gridIndex(100, TILE), IZ = gridIndex(100, TILE);

/** the two cars parked in the western tile */
inline std::vector<ParkedCar> parkedCars() {
  ParkedCar a;
  a.x = 200;
  a.y = 50;
  a.z = 305;
  a.yaw = HALF_PI;
  a.model = 1;
  a.colour = 2;
  ParkedCar b = a;
  b.x = 210;
  b.model = 3;
  b.colour = 7;
  return {a, b};
}

/**
 * (for the tests of baked things) the western tile has two houses wall to wall – 240…250 and 250…260 east,
 * 150…160 south, 6 m high: each four walls and a flat roof in the mesh "bldg" and an outline for the collisions –
 * and three bars of paint on the street (at 120, 140 and 160 east), in the mesh "mark"
 */
inline bool built = false;
/**
 * (2.4, N6 – bake_stage2_test; with `built`) the houses' walls have measured details as the map's build makes them
 * (`fdet_*`): a window on the northern wall of each house, 5 cm out of it, and a balcony out of the eastern house's
 * southern wall (1.2 m deep); the eastern house's walls are marked as having them (`bldg_obs`); and the tile says that
 * nothing of it stands in a lane (`clr`)
 */
inline bool detailed = false;
/**
 * (2.4, N6 rails – bake_stage2_test) the western tile's structures have the rails of two tram tracks as the map's build
 * draws them (objects.ts: the tops of two rails ±0.7175 m off the track's middle, 50.125 m high) – along z 230 and
 * along z 400, each from x 60 to 460 – and a fence at x 50 (the tracks themselves: `railsFile`)
 */
inline bool railed = false;

/** a level rectangle (two triangles, seen from above) or an upright one between two ground points, into a mesh's corners and index */
inline void quadInto(std::vector<int16_t>& pos, std::vector<uint16_t>& idx, const TileHeader& h, const std::array<std::array<double, 3>, 4>& corners) {
  const uint16_t base = static_cast<uint16_t>(pos.size() / 3);
  for (const auto& c : corners) {
    pos.push_back(static_cast<int16_t>(std::round((c[0] - h.cx) / POS_XZ_SCALE)));
    pos.push_back(static_cast<int16_t>(std::round((c[1] - h.yBase) / POS_Y_SCALE)));
    pos.push_back(static_cast<int16_t>(std::round((c[2] - h.cz) / POS_XZ_SCALE)));
  }
  for (const int k : {0, 1, 2, 0, 2, 3}) idx.push_back(static_cast<uint16_t>(base + k));
}

inline Bytes tileBytes(bool west) {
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
    // beside the street, read by who drives along it from a to b
    SignPost give = s;
    give.x = 150;
    give.z = 296;
    give.yaw = HALF_PI;
    give.s = {"205"};
    h.signs = {s, give};
    TileObject lamp;
    lamp.k = "lamp";
    lamp.x = 140;
    lamp.y = 50;
    lamp.z = 100;
    h.objects = {lamp};
    const auto q = [&](double v, double c) { return static_cast<int16_t>(std::round((v - c) / TREE_SCALE)); };
    sections.emplace_back("treeXZ", SectionData(SectionArray(std::vector<int16_t>{q(180, h.cx), q(100, h.cz), q(220, h.cx), q(100, h.cz)})));
    sections.emplace_back("treeHK", SectionData(SectionArray(std::vector<uint8_t>{50, 40, 0, 1})));
    const std::vector<ParkedCar> cars = parkedCars();
    PackedParked packed = packParked(cars, h.cx, h.cz, h.yBase);
    // (the walls: a fence that is nobody's car, then the cars' outlines – as they are after the tile's rounding)
    std::vector<float> walls = {50, 50, 60, 50, 50};
    for (const ParkedCar& c : unpackParked(&packed.parked, &packed.parkedK, h.cx, h.cz, h.yBase)) {
      const std::vector<float> w = carWalls(c);
      walls.insert(walls.end(), w.begin(), w.end());
    }
    sections.emplace_back("parked", SectionData(SectionArray(std::move(packed.parked))));
    sections.emplace_back("parkedK", SectionData(SectionArray(std::move(packed.parkedK))));
    sections.emplace_back("collSeg", SectionData(SectionArray(std::move(walls))));
    if (built) {
      std::vector<int16_t> pos, rings;
      std::vector<uint16_t> idx, counts;
      for (const double x0 : {240.0, 250.0}) {
        const double x1 = x0 + 10, z0 = 150, z1 = 160, y0 = 50, y1 = 56;
        // the roof (seen from above), then the walls: north, east, south, west – each facing out of the house, as the
        // map's build winds them (the two walls on the line between the houses face away from each other)
        quadInto(pos, idx, h, {{{x0, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}}});
        quadInto(pos, idx, h, {{{x0, y1, z0}, {x1, y1, z0}, {x1, y0, z0}, {x0, y0, z0}}});
        quadInto(pos, idx, h, {{{x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1}, {x1, y0, z0}}});
        quadInto(pos, idx, h, {{{x1, y1, z1}, {x0, y1, z1}, {x0, y0, z1}, {x1, y0, z1}}});
        quadInto(pos, idx, h, {{{x0, y1, z1}, {x0, y1, z0}, {x0, y0, z0}, {x0, y0, z1}}});
        for (const auto& [x, z] : {std::pair{x0, z0}, std::pair{x1, z0}, std::pair{x1, z1}, std::pair{x0, z1}}) {
          rings.push_back(static_cast<int16_t>(std::round((x - h.cx) / RING_SCALE)));
          rings.push_back(static_cast<int16_t>(std::round((z - h.cz) / RING_SCALE)));
        }
        counts.push_back(4);
      }
      const size_t corners = pos.size() / 3;
      sections.emplace_back("bldg_pos", SectionData(SectionArray(std::move(pos))));
      sections.emplace_back("bldg_idx", SectionData(SectionArray(std::move(idx))));
      // (each house: its roof's four corners a flat roof's, grey; its walls' a house's, light – as the map's build marks them)
      std::vector<uint8_t> styles;
      for (size_t c = 0; c < corners; c++) {
        const bool roof = c % 20 < 4;
        for (const uint8_t v : roof ? std::array<uint8_t, 4>{9, 120, 120, 118} : std::array<uint8_t, 4>{0, 230, 220, 200}) styles.push_back(v);
      }
      sections.emplace_back("bldg_a8", SectionData(SectionArray(std::move(styles))));
      sections.emplace_back("bldg_a16", SectionData(SectionArray(std::vector<uint16_t>(corners * 4, 0))));
      sections.emplace_back("collQ", SectionData(SectionArray(std::move(rings))));
      sections.emplace_back("collCnt", SectionData(SectionArray(std::move(counts))));
      std::vector<int16_t> paint;
      std::vector<uint16_t> paintIdx;
      for (const double x : {120.0, 140.0, 160.0}) quadInto(paint, paintIdx, h, {{{x - 0.5, 50.02, 299.9}, {x - 0.5, 50.02, 300.1}, {x + 0.5, 50.02, 300.1}, {x + 0.5, 50.02, 299.9}}});
      const size_t paintCorners = paint.size() / 3;
      sections.emplace_back("mark_pos", SectionData(SectionArray(std::move(paint))));
      sections.emplace_back("mark_idx", SectionData(SectionArray(std::move(paintIdx))));
      sections.emplace_back("mark_a8", SectionData(SectionArray(std::vector<uint8_t>(paintCorners, 0))));
    }
    if (railed) {
      std::vector<int16_t> pos;
      std::vector<uint16_t> idx;
      for (const double z : {230.0, 400.0})
        for (const double c : {-0.7175, 0.7175}) quadInto(pos, idx, h, {{{60, 50.125, z + c - 0.035}, {60, 50.125, z + c + 0.035}, {460, 50.125, z + c + 0.035}, {460, 50.125, z + c - 0.035}}});
      quadInto(pos, idx, h, {{{50, 51, 200}, {50, 51, 260}, {50, 50, 260}, {50, 50, 200}}});
      std::vector<uint8_t> colours;
      for (size_t c = 0; c < pos.size() / 3; c++)
        for (const uint8_t v : c < 16 ? std::array<uint8_t, 3>{92, 86, 82} : std::array<uint8_t, 3>{140, 120, 90}) colours.push_back(v);
      sections.emplace_back("struct_pos", SectionData(SectionArray(std::move(pos))));
      sections.emplace_back("struct_idx", SectionData(SectionArray(std::move(idx))));
      sections.emplace_back("struct_a8", SectionData(SectionArray(std::move(colours))));
    }
    if (built && detailed) {
      std::vector<int16_t> pos;
      std::vector<uint16_t> idx;
      for (const double x0 : {243.0, 253.0}) quadInto(pos, idx, h, {{{x0, 54, 149.95}, {x0 + 2, 54, 149.95}, {x0 + 2, 52, 149.95}, {x0, 52, 149.95}}});
      quadInto(pos, idx, h, {{{254, 53, 160}, {254, 53, 161.2}, {257, 53, 161.2}, {257, 53, 160}}});
      std::vector<uint8_t> colours;
      for (size_t c = 0; c < pos.size() / 3; c++)
        for (const uint8_t v : c < 8 ? std::array<uint8_t, 3>{40, 60, 80} : std::array<uint8_t, 3>{170, 170, 165}) colours.push_back(v);
      sections.emplace_back("fdet_pos", SectionData(SectionArray(std::move(pos))));
      sections.emplace_back("fdet_idx", SectionData(SectionArray(std::move(idx))));
      sections.emplace_back("fdet_a8", SectionData(SectionArray(std::move(colours))));
      // (the eastern house: corners 20 … 39, its walls from the 24th)
      sections.emplace_back("bldg_obs", SectionData(SectionArray(std::vector<uint32_t>{24, 16})));
      h.clr = 1;
    }
  }
  return packTile(h, sections);
}

inline Task<plat::Response> serveTile(std::string url) {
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
  std::shared_ptr<patch::PatchSet> set;
  std::unique_ptr<TileManager> tiles;
  std::unique_ptr<LaneGraph> lanes;
  /** what the tiles' listeners were told: "+key" came, "-key" went */
  std::vector<std::string> told;

  /** `set`: the patches in force from the start (and what the game adds to the tiles itself: PatchSet::gameSigns) */
  explicit Place(std::shared_ptr<patch::PatchSet> have = nullptr, std::shared_ptr<MemoryFiles> otherMap = nullptr) : set(have ? std::move(have) : std::make_shared<patch::PatchSet>()) {
    // (`otherMap`: another road network than the one street)
    if (otherMap) files = std::move(otherMap);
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
  ed::EditorHost host(patch::PatchStore* store) {
    ed::EditorHost h;
    h.tiles = tiles.get();
    h.map = map;
    h.patches = set;
    h.store = store;
    h.game = "2.2.0-test";
    return h;
  }
};

inline const Vector3 DOWN(0, -1, 0);
inline Vector3 above(double x, double z) { return Vector3(x, 90, z); }

inline void forgetDevice() {
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
}

inline Json plates(std::initializer_list<const char*> codes) {
  Json a = Json::makeArray();
  for (const char* c : codes) a.push(Json(c));
  return a;
}

}  // namespace tmap
