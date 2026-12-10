// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.x (maps lane – G6, docs/EDITOR.md 7.3 "G6 – tile format v3"; world/tileown.h, worldgen/meshacc.h):
 *
 *  - a made-up tile written with owner runs (`ground_own`, `mark_own`, `bldg_own` with an id beyond 32 bits) and read
 *    again: the same runs; every other section as a tile without them has it – the runs are sections a reader that does
 *    not know them passes by (header `v` 3; nothing reads `v`);
 *  - a v2 tile: no runs; runs that do not add up to the layer's triangles: none (the layer read as v2);
 *  - the runs after a mask (the triangles kept, in order);
 *  - the generators say who owns a triangle: a town's roads made by the road mesher (RoadMesher, the same code the
 *    editor's roads made anew and fs_bake use) – each road's surface triangles owned by that road, each junction's by
 *    that junction, and the runs of a tile's worth of them as many triangles as the layer has.
 */
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "tests/town.h"
#include "world/tileown.h"
#include "world/tilefmt.h"
#include "world/world.h"
#include "worldgen/meshacc.h"
#include "worldgen/roadmesh.h"

using namespace fs;

namespace {

int failures = 0;

#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL " #cond ": "); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    } else {                           \
      std::printf("ok   ");            \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
    }                                  \
  } while (0)

TileHeader header(int v) {
  TileHeader h;
  h.v = v;
  h.ix = 3;
  h.iz = -2;
  h.cx = 1750;
  h.cz = -750;
  h.yBase = 100;
  h.size = 500;
  h.terrainN = 3;
  h.terrainMin = 100;
  h.terrainScale = 0.01;
  return h;
}

/** a ground of 4 triangles, a mark of 2, buildings of 3 */
SectionList baseSections() {
  SectionList s;
  s.emplace_back("hgt", SectionData(SectionArray(std::vector<uint16_t>(9, 0))));
  s.emplace_back("ground_pos", SectionData(SectionArray(std::vector<int16_t>{0, 0, 0, 10, 0, 0, 10, 0, 10, 0, 0, 10, 20, 0, 0, 20, 0, 10})));
  s.emplace_back("ground_idx", SectionData(SectionArray(std::vector<uint16_t>{0, 1, 2, 0, 2, 3, 1, 4, 5, 1, 5, 2})));
  s.emplace_back("mark_pos", SectionData(SectionArray(std::vector<int16_t>{0, 1, 0, 5, 1, 0, 5, 1, 5, 0, 1, 5})));
  s.emplace_back("mark_idx", SectionData(SectionArray(std::vector<uint16_t>{0, 1, 2, 0, 2, 3})));
  s.emplace_back("bldg_pos", SectionData(SectionArray(std::vector<int16_t>{0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 2, 0, 0})));
  s.emplace_back("bldg_idx", SectionData(SectionArray(std::vector<uint16_t>{0, 1, 2, 0, 2, 3, 1, 4, 2})));
  return s;
}

}  // namespace

