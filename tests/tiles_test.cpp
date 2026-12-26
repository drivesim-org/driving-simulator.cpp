// SPDX-License-Identifier: AGPL-3.0-only
// LINK: render engine world core platform geo
/**
 * The terrain tiles around the viewer (render/tiles: TileManager): a tile read from its packed
 * file is built – its heights and ground cover kept, its terrain in three detail levels, its road
 * surface and buildings as meshes –, the ground's height and cover are read from it (as the
 * physics and the sound of the tyres ask), tiles come as the viewer nears them and go when it
 * leaves, and whoever listens is told of both.
 *
 * (Ported from the first draft's tests/tiles_test.cpp – its checks, on today's interfaces; the
 * original's tests/world/groundlookup.test.ts asks the same of TileManager.heightAt / coverAt,
 * the part tests/groundlookup_test.cpp left to the render layer.)
 *
 *   tools/t.sh tiles_test
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "platform/native/native.h"
#include "render/tiles.h"
#include "world/cover.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"

using namespace fs;

namespace {

bool near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

const int IX = gridIndex(100, TILE), IZ = gridIndex(100, TILE);
/** the corner of the first tile with the smallest x and z (world metres) */
const double X0 = gridStart(IX, TILE), Z0 = gridStart(IZ, TILE);

/**
 * A tile of a 5 × 5 terrain grid (so the coarser levels of 2 and 4 steps fit): the heights rise
 * by 0.5 m a grid point (100 m at its first corner, 112 m at the last) – but the point of the
 * second row and column stands up at 120 m; eight rows of ground cover, meadow, farmland and
 * grass by turns; a square of road and a wall of a building.
 */
Bytes tileBytes(int ix, int iz) {
  TileHeader h;
  h.v = 2;
  h.ix = ix;
  h.iz = iz;
  h.cx = gridStart(ix, TILE) + TILE / 2;
  h.cz = gridStart(iz, TILE) + TILE / 2;
  h.yBase = 100;
  h.size = TILE;
  h.terrainN = 5;
  h.terrainMin = 100;
  h.terrainScale = 0.5;
  h.coverN = 8;
  std::vector<uint16_t> hgt;
  for (uint16_t i = 0; i < 25; i++) hgt.push_back(i);
  hgt[6] = 40;
  std::vector<uint8_t> cov;
  for (int i = 0; i < 64; i++) cov.push_back(static_cast<uint8_t>((i / 8) % 3));
  const auto q = [](double metres, double scale) { return static_cast<int16_t>(std::round(metres / scale)); };
  std::vector<int16_t> ground, bldg;
  for (const auto& [x, z] : {std::pair{0.0, 0.0}, std::pair{10.0, 0.0}, std::pair{10.0, 10.0}, std::pair{0.0, 10.0}})
    ground.insert(ground.end(), {q(x, POS_XZ_SCALE), q(0, POS_Y_SCALE), q(z, POS_XZ_SCALE)});
  for (const auto& [x, y] : {std::pair{0.0, 0.0}, std::pair{4.0, 0.0}, std::pair{4.0, 6.0}, std::pair{0.0, 6.0}})
    bldg.insert(bldg.end(), {q(x, POS_XZ_SCALE), q(y, POS_Y_SCALE), q(20, POS_XZ_SCALE)});
  SectionList sections;
  sections.emplace_back("hgt", SectionData(SectionArray(hgt)));
  sections.emplace_back("cov", SectionData(SectionArray(cov)));
  sections.emplace_back("ground_pos", SectionData(SectionArray(ground)));
  sections.emplace_back("ground_idx", SectionData(SectionArray(std::vector<uint16_t>{0, 1, 2, 0, 2, 3})));
  sections.emplace_back("ground_a8", SectionData(SectionArray(std::vector<uint8_t>(4, 0))));
  sections.emplace_back("bldg_pos", SectionData(SectionArray(bldg)));
  sections.emplace_back("bldg_idx", SectionData(SectionArray(std::vector<uint16_t>{0, 1, 2, 0, 2, 3})));
  sections.emplace_back("bldg_a8", SectionData(SectionArray(std::vector<uint8_t>(16, 0))));
  sections.emplace_back("bldg_a16", SectionData(SectionArray(std::vector<uint16_t>(16, 100))));
  return packTile(h, sections);
}

