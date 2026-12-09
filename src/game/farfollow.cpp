// SPDX-License-Identifier: AGPL-3.0-only
#include "game/farfollow.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include "patch/terrain.h"

namespace fs {

std::unordered_map<size_t, double> farLiftOf(const FarGround& f, const TileGrid& grid, int terrainN, patch::PatchSet& set) {
  std::unordered_map<size_t, double> lift;
  if (terrainN < 2 || !(grid.size > 0) || f.cell <= 0 || f.w <= 0 || f.h <= 0) return lift;
  // the changes of each tile, summed over the patches
  std::unordered_map<std::string, std::vector<float>> byTile;
  const size_t cells = static_cast<size_t>(terrainN) * static_cast<size_t>(terrainN);
  set.eachHeights([&](const patch::HeightPatch& p) {
    if (p.i < 0 || p.j < 0 || p.i + p.w > terrainN || p.j + p.h > terrainN) return;
    std::vector<float>& d = byTile[p.tile];
    if (d.empty()) d.assign(cells, 0.0f);
    patch::addHeights(p, terrainN, d);
  });
  for (const auto& [key, d] : byTile) {
    const size_t bar = key.find('_');
    if (bar == std::string::npos) continue;
    const int ix = std::atoi(key.substr(0, bar).c_str()), iz = std::atoi(key.substr(bar + 1).c_str());
    const double x0 = grid.x0 + ix * grid.size, z0 = grid.z0 + iz * grid.size;
    // (tools/build-far.ts: the points inside the tile – one on its edge belongs to the tile it begins)
    const int i0 = std::max(0, static_cast<int>(std::ceil((x0 - f.minX) / f.cell))), i1 = std::min(f.w - 1, static_cast<int>(std::floor((x0 + grid.size - f.minX - 1e-6) / f.cell)));
    const int j0 = std::max(0, static_cast<int>(std::ceil((z0 - f.minZ) / f.cell))), j1 = std::min(f.h - 1, static_cast<int>(std::floor((z0 + grid.size - f.minZ - 1e-6) / f.cell)));
    for (int j = j0; j <= j1; j++)
      for (int i = i0; i <= i1; i++) {
        const double x = f.minX + static_cast<double>(i) * f.cell, z = f.minZ + static_cast<double>(j) * f.cell;
        const double dy = patch::gridHeight(d, terrainN, x0 + grid.size / 2, z0 + grid.size / 2, grid.size, x, z);
        if (dy == dy && std::fabs(dy) >= 0.01) lift[static_cast<size_t>(j) * static_cast<size_t>(f.w) + static_cast<size_t>(i)] += dy;
      }
  }
  return lift;
}

}  // namespace fs