int main() {
  // ---- written and read
  const std::vector<OwnerRun> ground = {{roadOwner(12), 2}, {junctionOwner(5), 1}, {0, 1}};
  const std::vector<OwnerRun> mark = {{roadOwner(12), 2}};
  const uint64_t house = 1000000000000ull + 7, osm = 4294967296ull * 3 + 17;  // (a house made by a patch; an OSM way beyond 32 bits)
  const std::vector<OwnerRun> bldg = {{osm, 2}, {house, 1}};
  SectionList v3 = baseSections();
  v3.emplace_back(ownSection("ground"), SectionData(ownerSection(ground, ownWide("ground"))));
  v3.emplace_back(ownSection("mark"), SectionData(ownerSection(mark, false)));
  v3.emplace_back(ownSection("bldg"), SectionData(ownerSection(bldg, ownWide("bldg"))));
  UnpackedTile t3 = unpackTile(packTile(header(TILE_V3), v3));
  UnpackedTile t2 = unpackTile(packTile(header(2), baseSections()));
  CHECK(t3.header.v == TILE_V3 && t2.header.v == 2, "the headers' v: 3 and 2");
  CHECK(ownerRuns(t3, "ground") == ground && ownerRuns(t3, "mark") == mark, "the ground's and the marks' runs read back");
  CHECK(ownerRuns(t3, "bldg") == bldg, "the buildings' runs with ids beyond 32 bits read back");
  CHECK(ownerRuns(t3, "struct").empty(), "a layer without runs: none");
  // every section of v2 the same in the v3 tile
  bool same = true;
  for (const std::string name : {"hgt", "ground_pos", "ground_idx", "mark_pos", "mark_idx", "bldg_pos", "bldg_idx"}) {
    const SectionArray* a = t2.get(name);
    const SectionArray* b = t3.get(name);
    same = same && a && b && a->size() == b->size();
    for (size_t i = 0; same && i < a->size(); i++) same = a->at(i) == b->at(i);
  }
  CHECK(same, "every section a v2 reader asks for reads the same in the v3 tile");
  CHECK(ownerRuns(t2, "ground").empty() && !t2.get("ground_own"), "a v2 tile: no runs");
  // runs that do not add up
  SectionList bad = baseSections();
  bad.emplace_back(ownSection("ground"), SectionData(ownerSection({{roadOwner(1), 3}}, false)));
  UnpackedTile tb = unpackTile(packTile(header(TILE_V3), bad));
  CHECK(ownerRuns(tb, "ground").empty(), "runs of 3 triangles over a layer of 4: none (the layer as v2)");

  // ---- a mask: the triangles kept, in order
  CHECK(keptRuns(ground, {true, false, true, true}) == (std::vector<OwnerRun>{{roadOwner(12), 1}, {junctionOwner(5), 1}, {0, 1}}), "the runs of what a mask keeps");
  CHECK(runsOf(perTriangle(ground)) == ground, "runs → one owner per triangle → runs");
  CHECK(ownerRoad(roadOwner(12)) == 12 && ownerJunction(junctionOwner(5)) == 5 && ownerRoad(0) == -1 && ownerJunction(0) == -1 && ownerRoad(junctionOwner(5)) == -1, "owners name roads and junctions");

  // ---- the generators: a town's roads meshed, every triangle with its owner
  {
    TownOptions o;
    o.cols = 3;
    o.rows = 2;
    o.block = 100;
    o.pavement = 2;
    Town town = makeTown(o);
    World& world = *town.world;
    gen::TileSet ts(-100, -100, 300, 200, TILE);
    gen::RoadMesher mesher(world, ts, {});
    mesher.build();
    size_t tris = 0, owned = 0, roads = 0, junctions = 0, sized = 0, layers = 0;
    std::set<uint64_t> owners;
    for (const auto& t : ts.tiles)
      for (gen::MeshAcc* m : {&t->ground, &t->mark, &t->struct_}) {
        layers++;
        sized += m->own.size() * 3 == m->idx.size() ? 1 : 0;
        for (size_t k = 0; k < m->own.size(); k++) {
          const uint64_t ow = m->own[k];
          tris++;
          owners.insert(ow);
          if (ow == 0) continue;
          owned++;
          if (ownerRoad(ow) >= 0 && world.edges[ownerRoad(ow)]) roads++;
          if (ownerJunction(ow) >= 0 && world.nodes[ownerJunction(ow)]) junctions++;
        }
      }
    CHECK(tris > 0 && sized == layers, "one owner for each triangle made (%zu triangles, %zu of %zu layers sized)", tris, sized, layers);
    CHECK(owned == roads + junctions && roads > 0 && junctions > 0, "owned by a road of the town (%zu) or a junction (%zu) – %zu of %zu owned", roads, junctions, owned, tris);
    CHECK(owners.size() >= world.allEdges.size(), "each road owns some (%zu owners, %zu roads)", owners.size(), world.allEdges.size());
    // a road's ground triangles lie on it
    size_t near = 0, all = 0;
    for (const auto& t : ts.tiles) {
      const gen::MeshAcc& g = t->ground;
      for (size_t k = 0; k < g.own.size(); k++) {
        const int64_t e = ownerRoad(g.own[k]);
        if (e < 0 || !world.edges[e]) continue;
        double x = 0, z = 0;
        for (int c = 0; c < 3; c++) {
          x += g.pos[g.idx[k * 3 + c] * 3] / 3;
          z += g.pos[g.idx[k * 3 + c] * 3 + 2] / 3;
        }
        PolyProjection p;
        projectOnPolyline(world.edges[e]->pl, x, z, p);
        all++;
        near += std::sqrt(p.d2) <= world.edges[e]->width / 2 + 3 ? 1 : 0;
      }
    }
    CHECK(all > 0 && near == all, "a road's ground triangles lie on that road (%zu of %zu)", near, all);
    const gen::OwnerScope outer(roadOwner(99));
    {
      const gen::OwnerScope inner(junctionOwner(3));
      CHECK(gen::currentOwner() == junctionOwner(3), "a scope inside a scope");
    }
    CHECK(gen::currentOwner() == roadOwner(99), "… and the outer one again after it");
  }

  if (failures) {
    std::printf("tile_v3_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("tile_v3_test: ok");
  return 0;
}
