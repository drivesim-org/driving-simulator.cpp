// SPDX-License-Identifier: AGPL-3.0-only
/** A loaded tile's terrain made anew (see terrainedit.h; lane C, slice R5). */
#include "render/terrainedit.h"

#include <algorithm>
#include <cmath>

namespace fs {

namespace {

/** the terrain's mesh of a tile: its first level (the levels share the corners' arrays) */
std::shared_ptr<Mesh> terrainMesh(LoadedTile& tile) {
  if (!tile.group) return nullptr;
  for (const ObjectPtr& child : tile.group->children) {
    const std::shared_ptr<LOD> lod = std::dynamic_pointer_cast<LOD>(child);
    if (!lod || lod->levels.empty()) continue;
    return std::dynamic_pointer_cast<Mesh>(lod->levels[0].object);
  }
  return nullptr;
}

}  // namespace

std::vector<float> fileHeights(const LoadedTile& tile) {
  const TileHeader& h = tile.header;
  const int n = h.terrainN;
  const size_t cells = n > 1 ? static_cast<size_t>(n) * static_cast<size_t>(n) : 0;
  std::vector<float> out = tile.heights;
  const SectionArray* hgt = const_cast<LoadedTile&>(tile).data.get("hgt");
  if (!hgt || hgt->type != SectionType::U16 || cells == 0 || hgt->u16.size() < 2 * cells + 1) return out;
  const double min = h.terrainMin + hgt->u16[2 * cells] * h.terrainScale;
  out.resize(cells);
  for (size_t i = 0; i < cells; i++) out[i] = static_cast<float>(min + hgt->u16[cells + i] * h.terrainScale);
  return out;
}

bool reheightTile(LoadedTile& tile) {
  TileHeader& h = tile.data.header;
  const int n = h.terrainN;
  const SectionArray* hgt = tile.data.get("hgt");
  const size_t cells = n > 1 ? static_cast<size_t>(n) * static_cast<size_t>(n) : 0;
  if (!hgt || hgt->type != SectionType::U16 || cells == 0 || hgt->u16.size() < cells || tile.heights.size() != cells) return false;
  tile.header.terrainMin = h.terrainMin;
  int i0 = n, j0 = n, i1 = -1, j1 = -1;
  for (int j = 0; j < n; j++)
    for (int i = 0; i < n; i++) {
      const size_t k = static_cast<size_t>(j * n + i);
      const float v = static_cast<float>(h.terrainMin + hgt->u16[k] * h.terrainScale);
      if (v == tile.heights[k]) continue;
      tile.heights[k] = v;
      i0 = std::min(i0, i);
      i1 = std::max(i1, i);
      j0 = std::min(j0, j);
      j1 = std::max(j1, j);
    }
  if (i1 < 0) return false;
  refreshTerrainMesh(tile, i0, j0, i1, j1);
  return true;
}

void refreshTerrainMesh(LoadedTile& tile, int i0, int j0, int i1, int j1) {
  const std::shared_ptr<Mesh> mesh = terrainMesh(tile);
  if (!mesh || !mesh->geometry) return;
  const AttrPtr pos = mesh->geometry->position();
  const AttrPtr nor = mesh->geometry->normal();
  const TileHeader& h = tile.header;
  const int n = h.terrainN;
  if (!pos || !nor || n < 2 || pos->type != AttrType::F32 || nor->type != AttrType::F32) return;
  const size_t cells = static_cast<size_t>(n) * static_cast<size_t>(n);
  if (tile.heights.size() < cells || pos->f32.size() < (cells + 4 * static_cast<size_t>(n)) * 3 || nor->f32.size() < pos->f32.size()) return;
  // (the normals of the neighbours change with a corner)
  i0 = std::max(0, i0 - 1);
  j0 = std::max(0, j0 - 1);
  i1 = std::min(n - 1, i1 + 1);
  j1 = std::min(n - 1, j1 + 1);
  const std::vector<float>& hh = tile.heights;
  const double step = h.size / (n - 1);
  std::vector<float>& p = pos->f32;
  std::vector<float>& q = nor->f32;
  for (int j = j0; j <= j1; j++)
    for (int i = i0; i <= i1; i++) {
      const size_t k = static_cast<size_t>(j * n + i);
      p[k * 3 + 1] = static_cast<float>(hh[k] - h.yBase);
      // (as TileManager::build)
      const double hl = hh[static_cast<size_t>(j * n + std::max(0, i - 1))];
      const double hr = hh[static_cast<size_t>(j * n + std::min(n - 1, i + 1))];
      const double hu = hh[static_cast<size_t>(std::max(0, j - 1) * n + i)];
      const double hd = hh[static_cast<size_t>(std::min(n - 1, j + 1) * n + i)];
      const double sx = (i > 0 && i < n - 1 ? 2 : 1) * step;
      const double sz = (j > 0 && j < n - 1 ? 2 : 1) * step;
      const double nx = -(hr - hl) / sx, nz = -(hd - hu) / sz;
      const double l = std::hypot(nx, 1.0, nz);
      q[k * 3] = static_cast<float>(nx / l);
      q[k * 3 + 1] = static_cast<float>(1 / l);
      q[k * 3 + 2] = static_cast<float>(nz / l);
    }
  // the skirts: copies of the rim, 12 m down
  const auto rim = [n](int side, int t) { return side == 0 ? t : side == 1 ? (n - 1) * n + t : side == 2 ? t * n : t * n + n - 1; };
  for (int side = 0; side < 4; side++)
    for (int t = 0; t < n; t++) {
      const size_t src = static_cast<size_t>(rim(side, t)), dst = cells + static_cast<size_t>(side * n + t);
      p[dst * 3 + 1] = p[src * 3 + 1] - 12;
      for (int c = 0; c < 3; c++) q[dst * 3 + static_cast<size_t>(c)] = q[src * 3 + static_cast<size_t>(c)];
    }
  pos->needsUpdate();
  nor->needsUpdate();
  for (const ObjectPtr& child : tile.group->children) {
    const std::shared_ptr<LOD> lod = std::dynamic_pointer_cast<LOD>(child);
    if (!lod) continue;
    for (const LOD::Level& l : lod->levels)
      if (const std::shared_ptr<Mesh> m = std::dynamic_pointer_cast<Mesh>(l.object); m && m->geometry) m->geometry->computeBoundingSphere();
    break;
  }
}

}  // namespace fs
