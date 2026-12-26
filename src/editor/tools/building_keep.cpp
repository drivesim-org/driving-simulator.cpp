// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/building_keep.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <unordered_map>

#include "core/geom.h"
#include "core/js.h"
#include "editor/tools/baked.h"
#include "editor/tools/building_paint.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"

namespace fs::ed {

namespace {

/** how near the middle of a triangle must be to an outline to be a wall on it (m) – editor/tools/baked.cpp */
const double ON_OUTLINE = 0.3;
/** … and to another building's outline to be a wall the two share */
const double SHARED = 0.08;
/** how far a wall's measured detail may stand out of its building's outline (m) */
const double DETAIL_REACH = 2.5;
/** how far a roof's triangles may hang out over the outline (m): eaves, their boards and edge */
const double HANG = 1.8;

double toRing(double x, double z, const std::vector<double>& ring) {
  double best = 1e300;
  const size_t n = ring.size() / 2;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double ax = ring[i * 2], az = ring[i * 2 + 1], bx = ring[j * 2], bz = ring[j * 2 + 1];
    const double t = projectOnSegment(x, z, ax, az, bx, bz);
    best = std::min(best, std::hypot(x - (ax + (bx - ax) * t), z - (az + (bz - az) * t)));
  }
  return best;
}

struct RBox {
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  void take(const std::vector<double>& ring, double pad) {
    for (size_t i = 0; i + 1 < ring.size(); i += 2) {
      x0 = std::min(x0, ring[i] - pad);
      x1 = std::max(x1, ring[i] + pad);
      z0 = std::min(z0, ring[i + 1] - pad);
      z1 = std::max(z1, ring[i + 1] + pad);
    }
  }
  bool has(double x, double z) const { return x >= x0 && x <= x1 && z >= z0 && z <= z1; }
  bool meets(const RBox& o, double pad) const { return o.x1 >= x0 - pad && o.x0 <= x1 + pad && o.z1 >= z0 - pad && o.z0 <= z1 + pad; }
};

/** every outline of a tile (as editor/tools/baked.cpp reads them: `collPts`, `collCnt`) */
std::vector<std::vector<double>> allRings(const LoadedTile& tile) {
  std::vector<std::vector<double>> out;
  UnpackedTile& data = const_cast<LoadedTile&>(tile).data;
  const SectionArray* pts = data.get("collPts");
  const SectionArray* cnt = data.get("collCnt");
  if (!pts || !cnt) return out;
  size_t o = 0;
  for (const uint16_t n : cnt->u16) {
    if (o + static_cast<size_t>(n) * 2 > pts->f32.size()) return {};
    std::vector<double> ring;
    ring.reserve(static_cast<size_t>(n) * 2);
    for (size_t k = 0; k < static_cast<size_t>(n) * 2; k++) ring.push_back(pts->f32[o + k]);
    out.push_back(std::move(ring));
    o += static_cast<size_t>(n) * 2;
  }
  return out;
}

/** the tile's own mesh of a layer – not one made anew – with its whole index */
struct OwnMesh {
  const BufferAttribute* pos = nullptr;
  const BufferAttribute* idx = nullptr;
  const BufferAttribute* style = nullptr;
  const BufferAttribute* uvd = nullptr;
};

OwnMesh ownMeshOf(const LoadedTile& tile, const std::string& layer) {
  OwnMesh b;
  if (!tile.group) return b;
  for (const ObjectPtr& child : tile.group->children) {
    if (child->name != layer) continue;
    bool overlay = false;
    for (const auto& o : tile.overlays) overlay = overlay || o.second.get() == child.get();
    if (overlay) continue;
    const auto mesh = std::dynamic_pointer_cast<Mesh>(child);
    if (!mesh || !mesh->geometry || !mesh->geometry->position()) continue;
    b.pos = mesh->geometry->position().get();
    b.idx = mesh->geometry->index.get();
    b.style = mesh->geometry->getAttribute("astyle").get();
    b.uvd = mesh->geometry->getAttribute("auvd").get();
  }
  for (const auto& f : tile.fullIndex)
    if (f.first == layer) b.idx = f.second.get();
  return b;
}

/** one map of the plane: (x, z) → q + M (p − c) */
struct Fit {
  double a = 1, b = 0, c = 0, d = 1, px = 0, pz = 0, qx = 0, qz = 0;
  bool ok = false;
  /** nothing moves */
  bool same = false;
  void at(double x, double z, double& ox, double& oz) const {
    ox = qx + a * (x - px) + b * (z - pz);
    oz = qz + c * (x - px) + d * (z - pz);
  }
};

Fit fitOutline(const std::vector<double>& from, const std::vector<double>& to) {
  Fit best;
  const size_t n = from.size() / 2;
  if (n < 3 || to.size() != from.size()) return best;
  double same = 0;
  for (size_t i = 0; i < from.size(); i++) same = std::max(same, std::abs(from[i] - to[i]));
  if (same < 0.011) {
    best.ok = best.same = true;
    return best;
  }
  double px = 0, pz = 0, qx = 0, qz = 0;
  for (size_t i = 0; i < n; i++) {
    px += from[i * 2] / static_cast<double>(n);
    pz += from[i * 2 + 1] / static_cast<double>(n);
    qx += to[i * 2] / static_cast<double>(n);
    qz += to[i * 2 + 1] / static_cast<double>(n);
  }
  double sxx = 0, sxz = 0, szz = 0;
  for (size_t i = 0; i < n; i++) {
    const double dx = from[i * 2] - px, dz = from[i * 2 + 1] - pz;
    sxx += dx * dx;
    sxz += dx * dz;
    szz += dz * dz;
  }
  const double det = sxx * szz - sxz * sxz;
  if (std::abs(det) < 1e-9) return best;
  double least = 1e300;
  // (the corners in their order; the first corner may be another one of the outline)
  for (size_t s = 0; s < n; s++) {
    double txx = 0, txz = 0, tzx = 0, tzz = 0;
    for (size_t i = 0; i < n; i++) {
      const size_t k = (i + s) % n;
      const double dx = from[i * 2] - px, dz = from[i * 2 + 1] - pz, ex = to[k * 2] - qx, ez = to[k * 2 + 1] - qz;
      txx += ex * dx;
      txz += ex * dz;
      tzx += ez * dx;
      tzz += ez * dz;
    }
    Fit f;
    f.a = (txx * szz - txz * sxz) / det;
    f.b = (txz * sxx - txx * sxz) / det;
    f.c = (tzx * szz - tzz * sxz) / det;
    f.d = (tzz * sxx - tzx * sxz) / det;
    f.px = px;
    f.pz = pz;
    f.qx = qx;
    f.qz = qz;
    double worst = 0;
    for (size_t i = 0; i < n; i++) {
      const size_t k = (i + s) % n;
      double ox = 0, oz = 0;
      f.at(from[i * 2], from[i * 2 + 1], ox, oz);
      worst = std::max(worst, std::hypot(ox - to[k * 2], oz - to[k * 2 + 1]));
    }
    if (worst < least && f.a * f.d - f.b * f.c > 0.05) {
      least = worst;
      best = f;
    }
  }
  best.ok = least <= 0.06;
  return best;
}

gen::BldgTileSet tileSetOf(const LoadedTile& tile) {
  const size_t bar = tile.key.find('_');
  const int ix = std::atoi(tile.key.substr(0, bar).c_str()), iz = std::atoi(tile.key.substr(bar + 1).c_str());
  return gen::BldgTileSet(gridStart(ix, TILE), gridStart(iz, TILE), gridStart(ix + 1, TILE), gridStart(iz + 1, TILE), TILE);
}

int clampByte(double v) { return static_cast<int>(std::clamp(std::round(v), 0.0, 255.0)); }

}  // namespace

