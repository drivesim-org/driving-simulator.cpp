// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Triangles masked out of a tile's baked meshes (render/tiles.h mask, maskedIndex – docs/EDITOR.md
 * 4.9): the triangles whose middle is said to be gone are not drawn any more, the others are
 * untouched; another mask takes the place of the one before; no mask: the index the file had,
 * number for number.  And a tile's lists made anew (retile) leave its meshes alone.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "platform/native/native.h"
#include "render/tiles.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"

using namespace fs;

namespace {

const int IX = gridIndex(100, TILE), IZ = gridIndex(100, TILE);

/** a level tile with a wall of four squares in a row along x (struct), each two triangles: at x = 100, 110, 120, 130 (world), z = 100 */
Bytes tileBytes() {
  TileHeader h;
  h.v = 2;
  h.ix = IX;
  h.iz = IZ;
  h.cx = gridStart(IX, TILE) + 250;
  h.cz = gridStart(IZ, TILE) + 250;
  h.yBase = 50;
  h.size = 500;
  h.terrainN = 5;
  h.terrainMin = 50;
  h.terrainScale = 0.04;
  h.coverN = 2;
  SectionList sections;
  sections.emplace_back("hgt", SectionData(SectionArray(std::vector<uint16_t>(25, 0))));
  sections.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(4, 0))));
  std::vector<int16_t> pos;
  std::vector<uint16_t> idx;
  std::vector<uint8_t> col;
  const auto q = [](double metres, double scale) { return static_cast<int16_t>(std::round(metres / scale)); };
  for (int k = 0; k < 4; k++) {
    const double x0 = 100 + k * 10 - h.cx, x1 = x0 + 4, z = 100 - h.cz;
    const uint16_t base = static_cast<uint16_t>(pos.size() / 3);
    for (const auto& [x, y] : {std::pair{x0, 0.0}, std::pair{x1, 0.0}, std::pair{x1, 3.0}, std::pair{x0, 3.0}}) {
      pos.insert(pos.end(), {q(x, POS_XZ_SCALE), q(y, POS_Y_SCALE), q(z, POS_XZ_SCALE)});
      col.insert(col.end(), {200, 200, 200});
    }
    idx.insert(idx.end(), {base, static_cast<uint16_t>(base + 1), static_cast<uint16_t>(base + 2), base, static_cast<uint16_t>(base + 2), static_cast<uint16_t>(base + 3)});
  }
  sections.emplace_back("struct_pos", SectionData(SectionArray(pos)));
  sections.emplace_back("struct_idx", SectionData(SectionArray(idx)));
  sections.emplace_back("struct_a8", SectionData(SectionArray(col)));
  SignPost s;
  s.x = 100;
  s.y = 50;
  s.z = 90;
  s.s = {"306"};
  h.signs = {s};
  return packTile(h, sections);
}

Task<plat::Response> serveTile(std::string) {
  plat::Response res;
  res.body = tileBytes();
  res.status = 200;
  co_await plat::sleep(0);
  co_return res;
}

std::shared_ptr<Mesh> layerOf(LoadedTile& tile, const char* name) {
  for (const ObjectPtr& c : tile.group->children)
    if (c->name == name) return std::dynamic_pointer_cast<Mesh>(c);
  return nullptr;
}

}  // namespace

