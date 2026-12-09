// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane b: what the tests of buildings look at – the triangles that are drawn (the tile's own mesh "bldg" as it
 * is masked, the tile's overlays "bldg", "fdet" and "skin:<asset>"), in world metres.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

#include "editor/tools/building.h"
#include "render/tiles.h"
#include "world/tilefmt.h"

namespace b26 {

using namespace fs;

struct P {
  double x = 0, y = 0, z = 0;
};

struct Tri {
  P a, b, c;
  /** style, r, g, b of its first corner ("bldg"; -1: the mesh has none) */
  int style = -1;
  std::array<int, 3> colour{0, 0, 0};
  /** the facade numbers of its first corner: u, v, L, H in metres ("bldg") */
  std::array<double, 4> uvd{0, 0, 0, 0};
  P normal() const {
    const double ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z, vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
    P n{uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx};
    const double l = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    if (l > 1e-12) n = {n.x / l, n.y / l, n.z / l};
    return n;
  }
  P middle() const { return {(a.x + b.x + c.x) / 3, (a.y + b.y + c.y) / 3, (a.z + b.z + c.z) / 3}; }
  double top() const { return std::max({a.y, b.y, c.y}); }
  double foot() const { return std::min({a.y, b.y, c.y}); }
  bool upright() const { return std::abs(normal().y) < 0.1; }
  bool roof() const { return style >= 8 && style < 16; }
};

inline std::vector<Tri> trianglesOf(const LoadedTile& tile, const Mesh& mesh) {
  std::vector<Tri> out;
  if (!mesh.geometry || !mesh.geometry->index || !mesh.geometry->position()) return out;
  const BufferAttribute& p = *mesh.geometry->position();
  const BufferAttribute& ix = *mesh.geometry->index;
  const AttrPtr st = mesh.geometry->getAttribute("astyle");
  const AttrPtr uvd = mesh.geometry->getAttribute("auvd");
  const TileHeader& h = tile.header;
  const auto at = [&](size_t i) { return P{h.cx + p.at(i * 3) * POS_XZ_SCALE, h.yBase + p.at(i * 3 + 1) * POS_Y_SCALE, h.cz + p.at(i * 3 + 2) * POS_XZ_SCALE}; };
  for (size_t t = 0; t + 2 < ix.length(); t += 3) {
    const size_t i = static_cast<size_t>(ix.at(t)), j = static_cast<size_t>(ix.at(t + 1)), k = static_cast<size_t>(ix.at(t + 2));
    Tri tri;
    tri.a = at(i);
    tri.b = at(j);
    tri.c = at(k);
    if (st) {
      tri.style = static_cast<int>(st->at(i * 4));
      tri.colour = {static_cast<int>(st->at(i * 4 + 1)), static_cast<int>(st->at(i * 4 + 2)), static_cast<int>(st->at(i * 4 + 3))};
    }
    if (uvd)
      for (size_t q = 0; q < 4; q++) tri.uvd[q] = uvd->at(i * 4 + q) * UV_SCALE;
    out.push_back(tri);
  }
  return out;
}

/** the triangles of one of the tile's meshes made anew ("bldg", "fdet", "skin:<asset>") */
inline std::vector<Tri> made(const LoadedTile& tile, const std::string& layer) {
  for (const auto& o : tile.overlays)
    if (o.first == layer && o.second) return trianglesOf(tile, *o.second);
  return {};
}

/** the triangles of the tile's own mesh of a layer that are drawn now (what is masked is out) */
inline std::vector<Tri> own(const LoadedTile& tile, const std::string& layer = "bldg") {
  for (const ObjectPtr& child : tile.group->children) {
    if (child->name != layer) continue;
    bool overlay = false;
    for (const auto& o : tile.overlays) overlay = overlay || o.second.get() == child.get();
    if (overlay) continue;
    if (const auto mesh = std::dynamic_pointer_cast<Mesh>(child)) return trianglesOf(tile, *mesh);
  }
  // (the tile's measured details: a mesh per square of the tile, each in a level of detail – render/facadedetail)
  std::vector<Tri> out;
  if (layer == "fdet" && tile.detail)
    for (const ObjectPtr& child : tile.detail->children) {
      const std::shared_ptr<LOD> lod = std::dynamic_pointer_cast<LOD>(child);
      if (!lod || lod->levels.empty()) continue;
      if (const auto mesh = std::dynamic_pointer_cast<Mesh>(lod->levels[0].object)) {
        const std::vector<Tri> more = trianglesOf(tile, *mesh);
        out.insert(out.end(), more.begin(), more.end());
      }
    }
  return out;
}

/** the wall of an outline whose middle is nearest a place (its first corner's place in the outline) */
inline size_t wallNear(const ed::BuildingSpec& s, double x, double z) {
  const size_t n = s.p.size() / 2;
  size_t best = 0;
  double least = 1e300;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double d = std::hypot((s.p[i * 2] + s.p[j * 2]) / 2 - x, (s.p[i * 2 + 1] + s.p[j * 2 + 1]) / 2 - z);
    if (d < least) {
      least = d;
      best = i;
    }
  }
  return best;
}

/** the upright triangles in a wall's plane: `alongX` – the wall runs east–west at z = `at`, else north–south at x = `at` */
inline std::vector<Tri> onPlane(const std::vector<Tri>& all, bool alongX, double at, double tolerance = 0.03) {
  std::vector<Tri> out;
  for (const Tri& t : all) {
    if (!t.upright()) continue;
    const double d = alongX ? std::max({std::abs(t.a.z - at), std::abs(t.b.z - at), std::abs(t.c.z - at)}) : std::max({std::abs(t.a.x - at), std::abs(t.b.x - at), std::abs(t.c.x - at)});
    if (d <= tolerance) out.push_back(t);
  }
  return out;
}

}  // namespace b26