uint64_t faceKey(double x, double y, double z, double nx, double ny, double nz) {
  const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
  const auto way = [&](double v) -> uint64_t { return len > 0 && std::abs(v) > 0.05 * len ? (v > 0 ? 1u : 2u) : 0u; };
  uint64_t h = 1469598103934665603ull;
  for (const int64_t v : {static_cast<int64_t>(std::llround(x * 1000)), static_cast<int64_t>(std::llround(y * 1000)), static_cast<int64_t>(std::llround(z * 1000)),
                          static_cast<int64_t>(way(nx) | (way(ny) << 2) | (way(nz) << 4))}) {
    h ^= static_cast<uint64_t>(v) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    h *= 0x100000001b3ull;
  }
  return h;
}

namespace {

/** a triangle of a tile's mesh as the masks see it (render/tiles_patch.cpp maskedFaces: the same numbers) */
struct Face {
  double x = 0, y = 0, z = 0, nx = 0, ny = 0, nz = 0;
  size_t a = 0, b = 0, c = 0;
};

Face faceOf(const TileHeader& h, const BufferAttribute& position, const BufferAttribute& index, size_t t) {
  Face f;
  f.a = static_cast<size_t>(index.at(t * 3));
  f.b = static_cast<size_t>(index.at(t * 3 + 1));
  f.c = static_cast<size_t>(index.at(t * 3 + 2));
  const double ax = position.at(f.a * 3), ay = position.at(f.a * 3 + 1), az = position.at(f.a * 3 + 2);
  const double bx = position.at(f.b * 3), by = position.at(f.b * 3 + 1), bz = position.at(f.b * 3 + 2);
  const double cx = position.at(f.c * 3), cy = position.at(f.c * 3 + 1), cz = position.at(f.c * 3 + 2);
  const double ux = bx - ax, uy = by - ay, uz = bz - az, vx = cx - ax, vy = cy - ay, vz = cz - az;
  const double x = (ax + bx + cx) / 3, y = (ay + by + cy) / 3, z = (az + bz + cz) / 3;
  const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
  f.x = h.cx + x * POS_XZ_SCALE;
  f.y = h.yBase + y * POS_Y_SCALE;
  f.z = h.cz + z * POS_XZ_SCALE;
  f.nx = nx * POS_Y_SCALE * POS_XZ_SCALE;
  f.ny = ny * POS_XZ_SCALE * POS_XZ_SCALE;
  f.nz = nz * POS_XZ_SCALE * POS_Y_SCALE;
  return f;
}

uint64_t cornerKey(const BufferAttribute& position, size_t v) {
  const auto q = [&](size_t i) { return static_cast<uint64_t>(static_cast<uint16_t>(static_cast<int16_t>(std::lround(position.at(v * 3 + i))))); };
  return q(0) | (q(1) << 16) | (q(2) << 32);
}

}  // namespace