int main() {
  // --- the plain function: triangles by their middles ---
  {
    BufferAttribute position(std::vector<float>{0, 0, 0, 1, 0, 0, 0, 1, 0, 10, 0, 0, 11, 0, 0, 10, 1, 0}, 3);
    BufferAttribute index(std::vector<uint16_t>{0, 1, 2, 3, 4, 5}, 1);
    size_t taken = 0;
    AttrPtr kept = maskedIndex(position, index, [](double x, double, double) { return x > 5; }, &taken);
    assert(taken == 1 && kept->type == AttrType::U16 && kept->u16 == (std::vector<uint16_t>{0, 1, 2}));
    kept = maskedIndex(position, index, [](double, double, double) { return false; }, &taken);
    assert(taken == 0 && kept->u16 == index.u16);
    BufferAttribute wide(std::vector<uint32_t>{0, 1, 2, 3, 4, 5}, 1);
    kept = maskedIndex(position, wide, [](double x, double, double) { return x < 5; }, &taken);
    assert(taken == 1 && kept->type == AttrType::U32 && kept->u32 == (std::vector<uint32_t>{3, 4, 5}));
  }

  // --- on a loaded tile ---
  TileGrid grid;
  grid.x0 = -GRID_OFFSET;
  grid.z0 = -GRID_OFFSET;
  grid.size = TILE;
  grid.has = [](int ix, int iz) { return ix == IX && iz == IZ; };
  TileManager tiles(grid, "http://test/map/");
  tiles.fetch = serveTile;
  tiles.viewRadius = 100;
  int patched = 0;
  tiles.patchTile = [&patched](UnpackedTile& t) {
    patched++;
    // (what a patch would do: the sign's plate changed)
    if (!t.header.signs.empty()) t.header.signs[0].s = {"205"};
  };
  std::vector<std::string> told;
  tiles.onTile([&told](LoadedTile& t, bool loaded) { told.push_back((loaded ? "+" : "-") + t.key + ":" + (t.header.signs.empty() ? "" : t.header.signs[0].s[0])); });
  const std::string key = tileKey(IX, IZ);
  for (int i = 0; i < 200 && !tiles.tiles.count(key); i++) {
    tiles.update(gridStart(IX, TILE) + 250, gridStart(IZ, TILE) + 250);
    plat::native::wait(plat::sleep(1));
  }
  assert(tiles.tiles.count(key));
  LoadedTile& tile = *tiles.tiles.at(key);
  std::shared_ptr<Mesh> wall = layerOf(tile, "struct");
  assert(wall && wall->geometry->index && wall->geometry->index->length() == 24);
  const std::vector<uint16_t> whole = wall->geometry->index->u16;
  // the second and the fourth square go (their middles lie at x = 112 and 132)
  size_t n = tiles.mask(key, "struct", [](double x, double y, double z) { return std::abs(z - 100) < 0.1 && y > 50 && y < 53 && ((x > 110 && x < 114) || x > 130); });
  assert(n == 4 && wall->geometry->index->length() == 12);
  assert(wall->geometry->index->u16 == (std::vector<uint16_t>{0, 1, 2, 0, 2, 3, 8, 9, 10, 8, 10, 11}));
  // another mask is this one alone: the first square only
  n = tiles.mask(key, "struct", [](double x, double, double) { return x < 105; });
  assert(n == 2 && wall->geometry->index->length() == 18 && wall->geometry->index->u16[0] == 4);
  // a mask that takes nothing leaves the whole mesh
  n = tiles.mask(key, "struct", [](double, double, double) { return false; });
  assert(n == 0 && wall->geometry->index->u16 == whole);
  // no mask: the index of the file again
  tiles.mask(key, "struct", [](double x, double, double) { return x < 125; });
  assert(wall->geometry->index->length() == 6);
  n = tiles.mask(key, "struct", nullptr);
  assert(n == 0 && wall->geometry->index->u16 == whole && tile.fullIndex.empty());
  // a layer the tile does not have, a tile that is not loaded
  assert(tiles.mask(key, "bldg", [](double, double, double) { return true; }) == 0 && tiles.mask("1_1", "struct", [](double, double, double) { return true; }) == 0);

  // --- the lists made anew: through the patch again, from the file's own lists; the meshes stay ---
  assert(patched == 1 && tile.base && tile.base->signs.size() == 1 && tile.base->signs[0].s[0] == "306" && tile.header.signs[0].s[0] == "205");
  // (somebody changed the list meanwhile – as the game moves posts out of lanes)
  tile.header.signs.clear();
  told.clear();
  tiles.mask(key, "struct", [](double x, double, double) { return x < 105; });
  // (… and hung something into the tile's picture, as the renderers of signs and trees do)
  const size_t own = tile.group->children.size();
  assert(own == tile.ownParts);
  tile.group->add(make<Group>());
  assert(tiles.retile(key) && patched == 2);
  // what was hung in went with the lists: whoever listens hangs it in anew
  assert(tile.group->children.size() == own);
  assert(told.size() == 2 && told[0] == "-" + key + ":" && told[1] == "+" + key + ":205");
  assert(tile.header.signs.size() == 1 && tile.header.signs[0].s[0] == "205" && tile.header.signs[0].x == 100);
  assert(layerOf(tile, "struct") == wall && wall->geometry->index->length() == 18);
  assert(!tiles.retile("1_1"));

  // --- whole-building masking: a mask box crossing a single 2-triangle wall quad must NEVER
  //     leave a diagonal half-wall (either both triangles stay or both are removed) ---
  {
    TileHeader h;
    h.v = 2;
    h.ix = IX;
    h.iz = IZ;
    h.cx = gridStart(IX, TILE) + 250;
    h.cz = gridStart(IZ, TILE) + 250;
    h.yBase = 50;
    h.size = 500;
    h.terrainN = 5;
    h.terrainMin = 50;
    h.terrainScale = 0.04;
    h.coverN = 2;
    SectionList sections;
    sections.emplace_back("hgt", SectionData(SectionArray(std::vector<uint16_t>(25, 0))));
    sections.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(4, 0))));
    std::vector<int16_t> bpos, buvd;
    std::vector<uint16_t> bidx;
    std::vector<uint8_t> ba8;
    const auto qv = [](double metres, double scale) { return static_cast<int16_t>(std::round(metres / scale)); };
    // Quad A (wall: 2 triangles sharing 4 corners): world x=[100..104], z=100, y=0..3 above yBase.
    // Triangle centroids at x = 102.667 (base,1,2) and x = 101.333 (base,2,3).
    // Quad B (separate building outside the mask, separate z): world x=[110..114], z=80.
    const auto addBldgQuad = [&](double x0, double x1, double z) {
      const uint16_t base = static_cast<uint16_t>(bpos.size() / 3);
      const double wx0 = x0 - h.cx, wx1 = x1 - h.cx, wz = z - h.cz;
      for (const auto& [x, y] : {std::pair{wx0, 0.0}, std::pair{wx1, 0.0}, std::pair{wx1, 3.0}, std::pair{wx0, 3.0}}) {
        bpos.insert(bpos.end(), {qv(x, POS_XZ_SCALE), qv(y, POS_Y_SCALE), qv(wz, POS_XZ_SCALE)});
        ba8.insert(ba8.end(), {1, 180, 180, 180});
        buvd.insert(buvd.end(), {0, 0, qv(4.0, 0.1), qv(3.0, 0.1)});
      }
      bidx.insert(bidx.end(), {base, static_cast<uint16_t>(base + 1), static_cast<uint16_t>(base + 2),
                               base, static_cast<uint16_t>(base + 2), static_cast<uint16_t>(base + 3)});
    };
    addBldgQuad(100.0, 104.0, 100.0);
    addBldgQuad(110.0, 114.0, 80.0);
    sections.emplace_back("bldg_pos", SectionData(SectionArray(bpos)));
    sections.emplace_back("bldg_idx", SectionData(SectionArray(bidx)));
    sections.emplace_back("bldg_a8", SectionData(SectionArray(ba8)));
    sections.emplace_back("bldg_a16", SectionData(SectionArray(buvd)));
    const Bytes btile = packTile(h, sections);

    TileGrid gridB;
    gridB.x0 = -GRID_OFFSET;
    gridB.z0 = -GRID_OFFSET;
    gridB.size = TILE;
    gridB.has = [](int ix, int iz) { return ix == IX && iz == IZ; };
    TileManager tilesB(gridB, "http://test/map/");
    tilesB.fetch = [btile](std::string) -> Task<plat::Response> {
      plat::Response res;
      res.body = btile;
      res.status = 200;
      co_await plat::sleep(0);
      co_return res;
    };
    tilesB.viewRadius = 100;
    for (int i = 0; i < 200 && !tilesB.tiles.count(key); i++) {
      tilesB.update(gridStart(IX, TILE) + 250, gridStart(IZ, TILE) + 250);
      plat::native::wait(plat::sleep(1));
    }
    assert(tilesB.tiles.count(key));
    LoadedTile& tb = *tilesB.tiles.at(key);
    std::shared_ptr<Mesh> bm = layerOf(tb, "bldg");
    assert(bm && bm->geometry && bm->geometry->index && bm->geometry->index->length() == 12);
    const std::vector<uint16_t> wholeB = bm->geometry->index->u16;

    // Mask box at x > 102.0 catches ONLY one triangle centroid of quad A (102.667), NOT the other (101.333).
    // Whole-component masking must drop the entire connected wall quad A (both triangles), leaving quad B intact.
    size_t takenB = tilesB.mask(key, "bldg", [](double x, double y, double z) {
      return std::abs(z - 100.0) < 0.1 && y > 50.0 && y < 53.0 && x > 102.0;
    });
    assert(takenB == 2 && bm->geometry->index->length() == 6);
    // Remaining triangles must be quad B whole (indices 4,5,6, 4,6,7), never a lone diagonal triangle.
    assert(bm->geometry->index->u16 == (std::vector<uint16_t>{4, 5, 6, 4, 6, 7}));

    // A mask box that catches only the other triangle centroid (x < 102.0) must likewise drop whole quad A.
    takenB = tilesB.mask(key, "bldg", [](double x, double y, double z) {
      return std::abs(z - 100.0) < 0.1 && y > 50.0 && y < 53.0 && x < 102.0 && x > 95.0;
    });
    assert(takenB == 2 && bm->geometry->index->length() == 6);
    assert(bm->geometry->index->u16 == (std::vector<uint16_t>{4, 5, 6, 4, 6, 7}));

    // Mask hitting quad B fully drops quad B whole too.
    takenB = tilesB.mask(key, "bldg", [](double x, double, double) { return x > 110.0; });
    assert(takenB == 2 && bm->geometry->index->length() == 6);
    assert(bm->geometry->index->u16 == (std::vector<uint16_t>{0, 1, 2, 0, 2, 3}));

    // No mask restores the original 4-triangle index verbatim.
    takenB = tilesB.mask(key, "bldg", nullptr);
    assert(takenB == 0 && bm->geometry->index->u16 == wholeB);
  }

  std::puts("tile_mask_test: ok");
  return 0;
}