int served = 0;
Task<plat::Response> serveTile(std::string url) {
  served++;
  plat::Response res;
  // (the address ends in the tile's key: "…/tiles/<ix>_<iz>.fsb")
  const int ix = url.find(tileKey(IX + 1, IZ)) != std::string::npos ? IX + 1 : IX;
  res.body = tileBytes(ix, IZ);
  res.status = 200;
  co_await plat::sleep(0);
  co_return res;
}

/** the grid of the map: two tiles side by side, (IX, IZ) and (IX + 1, IZ) */
TileGrid twoTiles() {
  TileGrid grid;
  grid.x0 = -GRID_OFFSET;
  grid.z0 = -GRID_OFFSET;
  grid.size = TILE;
  grid.has = [](int ix, int iz) { return iz == IZ && (ix == IX || ix == IX + 1); };
  return grid;
}

/** ask for the tiles around (x, z) until they are all there */
void loadAround(TileManager& tiles, double x, double z) {
  tiles.update(x, z);
  for (int i = 0; i < 400 && !tiles.settled(); i++) {
    plat::native::wait(plat::sleep(1));
    tiles.update(x, z);
  }
  assert(tiles.settled());
}

}  // namespace

int main() {
  TileManager tiles(twoTiles(), "http://test/map/");
  tiles.fetch = serveTile;
  tiles.viewRadius = 100;
  int loaded = 0, unloaded = 0;
  std::vector<std::string> told;
  tiles.onTile([&](LoadedTile& t, bool up) {
    (up ? loaded : unloaded)++;
    told.push_back((up ? "+" : "-") + t.key);
  });
  // nothing asked for yet: nothing wanted, nothing missing
  assert(tiles.settled() && tiles.tiles.empty());
  // before any tile is there: no height (the ground then pretends to go on), the cover meadow
  assert(std::isnan(tiles.heightAt(X0 + 10, Z0 + 10)) && tiles.coverAt(X0 + 10, Z0 + 10) == COVER_MEADOW);

  // ---- near the first tile's middle: it is fetched and built, the second (900 m off its middle) is not wanted ----
  tiles.update(X0 + 250, Z0 + 250);
  assert(!tiles.settled());   // (on its way)
  loadAround(tiles, X0 + 250, Z0 + 250);
  const std::string key = tileKey(IX, IZ);
  assert(tiles.tiles.size() == 1 && tiles.tiles.count(key) && served == 1);
  assert(loaded == 1 && told.back() == "+" + key && near(tiles.progress, 1));
  const LoadedTile& tile = *tiles.tiles.at(key);
  assert(tile.header.terrainN == 5 && tile.heights.size() == 25 && tile.cover.size() == 64);
  assert(near(tile.heights[0], 100) && near(tile.heights[24], 112) && near(tile.heights[6], 120));
  // the tile's picture hangs in the manager's group: the terrain in three levels (1, 2 and 4 grid steps), then the road and the building
  assert(tile.group && tile.group->parent == tiles.group.get());
  assert(tile.group->children.size() == 3 && tile.ownParts == 3);
  assert(tile.group->children[0]->type == ObjectType::LOD && tile.group->children[0]->children.size() == 3);
  assert(tile.group->children[1]->name == "ground" && tile.group->children[2]->name == "bldg");
  // (the arrays that went into the meshes are not kept twice: those sections of the tile are left empty)
  UnpackedTile& data = tiles.tiles.at(key)->data;
  assert(data.get("ground_pos")->size() == 0 && data.get("bldg_pos")->size() == 0 && data.get("hgt"));

  // ---- the height of the ground: on a grid point exactly, between them on the two triangles the terrain is drawn with ----
  // (the grid points are 125 m apart; the triangles of a square meet along the diagonal from its corner (1, 0) to (0, 1))
  const double step = TILE / 4.0;
  assert(near(tiles.heightAt(X0, Z0), 100));
  assert(near(tiles.heightAt(X0 + 2 * step, Z0 + 2 * step), 106));
  assert(near(tiles.heightAt(X0 + step, Z0 + step), 120));
  assert(near(tiles.heightAt(X0 + step / 2, Z0), 100.25));
  // the first triangle of the first square does not reach the corner that stands up …
  assert(near(tiles.heightAt(X0 + step / 4, Z0 + step / 4), 100.75, 1e-5));
  // … the second one does: 110.75 m, where a bilinear blend of the four corners would say 111.81 m – the car keeps to the ground that is drawn
  assert(near(tiles.heightAt(X0 + step * 0.75, Z0 + step * 0.75), 110.75, 1e-5));
  // the last row and column: as far as the tile's edge, and the height rises along the ramp
  const double edge = tiles.heightAt(X0 + TILE - 0.01, Z0 + TILE - 0.01);
  assert(!std::isnan(edge) && near(edge, 112, 1e-3));
  // outside the loaded tiles: no height – the second tile is part of the map, but not loaded
  assert(std::isnan(tiles.heightAt(X0 + TILE + 10, Z0 + 10)) && std::isnan(tiles.heightAt(X0 - 10, Z0 + 10)));

  // ---- the ground cover: by its rows of 62.5 m – meadow, farmland, grass –, meadow where no tile is ----
  assert(tiles.coverAt(X0 + 10, Z0 + 10) == COVER_MEADOW);
  assert(tiles.coverAt(X0 + 10, Z0 + 62.5 + 10) == COVER_FARMLAND);
  assert(tiles.coverAt(X0 + 400, Z0 + 2 * 62.5 + 10) == COVER_GRASS);
  assert(tiles.coverAt(X0 + 10, Z0 + 3 * 62.5 + 10) == COVER_MEADOW);
  assert(tiles.coverAt(X0 + TILE + 10, Z0 + 62.5 + 10) == COVER_MEADOW);

  // ---- the viewer at the border of the two: the second comes as well ----
  loadAround(tiles, X0 + TILE, Z0 + 250);
  const std::string key2 = tileKey(IX + 1, IZ);
  assert(tiles.tiles.size() == 2 && tiles.tiles.count(key2) && loaded == 2 && told.back() == "+" + key2);
  // (its heights: the ramp of its own, from 100 m at its first corner)
  assert(near(tiles.heightAt(X0 + TILE, Z0), 100) && tiles.coverAt(X0 + TILE + 10, Z0 + 62.5 + 10) == COVER_FARMLAND);
  // (… and the first answers as before, though the lookup remembered the second last)
  assert(near(tiles.heightAt(X0 + step, Z0 + step), 120));

  // ---- the viewer leaves: the first stays while it is near (within the view and 1.6 tiles of its middle), then both go ----
  tiles.update(X0 + TILE + 600, Z0 + 250);
  assert(tiles.tiles.size() == 2 && unloaded == 0);
  // (at X0 + 3 tiles: the first's middle is 1250 m off – more than 100 + 1.6 × 500 – the second's 750 m)
  tiles.update(X0 + 3 * TILE, Z0 + 250);
  assert(tiles.tiles.count(key2) && !tiles.tiles.count(key) && unloaded == 1 && told.back() == "-" + key);
  // (what went is no longer looked up – the ground there has no height any more)
  assert(std::isnan(tiles.heightAt(X0 + step, Z0 + step)) && tiles.coverAt(X0 + 10, Z0 + 62.5 + 10) == COVER_MEADOW);
  tiles.update(X0 + 5000, Z0 + 5000);
  assert(tiles.tiles.empty() && unloaded == 2 && tiles.group->children.empty() && tiles.settled());

  // ---- back: fetched anew ----
  loadAround(tiles, X0 + 250, Z0 + 250);
  assert(tiles.tiles.size() == 1 && loaded == 3 && served == 3 && near(tiles.heightAt(X0 + step, Z0 + step), 120));

  std::printf("tiles_test: ok (%d loaded, %d unloaded)\n", loaded, unloaded);
  return 0;
}