std::vector<int> bakedOwners(const LoadedTile& tile, const BufferAttribute& pos, const BufferAttribute& idx, const BufferAttribute* style, const std::vector<size_t>& rings) {
  const size_t n = idx.length() / 3;
  std::vector<int> owner(n, -1);
  if (rings.empty() || n == 0) return owner;
  const TileHeader& h = tile.header;
  const std::vector<std::vector<double>> all = allRings(tile);
  std::vector<RBox> boxes(all.size());
  for (size_t i = 0; i < all.size(); i++) boxes[i].take(all[i], 0);
  /** one of the buildings meant: its outline, and the other outlines of the tile that come near it */
  struct One {
    const std::vector<double>* ring = nullptr;
    RBox box;
    std::vector<size_t> near;
  };
  std::vector<One> mine(rings.size());
  RBox reach;
  for (size_t k = 0; k < rings.size(); k++) {
    const size_t r = rings[k];
    if (r >= all.size() || all[r].size() < 6) continue;
    One& o = mine[k];
    o.ring = &all[r];
    o.box.take(all[r], 0);
    reach.take(all[r], HANG + 0.1);
    for (size_t i = 0; i < all.size(); i++)
      if (i != r && all[i].size() >= 6 && o.box.meets(boxes[i], HANG + 0.5)) o.near.push_back(i);
  }
  const auto owns = [&](const One& o, const Face& f, bool upright) {
    const std::vector<double>& ring = *o.ring;
    const double d = toRing(f.x, f.z, ring);
    const bool inside = pointInRing(f.x, f.z, ring);
    if (d < SHARED) {
      // a wall on the outline: its own, unless another building has its outline there too – then the wall that
      // faces out of this outline (into the neighbour) is this building's; the neighbour's faces into it
      bool shared = false;
      for (const size_t i : o.near) shared = shared || (boxes[i].meets(RBox{f.x, f.z, f.x, f.z}, SHARED) && toRing(f.x, f.z, all[i]) < SHARED);
      if (!shared) return true;
      const double hl = std::hypot(f.nx, f.nz);
      if (upright && hl > 1e-12) return !pointInRing(f.x + f.nx / hl * 0.4, f.z + f.nz / hl * 0.4, ring);
      return inside;
    }
    if (inside) return true;
    if (d >= ON_OUTLINE) return false;
    // (beside the outline: not what lies in a neighbour)
    for (const size_t i : o.near)
      if (boxes[i].has(f.x, f.z) && pointInRing(f.x, f.z, all[i])) return false;
    return true;
  };
  /** a roof's triangle that nobody has yet: it may hang on a building's roof (eaves out over the walls) */
  struct Loose {
    size_t t = 0;
    double x = 0, z = 0;
    std::array<uint64_t, 3> corner{};
  };
  std::vector<Loose> loose;
  std::vector<std::unordered_set<uint64_t>> roofCorners(mine.size());
  for (size_t t = 0; t < n; t++) {
    const Face f = faceOf(h, pos, idx, t);
    if (!reach.has(f.x, f.z)) continue;
    const double len = std::sqrt(f.nx * f.nx + f.ny * f.ny + f.nz * f.nz);
    const bool upright = std::abs(f.ny) < 0.5 * len;
    const bool roof = style ? (static_cast<int>(style->at(f.a * 4)) % 16) >= 8 : !upright;
    for (size_t k = 0; k < mine.size() && owner[t] < 0; k++) {
      if (!mine[k].ring || !mine[k].box.meets(RBox{f.x, f.z, f.x, f.z}, ON_OUTLINE)) continue;
      if (owns(mine[k], f, upright)) owner[t] = static_cast<int>(k);
    }
    if (!roof) continue;
    const std::array<uint64_t, 3> corner{cornerKey(pos, f.a), cornerKey(pos, f.b), cornerKey(pos, f.c)};
    if (owner[t] >= 0) roofCorners[static_cast<size_t>(owner[t])].insert(corner.begin(), corner.end());
    else loose.push_back(Loose{t, f.x, f.z, corner});
  }
  // the roofs' triangles further out than the outline's band: those that hang on a corner of the building's roof
  // and lie in no other building (a few rounds: an edge hangs on the boards, the boards on the roof)
  for (int round = 0; round < 6 && !loose.empty(); round++) {
    bool any = false;
    for (Loose& l : loose) {
      if (owner[l.t] >= 0) continue;
      for (size_t k = 0; k < mine.size(); k++) {
        const One& o = mine[k];
        if (!o.ring || !o.box.meets(RBox{l.x, l.z, l.x, l.z}, HANG)) continue;
        if (!roofCorners[k].count(l.corner[0]) && !roofCorners[k].count(l.corner[1]) && !roofCorners[k].count(l.corner[2])) continue;
        if (toRing(l.x, l.z, *o.ring) > HANG) continue;
        bool other = false;
        for (const size_t i : o.near) other = other || (boxes[i].has(l.x, l.z) && pointInRing(l.x, l.z, all[i]));
        if (other) continue;
        owner[l.t] = static_cast<int>(k);
        roofCorners[k].insert(l.corner.begin(), l.corner.end());
        any = true;
        break;
      }
    }
    if (!any) break;
  }
  return owner;
}

std::unordered_set<uint64_t> bakedFaces(const LoadedTile& tile, const std::string& layer, const std::vector<size_t>& rings) {
  std::unordered_set<uint64_t> out;
  const OwnMesh m = ownMeshOf(tile, layer);
  if (!m.pos || !m.idx || rings.empty()) return out;
  const std::vector<int> owner = bakedOwners(tile, *m.pos, *m.idx, m.style, rings);
  for (size_t t = 0; t < owner.size(); t++) {
    if (owner[t] < 0) continue;
    const Face f = faceOf(tile.header, *m.pos, *m.idx, t);
    out.insert(faceKey(f.x, f.y, f.z, f.nx, f.ny, f.nz));
  }
  return out;
}

std::vector<BakedHouse> bakedHouses(const LoadedTile& tile, const std::vector<size_t>& rings) {
  std::vector<BakedHouse> out(rings.size());
  const OwnMesh m = ownMeshOf(tile, "bldg");
  if (!m.pos || !m.idx || !m.style || rings.empty()) return out;
  const TileHeader& h = tile.header;
  const std::vector<int> owner = bakedOwners(tile, *m.pos, *m.idx, m.style, rings);
  const bool uvd = m.uvd && m.uvd->length() >= m.pos->length() / 3 * 4;
  std::vector<std::unordered_map<size_t, uint32_t>> made(rings.size());
  for (size_t t = 0; t < owner.size(); t++) {
    if (owner[t] < 0) continue;
    BakedHouse& b = out[static_cast<size_t>(owner[t])];
    std::unordered_map<size_t, uint32_t>& seen = made[static_cast<size_t>(owner[t])];
    for (size_t k = 0; k < 3; k++) {
      const size_t v = static_cast<size_t>(m.idx->at(t * 3 + k));
      const auto it = seen.find(v);
      if (it != seen.end()) {
        b.idx.push_back(it->second);
        continue;
      }
      const uint32_t at = static_cast<uint32_t>(b.pos.size() / 3);
      b.pos.insert(b.pos.end(), {h.cx + m.pos->at(v * 3) * POS_XZ_SCALE, h.yBase + m.pos->at(v * 3 + 1) * POS_Y_SCALE, h.cz + m.pos->at(v * 3 + 2) * POS_XZ_SCALE});
      for (size_t c = 0; c < 4; c++) b.a8.push_back(m.style->at(v * 4 + c));
      for (size_t c = 0; c < 4; c++) b.a16.push_back(uvd ? m.uvd->at(v * 4 + c) * UV_SCALE : 0);
      seen[v] = at;
      b.idx.push_back(at);
    }
  }
  // --- the measured details: a detail is the building's whose outline is the nearest to it (it stands out of its
  // wall: a balcony, steps), up to DETAIL_REACH ---
  if (!tile.detail) return out;
  const std::vector<std::vector<double>> all = allRings(tile);
  std::vector<RBox> boxes(all.size());
  for (size_t i = 0; i < all.size(); i++) boxes[i].take(all[i], 0);
  RBox reach;
  for (const size_t r : rings)
    if (r < all.size()) reach.take(all[r], DETAIL_REACH);
  const auto distance = [](double x, double z, const std::vector<double>& ring) { return pointInRing(x, z, ring) ? 0.0 : toRing(x, z, ring); };
  size_t square = 0;
  for (const ObjectPtr& child : tile.detail->children) {
    const std::shared_ptr<LOD> lod = std::dynamic_pointer_cast<LOD>(child);
    if (!lod || lod->levels.empty()) continue;
    const std::shared_ptr<Mesh> mesh = std::dynamic_pointer_cast<Mesh>(lod->levels[0].object);
    const std::string name = "fdet#" + std::to_string(square++);
    if (!mesh || !mesh->geometry || !mesh->geometry->index || !mesh->geometry->position()) continue;
    const BufferAttribute& p = *mesh->geometry->position();
    const AttrPtr colour = mesh->geometry->getAttribute("color");
    const BufferAttribute* ix = mesh->geometry->index.get();
    for (const auto& f : tile.fullIndex)
      if (f.first == name) ix = f.second.get();
    for (size_t t = 0; t + 2 < ix->length(); t += 3) {
      const size_t v[3] = {static_cast<size_t>(ix->at(t)), static_cast<size_t>(ix->at(t + 1)), static_cast<size_t>(ix->at(t + 2))};
      double x = 0, z = 0;
      for (const size_t c : v) {
        x += (h.cx + p.at(c * 3) * POS_XZ_SCALE) / 3;
        z += (h.cz + p.at(c * 3 + 2) * POS_XZ_SCALE) / 3;
      }
      if (!reach.has(x, z)) continue;
      long best = -1;
      double least = DETAIL_REACH;
      for (size_t k = 0; k < rings.size(); k++) {
        if (rings[k] >= all.size()) continue;
        const double d = distance(x, z, all[rings[k]]);
        if (d <= least) {
          least = d;
          best = static_cast<long>(k);
        }
      }
      if (best < 0) continue;
      bool nearer = false;
      for (size_t i = 0; i < all.size() && !nearer; i++) {
        if (i == rings[static_cast<size_t>(best)] || !boxes[i].meets(RBox{x, z, x, z}, least)) continue;
        nearer = distance(x, z, all[i]) < least;
      }
      if (nearer) continue;
      BakedHouse& b = out[static_cast<size_t>(best)];
      for (const size_t c : v) {
        b.dpos.insert(b.dpos.end(), {h.cx + p.at(c * 3) * POS_XZ_SCALE, h.yBase + p.at(c * 3 + 1) * POS_Y_SCALE, h.cz + p.at(c * 3 + 2) * POS_XZ_SCALE});
        for (size_t k = 0; k < 3; k++) b.dcol.push_back(colour && colour->length() > c * 3 + k ? colour->at(c * 3 + k) : 160.0);
      }
    }
  }
  return out;
}

bool keepFits(const std::vector<double>& measured, const std::vector<double>& now) { return fitOutline(measured, now).ok; }

std::vector<long> wallsOfTriangles(const gen::MeshAcc& m, size_t i0, const std::vector<double>& ring) {
  std::vector<long> out;
  const size_t n = ring.size() / 2;
  for (size_t i = i0; i + 2 < m.idx.size(); i += 3) {
    long wall = -1;
    const uint32_t v[3] = {m.idx[i], m.idx[i + 1], m.idx[i + 2]};
    const int st = static_cast<int>(m.a8[v[0] * static_cast<size_t>(m.n8)]);
    if (st % 16 < 8 && n >= 3) {
      double p[3][3];
      for (int k = 0; k < 3; k++)
        for (int c = 0; c < 3; c++) p[k][c] = m.pos[v[k] * 3 + static_cast<size_t>(c)];
      const double ax = p[1][0] - p[0][0], ay = p[1][1] - p[0][1], az = p[1][2] - p[0][2], bx = p[2][0] - p[0][0], by = p[2][1] - p[0][1], bz = p[2][2] - p[0][2];
      const double nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
      const double len = std::sqrt(nx * nx + ny * ny + nz * nz), hl = std::hypot(nx, nz);
      if (len > 1e-12 && std::abs(ny) < 0.3 * len && hl > 1e-12) {
        const double x = (p[0][0] + p[1][0] + p[2][0]) / 3, z = (p[0][2] + p[1][2] + p[2][2]) / 3;
        double best = 0.35;
        for (size_t s = 0; s < n; s++) {
          const size_t j = (s + 1) % n;
          const double sx = ring[s * 2], sz = ring[s * 2 + 1], ex = ring[j * 2], ez = ring[j * 2 + 1], L = std::hypot(ex - sx, ez - sz);
          if (L < 0.05) continue;
          // (out of a counter-clockwise outline: to the right of its side)
          const double ox = -(ez - sz) / L, oz = (ex - sx) / L;
          if ((nx * ox + nz * oz) / hl < 0.7) continue;
          const double t = projectOnSegment(x, z, sx, sz, ex, ez);
          const double d = std::hypot(x - (sx + (ex - sx) * t), z - (sz + (ez - sz) * t));
          if (d < best) {
            best = d;
            wall = static_cast<long>(s);
          }
        }
      }
    }
    out.push_back(wall);
  }
  return out;
}

bool raiseKept(const LoadedTile& tile, size_t ring, const BakedHouse& house, BuildingSpec& spec, const std::function<double(double x, double z)>& ground, gen::BldgTileSet& ts, double* baseOut) {
  if (!house.any() || spec.p.size() < 6) return false;
  const BuildingSpec meas = measureBuilding(tile, ring);
  const Fit fit = fitOutline(meas.p, spec.p);
  if (!fit.ok) return false;
  // the measured building's foot as `measureBuilding` takes it (its heights are counted from there)
  double base0 = 1e300;
  for (size_t i = 0; i + 1 < meas.p.size(); i += 2) base0 = std::min(base0, tileGroundAt(tile, meas.p[i], meas.p[i + 1]));
  if (!(base0 < 1e299)) return false;
  const auto lowest = [&](const std::vector<double>& p) {
    double b = 1e300;
    for (size_t i = 0; i + 1 < p.size(); i += 2) {
      const double g = ground ? ground(p[i], p[i + 1]) : JS_NAN;
      if (g == g) b = std::min(b, g);
    }
    return b;
  };
  double base1 = base0;
  if (!fit.same) {
    const double was = lowest(meas.p), now = lowest(spec.p);
    if (was < 1e299 && now < 1e299) base1 = base0 + (now - was);
  }
  const double eave0 = base0 + meas.h;
  const double kh = meas.h > 0.1 ? spec.h / meas.h : 1, kr = meas.r > 0.2 && spec.roof != "flat" ? spec.r / meas.r : 1;
  const bool level = std::abs(kh - 1) < 1e-9 && std::abs(kr - 1) < 1e-9 && fit.same;
  const auto height = [&](double y) { return level ? y : y <= eave0 + 1e-6 ? base1 + (y - base0) * kh : base1 + spec.h + (y - eave0) * kr; };
  // the walls and the roof in another style or colour than was measured: each corner's own colour by as much
  const std::optional<gen::RGB> wm = gen::rgbOf(meas.wc), wn = gen::rgbOf(spec.wc), rm = gen::rgbOf(meas.rc), rn = gen::rgbOf(spec.rc);
  const bool wallStyle = spec.st != meas.st, wallColour = wm && wn && *wm != *wn;
  const bool roofStyle = spec.rs >= 0 && meas.rs >= 0 && spec.rs != meas.rs, roofColour = rm && rn && *rm != *rn;
  double cx = 0, cz = 0;
  const size_t corners = spec.p.size() / 2;
  for (size_t i = 0; i < corners; i++) {
    cx += spec.p[i * 2] / static_cast<double>(corners);
    cz += spec.p[i * 2 + 1] / static_cast<double>(corners);
  }
  gen::BldgTile& t = ts.at(cx, cz);
  gen::MeshAcc& m = t.bldg;
  const size_t i0 = m.idx.size();
  const uint32_t first = static_cast<uint32_t>(m.count());
  const size_t count = house.pos.size() / 3;
  for (size_t v = 0; v < count; v++) {
    double x = house.pos[v * 3], z = house.pos[v * 3 + 2];
    if (!fit.same) fit.at(house.pos[v * 3], house.pos[v * 3 + 2], x, z);
    std::vector<double> attrs(house.a8.begin() + static_cast<long>(v * 4), house.a8.begin() + static_cast<long>(v * 4 + 4));
    const int st = static_cast<int>(attrs[0]);
    const bool roof = st % 16 >= 8;
    if (!roof) {
      if (wallStyle) attrs[0] = spec.st + (st >= 16 ? 16 : 0);
      if (wallColour)
        for (size_t c = 0; c < 3; c++) attrs[1 + c] = clampByte(attrs[1 + c] * (*wn)[c] / std::max(1, (*wm)[c]));
    } else {
      if (roofStyle && st % 16 == meas.rs) attrs[0] = spec.rs + (st >= 16 ? 16 : 0);
      if (roofColour)
        for (size_t c = 0; c < 3; c++) attrs[1 + c] = clampByte(attrs[1 + c] * (*rn)[c] / std::max(1, (*rm)[c]));
    }
    attrs.insert(attrs.end(), house.a16.begin() + static_cast<long>(v * 4), house.a16.begin() + static_cast<long>(v * 4 + 4));
    m.vert(x, height(house.pos[v * 3 + 1]), z, attrs);
  }
  for (const uint32_t i : house.idx) m.idx.push_back(first + i);
  if (baseOut) *baseOut = base1;
  const size_t n = corners;
  const std::vector<long> walls = wallsOfTriangles(m, i0, spec.p);
  // --- the walls' numbers: carried along with the walls (the shader's windows to the new sizes), and worked out
  // where the tile has none ---
  auto kw = std::make_shared<KeptWalls>();
  kw->foot.assign(n, 0);
  kw->measured.assign(n, 0);
  kw->windows.assign(n, {});
  std::vector<double> length(n, 0);
  for (size_t w = 0; w < n; w++) {
    const size_t j = (w + 1) % n;
    length[w] = std::hypot(spec.p[j * 2] - spec.p[w * 2], spec.p[j * 2 + 1] - spec.p[w * 2 + 1]);
    const double ga = ground ? ground(spec.p[w * 2], spec.p[w * 2 + 1]) : JS_NAN, gb = ground ? ground(spec.p[j * 2], spec.p[j * 2 + 1]) : JS_NAN;
    const double g = ga == ga && gb == gb ? std::min(ga, gb) : ga == ga ? ga : gb;
    // (no higher than leaves a storey of wall)
    if (g == g) kw->foot[w] = std::clamp(g - base1, 0.0, std::max(0.0, spec.h - 2.2));
  }
  const auto along = [&](size_t w, double x, double z) {
    const size_t j = (w + 1) % n;
    const double L = std::max(1e-9, length[w]);
    return ((x - spec.p[w * 2]) * (spec.p[j * 2] - spec.p[w * 2]) + (z - spec.p[w * 2 + 1]) * (spec.p[j * 2 + 1] - spec.p[w * 2 + 1])) / L;
  };
  std::vector<int> blank(n, 0), faces(n, 0);
  std::vector<char> done(m.count() - first, 0);
  for (size_t ti = 0; ti < walls.size(); ti++) {
    const uint32_t v[3] = {m.idx[i0 + ti * 3], m.idx[i0 + ti * 3 + 1], m.idx[i0 + ti * 3 + 2]};
    const int st = static_cast<int>(m.a8[v[0] * 4]);
    if (st % 16 >= 8) continue;
    const long w = walls[ti];
    if (w >= 0) {
      faces[static_cast<size_t>(w)]++;
      blank[static_cast<size_t>(w)] += st >= 16 ? 1 : 0;
    }
    // how much longer and higher the wall is now
    double p[3][3];
    for (int k = 0; k < 3; k++)
      for (int c = 0; c < 3; c++) p[k][c] = house.pos[(v[k] - first) * 3 + static_cast<size_t>(c)];
    const double ax = p[1][0] - p[0][0], ay = p[1][1] - p[0][1], az = p[1][2] - p[0][2], bx = p[2][0] - p[0][0], by = p[2][1] - p[0][1], bz = p[2][2] - p[0][2];
    const double nx = ay * bz - az * by, nz = ax * by - ay * bx, hl = std::hypot(nx, nz);
    const double tx = hl > 1e-12 ? nz / hl : 1, tz = hl > 1e-12 ? -nx / hl : 0;
    const double su = fit.same ? 1 : std::hypot(fit.a * tx + fit.b * tz, fit.c * tx + fit.d * tz);
    for (const uint32_t c : v) {
      if (done[c - first]) continue;
      done[c - first] = 1;
      double* q = &m.a16[c * 4];
      if (q[2] < 0.01 && w >= 0) {
        // (the tile says nothing of this wall: by its side of the outline)
        q[0] = along(static_cast<size_t>(w), m.pos[c * 3], m.pos[c * 3 + 2]);
        q[1] = m.pos[c * 3 + 1] - (base1 + kw->foot[static_cast<size_t>(w)]);
        q[2] = length[static_cast<size_t>(w)];
        q[3] = std::max(0.1, spec.h - kw->foot[static_cast<size_t>(w)]);
        continue;
      }
      q[0] *= su;
      q[2] *= su;
      q[1] *= kh;
      q[3] *= kh;
    }
  }
  for (size_t w = 0; w < n; w++) kw->measured[w] = faces[w] > 0 && blank[w] * 2 > faces[w] ? 1 : 0;
  // --- the windows the shader draws on each wall: per face of the map (the same style, length and height), where
  // its own numbers put them, seen in the wall's metres ---
  {
    struct FaceGroup {
      int st = 0;
      double L = 0, H = 0;
      // two corners furthest apart along it and up it: its own u against the side's, its v against the height
      double u0 = 1e300, u1 = -1e300, s0 = 0, s1 = 0, v0 = 1e300, v1 = -1e300, y0 = 0, y1 = 0;
    };
    std::vector<std::map<std::array<long, 3>, FaceGroup>> groups(n);
    for (size_t ti = 0; ti < walls.size(); ti++) {
      const long w = walls[ti];
      if (w < 0) continue;
      for (size_t k = 0; k < 3; k++) {
        const uint32_t c = m.idx[i0 + ti * 3 + k];
        const int st = static_cast<int>(m.a8[c * 4]);
        if (st >= 8) continue;
        const double* q = &m.a16[c * 4];
        const std::array<long, 3> key{static_cast<long>(st), std::lround(q[2] * 20), std::lround(q[3] * 20)};
        FaceGroup& g = groups[static_cast<size_t>(w)][key];
        g.st = st;
        g.L = q[2];
        g.H = q[3];
        const double s = along(static_cast<size_t>(w), m.pos[c * 3], m.pos[c * 3 + 2]), y = m.pos[c * 3 + 1];
        if (q[0] < g.u0) {
          g.u0 = q[0];
          g.s0 = s;
        }
        if (q[0] > g.u1) {
          g.u1 = q[0];
          g.s1 = s;
        }
        if (q[1] < g.v0) {
          g.v0 = q[1];
          g.y0 = y;
        }
        if (q[1] > g.v1) {
          g.v1 = q[1];
          g.y1 = y;
        }
      }
    }
    for (size_t w = 0; w < n; w++)
      for (const auto& entry : groups[w]) {
        const FaceGroup& g = entry.second;
        if (g.u1 - g.u0 < 0.3 || g.v1 - g.v0 < 0.3) continue;
        const double b = (g.s1 - g.s0) / (g.u1 - g.u0) >= 0 ? 1.0 : -1.0, a = g.s0 - b * g.u0;
        const double k = (g.y1 - g.y0) / (g.v1 - g.v0), c0 = g.y0 - k * g.v0, foot = base1 + kw->foot[w];
        for (const auto& r : shaderWindows(g.st, g.L, g.H)) {
          const double sa = a + b * r[0], sb = a + b * r[2];
          const std::array<double, 4> q{std::min(sa, sb), c0 + k * r[1] - foot, std::max(sa, sb), c0 + k * r[3] - foot};
          if (q[0] < 0.05 || q[2] > length[w] - 0.05 || q[1] < 0.05 || q[3] - q[1] < 0.2) continue;
          kw->windows[w].push_back(q);
        }
      }
  }
  spec.kept = kw;
  // --- what was added to its walls: the wall's details as geometry (and no window grid of the shader's on it) ---
  struct Hole {
    size_t wall = 0;
    double u0 = 0, v0 = 0, u1 = 0, v1 = 0;
  };
  std::vector<Hole> holes;
  for (size_t w = 0; w < n; w++) {
    if (!spec.detailedWall(w) || length[w] < 0.3) continue;
    // (a wall against a neighbour from end to end takes nothing: it stays as the map has it)
    if (const auto against = spec.against.find(w); against != spec.against.end() && whollyAgainst(against->second, length[w])) continue;
    for (size_t ti = 0; ti < walls.size(); ti++) {
      if (walls[ti] != static_cast<long>(w)) continue;
      for (size_t k = 0; k < 3; k++) {
        const uint32_t c = m.idx[i0 + ti * 3 + k];
        if (m.a8[c * 4] < 8) m.a8[c * 4] += 16;
      }
    }
    const size_t j = (w + 1) % n;
    const gen::XZ A{spec.p[w * 2], spec.p[w * 2 + 1]}, B{spec.p[j * 2], spec.p[j * 2 + 1]};
    const double L = length[w], H = wallHeight(spec, w), foot = base1 + kw->foot[w];
    const double nx = -(B[1] - A[1]) / L, nz = (B[0] - A[0]) / L;
    const WallLayout lay = wallLayout(spec, w, L, H);
    const WallMaterial mat = wallMaterialAt(spec, w, L / 2, BAND_UPPER);
    gen::emitWallDetail(t.fdet, lay.w, A, B, nx, nz, foot, foot + H, gen::rgbOf(mat.wc).value_or(gen::RGB{233, 225, 207}));
    emitWallSteps(t.fdet, lay, A, B, foot);
    // (the measured details of the map give way where something new lies – all of them where the wall's windows
    // are laid out anew by a rule of its own)
    const auto fit2 = spec.fw.find(w);
    const bool relaid = spec.win || (fit2 != spec.fw.end() && (fit2->second.win || fit2->second.cols >= 0 || fit2->second.from != 0 || fit2->second.to >= 0));
    if (relaid) holes.push_back(Hole{w, -1e9, -1e9, 1e9, 1e9});
    if (fit2 != spec.fw.end())
      for (const auto& b : fit2->second.blank) holes.push_back(Hole{w, std::min(b[0], b[2]), std::min(b[1], b[3]), std::max(b[0], b[2]), std::max(b[1], b[3])});
    for (const auto& d : lay.w.doors) holes.push_back(Hole{w, d[0], d[1], d[2], d[3]});
    for (const auto& d : lay.w.shopfront) holes.push_back(Hole{w, d[0], d[1], d[2], d[3]});
    for (const auto& d : lay.w.balconies) holes.push_back(Hole{w, d[0], d[2] - 0.2, d[1], d[2] + 1.2});
    for (size_t i = 0; i < lay.w.windows.size() && i < lay.winFrom.size(); i++)
      if (!lay.winFrom[i].empty()) holes.push_back(Hole{w, lay.w.windows[i][0], lay.w.windows[i][1], lay.w.windows[i][2], lay.w.windows[i][3]});
  }
  // --- the measured details it has in the map: carried along, but for those something new lies on ---
  for (size_t d = 0; d + 8 < house.dpos.size(); d += 9) {
    double q[3][3];
    double mx = 0, my = 0, mz = 0;
    for (size_t k = 0; k < 3; k++) {
      double x = house.dpos[d + k * 3], z = house.dpos[d + k * 3 + 2];
      if (!fit.same) fit.at(house.dpos[d + k * 3], house.dpos[d + k * 3 + 2], x, z);
      q[k][0] = x;
      q[k][1] = height(house.dpos[d + k * 3 + 1]);
      q[k][2] = z;
      mx += x / 3;
      my += q[k][1] / 3;
      mz += z / 3;
    }
    bool gone = false;
    if (!holes.empty()) {
      // (the wall it is on: the side of the outline nearest to it)
      size_t wall = 0;
      double best = 1e300;
      for (size_t w = 0; w < n; w++) {
        const size_t j = (w + 1) % n;
        const double tt = projectOnSegment(mx, mz, spec.p[w * 2], spec.p[w * 2 + 1], spec.p[j * 2], spec.p[j * 2 + 1]);
        const double dd = std::hypot(mx - (spec.p[w * 2] + (spec.p[j * 2] - spec.p[w * 2]) * tt), mz - (spec.p[w * 2 + 1] + (spec.p[j * 2 + 1] - spec.p[w * 2 + 1]) * tt));
        if (dd < best) {
          best = dd;
          wall = w;
        }
      }
      const double u = along(wall, mx, mz), v = my - (base1 + kw->foot[wall]);
      for (const Hole& hole : holes) gone = gone || (hole.wall == wall && u > hole.u0 - 0.1 && u < hole.u1 + 0.1 && v > hole.v0 - 0.1 && v < hole.v1 + 0.1);
    }
    if (gone) continue;
    uint32_t c[3];
    for (size_t k = 0; k < 3; k++) c[k] = t.fdet.vert(q[k][0], q[k][1], q[k][2], {house.dcol[d + k * 3], house.dcol[d + k * 3 + 1], house.dcol[d + k * 3 + 2]});
    // (as the map wound it: the outline's map does not turn a face over)
    t.fdet.idx.insert(t.fdet.idx.end(), {c[0], c[1], c[2]});
  }
  return true;
}

std::shared_ptr<const KeptWalls> keptWallsOf(const LoadedTile& tile, size_t ring, const BuildingSpec& spec, const std::function<double(double x, double z)>& ground) {
  const std::vector<BakedHouse> houses = bakedHouses(tile, {ring});
  if (houses.empty() || !houses[0].any()) return nullptr;
  gen::BldgTileSet ts = tileSetOf(tile);
  BuildingSpec s = spec;
  s.kept.reset();
  if (!raiseKept(tile, ring, houses[0], s, ground, ts)) return nullptr;
  return s.kept;
}

}  // namespace fs::ed
