// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2: what the world editor asks of the tiles (docs/EDITOR.md 4.9, 6.2): a loaded tile's lists made
 * anew from the lists of its file, and triangles masked out of its baked meshes.  (In a file of its
 * own: render/tiles.cpp is built with less optimisation in the browser build – CMakeLists.txt.)
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <numeric>
#include <unordered_map>
#include <vector>

#include "core/geom.h"
#include "core/threadpool.h"
#include "render/assetmodels.h"
#include "render/coveredge.h"
#include "render/facadedetail.h"
#include "render/terrainedit.h"
#include "render/tiles.h"
#include "world/cover.h"
#include "spatial/grid.h"

namespace fs {

bool TileManager::retile(const std::string& key) {
  const auto it = tiles.find(key);
  if (it == tiles.end()) return false;
  LoadedTile& tile = *it->second;
  for (const TileListener& l : listeners_) l(tile, false);
  // (what the listeners hung into the tile's picture – signs, trees, lamps, parked cars – goes: when a tile really
  // leaves, it goes with the tile, so nobody takes it out himself; the tile's own meshes stay)
  if (tile.ownParts > 0) {
    std::vector<ObjectPtr> theirs;
    for (size_t i = tile.ownParts; i < tile.group->children.size(); i++)
      if (tile.group->children[i] != tile.detail) theirs.push_back(tile.group->children[i]);
    for (const ObjectPtr& part : theirs) tile.group->remove(part);
  }
  if (tile.base) {
    tile.data.header.signs = tile.base->signs;
    tile.data.header.objects = tile.base->objects;
    if (SectionArray* trees = tile.data.get("trees")) trees->f32 = tile.base->trees;
    tile.data.treeIds.clear();
    tile.data.parkedCars() = tile.base->cars;
    tile.data.carIds.clear();
    if (patchTile) {
      std::lock_guard<std::mutex> pl(patchMutex_);
      patchTile(tile.data);
    }
    reheightTile(tile);  // (lane C, R5: the ground's heights may be others now – the terrain follows)
    tile.header.signs = tile.data.header.signs;
    tile.header.objects = tile.data.header.objects;
    // --- lane C (S7): the ground's cover may be another now (an area that says "no grass" came or went –
    // patch/apply.cpp applyTile): the raster whoever asks reads, and the terrain's picture of it ---
    const SectionArray* cov = tile.data.get("cov");
    const size_t cells = tile.header.coverN > 0 ? static_cast<size_t>(tile.header.coverN) * static_cast<size_t>(tile.header.coverN) : 0;
    if (cov && cells > 0 && cov->u8.size() >= cells && tile.cover.size() >= cells && !std::equal(cov->u8.begin(), cov->u8.begin() + static_cast<long>(cells), tile.cover.begin())) {
      std::copy(cov->u8.begin(), cov->u8.begin() + static_cast<long>(cells), tile.cover.begin());
      const SectionArray* cedge = tile.data.get("cedge");
      TexturePtr picture;
      for (const ObjectPtr& child : tile.group->children) {
        const std::shared_ptr<LOD> lod = std::dynamic_pointer_cast<LOD>(child);
        if (!lod || lod->levels.empty()) continue;
        const std::shared_ptr<Mesh> mesh = std::dynamic_pointer_cast<Mesh>(lod->levels[0].object);
        if (mesh && mesh->material) picture = mesh->material->map;
        break;
      }
      if (picture && picture->data && picture->data->size() >= cells * 4) {
        std::vector<uint8_t>& px = *picture->data;
        const size_t classes = sizeof(COVER_COLORS) / sizeof(COVER_COLORS[0]);
        for (size_t i = 0; i < cells; i++) {
          const uint32_t c = COVER_COLORS[tile.cover[i] < classes ? tile.cover[i] : 0];
          px[i * 4] = static_cast<uint8_t>((c >> 16) & 255);
          px[i * 4 + 1] = static_cast<uint8_t>((c >> 8) & 255);
          px[i * 4 + 2] = static_cast<uint8_t>(c & 255);
          px[i * 4 + 3] = static_cast<uint8_t>(coverEdgeAlpha(cedge && i < cedge->u8.size() ? cedge->u8[i] : 0));
        }
        picture->needsUpdate();
      }
    }
    // --- end lane C ---
  }
  for (const TileListener& l : listeners_) l(tile, true);
  return true;
}

namespace {

constexpr size_t PARALLEL_MASK_TRIS = 2048;

/** (lane B) the triangles that stay: `gone(x, y, z, nx, ny, nz)` asked with each one's middle and its normal (by its winding, not of unit length) */
AttrPtr maskedFaces(const BufferAttribute& position, const BufferAttribute& index, const std::function<bool(double x, double y, double z, double nx, double ny, double nz)>& gone, size_t* taken) {
  const size_t n = index.length() / 3;
  std::vector<uint32_t> kept;
  kept.reserve(n * 3);
  size_t out = 0;
  auto evalTri = [&](size_t t) -> bool {
    const size_t a = static_cast<size_t>(index.at(t * 3)), b = static_cast<size_t>(index.at(t * 3 + 1)), c = static_cast<size_t>(index.at(t * 3 + 2));
    const double ax = position.at(a * 3), ay = position.at(a * 3 + 1), az = position.at(a * 3 + 2);
    const double bx = position.at(b * 3), by = position.at(b * 3 + 1), bz = position.at(b * 3 + 2);
    const double cx = position.at(c * 3), cy = position.at(c * 3 + 1), cz = position.at(c * 3 + 2);
    const double ux = bx - ax, uy = by - ay, uz = bz - az, vx = cx - ax, vy = cy - ay, vz = cz - az;
    return gone((ax + bx + cx) / 3, (ay + by + cy) / 3, (az + bz + cz) / 3, uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx);
  };
  if (n >= PARALLEL_MASK_TRIS && threadsAvailable() && !ThreadPool::inWorkerThread()) {
    std::vector<uint8_t> hit(n, 0);
    // Evaluate triangle 0 on the calling thread first to warm any lazy read-only caches (e.g. RoadRegen::masked).
    hit[0] = evalTri(0) ? 1u : 0u;
    parallelFor(n - 1, [&](size_t i) { hit[i + 1] = evalTri(i + 1) ? 1u : 0u; }, 512);
    for (size_t t = 0; t < n; t++) {
      if (hit[t]) {
        out++;
        continue;
      }
      const uint32_t a = static_cast<uint32_t>(index.at(t * 3));
      const uint32_t b = static_cast<uint32_t>(index.at(t * 3 + 1));
      const uint32_t c = static_cast<uint32_t>(index.at(t * 3 + 2));
      kept.insert(kept.end(), {a, b, c});
    }
  } else {
    for (size_t t = 0; t < n; t++) {
      if (evalTri(t)) {
        out++;
        continue;
      }
      const uint32_t a = static_cast<uint32_t>(index.at(t * 3));
      const uint32_t b = static_cast<uint32_t>(index.at(t * 3 + 1));
      const uint32_t c = static_cast<uint32_t>(index.at(t * 3 + 2));
      kept.insert(kept.end(), {a, b, c});
    }
  }
  if (taken) *taken = out;
  if (index.type == AttrType::U16) return std::make_shared<BufferAttribute>(std::vector<uint16_t>(kept.begin(), kept.end()), 1);
  return std::make_shared<BufferAttribute>(std::move(kept), 1);
}

/**
 * Connected wall/quad component roots for every vertex of a baked building or facade-detail mesh.
 * Vertices are joined strictly by triangle index connectivity (never by XZ proximity across
 * distinct opposing party walls), so every 2-triangle rectangular wall quad stays whole while
 * adjacent terraced buildings keep independent faces.
 */
std::vector<uint32_t> buildVertexComponents(const BufferAttribute& position, const BufferAttribute& index) {
  const size_t nv = position.count();
  std::vector<uint32_t> parent(nv);
  std::iota(parent.begin(), parent.end(), 0u);
  auto findRoot = [&](uint32_t x) -> uint32_t {
    while (parent[x] != x) {
      parent[x] = parent[parent[x]];
      x = parent[x];
    }
    return x;
  };
  auto unite = [&](uint32_t a, uint32_t b) {
    if (a >= nv || b >= nv) return;
    a = findRoot(a);
    b = findRoot(b);
    if (a != b) parent[b] = a;
  };
  const size_t n = index.length() / 3;
  for (size_t t = 0; t < n; t++) {
    const uint32_t a = static_cast<uint32_t>(index.at(t * 3));
    const uint32_t b = static_cast<uint32_t>(index.at(t * 3 + 1));
    const uint32_t c = static_cast<uint32_t>(index.at(t * 3 + 2));
    if (a < nv && b < nv && c < nv) {
      unite(a, b);
      unite(b, c);
    }
  }
  std::vector<uint32_t> roots(nv);
  for (size_t i = 0; i < nv; i++) roots[i] = findRoot(static_cast<uint32_t>(i));
  return roots;
}

/** Whole-component triangle mask: every connected wall/building component is either kept completely or
 *  removed completely, never leaving a diagonally sliced half-wall when a mask box crosses a quad.
 *  A component is removed when at least half of its triangles (ceil for odd sizes) evaluate `gone`. */
AttrPtr maskedWholeComponents(const BufferAttribute& position, const BufferAttribute& index,
                              const std::vector<uint32_t>& vertRoots,
                              const std::function<bool(double x, double y, double z, double nx, double ny, double nz)>& gone,
                              size_t* taken) {
  const size_t n = index.length() / 3;
  if (n == 0) {
    if (taken) *taken = 0;
    return std::make_shared<BufferAttribute>(std::vector<uint32_t>{}, 1);
  }
  std::vector<uint32_t> compId(n, 0);
  std::vector<int32_t> rootComp(vertRoots.size(), -1);
  std::unordered_map<uint32_t, int32_t> extraRoots;
  std::vector<size_t> compTotal;
  std::vector<size_t> compHit;
  auto evalTri = [&](size_t t) -> bool {
    const size_t ia = static_cast<size_t>(index.at(t * 3));
    const size_t ib = static_cast<size_t>(index.at(t * 3 + 1));
    const size_t ic = static_cast<size_t>(index.at(t * 3 + 2));
    const double ax = position.at(ia * 3), ay = position.at(ia * 3 + 1), az = position.at(ia * 3 + 2);
    const double bx = position.at(ib * 3), by = position.at(ib * 3 + 1), bz = position.at(ib * 3 + 2);
    const double cx = position.at(ic * 3), cy = position.at(ic * 3 + 1), cz = position.at(ic * 3 + 2);
    const double ux = bx - ax, uy = by - ay, uz = bz - az, vx = cx - ax, vy = cy - ay, vz = cz - az;
    return gone((ax + bx + cx) / 3, (ay + by + cy) / 3, (az + bz + cz) / 3,
                uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx);
  };
  std::vector<uint8_t> hit;
  const bool useParallel = n >= PARALLEL_MASK_TRIS && threadsAvailable() && !ThreadPool::inWorkerThread();
  if (useParallel) {
    hit.assign(n, 0);
    hit[0] = evalTri(0) ? 1u : 0u;
    parallelFor(n - 1, [&](size_t i) { hit[i + 1] = evalTri(i + 1) ? 1u : 0u; }, 512);
  }
  for (size_t t = 0; t < n; t++) {
    const uint32_t ia = static_cast<uint32_t>(index.at(t * 3));
    const uint32_t ib = static_cast<uint32_t>(index.at(t * 3 + 1));
    const uint32_t ic = static_cast<uint32_t>(index.at(t * 3 + 2));
    uint32_t root = ia;
    if (ia < vertRoots.size()) root = vertRoots[ia];
    else if (ib < vertRoots.size()) root = vertRoots[ib];
    else if (ic < vertRoots.size()) root = vertRoots[ic];
    int32_t cid = -1;
    if (root < rootComp.size()) {
      cid = rootComp[root];
      if (cid < 0) {
        cid = static_cast<int32_t>(compTotal.size());
        rootComp[root] = cid;
        compTotal.push_back(0);
        compHit.push_back(0);
      }
    } else {
      auto [it, inserted] = extraRoots.emplace(root, static_cast<int32_t>(compTotal.size()));
      cid = it->second;
      if (inserted) {
        compTotal.push_back(0);
        compHit.push_back(0);
      }
    }
    compId[t] = static_cast<uint32_t>(cid);
    compTotal[static_cast<size_t>(cid)]++;
    if (useParallel ? (hit[t] != 0) : evalTri(t)) {
      compHit[static_cast<size_t>(cid)]++;
    }
  }
  std::vector<uint8_t> drop(compTotal.size(), 0);
  for (size_t c = 0; c < compTotal.size(); c++) {
    if (compHit[c] > 0 && compHit[c] * 2 >= compTotal[c]) drop[c] = 1;
  }
  std::vector<uint32_t> kept;
  kept.reserve(n * 3);
  size_t out = 0;
  for (size_t t = 0; t < n; t++) {
    const uint32_t ia = static_cast<uint32_t>(index.at(t * 3));
    const uint32_t ib = static_cast<uint32_t>(index.at(t * 3 + 1));
    const uint32_t ic = static_cast<uint32_t>(index.at(t * 3 + 2));
    if (drop[compId[t]]) {
      out++;
      continue;
    }
    kept.insert(kept.end(), {ia, ib, ic});
  }
  if (taken) *taken = out;
  if (index.type == AttrType::U16) return std::make_shared<BufferAttribute>(std::vector<uint16_t>(kept.begin(), kept.end()), 1);
  return std::make_shared<BufferAttribute>(std::move(kept), 1);
}

const std::vector<uint32_t>& cachedComponents(LoadedTile& tile, const std::string& cacheKey,
                                              const BufferAttribute& position, const AttrPtr& whole) {
  auto& entry = tile.maskCompCache[cacheKey];
  if (entry.whole.get() != whole.get() || entry.roots.empty()) {
    entry.whole = whole;
    entry.roots = buildVertexComponents(position, *whole);
  }
  return entry.roots;
}

}  // namespace

namespace {

/**
 * 2.4 (N6): the mask of the tile's own measured details (render/facadedetail: one mesh per square of the tile, each
 * in a level of detail, all of them on the same corners) – each square's index masked by itself, its whole index kept
 * as "fdet#<square>"; `gone` is kept with the tile, so that details built later get it too.
 */
size_t maskDetail(LoadedTile& tile, const std::function<bool(double x, double y, double z, double nx, double ny, double nz)>& gone) {
  tile.detailGone = gone;
  if (!tile.detail) return 0;
  const TileHeader& h = tile.header;
  size_t taken = 0, square = 0;
  for (const ObjectPtr& child : tile.detail->children) {
    const std::shared_ptr<LOD> lod = std::dynamic_pointer_cast<LOD>(child);
    if (!lod || lod->levels.empty()) continue;
    const std::shared_ptr<Mesh> mesh = std::dynamic_pointer_cast<Mesh>(lod->levels[0].object);
    const std::string name = "fdet#" + std::to_string(square++);
    if (!mesh || !mesh->geometry || !mesh->geometry->index || !mesh->geometry->position()) continue;
    BufferGeometry& g = *mesh->geometry;
    auto full = std::find_if(tile.fullIndex.begin(), tile.fullIndex.end(), [&](const auto& e) { return e.first == name; });
    if (full != tile.fullIndex.end()) {
      g.setIndex(full->second);
      if (!gone) tile.fullIndex.erase(full);
    }
    if (!gone) continue;
    if (full == tile.fullIndex.end()) tile.fullIndex.emplace_back(name, g.index);
    size_t out = 0;
    // Whole-component masking per facade square prevents diagonal half-cuts of individual 2-triangle quads.
    const std::vector<uint32_t>& roots = cachedComponents(tile, name, *g.position(), g.index);
    AttrPtr kept = maskedWholeComponents(
        *g.position(), *g.index, roots,
        [&](double x, double y, double z, double nx, double ny, double nz) {
          return gone(h.cx + x * POS_XZ_SCALE, h.yBase + y * POS_Y_SCALE, h.cz + z * POS_XZ_SCALE, nx * POS_Y_SCALE * POS_XZ_SCALE, ny * POS_XZ_SCALE * POS_XZ_SCALE, nz * POS_XZ_SCALE * POS_Y_SCALE);
        },
        &out);
    if (out > 0) g.setIndex(kept);
    taken += out;
  }
  return taken;
}

}  // namespace

AttrPtr maskedIndex(const BufferAttribute& position, const BufferAttribute& index, const std::function<bool(double x, double y, double z)>& gone, size_t* taken) {
  const size_t n = index.length() / 3;
  std::vector<uint32_t> kept;
  kept.reserve(n * 3);
  size_t out = 0;
  auto evalTri = [&](size_t t) -> bool {
    const size_t a = static_cast<size_t>(index.at(t * 3)), b = static_cast<size_t>(index.at(t * 3 + 1)), c = static_cast<size_t>(index.at(t * 3 + 2));
    const double x = (position.at(a * 3) + position.at(b * 3) + position.at(c * 3)) / 3;
    const double y = (position.at(a * 3 + 1) + position.at(b * 3 + 1) + position.at(c * 3 + 1)) / 3;
    const double z = (position.at(a * 3 + 2) + position.at(b * 3 + 2) + position.at(c * 3 + 2)) / 3;
    return gone(x, y, z);
  };
  if (n >= PARALLEL_MASK_TRIS && threadsAvailable() && !ThreadPool::inWorkerThread()) {
    std::vector<uint8_t> hit(n, 0);
    hit[0] = evalTri(0) ? 1u : 0u;
    parallelFor(n - 1, [&](size_t i) { hit[i + 1] = evalTri(i + 1) ? 1u : 0u; }, 512);
    for (size_t t = 0; t < n; t++) {
      if (hit[t]) {
        out++;
        continue;
      }
      const uint32_t a = static_cast<uint32_t>(index.at(t * 3));
      const uint32_t b = static_cast<uint32_t>(index.at(t * 3 + 1));
      const uint32_t c = static_cast<uint32_t>(index.at(t * 3 + 2));
      kept.insert(kept.end(), {a, b, c});
    }
  } else {
    for (size_t t = 0; t < n; t++) {
      if (evalTri(t)) {
        out++;
        continue;
      }
      const uint32_t a = static_cast<uint32_t>(index.at(t * 3));
      const uint32_t b = static_cast<uint32_t>(index.at(t * 3 + 1));
      const uint32_t c = static_cast<uint32_t>(index.at(t * 3 + 2));
      kept.insert(kept.end(), {a, b, c});
    }
  }
  if (taken) *taken = out;
  if (index.type == AttrType::U16) return std::make_shared<BufferAttribute>(std::vector<uint16_t>(kept.begin(), kept.end()), 1);
  return std::make_shared<BufferAttribute>(std::move(kept), 1);
}

size_t TileManager::mask(const std::string& key, const std::string& layer, const std::function<bool(double x, double y, double z)>& gone) {
  if (!gone) return maskFaces(key, layer, nullptr);
  return maskFaces(key, layer, [&gone](double x, double y, double z, double, double, double) { return gone(x, y, z); });
}

namespace {

/** the mesh of the tile's own of a layer (not an overlay made anew) – null: none to mask */
std::shared_ptr<Mesh> ownMesh(LoadedTile& tile, const std::string& layer) {
  std::shared_ptr<Mesh> mesh;
  for (const ObjectPtr& child : tile.group->children) {
    if (child->name != layer) continue;
    // (lane B: a mesh made anew – an overlay – is never masked: only the tile's own)
    bool overlay = false;
    for (const auto& o : tile.overlays) overlay = overlay || o.second.get() == child.get();
    if (!overlay) mesh = std::dynamic_pointer_cast<Mesh>(child);
  }
  if (!mesh || !mesh->geometry || !mesh->geometry->index || !mesh->geometry->position()) return nullptr;
  return mesh;
}

}  // namespace

size_t TileManager::maskFaces(const std::string& key, const std::string& layer, const std::function<bool(double x, double y, double z, double nx, double ny, double nz)>& gone) {
  const auto it = tiles.find(key);
  if (it == tiles.end()) return 0;
  LoadedTile& tile = *it->second;
  // --- 2.4, lane x (N2): the terrain – each level of its LOD (an opening over a road below the ground: editor/tools/roadregen.h) ---
  if (layer == "terrain") {
    std::shared_ptr<LOD> lod;
    for (const ObjectPtr& child : tile.group->children)
      if ((lod = std::dynamic_pointer_cast<LOD>(child))) break;
    if (!lod) return 0;
    const TileHeader& h = tile.header;
    size_t taken = 0;
    for (size_t li = 0; li < lod->levels.size(); li++) {
      const std::shared_ptr<Mesh> level = std::dynamic_pointer_cast<Mesh>(lod->levels[li].object);
      if (!level || !level->geometry || !level->geometry->index || !level->geometry->position()) continue;
      BufferGeometry& g = *level->geometry;
      const std::string name = "terrain" + std::to_string(li);
      auto full = std::find_if(tile.fullIndex.begin(), tile.fullIndex.end(), [&](const auto& e) { return e.first == name; });
      const bool had = full != tile.fullIndex.end();
      if (had) {
        g.setIndex(full->second);
        if (!gone) tile.fullIndex.erase(full);
      }
      if (!gone) continue;
      if (!had) tile.fullIndex.emplace_back(name, g.index);
      size_t t = 0;
      // (the terrain's corners are metres round the tile's middle, at the height above its base)
      AttrPtr kept = maskedFaces(
          *g.position(), *g.index, [&](double x, double y, double z, double nx, double ny, double nz) { return gone(h.cx + x, h.yBase + y, h.cz + z, nx, ny, nz); }, &t);
      if (t > 0) g.setIndex(kept);
      taken += t;
    }
    return taken;
  }
  // --- lane x: end ---
  if (layer == "fdet") return maskDetail(tile, gone);  // (N6: the tile's own facade details)
  // (2.6, lane t: the pictures on the ground are taken out of what this mask leaves – first the ground as it was)
  const bool pictures = layer == "ground";
  if (pictures) unsurface(tile);
  const std::shared_ptr<Mesh> mesh = ownMesh(tile, layer);
  if (!mesh) {
    if (pictures) surface(tile);
    return 0;
  }
  BufferGeometry& g = *mesh->geometry;
  // the whole index back first
  auto full = std::find_if(tile.fullIndex.begin(), tile.fullIndex.end(), [&](const auto& e) { return e.first == layer; });
  if (full != tile.fullIndex.end()) g.setIndex(full->second);
  const AttrPtr whole = g.index;
  const TileHeader& h = tile.header;
  size_t taken = 0;
  AttrPtr kept = whole;
  if (gone) {
    // (the mesh's corners are whole numbers round the tile's middle: tilefmt.h POS_XZ_SCALE, POS_Y_SCALE)
    // (the normal in metres too: the scales of x, z and y differ)
    auto judge = [&](double x, double y, double z, double nx, double ny, double nz) {
      return gone(h.cx + x * POS_XZ_SCALE, h.yBase + y * POS_Y_SCALE, h.cz + z * POS_XZ_SCALE, nx * POS_Y_SCALE * POS_XZ_SCALE, ny * POS_XZ_SCALE * POS_XZ_SCALE, nz * POS_XZ_SCALE * POS_Y_SCALE);
    };
    if (layer == "bldg") {
      // Native OSM buildings are suppressed per whole connected building/wall footprint so a mask
      // box or cover grid boundary never slices a rectangular wall diagonally in half.
      const std::vector<uint32_t>& roots = cachedComponents(tile, layer, *g.position(), whole);
      kept = maskedWholeComponents(*g.position(), *whole, roots, judge, &taken);
    } else {
      kept = maskedFaces(*g.position(), *whole, judge, &taken);
    }
    if (taken == 0) kept = whole;
  }
  // (2.4, lane t: what this mask left is kept – `remask` puts the second mask over it again)
  const std::string mk = key + "\n" + layer;
  if (taken > 0) lastMask_[mk] = {whole, kept};
  else lastMask_.erase(mk);
  // (those of tiles no longer loaded go now and then)
  if (lastMask_.size() > 64)
    for (auto e = lastMask_.begin(); e != lastMask_.end();) e = tiles.count(e->first.substr(0, e->first.find('\n'))) ? std::next(e) : lastMask_.erase(e);
  const size_t out = taken + maskAlsoOver(tile, layer, g, whole, kept);
  if (pictures) surface(tile);  // (2.6, lane t)
  return out;
}

// (2.4, lane t) the second mask over what the last `mask` left (or the whole index)
size_t TileManager::maskAlsoOver(LoadedTile& tile, const std::string& layer, BufferGeometry& g, const AttrPtr& whole, const AttrPtr& left) {
  auto full = std::find_if(tile.fullIndex.begin(), tile.fullIndex.end(), [&](const auto& e) { return e.first == layer; });
  AttrPtr now = left;
  size_t taken = 0;
  if (maskAlso) {
    const TileHeader& h = tile.header;
    const std::function<bool(const std::string&, double, double, double)>& also = maskAlso;
    auto judge = [&](double x, double y, double z, double, double, double) {
      return also(layer, h.cx + x * POS_XZ_SCALE, h.yBase + y * POS_Y_SCALE, h.cz + z * POS_XZ_SCALE);
    };
    AttrPtr more;
    if (layer == "bldg") {
      const std::vector<uint32_t>& roots = cachedComponents(tile, layer, *g.position(), whole);
      more = maskedWholeComponents(*g.position(), *left, roots, judge, &taken);
    } else {
      more = maskedFaces(*g.position(), *left, judge, &taken);
    }
    if (taken > 0) now = more;
  }
  if (now == whole) {
    // (nothing masked: the whole index, and nothing kept of it)
    g.setIndex(whole);
    if (full != tile.fullIndex.end()) tile.fullIndex.erase(full);
    return 0;
  }
  if (full == tile.fullIndex.end()) tile.fullIndex.emplace_back(layer, whole);
  g.setIndex(now);
  return taken;
}

void TileManager::remask(const std::string& key, const std::string& layer) {
  const auto it = tiles.find(key);
  if (it == tiles.end()) return;
  LoadedTile& tile = *it->second;
  if (layer == "ground") unsurface(tile);  // (2.6, lane t)
  const std::shared_ptr<Mesh> mesh = ownMesh(tile, layer);
  if (!mesh) {
    if (layer == "ground") surface(tile);
    return;
  }
  BufferGeometry& g = *mesh->geometry;
  auto full = std::find_if(tile.fullIndex.begin(), tile.fullIndex.end(), [&](const auto& e) { return e.first == layer; });
  const AttrPtr whole = full != tile.fullIndex.end() ? full->second : g.index;
  // (what the last mask left – only if it was made of this tile's mesh as it is now: a tile read again has another)
  const auto had = lastMask_.find(key + "\n" + layer);
  const AttrPtr left = had != lastMask_.end() && had->second.first == whole ? had->second.second : whole;
  maskAlsoOver(tile, layer, g, whole, left);
  if (layer == "ground") surface(tile);  // (2.6, lane t)
}

bool TileManager::overlay(const std::string& key, const std::string& layer, const std::vector<double>& pos, const std::vector<uint32_t>& idx, const std::vector<double>& a8) {
  const auto it = tiles.find(key);
  if (it == tiles.end()) return false;
  LoadedTile& tile = *it->second;
  // (2.6, lane t: the ground made anew comes or goes – the pictures on it are taken out of the new one)
  if (layer == "ground") unsurface(tile);
  const auto had = std::find_if(tile.overlays.begin(), tile.overlays.end(), [&](const auto& e) { return e.first == layer; });
  if (had != tile.overlays.end()) {
    // (one of the tile's own parts goes: what the listeners hung behind them moves up)
    const auto at = std::find(tile.group->children.begin(), tile.group->children.end(), ObjectPtr(had->second));
    if (at != tile.group->children.end() && static_cast<size_t>(at - tile.group->children.begin()) < tile.ownParts) tile.ownParts--;
    tile.group->remove(had->second);
    if (had->second->geometry) had->second->geometry->dispose();
    tile.overlays.erase(had);
  }
  if (idx.empty() || pos.empty()) {
    if (layer == "ground") surface(tile);
    return true;
  }
  // (lane B, B1: buildings made anew – "bldg": eight numbers per corner in `a8`: style, r, g, b, then u, v, the wall's
  // length and its height in metres – the facades' numbers, editor/tools/building.h)
  // (… and "fdet": the details of their facades – windows, doors, steps, balconies – r, g, b per corner, in the material
  // of the measured details of the map's walls: render/facadedetail.h)
  // (lane B, R4: "pmark" – the paint of parking areas, beside the roads' own: editor/tools/parking.h)
  // (B4: "skin:<asset>" – an imported picture on the walls and roofs of buildings made anew: u, v per corner in `a8`,
  // editor/tools/building.cpp overlayRemade; its material is the picture's – render/assetmodels.h)
  // (2.6, lane t: "skin:<asset>#s" – a picture on the ground's surfaces, `surface` below: a mesh "skin:<asset>" like the
  // buildings', beside theirs – the bake writes both into the tile's `skin_*`)
  const bool skin = layer.rfind("skin:", 0) == 0;
  const size_t hash = skin ? layer.find('#', 5) : std::string::npos;
  const bool onGround = skin && hash != std::string::npos;
  const std::string skinId = skin ? layer.substr(5, hash == std::string::npos ? std::string::npos : hash - 5) : std::string();
  const MaterialPtr mat = skin ? AssetModels::get().skin(skinId) : layer == "ground" ? groundMat_ : layer == "mark" || layer == "pmark" ? paintMat_ : layer == "struct" || layer == "rails" /* 2.4, lane t: tracks drawn anew */ ? structMat_ : layer == "bldg" ? (facades_ ? bldgMat_ : plainMat_) : layer == "fdet" ? detailMat_ : layer == "glow" /* 2.5.0, lane z: a tunnel's lamps */ ? glowMat_ : nullptr;
  if (!mat) return false;
  const TileHeader& h = tile.header;
  // (as the tile's own meshes: whole numbers round the tile's middle – tilefmt.h POS_XZ_SCALE, POS_Y_SCALE)
  const auto q = [](double v) { return static_cast<int16_t>(std::max(-32767.0, std::min(32767.0, std::floor(v + 0.5)))); };
  std::vector<int16_t> p(pos.size());
  for (size_t i = 0; i + 2 < pos.size(); i += 3) {
    p[i] = q((pos[i] - h.cx) / POS_XZ_SCALE);
    p[i + 1] = q((pos[i + 1] - h.yBase) / POS_Y_SCALE);
    p[i + 2] = q((pos[i + 2] - h.cz) / POS_XZ_SCALE);
  }
  std::vector<uint8_t> bytes(skin ? 0 : a8.size());
  for (size_t i = 0; i < bytes.size(); i++) bytes[i] = static_cast<uint8_t>(a8[i]);
  std::vector<int16_t> uvd;
  if (layer == "bldg") {
    const size_t n = pos.size() / 3;
    if (a8.size() < n * 8) return false;
    bytes.assign(n * 4, 0);
    uvd.assign(n * 4, 0);
    for (size_t i = 0; i < n; i++)
      for (size_t k = 0; k < 4; k++) {
        bytes[i * 4 + k] = static_cast<uint8_t>(std::clamp(a8[i * 8 + k], 0.0, 255.0));
        uvd[i * 4 + k] = q(a8[i * 8 + 4 + k] / UV_SCALE);
      }
  }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", std::make_shared<BufferAttribute>(std::move(p), 3));
  g->setIndex(std::make_shared<BufferAttribute>(std::vector<uint32_t>(idx), 1));
  if (skin) {
    std::vector<float> uv(a8.begin(), a8.end());
    if (uv.size() != pos.size() / 3 * 2) return false;
    g->setAttribute("uv", std::make_shared<BufferAttribute>(std::move(uv), 2));
  } else if (layer == "struct" || layer == "fdet" || layer == "rails" || layer == "glow") g->setAttribute("color", std::make_shared<BufferAttribute>(std::move(bytes), 3, true));
  else if (layer == "bldg") {
    const size_t n = pos.size() / 3;
    g->setAttribute("astyle", std::make_shared<BufferAttribute>(std::move(bytes), 4));
    g->setAttribute("auvd", std::make_shared<BufferAttribute>(std::move(uvd), 4));
    // Compute per-building seamless hash for editor-rebuilt buildings too
    std::vector<uint8_t> bHash(n, 128);
    if (n > 0) {
      double sx = 0.0, sz = 0.0;
      for (size_t i = 0; i < n; i++) {
        sx += pos[i * 3];
        sz += pos[i * 3 + 2];
      }
      const int32_t hx = static_cast<int32_t>(std::llround((sx / n) * 0.5));
      const int32_t hz = static_cast<int32_t>(std::llround((sz / n) * 0.5));
      uint32_t hv = (static_cast<uint32_t>(hx) * 374761393u) ^ (static_cast<uint32_t>(hz) * 668265263u);
      hv = (hv ^ (hv >> 13)) * 1274126177u;
      hv ^= (hv >> 16);
      bHash.assign(n, static_cast<uint8_t>(1u + (hv % 255u)));
    }
    g->setAttribute("aCourtyard", std::make_shared<BufferAttribute>(std::vector<uint8_t>(n, 0), 1, true));
    g->setAttribute("aBldgHash", std::make_shared<BufferAttribute>(std::move(bHash), 1, true));
  } else g->setAttribute("amat", std::make_shared<BufferAttribute>(std::move(bytes), 1));
  // Contact AO at the base of vertical kerb faces (GM_KERB) for editor-rebuilt roads.
  if (layer == "ground") {
    const AttrPtr posAttr = g->position();
    const AttrPtr idxAttr = g->index;
    const AttrPtr matAttr = g->getAttribute("amat");
    if (posAttr && idxAttr && matAttr && matAttr->type == AttrType::U8 && posAttr->count() > 0) {
      const size_t nv = posAttr->count(), nt = idxAttr->count() / 3;
      std::vector<uint8_t> kerbAo(nv, 0);
      bool anyKerb = false;
      for (size_t t = 0; t < nt; t++) {
        const size_t v[3] = {static_cast<size_t>(idxAttr->at(t * 3)), static_cast<size_t>(idxAttr->at(t * 3 + 1)), static_cast<size_t>(idxAttr->at(t * 3 + 2))};
        if (v[0] >= nv || v[1] >= nv || v[2] >= nv) continue;
        if (matAttr->u8[v[0]] != GM_KERB || matAttr->u8[v[1]] != GM_KERB || matAttr->u8[v[2]] != GM_KERB) continue;
        anyKerb = true;
        double px[3], py[3], pz[3];
        for (int k = 0; k < 3; k++) {
          px[k] = posAttr->at(v[k] * 3) * POS_XZ_SCALE;
          py[k] = posAttr->at(v[k] * 3 + 1) * POS_Y_SCALE;
          pz[k] = posAttr->at(v[k] * 3 + 2) * POS_XZ_SCALE;
        }
        const double ux = px[1] - px[0], uy = py[1] - py[0], uz = pz[1] - pz[0];
        const double vx = px[2] - px[0], vy = py[2] - py[0], vz = pz[2] - pz[0];
        const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        const double len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (!(len > 1e-6) || std::abs(ny) / len >= 0.4) continue;
        const double minY = std::min({py[0], py[1], py[2]}), maxY = std::max({py[0], py[1], py[2]});
        if (maxY - minY >= 0.03)
          for (int k = 0; k < 3; k++)
            if (py[k] <= minY + 0.02) kerbAo[v[k]] = 255;
      }
      if (anyKerb) g->setAttribute("aKerbAo", std::make_shared<BufferAttribute>(std::move(kerbAo), 1, true));
    }
  }
  g->computeVertexNormals();
  g->computeBoundingSphere();
  auto m = make<Mesh>(g, mat);
  m->position.set(h.cx, h.yBase, h.cz);
  m->scale.set(POS_XZ_SCALE, POS_Y_SCALE, POS_XZ_SCALE);
  m->updateMatrix();
  m->matrixAutoUpdate = false;
  m->name = onGround ? "skin:" + skinId : layer;
  if (layer == "ground" || onGround) m->receiveShadow = true;
  else if (layer == "mark" || layer == "pmark") {
    // Road markings are always drawn above road texture overlay patches (renderOrder = 1).
    m->renderOrder = 2;
    m->receiveShadow = true;
  } else m->castShadow = m->receiveShadow = true;
  // among the tile's own parts (behind them hangs what the listeners put there – retile takes that away)
  tile.group->add(m);
  if (tile.ownParts > 0 && tile.ownParts < tile.group->children.size()) {
    std::vector<ObjectPtr>& c = tile.group->children;
    std::rotate(c.begin() + static_cast<long>(tile.ownParts), c.end() - 1, c.end());
    tile.ownParts++;
  }
  tile.overlays.emplace_back(layer, m);
  if (layer == "ground") surface(tile);  // (2.6, lane t)
  return true;
}

// --- 2.6 lane t: pictures on the ground's surfaces ---------------------------------------------------------------

namespace {

/** a polygon (x, z, …) cut to the half-plane `keep(x, z) >= 0` of a line across one axis (Sutherland–Hodgman) */
std::vector<double> clipAxis(const std::vector<double>& poly, bool xAxis, double at, bool above) {
  std::vector<double> out;
  const size_t n = poly.size() / 2;
  const auto side = [&](size_t i) {
    const double v = xAxis ? poly[i * 2] : poly[i * 2 + 1];
    return above ? v - at : at - v;
  };
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double a = side(i), b = side(j);
    if (a >= 0) out.insert(out.end(), {poly[i * 2], poly[i * 2 + 1]});
    if ((a >= 0) != (b >= 0)) {
      const double t = a / (a - b);
      out.insert(out.end(), {poly[i * 2] + (poly[j * 2] - poly[i * 2]) * t, poly[i * 2 + 1] + (poly[j * 2 + 1] - poly[i * 2 + 1]) * t});
    }
  }
  return out;
}

/** what the pictures of a tile are drawn from, by their assets */
struct SkinOut {
  std::vector<double> pos, uv;
  std::vector<uint32_t> idx;
};

/** where a place lies in a picture: u, v in pictures */
struct SurfaceUv {
  const patch::SurfacePicture& s;
  Polyline3 line;
  double c = 1, sn = 0;
  /** where u, v are 0 (a picture without an outline: a whole number of pictures from the map's origin, near the tile – small numbers, and the same picture across the tiles' rims) */
  double ox = 0, oz = 0;
  SurfaceUv(const patch::SurfacePicture& picture, double nearX, double nearZ) : s(picture) {
    const double m = s.m > 0 ? s.m : 3;
    if (s.ring.size() >= 2) {
      ox = s.ring[0];
      oz = s.ring[1];
    } else {
      ox = std::floor(nearX / m) * m;
      oz = std::floor(nearZ / m) * m;
    }
    c = std::cos(s.r);
    sn = std::sin(s.r);
    if (s.along.size() >= 4) {
      std::vector<double> pts;
      for (size_t i = 0; i + 1 < s.along.size(); i += 2) pts.insert(pts.end(), {s.along[i], 0.0, s.along[i + 1]});
      line = makePolyline(std::move(pts));
    }
  }
  void at(double x, double z, double& u, double& v) const {
    double a, b;
    if (line.pts.size() >= 6 && line.len > 0) {
      // (along the line: v its station, u how far to its left)
      PolyProjection p;
      projectOnPolyline(line, x, z, p);
      a = p.off;
      b = p.s;
    } else {
      a = x - ox;
      b = z - oz;
    }
    const double m = s.m > 0 ? s.m : 3;
    u = s.uo + (a * c + b * sn) / m;
    v = s.vo + (-a * sn + b * c) / m;
  }
};

/** Exact height sampling of the road/ground mesh at (x, z) for overlay patches. */
struct GroundPatchSampler {
  struct Tri {
    double x0, y0, z0, x1, y1, z1, x2, y2, z2;
  };
  std::vector<Tri> tris;
  void collect(const LoadedTile& tile, const std::shared_ptr<Mesh>& mesh, double bx0, double bz0, double bx1, double bz1) {
    if (!mesh || !mesh->geometry || !mesh->geometry->index || !mesh->geometry->position()) return;
    const TileHeader& h = tile.header;
    const BufferAttribute& pos = *mesh->geometry->position();
    const BufferAttribute& idx = *mesh->geometry->index;
    const size_t n = idx.length() / 3;
    for (size_t t = 0; t < n; t++) {
      const uint32_t v0 = static_cast<uint32_t>(idx.at(t * 3));
      const uint32_t v1 = static_cast<uint32_t>(idx.at(t * 3 + 1));
      const uint32_t v2 = static_cast<uint32_t>(idx.at(t * 3 + 2));
      const double x0 = h.cx + pos.at(v0 * 3) * POS_XZ_SCALE, z0 = h.cz + pos.at(v0 * 3 + 2) * POS_XZ_SCALE;
      const double x1 = h.cx + pos.at(v1 * 3) * POS_XZ_SCALE, z1 = h.cz + pos.at(v1 * 3 + 2) * POS_XZ_SCALE;
      const double x2 = h.cx + pos.at(v2 * 3) * POS_XZ_SCALE, z2 = h.cz + pos.at(v2 * 3 + 2) * POS_XZ_SCALE;
      if (std::max({x0, x1, x2}) < bx0 || std::min({x0, x1, x2}) > bx1 || std::max({z0, z1, z2}) < bz0 || std::min({z0, z1, z2}) > bz1) continue;
      const double y0 = h.yBase + pos.at(v0 * 3 + 1) * POS_Y_SCALE;
      const double y1 = h.yBase + pos.at(v1 * 3 + 1) * POS_Y_SCALE;
      const double y2 = h.yBase + pos.at(v2 * 3 + 1) * POS_Y_SCALE;
      tris.push_back(Tri{x0, y0, z0, x1, y1, z1, x2, y2, z2});
    }
  }
  GroundPatchSampler subset(double bx0, double bz0, double bx1, double bz1) const {
    GroundPatchSampler sub;
    for (const Tri& t : tris) {
      if (std::max({t.x0, t.x1, t.x2}) < bx0 || std::min({t.x0, t.x1, t.x2}) > bx1 || std::max({t.z0, t.z1, t.z2}) < bz0 || std::min({t.z0, t.z1, t.z2}) > bz1) continue;
      sub.tris.push_back(t);
    }
    return sub;
  }
  double sample(double x, double z, double fallback, bool* hit = nullptr) const {
    double best = fallback;
    bool found = false;
    for (const Tri& t : tris) {
      const double d00 = (t.x1 - t.x0) * (t.z2 - t.z0) - (t.z1 - t.z0) * (t.x2 - t.x0);
      if (std::abs(d00) < 1e-9) continue;
      const double w1 = ((x - t.x0) * (t.z2 - t.z0) - (z - t.z0) * (t.x2 - t.x0)) / d00;
      const double w2 = ((t.x1 - t.x0) * (z - t.z0) - (t.z1 - t.z0) * (x - t.x0)) / d00;
      const double w0 = 1.0 - w1 - w2;
      if (w0 >= -1e-4 && w1 >= -1e-4 && w2 >= -1e-4) {
        const double y = w0 * t.y0 + w1 * t.y1 + w2 * t.y2;
        if (!found || y > best) best = y;
        found = true;
      }
    }
    if (hit) *hit = found;
    return best;
  }
};

/** Euclidean distance from point (x, z) to the boundary of closed contour `ring`. */
double distToRing(double x, double z, const std::vector<double>& ring) {
  const size_t n = ring.size() / 2;
  if (n < 2) return 0.0;
  double best2 = 1e30;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double ax = ring[i * 2], az = ring[i * 2 + 1];
    const double bx = ring[j * 2], bz = ring[j * 2 + 1];
    const double abx = bx - ax, abz = bz - az;
    const double len2 = abx * abx + abz * abz;
    const double t = len2 > 1e-12 ? std::clamp(((x - ax) * abx + (z - az) * abz) / len2, 0.0, 1.0) : 0.0;
    const double dx = x - (ax + abx * t), dz = z - (az + abz * t);
    best2 = std::min(best2, dx * dx + dz * dz);
  }
  return std::sqrt(best2);
}

double smoothstep01(double edge, double x) {
  const double t = edge > 1e-6 ? std::clamp(x / edge, 0.0, 1.0) : 1.0;
  return t * t * (3.0 - 2.0 * t);
}

}  // namespace

void TileManager::setSurfaces(std::vector<patch::SurfacePicture> list) {
  if (!surfaceListens_) {
    surfaceListens_ = true;
    // (a tile that comes, or whose lists were made anew: its ground as the pictures have it)
    onTile([this](LoadedTile& t, bool loaded) {
      if (!loaded || !tiles.count(t.key)) return;
      unsurface(t);
      surface(t);
    });
  }
  const std::vector<patch::SurfacePicture> old = std::move(surfaces_);
  surfaces_ = std::move(list);
  // (the states of tiles no longer loaded go now and then)
  if (surfaced_.size() > 64)
    for (auto e = surfaced_.begin(); e != surfaced_.end();) e = tiles.count(e->first) ? std::next(e) : surfaced_.erase(e);
  for (auto& [key, tile] : tiles) {
    const TileHeader& h = tile->header;
    const double x0 = h.cx - h.size / 2, z0 = h.cz - h.size / 2, x1 = h.cx + h.size / 2, z1 = h.cz + h.size / 2;
    bool touched = surfaced_.count(key) > 0;
    for (const std::vector<patch::SurfacePicture>* l : std::initializer_list<const std::vector<patch::SurfacePicture>*>{&old, &surfaces_})
      for (const patch::SurfacePicture& s : *l) touched = touched || s.everywhere || !(s.x1 < x0 || s.x0 > x1 || s.z1 < z0 || s.z0 > z1);
    if (!touched) continue;
    unsurface(*tile);
    surface(*tile);
  }
}

size_t TileManager::surfaced(const std::string& key) const {
  const auto it = surfaced_.find(key);
  return it == surfaced_.end() ? 0 : it->second.triangles;
}

void TileManager::unsurface(LoadedTile& tile) {
  const auto it = surfaced_.find(tile.key);
  if (it != surfaced_.end()) {
    for (const auto& [weak, before] : it->second.before)
      if (const std::shared_ptr<Mesh> m = weak.lock(); m && m->geometry) m->geometry->setIndex(before);
    if (it->second.addedFull) {
      const auto full = std::find_if(tile.fullIndex.begin(), tile.fullIndex.end(), [](const auto& e) { return e.first == "ground"; });
      if (full != tile.fullIndex.end()) tile.fullIndex.erase(full);
    }
    surfaced_.erase(it);
  }
  std::vector<std::string> mine;
  for (const auto& o : tile.overlays)
    if (o.first.rfind("skin:", 0) == 0 && o.first.find('#', 5) != std::string::npos) mine.push_back(o.first);
  static const std::vector<double> none;
  static const std::vector<uint32_t> noIdx;
  for (const std::string& layer : mine) overlay(tile.key, layer, none, noIdx, none);
}

void TileManager::surface(LoadedTile& tile) {
  if (surfaces_.empty()) return;
  const TileHeader& h = tile.header;
  const double tx0 = h.cx - h.size / 2, tz0 = h.cz - h.size / 2, tx1 = h.cx + h.size / 2, tz1 = h.cz + h.size / 2;
  std::vector<SurfaceUv> here;
  for (const patch::SurfacePicture& s : surfaces_)
    if (!s.asset.empty() && (s.everywhere || (s.ring.size() >= 6 && !(s.x1 < tx0 || s.x0 > tx1 || s.z1 < tz0 || s.z0 > tz1)))) here.emplace_back(s, tx0, tz0);
  if (here.empty()) return;
  // Raise baked markings renderOrder to 2 so road markings always sit above overlay patches (renderOrder = 1).
  if (std::shared_ptr<Mesh> ownMark = ownMesh(tile, "mark")) ownMark->renderOrder = 2;
  std::map<std::string, SkinOut> out;
  Surfaced state;
  std::shared_ptr<Mesh> own = ownMesh(tile, "ground");
  // Collect original road triangles BEFORE take(own)/take(ov) cutting so overlay patches
  // always know exact road elevation (even over replaced surfaces) and on=="both" never covers asphalt.
  GroundPatchSampler fullRoadSampler;
  {
    double rx0 = 1e30, rz0 = 1e30, rx1 = -1e30, rz1 = -1e30;
    for (const SurfaceUv& p : here) {
      const patch::SurfacePicture& s = p.s;
      if (s.everywhere) continue;
      if (!s.patch && !(s.terrain && s.mats != 0)) continue;
      rx0 = std::min(rx0, std::max(tx0, s.x0));
      rz0 = std::min(rz0, std::max(tz0, s.z0));
      rx1 = std::max(rx1, std::min(tx1, s.x1));
      rz1 = std::max(rz1, std::min(tz1, s.z1));
    }
    if (rx1 > rx0 && rz1 > rz0) {
      fullRoadSampler.collect(tile, own, rx0 - 0.5, rz0 - 0.5, rx1 + 0.5, rz1 + 0.5);
      for (const auto& ov : tile.overlays)
        if (ov.first == "ground") fullRoadSampler.collect(tile, ov.second, rx0 - 0.5, rz0 - 0.5, rx1 + 0.5, rz1 + 0.5);
    }
  }
  // the ground's meshes: the tile's own and the one made anew – each triangle to the last picture that takes it
  const auto take = [&](const std::shared_ptr<Mesh>& mesh) {
    if (!mesh || !mesh->geometry || !mesh->geometry->index || !mesh->geometry->position()) return;
    BufferGeometry& g = *mesh->geometry;
    const BufferAttribute& position = *g.position();
    const BufferAttribute& index = *g.index;
    const AttrPtr amat = g.getAttribute("amat");
    const size_t n = index.length() / 3;
    std::vector<uint32_t> kept;
    kept.reserve(n * 3);
    // (per picture: a corner of this mesh → its corner among the picture's)
    std::vector<std::unordered_map<uint32_t, uint32_t>> corner(here.size());
    size_t taken = 0;
    for (size_t t = 0; t < n; t++) {
      const uint32_t v[3] = {static_cast<uint32_t>(index.at(t * 3)), static_cast<uint32_t>(index.at(t * 3 + 1)), static_cast<uint32_t>(index.at(t * 3 + 2))};
      double wx[3], wy[3], wz[3];
      for (size_t k = 0; k < 3; k++) {
        wx[k] = h.cx + position.at(v[k] * 3) * POS_XZ_SCALE;
        wy[k] = h.yBase + position.at(v[k] * 3 + 1) * POS_Y_SCALE;
        wz[k] = h.cz + position.at(v[k] * 3 + 2) * POS_XZ_SCALE;
      }
      const double mx = (wx[0] + wx[1] + wx[2]) / 3, mz = (wz[0] + wz[1] + wz[2]) / 3;
      const int mat = amat && v[0] < amat->length() ? static_cast<int>(amat->at(v[0])) : -1;
      size_t which = here.size();
      for (size_t k = here.size(); k-- > 0;) {
        const patch::SurfacePicture& s = here[k].s;
        if (s.patch || s.mats == 0 || (!s.everywhere && (mx < s.x0 || mx > s.x1 || mz < s.z0 || mz > s.z1))) continue;
        if (s.mats != 0xffffffffu && (mat < 0 || mat > 31 || !((s.mats >> mat) & 1u))) continue;
        if (!s.everywhere && !pointInRing(mx, mz, s.ring)) continue;
        which = k;
        break;
      }
      if (which == here.size()) {
        kept.insert(kept.end(), {v[0], v[1], v[2]});
        continue;
      }
      taken++;
      SkinOut& o = out[here[which].s.asset];
      for (size_t k = 0; k < 3; k++) {
        const auto [at, fresh] = corner[which].emplace(v[k], static_cast<uint32_t>(o.pos.size() / 3));
        if (fresh) {
          o.pos.insert(o.pos.end(), {wx[k], wy[k], wz[k]});
          double u, w;
          here[which].at(wx[k], wz[k], u, w);
          o.uv.insert(o.uv.end(), {u, w});
        }
        o.idx.push_back(at->second);
      }
    }
    if (taken == 0) return;
    state.before.emplace_back(mesh, g.index);
    state.triangles += taken;
    if (index.type == AttrType::U16) g.setIndex(std::make_shared<BufferAttribute>(std::vector<uint16_t>(kept.begin(), kept.end()), 1));
    else g.setIndex(std::make_shared<BufferAttribute>(std::move(kept), 1));
    // (the tile's own mesh drawn without some of its triangles: its whole index is kept, as a mask keeps it – the
    //  bake then writes the index as drawn)
    if (mesh == own && std::none_of(tile.fullIndex.begin(), tile.fullIndex.end(), [](const auto& e) { return e.first == "ground"; })) {
      tile.fullIndex.emplace_back("ground", state.before.back().second);
      state.addedFull = true;
    }
  };
  take(own);
  for (const auto& o : tile.overlays)
    if (o.first == "ground") take(o.second);
  // 1) Non-patch terrain coverings (!s.patch && s.terrain): merged per asset into standard #s replacement layers.
  for (const SurfaceUv& p : here) {
    const patch::SurfacePicture& s = p.s;
    if (s.patch || !s.terrain || s.everywhere) continue;
    const double x0 = std::max(tx0, s.x0), z0 = std::max(tz0, s.z0), x1 = std::min(tx1, s.x1), z1 = std::min(tz1, s.z1);
    if (!(x1 > x0) || !(z1 > z0)) continue;
    double step = 2.0;
    while ((x1 - x0) * (z1 - z0) / (step * step) > 20000) step *= 2;
    const bool avoidRoad = s.mats != 0 && !fullRoadSampler.tris.empty();
    const GroundPatchSampler localRoad = avoidRoad ? fullRoadSampler.subset(x0 - 0.5, z0 - 0.5, x1 + 0.5, z1 + 0.5) : GroundPatchSampler{};
    const double lift = 0.04;
    SkinOut& o = out[s.asset];
    for (double cz = std::floor(z0 / step) * step; cz < z1; cz += step)
      for (double cx = std::floor(x0 / step) * step; cx < x1; cx += step) {
        const double ax = std::max(cx, tx0), bx = std::min(cx + step, tx1), az = std::max(cz, tz0), bz = std::min(cz + step, tz1);
        if (!(bx > ax) || !(bz > az)) continue;
        std::vector<double> poly = clipAxis(s.ring, true, ax, true);
        poly = clipAxis(poly, true, bx, false);
        poly = clipAxis(poly, false, az, true);
        poly = clipAxis(poly, false, bz, false);
        const size_t n = poly.size() / 2;
        if (n < 3) continue;
        bool whole = true;
        std::vector<double> ys(n);
        size_t roadHits = 0;
        double mx = 0.0, mz = 0.0;
        for (size_t i = 0; i < n && whole; i++) {
          const double vx = poly[i * 2], vz = poly[i * 2 + 1];
          mx += vx;
          mz += vz;
          const double px = std::clamp(vx, tx0 + 0.01, tx1 - 0.01);
          const double pz = std::clamp(vz, tz0 + 0.01, tz1 - 0.01);
          double y = heightAt(px, pz);
          if (avoidRoad && !localRoad.tris.empty()) {
            bool hit = false;
            const double ry = localRoad.sample(vx, vz, y, &hit);
            if (hit) {
              roadHits++;
              // Depress the terrain cell edge 2 cm below asphalt to avoid double overlap.
              y = std::min(y, ry - 0.02 - lift);
            }
          }
          ys[i] = y;
          whole = ys[i] == ys[i];
        }
        if (!whole) continue;
        if (avoidRoad && !localRoad.tris.empty() && roadHits == n) {
          bool centerHit = false;
          localRoad.sample(mx / static_cast<double>(n), mz / static_cast<double>(n), 0.0, &centerHit);
          if (centerHit) continue;
        }
        const uint32_t first = static_cast<uint32_t>(o.pos.size() / 3);
        for (size_t i = 0; i < n; i++) {
          o.pos.insert(o.pos.end(), {poly[i * 2], ys[i] + lift, poly[i * 2 + 1]});
          double u, w;
          p.at(poly[i * 2], poly[i * 2 + 1], u, w);
          o.uv.insert(o.uv.end(), {u, w});
        }
        for (size_t i = 1; i + 1 < n; i++) {
          const double area2 = (poly[i * 2] - poly[0]) * (poly[(i + 1) * 2 + 1] - poly[1]) - (poly[(i + 1) * 2] - poly[0]) * (poly[i * 2 + 1] - poly[1]);
          if (std::abs(area2) < 1e-6) continue;
          const uint32_t b = first + static_cast<uint32_t>(area2 < 0 ? i : i + 1), c = first + static_cast<uint32_t>(area2 < 0 ? i + 1 : i);
          o.idx.insert(o.idx.end(), {first, b, c});
          state.triangles++;
        }
      }
  }
  std::unordered_set<std::string> usedSimpleKey;
  for (const auto& [asset, o] : out) {
    if (!o.idx.empty()) {
      overlay(tile.key, "skin:" + asset + "#s", o.pos, o.idx, o.uv);
      usedSimpleKey.insert(asset);
    }
  }
  // 2) Road overlay patches (s.patch): layered emission in deterministic `here` order with float32 positions,
  // strict per-layer lift (0.004..0.0136 m < PAINT_LIFT 0.018 m), feathered vertex-alpha edges, and progressive polygonOffset.
  int layerIdx = 0;
  for (const SurfaceUv& p : here) {
    const patch::SurfacePicture& s = p.s;
    if (!s.patch || s.everywhere) continue;
    const double x0 = std::max(tx0, s.x0), z0 = std::max(tz0, s.z0), x1 = std::min(tx1, s.x1), z1 = std::min(tz1, s.z1);
    if (!(x1 > x0) || !(z1 > z0)) continue;
    const MaterialPtr mat = AssetModels::get().skinPatch(s.asset, layerIdx);
    if (!mat) continue;
    double step = std::clamp(std::min(x1 - x0, z1 - z0) * 0.25, 0.20, 0.50);
    while ((x1 - x0) * (z1 - z0) / (step * step) > 20000) step *= 2.0;
    const double fullMinSide = std::min(s.x1 - s.x0, s.z1 - s.z0);
    const double feather = std::clamp(fullMinSide * 0.14, 0.08, 0.35);
    const double lift = 0.004 + static_cast<double>(std::min(layerIdx, 12)) * 0.0008;
    const GroundPatchSampler roadSampler = fullRoadSampler.subset(x0 - 0.5, z0 - 0.5, x1 + 0.5, z1 + 0.5);
    std::vector<float> pPos;
    std::vector<float> pUv;
    std::vector<float> pCol;
    std::vector<uint32_t> pIdx;
    const auto pushVert = [&](double vx, double vy, double vz, double alpha) {
      pPos.push_back(static_cast<float>((vx - h.cx) / POS_XZ_SCALE));
      pPos.push_back(static_cast<float>((vy + lift - h.yBase) / POS_Y_SCALE));
      pPos.push_back(static_cast<float>((vz - h.cz) / POS_XZ_SCALE));
      double u, w;
      p.at(vx, vz, u, w);
      pUv.push_back(static_cast<float>(u));
      pUv.push_back(static_cast<float>(w));
      pCol.push_back(1.0f);
      pCol.push_back(1.0f);
      pCol.push_back(1.0f);
      pCol.push_back(static_cast<float>(alpha));
    };
    for (double cz = std::floor(z0 / step) * step; cz < z1; cz += step)
      for (double cx = std::floor(x0 / step) * step; cx < x1; cx += step) {
        const double ax = std::max(cx, tx0), bx = std::min(cx + step, tx1), az = std::max(cz, tz0), bz = std::min(cz + step, tz1);
        if (!(bx > ax) || !(bz > az)) continue;
        std::vector<double> poly = clipAxis(s.ring, true, ax, true);
        poly = clipAxis(poly, true, bx, false);
        poly = clipAxis(poly, false, az, true);
        poly = clipAxis(poly, false, bz, false);
        const size_t n = poly.size() / 2;
        if (n < 3) continue;
        bool whole = true;
        std::vector<double> ys(n), alphas(n);
        double maxAlpha = 0.0;
        double mx = 0.0, mz = 0.0;
        for (size_t i = 0; i < n && whole; i++) {
          const double vx = poly[i * 2], vz = poly[i * 2 + 1];
          mx += vx;
          mz += vz;
          const double px = std::clamp(vx, tx0 + 0.01, tx1 - 0.01);
          const double pz = std::clamp(vz, tz0 + 0.01, tz1 - 0.01);
          double y = heightAt(px, pz);
          y = roadSampler.sample(vx, vz, y);
          ys[i] = y;
          whole = ys[i] == ys[i];
          const double a = smoothstep01(feather, distToRing(vx, vz, s.ring));
          alphas[i] = a;
          maxAlpha = std::max(maxAlpha, a);
        }
        if (!whole) continue;
        mx /= static_cast<double>(n);
        mz /= static_cast<double>(n);
        // If all cell vertices lie on the contour boundary (small patch inside a single grid cell), add an interior fan center.
        bool useCenter = false;
        double my = 0.0, mAlpha = 0.0;
        if (maxAlpha < 0.2 && pointInRing(mx, mz, s.ring)) {
          const double cpx = std::clamp(mx, tx0 + 0.01, tx1 - 0.01);
          const double cpz = std::clamp(mz, tz0 + 0.01, tz1 - 0.01);
          my = roadSampler.sample(mx, mz, heightAt(cpx, cpz));
          mAlpha = smoothstep01(feather, distToRing(mx, mz, s.ring));
          useCenter = (my == my) && (mAlpha > maxAlpha + 0.02);
        }
        const uint32_t first = static_cast<uint32_t>(pPos.size() / 3);
        for (size_t i = 0; i < n; i++) pushVert(poly[i * 2], ys[i], poly[i * 2 + 1], alphas[i]);
        if (useCenter) {
          const uint32_t centerIdx = first + static_cast<uint32_t>(n);
          pushVert(mx, my, mz, mAlpha);
          for (size_t i = 0; i < n; i++) {
            const size_t j = (i + 1) % n;
            const double area2 = (poly[i * 2] - mx) * (poly[j * 2 + 1] - mz) - (poly[j * 2] - mx) * (poly[i * 2 + 1] - mz);
            if (std::abs(area2) < 1e-6) continue;
            const uint32_t b = first + static_cast<uint32_t>(area2 < 0 ? i : j);
            const uint32_t c = first + static_cast<uint32_t>(area2 < 0 ? j : i);
            pIdx.insert(pIdx.end(), {centerIdx, b, c});
            state.triangles++;
          }
        } else {
          for (size_t i = 1; i + 1 < n; i++) {
            const double area2 = (poly[i * 2] - poly[0]) * (poly[(i + 1) * 2 + 1] - poly[1]) - (poly[(i + 1) * 2] - poly[0]) * (poly[i * 2 + 1] - poly[1]);
            if (std::abs(area2) < 1e-6) continue;
            const uint32_t b = first + static_cast<uint32_t>(area2 < 0 ? i : i + 1), c = first + static_cast<uint32_t>(area2 < 0 ? i + 1 : i);
            pIdx.insert(pIdx.end(), {first, b, c});
            state.triangles++;
          }
        }
      }
    if (pIdx.empty()) continue;
    auto g = make<BufferGeometry>();
    g->setAttribute("position", std::make_shared<BufferAttribute>(std::move(pPos), 3));
    g->setAttribute("uv", std::make_shared<BufferAttribute>(std::move(pUv), 2));
    g->setAttribute("color", std::make_shared<BufferAttribute>(std::move(pCol), 4));
    g->setIndex(std::make_shared<BufferAttribute>(std::move(pIdx), 1));
    g->computeVertexNormals();
    g->computeBoundingSphere();
    auto m = make<Mesh>(g, mat);
    m->position.set(h.cx, h.yBase, h.cz);
    m->scale.set(POS_XZ_SCALE, POS_Y_SCALE, POS_XZ_SCALE);
    m->updateMatrix();
    m->matrixAutoUpdate = false;
    m->name = "skin:" + s.asset;
    m->receiveShadow = true;
    m->renderOrder = 1;
    // First overlay patch for an asset without a replacement layer keeps key "skin:<asset>#s" for test compatibility,
    // while subsequent layers get unique keys "skin:<asset>#p<layerIdx>#s" (#s suffix prevents removal in building.cpp).
    std::string ovKey;
    if (!usedSimpleKey.count(s.asset)) {
      ovKey = "skin:" + s.asset + "#s";
      usedSimpleKey.insert(s.asset);
    } else {
      ovKey = "skin:" + s.asset + "#p" + std::to_string(layerIdx) + "#s";
    }
    tile.group->add(m);
    if (tile.ownParts > 0 && tile.ownParts < tile.group->children.size()) {
      std::vector<ObjectPtr>& c = tile.group->children;
      std::rotate(c.begin() + static_cast<long>(tile.ownParts), c.end() - 1, c.end());
      tile.ownParts++;
    }
    tile.overlays.emplace_back(std::move(ovKey), std::move(m));
    layerIdx++;
  }
  if (state.triangles > 0 || !state.before.empty()) surfaced_[tile.key] = std::move(state);
}

// --- 2.6 lane t: the Poly Haven look of the tiles' own materials ---

namespace {

std::string num(double v) {
  char s[32];
  std::snprintf(s, sizeof s, "%.6f", v);
  return s;
}

/** pictures per metre, such that a whole number of pictures lies on a tile's side: the tiles' own corners (exact, small numbers) can be the uv, and the picture runs on across their rims */
double perMetre(double metres) { return std::max(1.0, std::round(TILE / std::max(0.05, metres))) / TILE; }

/** Convert an 8-bit channel to linear space (for sRGB textures). */
double channelToLin(uint8_t b, bool srgb) {
  const double v = static_cast<double>(b) / 255.0;
  if (!srgb) return v;
  return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

/**
 * Precompute a texture's mean linear RGB on the CPU (replaces per-pixel textureLod(..., 12.0)).
 * Returns (0, 0, 0) if texture pixels are not decoded yet — in that case the shader
 * temporarily falls back to textureLod until the uniform is updated in lookFollow().
 */
Vector3 textureMeanRgb(const TexturePtr& tex) {
  if (!tex) return Vector3(0, 0, 0);
  const uint64_t cacheKey = (static_cast<uint64_t>(tex->id) << 32) | static_cast<uint64_t>(tex->version);
  static std::unordered_map<uint64_t, Vector3> cache;
  if (const auto it = cache.find(cacheKey); it != cache.end()) return it->second;

  double sr = 0, sg = 0, sb = 0, sw = 0;
  const bool srgb = tex->srgb;

  if (tex->data && !tex->data->empty()) {
    const std::vector<uint8_t>& buf = *tex->data;
    const size_t ch = tex->format == PixelFormat::Red ? 1 : tex->format == PixelFormat::RGB ? 3 : 4;
    const size_t total = buf.size() / ch;
    const size_t step = std::max<size_t>(1, total / 256);
    for (size_t i = 0; i < total; i += step) {
      const size_t o = i * ch;
      const double a = ch == 4 ? static_cast<double>(buf[o + 3]) / 255.0 : 1.0;
      if (a <= 0.01) continue;
      const double r = channelToLin(buf[o], srgb);
      const double g = ch >= 3 ? channelToLin(buf[o + 1], srgb) : r;
      const double b = ch >= 3 ? channelToLin(buf[o + 2], srgb) : r;
      sr += r * a;
      sg += g * a;
      sb += b * a;
      sw += a;
    }
  } else if (tex->canvas || tex->image > 0) {
    static Canvas probe;
    if (!probe) probe = Canvas(16, 16);
    const Ctx2D ctx = probe.getContext2D();
    if (ctx) {
      ctx.clearRect(0, 0, 16, 16);
      if (tex->canvas) {
        ctx.drawImage(tex->canvas, 0, 0, 16, 16);
      } else {
        Image im;
        im.handle = tex->image;
        im.width = tex->width;
        im.height = tex->height;
        ctx.drawImage(im, 0, 0, 16, 16);
      }
      const ImageData px = ctx.getImageData(0, 0, 16, 16);
      for (size_t o = 0; o + 3 < px.data.size(); o += 4) {
        const double a = static_cast<double>(px.data[o + 3]) / 255.0;
        if (a <= 0.01) continue;
        sr += channelToLin(px.data[o], srgb) * a;
        sg += channelToLin(px.data[o + 1], srgb) * a;
        sb += channelToLin(px.data[o + 2], srgb) * a;
        sw += a;
      }
    }
  }

  if (sw > 0.0) {
    const Vector3 mean(sr / sw, sg / sw, sb / sw);
    if (mean.x + mean.y + mean.z > 0.001) {
      if (cache.size() > 512) cache.clear();
      cache[cacheKey] = mean;
      return mean;
    }
  }
  return Vector3(0, 0, 0);
}

/** Bind deferred CPU mean-RGB uniforms for asynchronously decoded textures. */
struct MeanBinding {
  std::weak_ptr<ShaderPatch> patch;
  std::vector<std::pair<std::weak_ptr<Texture>, UniformPtr>> items;
};

std::vector<MeanBinding>& meanBindings() {
  static std::vector<MeanBinding> bindings;
  return bindings;
}

void refreshMeanBindings() {
  auto& list = meanBindings();
  std::erase_if(list, [](const MeanBinding& b) { return b.patch.expired() || b.items.empty(); });
  for (MeanBinding& b : list) {
    std::erase_if(b.items, [](const auto& item) {
      const TexturePtr t = item.first.lock();
      if (!t || !item.second) return true;
      const Vector3 m = textureMeanRgb(t);
      if (m.x + m.y + m.z <= 0.001) return false;
      item.second->value = m;
      return true;
    });
  }
}

void bindMean(ShaderPatch& patch, MeanBinding& mb, const std::string& name, const TexturePtr& tex) {
  const Vector3 m = textureMeanRgb(tex);
  const UniformPtr u = uniform(m);
  patch.uniform(name, u);
  if (tex && m.x + m.y + m.z <= 0.001) mb.items.emplace_back(tex, u);
}

const char* const LOOK_VARYING = "varying vec2 vFsPhLocal;\n";
const char* const LOOK_GROUND_VARYING = "varying vec2 vFsPhLocal;\nvarying float vFsPhNormY;\nvarying float vFsPhKerbAo;\n";
/** (look-1) the textures the ground's shader may take: 16 units (WebGL 2's least) less the stock picture, the shadow map and the shade map */
constexpr size_t LOOK_GROUND_SAMPLERS = 13;
const char* const LOOK_VERTEX = "vFsPhLocal = ( modelMatrix * vec4( position, 0.0 ) ).xz;\n";
const char* const LOOK_GROUND_VERTEX =
    "vFsPhLocal = ( modelMatrix * vec4( position, 0.0 ) ).xz;\n"
    "vFsPhNormY = dot( normalize( transformedNormal ), normalize( ( viewMatrix * vec4( 0.0, 1.0, 0.0, 0.0 ) ).xyz ) );\n"
    "vFsPhKerbAo = aKerbAo;\n";
/**
 * (2.6 fix of the look, after the look check: grass repeated in stripes, one crack of the asphalt every 3 m, a white
 * plaster drawn as speckled stone, verges autumn-brown)
 *
 * `fsPhTex`: a picture **without visible repeats** – two of eight shifted copies of it, chosen by a smooth noise over
 * the world (`w`: about two pictures to a change) and blended where they meet (after Inigo Quilez, "texture
 * repetition", technique 3), and from 10 m on a copy three times as large blended in, so that what is left of a
 * repeat near by is not seen from afar either.  The gradients are the surface's own (`d`: taken where the flow is
 * the same for all pixels), so the copies' seams have no mip-map rims.  A picture of a regular pattern (bricks,
 * pavers, roof tiles – `pattern`) is drawn as it is: shifted copies would cut its joints.
 *
 * `fsPhDetail`: the picture's *detail* – its brightness over its mean (precomputed CPU meanRgb, with fallback to
 * textureLod): 1 on average, so the colour stays the map's (a verge green, a house its own colour), and only the
 * light and dark of the picture is added.  `strength` is an exponent: 1 the picture's own contrast in linear light.
 */
const char* const LOOK_COMMON =
    "float fsPhHash( vec2 p ) { p = fract( p * vec2( 123.34, 456.21 ) ); p += dot( p, p + 45.32 ); return fract( p.x * p.y ); }\n"
    "float fsPhNoise( vec2 p ) {\n"
    "\tvec2 i = floor( p ); vec2 f = fract( p ); f = f * f * ( 3.0 - 2.0 * f );\n"
    "\treturn mix( mix( fsPhHash( i ), fsPhHash( i + vec2( 1.0, 0.0 ) ), f.x ), mix( fsPhHash( i + vec2( 0.0, 1.0 ) ), fsPhHash( i + vec2( 1.0, 1.0 ) ), f.x ), f.y );\n"
    "}\n"
    "vec4 fsPhPair( sampler2D t, vec2 uv, vec2 w, vec2 dx, vec2 dy ) {\n"
    "\tfloat k = fsPhNoise( w ) * 8.0; float i = floor( k );\n"
    "\tfloat f = smoothstep( 0.2, 0.8, fract( k ) );\n"
    "\tif ( f <= 0.001 ) return textureGrad( t, uv + sin( vec2( 3.0, 7.0 ) * i ), dx, dy );\n"
    "\tif ( f >= 0.999 ) return textureGrad( t, uv + sin( vec2( 3.0, 7.0 ) * ( i + 1.0 ) ), dx, dy );\n"
    "\tvec4 a = textureGrad( t, uv + sin( vec2( 3.0, 7.0 ) * i ), dx, dy );\n"
    "\tvec4 b = textureGrad( t, uv + sin( vec2( 3.0, 7.0 ) * ( i + 1.0 ) ), dx, dy );\n"
    "\treturn mix( a, b, f );\n"
    "}\n"
    "vec4 fsPhTex( sampler2D t, vec2 p, float k, float kFar, vec2 w, float far, vec4 d ) {\n"
    "\tvec4 c = fsPhPair( t, p * k, w, d.xy * k, d.zw * k );\n"
    "\tif ( far > 0.001 ) c = mix( c, fsPhPair( t, p * kFar, w * 0.31 + 41.0, d.xy * kFar, d.zw * kFar ), far );\n"
    "\treturn c;\n"
    "}\n"
    "vec4 fsPhFlat( sampler2D t, vec2 p, float k, vec4 d ) { return textureGrad( t, p * k, d.xy * k, d.zw * k ); }\n"
    "float fsPhLum( vec3 c ) { return dot( c, vec3( 0.2126, 0.7152, 0.0722 ) ); }\n"
    "float fsPhMeanLum( sampler2D t, vec3 meanRgb ) {\n"
    "\tfloat m = fsPhLum( meanRgb );\n"
    "\treturn max( m > 0.001 ? m : fsPhLum( textureLod( t, vec2( 0.5 ), 12.0 ).rgb ), 0.02 );\n"
    "}\n"
    "float fsPhDetail( sampler2D t, vec4 s, float strength ) {\n"
    "\treturn pow( max( fsPhLum( s.rgb ), 0.002 ) / max( fsPhLum( textureLod( t, vec2( 0.5 ), 12.0 ).rgb ), 0.02 ), strength );\n"
    "}\n"
    "float fsPhDetail( sampler2D t, vec4 s, float strength, vec3 meanRgb ) {\n"
    "\treturn pow( max( fsPhLum( s.rgb ), 0.002 ) / fsPhMeanLum( t, meanRgb ), strength );\n"
    "}\n"
    "vec3 fsPhWallTint( sampler2D t, vec4 s, float strength, float chromaMix, vec3 meanRgb ) {\n"
    "\tfloat d = fsPhDetail( t, s, strength, meanRgb );\n"
    "\tvec3 m = max( meanRgb, vec3( 0.03 ) );\n"
    "\tvec3 ratio = clamp( s.rgb / m, vec3( 0.58 ), vec3( 1.52 ) );\n"
    "\treturn mix( vec3( d ), mix( vec3( d ), ratio, 0.55 ) * pow( d, 0.45 ), chromaMix );\n"
    "}\n";
/** 3.0.0: High/Medium cheap fast-path — drops 4-tap fsPhTex to 1 tap past ~42m and 1-2 near + 1 far mid-range. */
const char* const LOOK_COMMON_CHEAP =
    "float fsPhHash( vec2 p ) { p = fract( p * vec2( 123.34, 456.21 ) ); p += dot( p, p + 45.32 ); return fract( p.x * p.y ); }\n"
    "float fsPhNoise( vec2 p ) {\n"
    "\tvec2 i = floor( p ); vec2 f = fract( p ); f = f * f * ( 3.0 - 2.0 * f );\n"
    "\treturn mix( mix( fsPhHash( i ), fsPhHash( i + vec2( 1.0, 0.0 ) ), f.x ), mix( fsPhHash( i + vec2( 0.0, 1.0 ) ), fsPhHash( i + vec2( 1.0, 1.0 ) ), f.x ), f.y );\n"
    "}\n"
    "vec4 fsPhPair( sampler2D t, vec2 uv, vec2 w, vec2 dx, vec2 dy ) {\n"
    "\tfloat k = fsPhNoise( w ) * 8.0; float i = floor( k );\n"
    "\tfloat f = smoothstep( 0.2, 0.8, fract( k ) );\n"
    "\tif ( f <= 0.001 ) return textureGrad( t, uv + sin( vec2( 3.0, 7.0 ) * i ), dx, dy );\n"
    "\tif ( f >= 0.999 ) return textureGrad( t, uv + sin( vec2( 3.0, 7.0 ) * ( i + 1.0 ) ), dx, dy );\n"
    "\tvec4 a = textureGrad( t, uv + sin( vec2( 3.0, 7.0 ) * i ), dx, dy );\n"
    "\tvec4 b = textureGrad( t, uv + sin( vec2( 3.0, 7.0 ) * ( i + 1.0 ) ), dx, dy );\n"
    "\treturn mix( a, b, f );\n"
    "}\n"
    "vec4 fsPhTex( sampler2D t, vec2 p, float k, float kFar, vec2 w, float far, vec4 d ) {\n"
    "\tif ( far >= 0.42 ) return textureGrad( t, p * kFar + vec2( 0.37, 0.71 ), d.xy * kFar, d.zw * kFar );\n"
    "\tvec4 c = fsPhPair( t, p * k, w, d.xy * k, d.zw * k );\n"
    "\tif ( far > 0.02 ) c = mix( c, textureGrad( t, p * kFar + vec2( 0.37, 0.71 ), d.xy * kFar, d.zw * kFar ), far );\n"
    "\treturn c;\n"
    "}\n"
    "vec4 fsPhFlat( sampler2D t, vec2 p, float k, vec4 d ) { return textureGrad( t, p * k, d.xy * k, d.zw * k ); }\n"
    "float fsPhLum( vec3 c ) { return dot( c, vec3( 0.2126, 0.7152, 0.0722 ) ); }\n"
    "float fsPhMeanLum( sampler2D t, vec3 meanRgb ) {\n"
    "\tfloat m = fsPhLum( meanRgb );\n"
    "\treturn max( m > 0.001 ? m : fsPhLum( textureLod( t, vec2( 0.5 ), 12.0 ).rgb ), 0.02 );\n"
    "}\n"
    "float fsPhDetail( sampler2D t, vec4 s, float strength ) {\n"
    "\treturn pow( max( fsPhLum( s.rgb ), 0.002 ) / max( fsPhLum( textureLod( t, vec2( 0.5 ), 12.0 ).rgb ), 0.02 ), strength );\n"
    "}\n"
    "float fsPhDetail( sampler2D t, vec4 s, float strength, vec3 meanRgb ) {\n"
    "\treturn pow( max( fsPhLum( s.rgb ), 0.002 ) / fsPhMeanLum( t, meanRgb ), strength );\n"
    "}\n"
    "vec3 fsPhWallTint( sampler2D t, vec4 s, float strength, float chromaMix, vec3 meanRgb ) {\n"
    "\tfloat d = fsPhDetail( t, s, strength, meanRgb );\n"
    "\tvec3 m = max( meanRgb, vec3( 0.03 ) );\n"
    "\tvec3 ratio = clamp( s.rgb / m, vec3( 0.58 ), vec3( 1.52 ) );\n"
    "\treturn mix( vec3( d ), mix( vec3( d ), ratio, 0.55 ) * pow( d, 0.45 ), chromaMix );\n"
    "}\n";
/** Meter-spaced granite kerb joints, gutter contact AO, and subtle chamfer brightening (GM_KERB). */
const char* const LOOK_KERB =
    "float fsPhKerbJoint( vec2 pk, float fk, float dist ) {\n"
    "\tfloat fade = 1.0 - smoothstep( 12.0, 48.0, dist );\n"
    "\tif ( fade <= 0.001 ) return 0.0;\n"
    "\tfloat f = fract( pk.x );\n"
    "\tfloat e = min( f, 1.0 - f );\n"
    "\treturn ( 1.0 - smoothstep( 0.006, max( 0.016, fk * 1.5 ), e ) ) * fade;\n"
    "}\n"
    "float fsPhKerbShade( vec2 pk, float fk, vec3 wp, float dist, float normY, float kerbAo ) {\n"
    "\tfloat joint = fsPhKerbJoint( pk, fk, dist );\n"
    "\tfloat blockVar = 0.94 + 0.12 * fsPhHash( vec2( floor( pk.x ), floor( ( wp.x - wp.z ) * 0.25 ) ) );\n"
    "\tfloat vert = 1.0 - smoothstep( 0.35, 0.65, abs( normY ) );\n"
    "\tfloat footAo = mix( 1.0, 0.56, clamp( kerbAo * kerbAo, 0.0, 1.0 ) * vert );\n"
    "\tfloat bevel = 1.0 + 0.06 * smoothstep( 0.5, 0.95, normY );\n"
    "\treturn blockVar * ( 1.0 - 0.34 * joint ) * footAo * bevel;\n"
    "}\n";
/** Fast base without procedural high-frequency noise/seams for materials already covered by a Poly Haven texture. */
const char* const LOOK_GROUND_BASE =
    "vec3 fsPhGroundBase( float m, vec3 wp, float dist ) {\n"
    "\tfloat mid = 1.0 - smoothstep( 40.0, 220.0, dist );\n"
    "\tfloat patch_ = ( fsNoise( wp.xz * 0.31 ) - 0.5 ) * mid;\n"
    "\tvec3 c;\n"
    "\tif ( m < 0.5 ) c = vec3( 0.325, 0.33, 0.345 ) * ( 1.0 + 0.16 * patch_ );\n"
    "\telse if ( m < 1.5 ) c = vec3( 0.60, 0.60, 0.58 ) * ( 1.0 + 0.10 * patch_ );\n"
    "\telse if ( m < 2.5 ) c = vec3( 0.56, 0.54, 0.52 ) * ( 1.0 + 0.12 * patch_ );\n"
    "\telse if ( m < 3.5 ) c = vec3( 0.43, 0.42, 0.41 ) * ( 1.0 + 0.14 * patch_ );\n"
    "\telse if ( m < 4.5 ) c = vec3( 0.60, 0.57, 0.50 ) * ( 1.0 + 0.15 * patch_ );\n"
    "\telse if ( m < 5.5 ) c = vec3( 0.46, 0.39, 0.29 ) * ( 1.0 + 0.22 * patch_ );\n"
    "\telse if ( m < 6.5 ) c = vec3( 0.36, 0.47, 0.22 ) * ( 1.0 + 0.25 * patch_ );\n"
    "\telse if ( m < 7.5 ) c = vec3( 0.66, 0.65, 0.62 ) * ( 1.0 + 0.08 * patch_ );\n"
    "\telse if ( m < 8.5 ) c = vec3( 0.72, 0.71, 0.69 );\n"
    "\telse if ( m < 9.5 ) c = vec3( 0.40, 0.52, 0.25 ) * ( 1.0 + 0.22 * patch_ );\n"
    "\telse if ( m < 10.5 ) c = vec3( 0.40, 0.40, 0.40 ) * ( 1.0 + 0.20 * patch_ );\n"
    "\telse if ( m < 11.5 ) c = vec3( 0.44, 0.40, 0.37 );\n"
    "\telse if ( m < 12.5 ) c = vec3( 0.62, 0.59, 0.54 ) * ( 1.0 + 0.10 * patch_ );\n"
    "\telse if ( m < 13.5 ) c = vec3( 0.56, 0.30, 0.26 ) * ( 1.0 + 0.12 * patch_ );\n"
    "\telse if ( m < 14.5 ) c = vec3( 0.62, 0.61, 0.58 ) * ( 1.0 + 0.10 * patch_ );\n"
    "\telse c = vec3( 0.93, 0.93, 0.91 );\n"
    "\treturn fsLin( clamp( c, 0.0, 1.0 ) );\n"
    "}\n";

/** "the material is one of these" for a flat float */
std::string matIs(uint32_t mats) {
  std::string c;
  for (int m = 0; m < 32; m++)
    if ((mats >> m) & 1u) c += (c.empty() ? "" : " || ") + std::string("abs( m - ") + std::to_string(m) + ".0 ) < 0.5";
  return c.empty() ? "false" : c;
}

/**
 * A picture's sample as GLSL: `p` the surface's place in metres (`perTile`: laid so that a whole number of pictures
 * lies on a tile's side), `w` the world's place in metres (for the copies' noise), `d` p's gradients.
 */
std::string sampleOf(const std::string& tex, const TileLook::Slot& s, const std::string& p, const std::string& w, bool perTile) {
  const double metres = std::max(0.05, s.metres);
  const double k = perTile ? perMetre(metres) : 1 / metres;
  if (s.pattern) return "fsPhFlat( " + tex + ", " + p + ", " + num(k) + ", d )";
  // (the large copy: about 3.3 pictures in one – on the ground a whole number of them on a tile's side too)
  const double kFar = perTile ? std::max(1.0, std::round(TILE / (metres * 3.3))) / TILE : 1 / (metres * 3.3);
  return "fsPhTex( " + tex + ", " + p + ", " + num(k) + ", " + num(kFar) + ", " + w + " * " + num(0.45 / metres) + ", far, d )";
}

// --- 2.6.x lane look (look-1): the look's light ---
/**
 * (look-1) The stock materials are Lambert's: light that falls on them is spread evenly, nothing shines, nothing is
 * shaded but by the sun's shadow – a photographed texture then looks printed on.  With the look on, the ground's,
 * the terrain's and the buildings' shaders light the surface as a modern game does (the stock shaders stay, with
 * their season, wetness and snow – only the light's equations are others):
 *  - **specular light** (GGX, Smith, Schlick – as three.js's MeshStandardMaterial) from the sun and every lamp, with
 *    a **roughness** per material (dry asphalt 0.74, setts 0.6, paving 0.8, grass 0.95, plaster 0.88, roof tiles 0.58,
 *    metal roofs 0.42, window glass 0.05), rougher in the texture's dark joints and cracks; a wet road is smooth
 *    (0.3, puddles 0.07): the sun and the lamps shine in it;
 *  - **the sky reflected** (Karis's approximation of the split-sum's lookup, so no cube map is needed): the sky's own
 *    colours from the game's Sky (night and weather reach in), blurred to their mean as the surface gets rough –
 *    windows show the sky, wet roads the horizon;
 *  - **ambient occlusion**: the ground near houses (`fsPhAoGround`: a map of the houses' footprints round the camera,
 *    blurred – TileManager::lookAo), the walls' foot and under the eaves; it takes away the sky's light (fully) and a
 *    little of the sun's;
 *  - **normal maps** on the ground (as 2.6 had them) and on walls and roofs (a tangent frame from the screen's
 *    derivatives – the walls' meshes have no tangents);
 *  - **fog that fits the sky**: brighter towards the sun as the sky is there, and a little haze from nearer on.
 */
const char* const LOOK_GLOBALS =
    "float fsPhRough = 1.0;\nfloat fsPhF0 = 0.04;\nfloat fsPhAo = 1.0;\nfloat fsPhGrain = 1.0;\n"
    "uniform vec3 fsPhSunDir;\nuniform vec3 fsPhZenith;\nuniform vec3 fsPhHorizon;\nuniform vec3 fsPhSunCol;\n";
/** Extra building-only global for dusk/night warm interior window glow. */
const char* const LOOK_BLDG_EMIT_GLOBAL = "vec3 fsPhWinEmit = vec3( 0.0 );\n";
const char* const LOOK_AO =
    "uniform sampler2D fsPhAoMap;\nuniform vec4 fsPhAoAt;\n"
    "float fsPhAoGround( vec3 wp ) {\n"
    "\tvec2 uv = ( wp.xz - fsPhAoAt.xy ) * fsPhAoAt.z;\n"
    "\tvec2 e = min( uv, 1.0 - uv );\n"
    "\tfloat inside = fsPhAoAt.w * smoothstep( 0.0, 0.08, min( e.x, e.y ) );\n"
    "\tif ( inside <= 0.0 ) return 1.0;\n"
    "\treturn 1.0 - 0.8 * texture( fsPhAoMap, uv ).r * inside;\n"
    "}\n";
const char* const LOOK_LIGHT =
    "void RE_Direct_FsPh( const in IncidentLight directLight, const in vec3 geometryPosition, const in vec3 geometryNormal, const in vec3 geometryViewDir, const in vec3 geometryClearcoatNormal, const in LambertMaterial material, inout ReflectedLight reflectedLight ) {\n"
    "\tfloat dotNL = saturate( dot( geometryNormal, directLight.direction ) );\n"
    "\tvec3 irradiance = dotNL * directLight.color;\n"
    "\treflectedLight.directDiffuse += irradiance * BRDF_Lambert( material.diffuseColor ) * mix( 1.0, fsPhAo, 0.4 );\n"
    "\tvec3 h = normalize( directLight.direction + geometryViewDir );\n"
    "\tfloat a = max( fsPhRough * fsPhRough, 0.003 );\n"
    "\tfloat a2 = a * a;\n"
    "\tfloat nh = saturate( dot( geometryNormal, h ) );\n"
    "\tfloat nv = saturate( dot( geometryNormal, geometryViewDir ) ) + 1e-4;\n"
    "\tfloat dd = nh * nh * ( a2 - 1.0 ) + 1.0;\n"
    "\tfloat k = a * 0.5;\n"
    "\tfloat vis = 0.25 / ( ( dotNL * ( 1.0 - k ) + k ) * ( nv * ( 1.0 - k ) + k ) );\n"
    "\tfloat f = fsPhF0 + ( 1.0 - fsPhF0 ) * pow( 1.0 - saturate( dot( geometryViewDir, h ) ), 5.0 );\n"
    "\treflectedLight.directSpecular += irradiance * min( f * a2 / ( PI * dd * dd ) * vis, 40.0 ) * fsPhAo;\n"
    "}\n"
    "#undef RE_Direct\n#define RE_Direct RE_Direct_FsPh\n"
    "void RE_IndirectDiffuse_FsPh( const in vec3 irradiance, const in vec3 geometryPosition, const in vec3 geometryNormal, const in vec3 geometryViewDir, const in vec3 geometryClearcoatNormal, const in LambertMaterial material, inout ReflectedLight reflectedLight ) {\n"
    "\treflectedLight.indirectDiffuse += irradiance * BRDF_Lambert( material.diffuseColor ) * fsPhAo;\n"
    "}\n"
    "#undef RE_IndirectDiffuse\n#define RE_IndirectDiffuse RE_IndirectDiffuse_FsPh\n"
    "vec3 fsPhSky( vec3 r ) {\n"
    "\tvec3 sky = mix( fsPhHorizon, fsPhZenith, smoothstep( 0.0, 0.55, r.y ) );\n"
    "\treturn mix( fsPhHorizon * 0.32, sky, smoothstep( -0.1, 0.03, r.y ) );\n"
    "}\n"
    "vec3 fsPhIndirectSpecular( vec3 n, vec3 v ) {\n"
    "\tif ( fsPhRough > 0.88 && fsPhF0 < 0.05 ) return vec3( 0.0 );\n"
    "\tvec3 r = inverseTransformDirection( reflect( - v, n ), viewMatrix );\n"
    "\tfloat nv = saturate( dot( n, v ) );\n"
    "\tvec4 q = fsPhRough * vec4( - 1.0, - 0.0275, - 0.572, 0.022 ) + vec4( 1.0, 0.0425, 1.04, - 0.04 );\n"
    "\tfloat a004 = min( q.x * q.x, exp2( - 9.28 * nv ) ) * q.x + q.y;\n"
    "\tvec2 ab = vec2( - 1.04, 1.04 ) * a004 + q.zw;\n"
    "\tvec3 env = mix( fsPhSky( r ), ( fsPhHorizon + fsPhZenith ) * 0.4, fsPhRough * fsPhRough );\n"
    "\treturn env * ( fsPhF0 * ab.x + ab.y ) * fsPhAo;\n"
    "}\n";
const char* const LOOK_OUTGOING_STOCK = "vec3 outgoingLight = reflectedLight.directDiffuse + reflectedLight.indirectDiffuse + totalEmissiveRadiance;";
const char* const LOOK_OUTGOING =
    "reflectedLight.indirectSpecular += fsPhIndirectSpecular( geometryNormal, geometryViewDir );\n"
    "\tvec3 outgoingLight = reflectedLight.directDiffuse + reflectedLight.indirectDiffuse + reflectedLight.directSpecular + reflectedLight.indirectSpecular + totalEmissiveRadiance;";
/** Building outgoing light with architectural Fresnel sky reflection, horizon band, sun glint, and dusk window glow. */
const char* const LOOK_OUTGOING_BLDG =
    "reflectedLight.indirectSpecular += fsPhIndirectSpecular( geometryNormal, geometryViewDir );\n"
    "\tvec3 outgoingLight = reflectedLight.directDiffuse + reflectedLight.indirectDiffuse + reflectedLight.directSpecular + reflectedLight.indirectSpecular + totalEmissiveRadiance;\n"
    "\tif ( fsGlass > 0.01 ) {\n"
    "\t\tvec3 rW = inverseTransformDirection( reflect( - geometryViewDir, geometryNormal ), viewMatrix );\n"
    "\t\tfloat nvG = saturate( dot( geometryNormal, geometryViewDir ) );\n"
    "\t\tfloat fresnel = 0.24 + 0.76 * pow( 1.0 - nvG, 3.0 );\n"
    "\t\tfloat dayG = smoothstep( - 0.08, 0.18, fsPhSunDir.y );\n"
    "\t\tvec3 skyUp = mix( fsPhHorizon * 1.15, fsPhZenith * 0.98, smoothstep( 0.0, 0.50, max( rW.y, 0.0 ) ) );\n"
    "\t\tfloat horBand = exp( - abs( rW.y - 0.025 ) * 14.0 );\n"
    "\t\tskyUp += fsPhHorizon * horBand * 0.30;\n"
    "\t\tfloat cloudHint = smoothstep( 0.46, 0.80, fsPhNoise( rW.xz / ( max( rW.y, 0.08 ) + 0.16 ) * 1.35 ) ) * smoothstep( 0.02, 0.26, rW.y );\n"
    "\t\tskyUp = mix( skyUp, mix( fsPhHorizon, vec3( 1.0 ), 0.38 ) * max( dayG, 0.12 ), cloudHint * 0.40 );\n"
    "\t\tvec3 streetBounce = mix( fsPhHorizon * 0.24, fsPhHorizon * 0.42, smoothstep( - 0.45, 0.02, rW.y ) );\n"
    "\t\tvec3 glassEnv = mix( streetBounce, skyUp, smoothstep( - 0.04, 0.04, rW.y ) );\n"
    "\t\tfloat sunGlint = pow( max( dot( rW, fsPhSunDir ), 0.0 ), 44.0 ) * dayG;\n"
    "\t\tglassEnv += fsPhSunCol * sunGlint * 1.75;\n"
    "\t\tvec3 glassLit = mix( outgoingLight * 0.52, glassEnv, fresnel );\n"
    "\t\toutgoingLight = mix( outgoingLight, glassLit, fsGlass );\n"
    "\t}\n"
    "\toutgoingLight += fsPhWinEmit;";
/** Facade detail (fdet) outgoing light with architectural Fresnel sky reflection on measured glass panes. */
const char* const LOOK_OUTGOING_DETAIL =
    "reflectedLight.indirectSpecular += fsPhIndirectSpecular( geometryNormal, geometryViewDir );\n"
    "\tvec3 outgoingLight = reflectedLight.directDiffuse + reflectedLight.indirectDiffuse + reflectedLight.directSpecular + reflectedLight.indirectSpecular + totalEmissiveRadiance;\n"
    "\tif ( fsPhDetGlass > 0.01 ) {\n"
    "\t\tvec3 rW = inverseTransformDirection( reflect( - geometryViewDir, geometryNormal ), viewMatrix );\n"
    "\t\tfloat nvG = saturate( dot( geometryNormal, geometryViewDir ) );\n"
    "\t\tfloat fresnel = 0.14 + 0.86 * pow( 1.0 - nvG, 3.8 );\n"
    "\t\tfloat dayG = smoothstep( - 0.08, 0.18, fsPhSunDir.y );\n"
    "\t\tvec3 skyUp = mix( fsPhHorizon * 1.12, fsPhZenith * 0.95, smoothstep( 0.0, 0.50, max( rW.y, 0.0 ) ) );\n"
    "\t\tfloat horBand = exp( - abs( rW.y - 0.025 ) * 14.0 );\n"
    "\t\tskyUp += fsPhHorizon * horBand * 0.28;\n"
    "\t\tvec3 streetBounce = mix( fsPhHorizon * 0.20, fsPhHorizon * 0.38, smoothstep( - 0.45, 0.02, rW.y ) );\n"
    "\t\tvec3 glassEnv = mix( streetBounce, skyUp, smoothstep( - 0.04, 0.04, rW.y ) );\n"
    "\t\tfloat sunGlint = pow( max( dot( rW, fsPhSunDir ), 0.0 ), 48.0 ) * dayG;\n"
    "\t\tglassEnv += fsPhSunCol * sunGlint * 1.65;\n"
    "\t\tvec3 glassLit = mix( outgoingLight * 0.65, glassEnv, fresnel ) + fsPhDetEmit;\n"
    "\t\toutgoingLight = mix( outgoingLight, glassLit, fsPhDetGlass );\n"
    "\t}";
/** Upgraded procedural facade windows: recessed reveal, bright sill, white/anthracite frames, curtains, Rolladen slats, dusk glow. */
const char* const LOOK_FACADE_WINDOW_STOCK =
    "      // frame\n"
    "      vec2 e = min(q - lo, lo + win - q);\n"
    "      float frame = (1.0 - smoothstep(0.03, 0.07, min(e.x, e.y))) * w * fine;\n"
    "      float mullion = (1.0 - smoothstep(0.015, 0.035, abs(q.x - (lo.x + win.x * 0.5)))) * w * fine;\n"
    "      vec3 glassCol = mix(vec3(0.10, 0.14, 0.19), vec3(0.32, 0.42, 0.52), 0.35 + 0.5 * rnd);\n"
    "      c = mix(c, glassCol, w);\n"
    "      c = mix(c, vec3(0.88, 0.88, 0.86), max(frame, mullion * 0.8));\n"
    "      c = mix(c, base * 0.45 + vec3(0.12, 0.09, 0.06), door * mid);\n"
    "      glass = w * (1.0 - max(frame, mullion));";
const char* const LOOK_FACADE_WINDOW_PBR =
    "      // recessed architectural window: sill, lintel reveal, floor cornice, frame, interior depth, curtains, Rolladen slats & dusk glow\n"
    "      float bSeed = fsHash(vec2(L * 1.37 + H * 2.91, dot(base, vec3(19.3, 37.7, 53.1))));\n"
    "      float rnd2 = fsHash(id * 1.73 + floor(wp.xz * 0.09) + vec2(17.3, 9.1));\n"
    "      float frameVis = max(fine, mid * 0.58);\n"
    "      // subtle floor-slab shadow seam & eave cornice so distant multi-storey German buildings read crisply\n"
    "      float slabBand = (1.0 - smoothstep(0.0, 0.11, min(q.y, cs.y - q.y))) * step(0.5, id.y) * below * mid;\n"
    "      float eaveShadow = smoothstep(H - 0.55, H - 0.04, uvd.y) * below * mid;\n"
    "      c *= 1.0 - slabBand * 0.075 - eaveShadow * 0.16;\n"
    "      vec2 puv = clamp((q - lo) / max(win, vec2(0.01)), 0.0, 1.0);\n"
    "      float hasDoor = step(id.y, 0.5) * step(0.82, rnd) * house;\n"
    "      float cellWin = below * mid * (1.0 - hasDoor);\n"
    "      float sillX = step(lo.x - 0.07, q.x) * step(q.x, lo.x + win.x + 0.07);\n"
    "      float sill = sillX * step(lo.y - 0.085, q.y) * step(q.y, lo.y + 0.012) * cellWin * frameVis;\n"
    "      float sillHi = smoothstep(lo.y - 0.045, lo.y + 0.005, q.y);\n"
    "      vec3 sillCol = mix(vec3(0.64, 0.63, 0.60), vec3(0.94, 0.93, 0.90), sillHi);\n"
    "      float sillShad = sillX * smoothstep(lo.y - 0.17, lo.y - 0.085, q.y) * step(q.y, lo.y - 0.085) * cellWin * frameVis;\n"
    "      float lintel = step(lo.x - 0.03, q.x) * step(q.x, lo.x + win.x + 0.03) * step(lo.y + win.y, q.y) * (1.0 - smoothstep(lo.y + win.y, lo.y + win.y + 0.07, q.y)) * cellWin * frameVis;\n"
    "      float sideRev = step(lo.y, q.y) * step(q.y, lo.y + win.y) * max(step(lo.x - 0.045, q.x) * step(q.x, lo.x) * smoothstep(lo.x - 0.045, lo.x, q.x), step(lo.x + win.x, q.x) * step(q.x, lo.x + win.x + 0.045) * (1.0 - smoothstep(lo.x + win.x, lo.x + win.x + 0.045, q.x))) * cellWin * frameVis;\n"
    "      c *= 1.0 - (sillShad * 0.28 + lintel * 0.24 + sideRev * 0.20);\n"
    "      c = mix(c, sillCol, sill);\n"
    "      vec2 e = min(q - lo, lo + win - q);\n"
    "      float frame = (1.0 - smoothstep(0.038, 0.082, min(e.x, e.y))) * w * frameVis;\n"
    "      float outerEdge = (1.0 - smoothstep(0.005, 0.022, min(e.x, e.y))) * w * frameVis;\n"
    "      float mullion = (1.0 - smoothstep(0.018, 0.042, abs(q.x - (lo.x + win.x * 0.5)))) * w * frameVis;\n"
    "      float transom = step(1.25, win.y) * step(0.28, bSeed) * step(bSeed, 0.78) * (1.0 - smoothstep(0.016, 0.036, abs(puv.y - 0.68))) * w * frameVis;\n"
    "      float frameMask = clamp(max(frame, max(mullion * 0.95, transom * 0.90)), 0.0, 1.0);\n"
    "      float darkFrame = clamp(step(0.62, bSeed) * house + (1.0 - house) * step(0.35, bSeed), 0.0, 1.0);\n"
    "      vec3 frameBase = mix(vec3(0.95, 0.95, 0.93), vec3(0.20, 0.22, 0.25), darkFrame);\n"
    "      vec3 frameCol = frameBase * mix(0.84, 1.05, smoothstep(0.15, 0.85, (1.0 - puv.y) * 0.65 + puv.x * 0.35));\n"
    "      frameCol *= 1.0 - 0.32 * outerEdge;\n"
    "      float innerReveal = max(smoothstep(0.82, 0.98, puv.y), 1.0 - smoothstep(0.02, 0.14, puv.x));\n"
    "      vec3 roomWall = mix(vec3(0.16, 0.19, 0.23), vec3(0.30, 0.28, 0.24), rnd2);\n"
    "      vec3 interior = mix(vec3(0.11, 0.135, 0.17), roomWall, smoothstep(0.08, 0.44, puv.y));\n"
    "      interior = mix(interior, vec3(0.09, 0.115, 0.155), smoothstep(0.68, 0.94, puv.y));\n"
    "      interior *= mix(1.0, 0.56, innerReveal * frameVis);\n"
    "      float hasCurtain = house * step(0.22, rnd) * step(rnd, 0.58);\n"
    "      float curtain = hasCurtain * smoothstep(0.26, 0.03, min(puv.x, 1.0 - puv.x)) * (0.86 + 0.14 * sin(puv.x * 46.0 + rnd * 11.0)) * frameVis;\n"
    "      interior = mix(interior, vec3(0.76, 0.74, 0.69) * mix(0.78, 1.0, puv.y), curtain * 0.68);\n"
    "      float hasRoll = house * step(0.74, rnd2);\n"
    "      float rollDrop = mix(0.26, 0.64, fract(rnd * 7.31));\n"
    "      float rollArea = hasRoll * step(1.0 - rollDrop, puv.y) * w;\n"
    "      float slatF = fract(q.y / 0.046);\n"
    "      float slatShade = (0.80 + 0.20 * smoothstep(0.12, 0.48, slatF)) * (0.64 + 0.36 * smoothstep(0.0, 0.15, slatF));\n"
    "      float rollBar = 1.0 - smoothstep(0.0, 0.04, abs(puv.y - (1.0 - rollDrop)));\n"
    "      vec3 rollCol = mix(vec3(0.80, 0.79, 0.75), vec3(0.26, 0.28, 0.31), darkFrame) * mix(slatShade, 1.06, rollBar * 0.65);\n"
    "      vec3 paneCol = mix(interior, rollCol, rollArea * frameVis);\n"
    "      c = mix(c, paneCol, w);\n"
    "      c = mix(c, frameCol, frameMask);\n"
    "      c = mix(c, (base * 0.42 + vec3(0.12, 0.09, 0.06)) * (0.88 + 0.12 * smoothstep(0.08, 0.18, abs(q.x - cs.x * 0.5))), door * mid);\n"
    "      float openPane = w * (1.0 - frameMask) * (1.0 - hasDoor);\n"
    "      glass = openPane * (1.0 - rollArea * frameVis) * (1.0 - curtain * 0.28);\n"
    "      float dusk = smoothstep(0.07, -0.05, fsPhSunDir.y);\n"
    "      float rOcc = fract(rnd * 13.7 + rnd2 * 5.3 + bSeed * 2.7);\n"
    "      float rCol = fract(rnd * 7.13 + rnd2 * 11.9);\n"
    "      float rBri = fract(rnd * 3.91 + rnd2 * 17.3);\n"
    "      float litRoom = step(0.54, rOcc);\n"
    "      vec3 lampCol = rCol < 0.46 ? mix(vec3(1.0, 0.48, 0.12), vec3(1.0, 0.60, 0.21), rCol / 0.46)\n"
    "                   : (rCol < 0.78 ? mix(vec3(1.0, 0.66, 0.28), vec3(1.0, 0.78, 0.44), (rCol - 0.46) / 0.32)\n"
    "                   : (rCol < 0.92 ? vec3(0.96, 0.86, 0.64) : vec3(0.32, 0.56, 1.0)));\n"
    "      float tvDim = rCol >= 0.92 ? 0.48 : 1.0;\n"
    "      float ceilGrad = mix(0.50, 1.08, smoothstep(0.06, 0.82, puv.y)) * (1.0 - 0.28 * smoothstep(0.84, 0.99, puv.y));\n"
    "      float bedside = step(0.84, rBri);\n"
    "      float vertDepth = mix(ceilGrad, mix(0.94, 0.38, smoothstep(0.15, 0.88, puv.y)) * 0.65, bedside);\n"
    "      float sideDepth = 0.66 + 0.34 * smoothstep(0.0, 0.14, min(puv.x, 1.0 - puv.x));\n"
    "      float roomGrad = 0.86 + 0.14 * sin(puv.x * 5.4 + rnd2 * 6.283);\n"
    "      float rollSlit = 0.03 + 0.10 * (1.0 - smoothstep(0.0, 0.14, slatF));\n"
    "      float drapeBlock = 1.0 - 0.58 * curtain;\n"
    "      float roomBri = mix(0.38, 0.74, rBri) * tvDim;\n"
    "      float glowK = openPane * dusk * litRoom * mix(1.0, rollSlit, rollArea * frameVis) * vertDepth * sideDepth * drapeBlock * roomGrad;\n"
    "      fsPhWinEmit = lampCol * (glowK * roomBri);";
/** Photorealistic THA-7 4x2 window atlas shader for procedural buildings (High/Ultra/No Mercy). */
const char* const LOOK_FACADE_WINDOW_ATLAS =
    "      // THA-7 photorealistic 4x2 window atlas: recessed reveal, aluminum sill, deterministic 8-variant cell pick & glass-only dusk glow\n"
    "      float bHash = vFsBldgHash > 0.002 ? vFsBldgHash : fsHash(vec2(L * 1.37 + H * 2.91, dot(base, vec3(19.3, 37.7, 53.1))));\n"
    "      float bSeed = fsHash(vec2(bHash * 97.3 + L * 0.37, H * 1.13 + dot(base, vec3(11.3, 23.7, 31.1))));\n"
    "      float rnd2 = fsHash(id * 1.73 + vec2(bHash * 53.7, bSeed * 29.3) + vec2(17.3, 9.1));\n"
    "      float varRnd = fsHash(vec2(id.x * 3.17 + bHash * 113.7, id.y * 7.31 + bHash * 41.9));\n"
    "      float frameVis = max(fine, mid * 0.58);\n"
    "      // Floor-slab shadow band & eave cornice so multi-storey buildings read crisply at every range\n"
    "      float slabBand = (1.0 - smoothstep(0.0, 0.11, min(q.y, cs.y - q.y))) * step(0.5, id.y) * below * mid;\n"
    "      float eaveShadow = smoothstep(H - 0.55, H - 0.04, uvd.y) * below * mid;\n"
    "      c *= 1.0 - slabBand * 0.075 - eaveShadow * 0.16;\n"
    "      vec2 puv = clamp((q - lo) / max(win, vec2(0.01)), 0.0, 1.0);\n"
    "      float hasDoor = step(id.y, 0.5) * step(0.82, rnd) * house;\n"
    "      float cellWin = below * mid * (1.0 - hasDoor);\n"
    "      // Recessed masonry reveal shadow + projecting aluminum sill (Fensterbank) around every window\n"
    "      float sillX = step(lo.x - 0.065, q.x) * step(q.x, lo.x + win.x + 0.065);\n"
    "      float sill = sillX * step(lo.y - 0.080, q.y) * step(q.y, lo.y + 0.010) * cellWin * frameVis;\n"
    "      float sillHi = smoothstep(lo.y - 0.045, lo.y + 0.005, q.y);\n"
    "      vec3 sillCol = mix(vec3(0.60, 0.62, 0.64), vec3(0.86, 0.88, 0.89), sillHi);\n"
    "      float sillShad = sillX * smoothstep(lo.y - 0.165, lo.y - 0.080, q.y) * step(q.y, lo.y - 0.080) * cellWin * frameVis;\n"
    "      float lintel = step(lo.x - 0.03, q.x) * step(q.x, lo.x + win.x + 0.03) * step(lo.y + win.y, q.y) * (1.0 - smoothstep(lo.y + win.y, lo.y + win.y + 0.075, q.y)) * cellWin * frameVis;\n"
    "      float sideRev = step(lo.y, q.y) * step(q.y, lo.y + win.y) * max(step(lo.x - 0.050, q.x) * step(q.x, lo.x) * smoothstep(lo.x - 0.050, lo.x, q.x), step(lo.x + win.x, q.x) * step(q.x, lo.x + win.x + 0.050) * (1.0 - smoothstep(lo.x + win.x, lo.x + win.x + 0.050, q.x))) * cellWin * frameVis;\n"
    "      c *= 1.0 - (sillShad * 0.30 + lintel * 0.28 + sideRev * 0.24);\n"
    "      c = mix(c, sillCol, sill);\n"
    "      // Deterministic 8-cell selection from 4x2 THA-7 atlas (row 0 top: 2pane, 3pane, rollladen, bath; row 1 bot: warm2, balcony, mirror3, blinds)\n"
    "      float winCol = 0.0;\n"
    "      float winRow = 0.0;\n"
    "      if (house > 0.5) {\n"
    "        if (varRnd < 0.23) { winCol = 0.0; winRow = 0.0; }\n"
    "        else if (varRnd < 0.45) { winCol = 0.0; winRow = 1.0; }\n"
    "        else if (varRnd < 0.60) { winCol = 1.0; winRow = 0.0; }\n"
    "        else if (varRnd < 0.73) { winCol = 2.0; winRow = 1.0; }\n"
    "        else if (varRnd < 0.85) { winCol = 2.0; winRow = 0.0; }\n"
    "        else if (varRnd < 0.92) { winCol = 3.0; winRow = 1.0; }\n"
    "        else if (varRnd < 0.96) { winCol = 1.0; winRow = 1.0; }\n"
    "        else { winCol = 3.0; winRow = 0.0; }\n"
    "      } else {\n"
    "        if (varRnd < 0.24) { winCol = 3.0; winRow = 1.0; }\n"
    "        else if (varRnd < 0.46) { winCol = 2.0; winRow = 1.0; }\n"
    "        else if (varRnd < 0.64) { winCol = 1.0; winRow = 0.0; }\n"
    "        else if (varRnd < 0.78) { winCol = 0.0; winRow = 0.0; }\n"
    "        else if (varRnd < 0.88) { winCol = 0.0; winRow = 1.0; }\n"
    "        else if (varRnd < 0.94) { winCol = 2.0; winRow = 0.0; }\n"
    "        else if (varRnd < 0.98) { winCol = 1.0; winRow = 1.0; }\n"
    "        else { winCol = 3.0; winRow = 0.0; }\n"
    "      }\n"
    "      vec2 winScale = vec2(0.25, 0.5) / max(win, vec2(0.15));\n"
    "      vec2 dWinX = dFdx(uvd.xy) * winScale;\n"
    "      vec2 dWinY = dFdy(uvd.xy) * winScale;\n"
    "      vec2 innerPuv = mix(vec2(0.008), vec2(0.992), puv);\n"
    "      vec2 atlasUv = vec2(winCol * 0.25, (1.0 - winRow) * 0.5) + innerPuv * vec2(0.25, 0.5);\n"
    "      vec3 atlasLin = textureGrad(uWinAtlas, atlasUv, dWinX, dWinY).rgb;\n"
    "      vec3 atlasSrgb = pow(max(atlasLin, vec3(0.0)), vec3(0.454545));\n"
    "      float glassMask = textureGrad(uWinMask, atlasUv, dWinX, dWinY).r;\n"
    "      // Subtle 3D reveal contact shadow cast onto top/left edge of the recessed PVC frame\n"
    "      float revTop = 1.0 - smoothstep(0.84, 1.0, puv.y) * 0.22;\n"
    "      float revLeft = 1.0 - (1.0 - smoothstep(0.0, 0.09, puv.x)) * 0.14;\n"
    "      atlasSrgb *= revTop * revLeft;\n"
    "      // Keep German white PVC on residential houses; allow dark-anthracite frames on ~45% of commercial facades\n"
    "      float darkFrame = (1.0 - house) * step(0.55, bSeed);\n"
    "      vec3 winColSrgb = mix(atlasSrgb, atlasSrgb * vec3(0.32, 0.34, 0.38), darkFrame * (1.0 - glassMask) * 0.72);\n"
    "      float dusk = smoothstep(0.07, -0.05, fsPhSunDir.y);\n"
    "      // Suppress daytime sky reflection baked into atlas glass at dusk/night so unlit rooms read as deep dark glass\n"
    "      winColSrgb = mix(winColSrgb, winColSrgb * 0.24, glassMask * dusk);\n"
    "      c = mix(c, winColSrgb, w);\n"
    "      c = mix(c, (base * 0.42 + vec3(0.12, 0.09, 0.06)) * (0.88 + 0.12 * smoothstep(0.08, 0.18, abs(q.x - cs.x * 0.5))), door * mid);\n"
    "      float openPane = w * (1.0 - hasDoor) * glassMask;\n"
    "      // Dynamic Fresnel sky reflection strictly on glass panes (frames, sills & Rollladen slats stay non-glass)\n"
    "      glass = openPane * frameVis * 0.72;\n"
    "      // Realistic dusk/night interior room lighting strictly gated by uWinMask (frames/sills/Rollladen = 0)\n"
    "      float rOcc = fract(rnd * 13.7 + rnd2 * 5.3 + bSeed * 2.7);\n"
    "      float rCol = fract(rnd * 7.13 + rnd2 * 11.9);\n"
    "      float rBri = fract(rnd * 3.91 + rnd2 * 17.3);\n"
    "      float litRoom = step(0.56, rOcc);\n"
    "      vec3 lampCol = rCol < 0.44 ? mix(vec3(1.0, 0.66, 0.30), vec3(1.0, 0.76, 0.44), rCol / 0.44)\n"
    "                   : (rCol < 0.78 ? mix(vec3(1.0, 0.80, 0.50), vec3(0.96, 0.90, 0.76), (rCol - 0.44) / 0.34)\n"
    "                   : (rCol < 0.92 ? vec3(0.94, 0.93, 0.86) : vec3(0.52, 0.72, 1.0)));\n"
    "      float tvDim = rCol >= 0.92 ? 0.52 : 1.0;\n"
    "      float ceilGrad = mix(0.50, 1.08, smoothstep(0.06, 0.82, puv.y)) * (1.0 - 0.28 * smoothstep(0.84, 0.99, puv.y));\n"
    "      float bedside = step(0.84, rBri);\n"
    "      float vertDepth = mix(ceilGrad, mix(0.94, 0.38, smoothstep(0.15, 0.88, puv.y)) * 0.65, bedside);\n"
    "      float sideDepth = 0.66 + 0.34 * smoothstep(0.0, 0.14, min(puv.x, 1.0 - puv.x));\n"
    "      float roomGrad = 0.86 + 0.14 * sin(puv.x * 5.4 + rnd2 * 6.283);\n"
    "      float texDetail = mix(0.62, 1.08, smoothstep(0.03, 0.38, fsPhLum(atlasLin)));\n"
    "      float roomBri = mix(0.38, 0.74, rBri) * tvDim;\n"
    "      float glowK = openPane * dusk * litRoom * vertDepth * sideDepth * roomGrad * texDetail;\n"
    "      fsPhWinEmit = lampCol * (glowK * roomBri);";
/** the fog: as the stock one, towards the sun as bright as the sky is there (render/sky.cpp), and a little haze nearer by */
const char* const LOOK_FOG =
    "#ifdef USE_FOG\n"
    "\t#ifdef FOG_EXP2\n"
    "\t\tfloat fogFactor = 1.0 - exp( - fogDensity * fogDensity * vFogDepth * vFogDepth );\n"
    "\t#else\n"
    "\t\tfloat fogFactor = smoothstep( fogNear, fogFar, vFogDepth );\n"
    "\t#endif\n"
    "\tfogFactor = max( fogFactor, ( 1.0 - exp( - vFogDepth * 0.0006 ) ) * 0.3 );\n"
    "\tfloat fsPhS = max( dot( normalize( vFsWorld - cameraPosition ), fsPhSunDir ), 0.0 );\n"
    "\tvec3 fsPhFog = fogColor + fsPhSunCol * ( pow( fsPhS, 4.0 ) * 0.06 + pow( fsPhS, 24.0 ) * 0.22 ) * 0.8;\n"
    "\tgl_FragColor.rgb = mix( gl_FragColor.rgb, fsPhFog, fogFactor );\n"
    "#endif\n";
/** the ground's roughness per material (GroundMat), its wetness, its shade near houses */
const char* const LOOK_GROUND_LIGHT =
    "bool fsPhIs( float m, float k ) { return abs( m - k ) < 0.5; }\n"
    "void fsPhGroundLight( float m, vec3 wp, float wet, float puddle ) {\n"
    "\tfloat hard = 1.0;\n"
    "\tfloat r = 0.95;\n"
    "\tif ( m < 0.5 || fsPhIs( m, 10.0 ) || fsPhIs( m, 13.0 ) ) r = 0.74;\n"
    "\telse if ( fsPhIs( m, 3.0 ) ) r = 0.6;\n"
    "\telse if ( m < 2.5 || fsPhIs( m, 7.0 ) || fsPhIs( m, 8.0 ) || fsPhIs( m, 12.0 ) || fsPhIs( m, 14.0 ) ) r = 0.8;\n"
    "\telse hard = 0.0;\n"
    "\tr = clamp( r + ( 1.0 - clamp( fsPhGrain, 0.0, 2.0 ) ) * 0.3, 0.3, 1.0 );\n"
    "\tr = mix( r, mix( 0.3, 0.07, puddle ), wet * hard );\n"
    "\tr = mix( r, 0.7, wet * ( 1.0 - hard ) * 0.5 );\n"
    "\tfsPhRough = r;\n"
    "\tfsPhF0 = 0.04;\n"
    "\tfsPhAo = fsPhAoGround( wp );\n"
    "}\n";
/** the walls' and roofs' roughness (by their style, as fsFacade draws them; glass smooth), the shade at a wall's foot and under its eaves */
const char* const LOOK_WALL_LIGHT =
    "void fsPhWallLight( float style, vec4 uvd, float glass, inout vec3 col ) {\n"
    "\tstyle -= 16.0 * step( 15.5, style );\n"
    "\tfloat r = 0.88;\n"
    "\tfloat f0 = 0.04;\n"
    "\tfloat ao = 1.0;\n"
    "\tif ( style > 9.5 ) { r = 0.42; f0 = 0.25; col *= 0.72; }\n"
    "\telse if ( style > 8.5 ) r = 0.9;\n"
    "\telse if ( style > 7.5 ) r = 0.58;\n"
    "\telse {\n"
    "\t\tif ( style > 5.5 && style < 6.5 ) r = 0.82;\n"
    "\t\tfloat H = max( uvd.w, 0.1 );\n"
    // (the map's walls reach 1.6 m below their foot, v running 0 … H from there to the eaves: the height above the foot)
    "\t\tfloat above = ( uvd.y - 1.6 * H / ( H + 1.6 ) ) * ( H + 1.6 ) / H;\n"
    "\t\tao = mix( 0.45, 1.0, smoothstep( 0.0, 1.8, above ) );\n"
    "\t\tif ( uvd.y < H ) ao *= mix( 0.7, 1.0, smoothstep( 0.0, 0.8, H - uvd.y ) );\n"
    "\t}\n"
    "\tfsPhRough = clamp( mix( r, 0.05, glass ) + ( 1.0 - clamp( fsPhGrain, 0.0, 2.0 ) ) * 0.2 * ( 1.0 - glass ), 0.04, 1.0 );\n"
    "\tfsPhF0 = mix( f0, 0.08, glass );\n"
    "\tfsPhAo = ao;\n"
    "}\n";
/** PBR lighting and headlight retroreflection for thermoplastic markings (paintMat_). */
const char* const LOOK_PAINT_LIGHT =
    "float fsPhRetro = 0.0;\n"
    "void RE_Direct_FsPaint( const in IncidentLight directLight, const in vec3 geometryPosition, const in vec3 geometryNormal, const in vec3 geometryViewDir, const in vec3 geometryClearcoatNormal, const in LambertMaterial material, inout ReflectedLight reflectedLight ) {\n"
    "\tfloat dotNL = saturate( dot( geometryNormal, directLight.direction ) );\n"
    "\tvec3 irradiance = dotNL * directLight.color;\n"
    "\treflectedLight.directDiffuse += irradiance * BRDF_Lambert( material.diffuseColor ) * mix( 1.0, fsPhAo, 0.4 );\n"
    "\tfloat retroCone = pow( saturate( dot( geometryViewDir, directLight.direction ) ), 6.0 );\n"
    "\tfloat nightF = smoothstep( 0.18, - 0.04, fsPhSunDir.y );\n"
    "\treflectedLight.directDiffuse += directLight.color * material.diffuseColor * ( retroCone * nightF * fsPhRetro * 0.65 * smoothstep( 0.0, 0.12, dotNL ) );\n"
    "\tvec3 h = normalize( directLight.direction + geometryViewDir );\n"
    "\tfloat a = max( fsPhRough * fsPhRough, 0.003 );\n"
    "\tfloat a2 = a * a;\n"
    "\tfloat nh = saturate( dot( geometryNormal, h ) );\n"
    "\tfloat nv = saturate( dot( geometryNormal, geometryViewDir ) ) + 1e-4;\n"
    "\tfloat dd = nh * nh * ( a2 - 1.0 ) + 1.0;\n"
    "\tfloat k = a * 0.5;\n"
    "\tfloat vis = 0.25 / ( ( dotNL * ( 1.0 - k ) + k ) * ( nv * ( 1.0 - k ) + k ) );\n"
    "\tfloat f = fsPhF0 + ( 1.0 - fsPhF0 ) * pow( 1.0 - saturate( dot( geometryViewDir, h ) ), 5.0 );\n"
    "\treflectedLight.directSpecular += irradiance * min( f * a2 / ( PI * dd * dd ) * vis, 40.0 ) * fsPhAo;\n"
    "}\n"
    "#undef RE_Direct\n#define RE_Direct RE_Direct_FsPaint\n"
    "void fsPhPaintLight( float m, vec3 wp, float wet, float puddle ) {\n"
    "\tif ( m >= 19.5 ) {\n"
    "\t\tfloat r = clamp( 0.56 + ( 1.0 - clamp( fsPhGrain, 0.0, 2.0 ) ) * 0.20, 0.34, 0.82 );\n"
    "\t\tfsPhRough = mix( r, mix( 0.22, 0.06, puddle ), wet );\n"
    "\t\tfsPhF0 = mix( 0.05, 0.04, wet );\n"
    "\t\tfsPhRetro = 1.0;\n"
    "\t} else {\n"
    "\t\tfloat r = clamp( 0.60 + ( 1.0 - clamp( fsPhGrain, 0.0, 2.0 ) ) * 0.30, 0.30, 1.0 );\n"
    "\t\tfsPhRough = mix( r, mix( 0.30, 0.07, puddle ), wet );\n"
    "\t\tfsPhF0 = 0.04;\n"
    "\t\tfsPhRetro = 0.0;\n"
    "\t}\n"
    "\tfsPhAo = fsPhAoGround( wp );\n"
    "}\n";
// --- lane look: end ---

}  // namespace

std::string TileManager::lookShader(const TileLook& look, const std::string& kind) {
  std::string code;
  if (kind == "ground") {
    std::string colours, normals;
    // (look-1: one sampler per texture – two rows of the same picture (its colour, its detail) share it – and at most
    //  LOOK_GROUND_SAMPLERS of them: WebGL 2 promises 16 units a shader, the stock ones and the shade map take three;
    //  more crashed the browser's build ("memory access out of bounds") – normal maps beyond that are left out)
    std::vector<std::pair<const Texture*, std::string>> samplers;
    const auto samplerOf = [&](const TexturePtr& t, const std::string& want, bool withMean) -> std::string {
      for (const auto& [tex, name] : samplers)
        if (tex == t.get()) return name;
      if (samplers.size() >= LOOK_GROUND_SAMPLERS) return "";
      samplers.emplace_back(t.get(), want);
      code += "uniform sampler2D " + want + ";\n";
      if (withMean) code += "uniform vec3 " + want + "Mean;\n";
      return want;
    };
    for (size_t i = 0; i < look.ground.size(); i++) {
      const TileLook::Ground& g = look.ground[i];
      if (!g.on() || g.mats == 0) continue;
      const std::string c = samplerOf(g.colour, "fsPhC" + std::to_string(i), true);
      if (c.empty()) continue;
      const std::string sample = sampleOf(c, g, "p", "wp.xz", true);
      const bool hasKerb = ((g.mats >> GM_KERB) & 1u) != 0;
      const std::string kerbMul = !hasKerb ? std::string()
                                           : (g.mats == (1u << GM_KERB)
                                                  ? " * fsPhKerbShade( pk, fk, wp, dist, vFsPhNormY, vFsPhKerbAo )"
                                                  : " * ( abs( m - 8.0 ) < 0.5 ? fsPhKerbShade( pk, fk, wp, dist, vFsPhNormY, vFsPhKerbAo ) : 1.0 )");
      // its colour at the stock colour's brightness (asphalt, paving: the picture's hue and grain, as light as the game's
      // own and as it varies over tens of metres – Clean Asphalt by its own colour was near black), or its detail over the
      // stock colour (a verge stays green)
      colours += "\tif ( " + matIs(g.mats) + " ) return " +
                 (g.detail ? "stock * fsPhDetail( " + c + ", " + sample + ", 0.85, " + c + "Mean )" + kerbMul + ";\n"
                           : sample + ".rgb * ( fsPhLum( stock ) / fsPhMeanLum( " + c + ", " + c + "Mean ) )" + kerbMul + ";\n");
    }
    for (size_t i = 0; i < look.ground.size(); i++) {
      const TileLook::Ground& g = look.ground[i];
      if (!g.on() || g.mats == 0 || !g.normal || g.detail) continue;
      const std::string nm = samplerOf(g.normal, "fsPhN" + std::to_string(i), false);
      if (nm.empty()) continue;
      normals += "\tif ( " + matIs(g.mats) + " ) { vec3 t = " + sampleOf(nm, g, "p", "wp.xz", true) +
                 ".xyz * 2.0 - 1.0; return normalize( n + ( viewMatrix * vec4( t.x, 0.0, t.y, 0.0 ) ).xyz * 0.7 * ( 1.0 - far ) ); }\n";
    }
    if (colours.empty()) return "";
    code = std::string(LOOK_GROUND_VARYING) + (look.cheap ? LOOK_COMMON_CHEAP : LOOK_COMMON) + LOOK_KERB + code;
    const char* groundHead =
        "\tvec2 pk = vec2( wp.x + wp.z, wp.y );\n"
        "\tvec4 d = vec4( dFdx( p ), dFdy( p ) );\n"
        "\tvec4 dk = vec4( dFdx( pk ), dFdy( pk ) );\n"
        "\tfloat fk = max( abs( dk.x ) + abs( dk.z ), 0.002 );\n"
        "\tif ( abs( m - 8.0 ) < 0.5 && abs( vFsPhNormY ) < 0.5 ) { p = pk; d = dk; }\n"
        "\tfloat far = smoothstep( 10.0, 60.0, dist ) * 0.55;\n";
    const char* normalHead =
        "\tvec2 pk = vec2( wp.x + wp.z, wp.y );\n"
        "\tvec4 d = vec4( dFdx( p ), dFdy( p ) );\n"
        "\tvec4 dk = vec4( dFdx( pk ), dFdy( pk ) );\n"
        "\tfloat fk = max( abs( dk.x ) + abs( dk.z ), 0.002 );\n"
        "\tvec3 dpx = dFdx( - vViewPosition );\n"
        "\tvec3 dpy = dFdy( - vViewPosition );\n"
        "\tfloat far = smoothstep( 10.0, 60.0, dist ) * 0.55;\n"
        "\tif ( dist > 45.0 ) return n;\n"
        "\tif ( abs( m - 8.0 ) < 0.5 && abs( vFsPhNormY ) < 0.5 ) {\n"
        "\t\tfloat fade = 1.0 - smoothstep( 8.0, 38.0, dist );\n"
        "\t\tif ( fade <= 0.001 ) return n;\n"
        "\t\tvec3 q1 = cross( dpy, n ), q2 = cross( n, dpx );\n"
        "\t\tvec3 T = q1 * dk.x + q2 * dk.z, B = q1 * dk.y + q2 * dk.w;\n"
        "\t\tfloat s = inversesqrt( max( max( dot( T, T ), dot( B, B ) ), 1e-12 ) );\n"
        "\t\tfloat jf = fract( pk.x );\n"
        "\t\tfloat jSlope = smoothstep( 0.978, 1.0, jf ) - ( 1.0 - smoothstep( 0.0, 0.022, jf ) );\n"
        "\t\tfloat jMask = fsPhKerbJoint( pk, fk, dist );\n"
        "\t\tfloat g0 = fsPhNoise( pk * 18.0 );\n"
        "\t\tfloat gx = fsPhNoise( ( pk + vec2( 0.015, 0.0 ) ) * 18.0 ) - g0;\n"
        "\t\tfloat gy = fsPhNoise( ( pk + vec2( 0.0, 0.015 ) ) * 18.0 ) - g0;\n"
        "\t\tvec3 t = normalize( vec3( gx * 1.4 + jSlope * jMask * 1.15, gy * 1.4, 1.0 ) );\n"
        "\t\treturn normalize( mix( n, mat3( T * s, B * s, n ) * t, fade * 0.65 ) );\n"
        "\t}\n";
    code += "vec3 fsPhGround( vec3 stock, float m, vec2 p, vec3 wp, float dist ) {\n" + std::string(groundHead) + colours + "\treturn stock;\n}\n";
    code += "vec3 fsPhGroundNormal( vec3 n, float m, vec2 p, vec3 wp, float dist ) {\n" + std::string(normalHead) + normals + "\treturn n;\n}\n";
    return code;
  }
  if (kind == "paint") {
    const TileLook::Ground* asph = nullptr;
    const TileLook::Ground* sett = nullptr;
    for (const TileLook::Ground& g : look.ground) {
      if (!g.on() || g.mats == 0) continue;
      if (!asph && ((g.mats >> GM_ASPHALT) & 1u)) asph = &g;
      if (!sett && ((g.mats >> GM_SETT) & 1u)) sett = &g;
    }
    if (!asph && !sett && look.ground.empty()) return "";
    code = std::string(LOOK_VARYING) + (look.cheap ? LOOK_COMMON_CHEAP : LOOK_COMMON);
    if (asph) code += "uniform sampler2D fsPhPaintAsph;\nuniform vec3 fsPhPaintAsphMean;\n";
    if (sett) {
      code += "uniform sampler2D fsPhPaintSett;\nuniform vec3 fsPhPaintSettMean;\n";
      if (sett->normal) code += "uniform sampler2D fsPhPaintSettN;\n";
    }
    std::string body = "\tvec4 d = vec4( dFdx( p ), dFdy( p ) );\n\tfloat far = smoothstep( 10.0, 60.0, dist ) * 0.55;\n";
    if (sett) {
      const std::string settSample = sampleOf("fsPhPaintSett", *sett, "p", "wp.xz", true);
      body += "\tif ( abs( m - 3.0 ) < 0.5 ) return " +
              (sett->detail ? "stock * fsPhDetail( fsPhPaintSett, " + settSample + ", 0.85, fsPhPaintSettMean );\n"
                            : settSample + ".rgb * ( fsPhLum( stock ) / fsPhMeanLum( fsPhPaintSett, fsPhPaintSettMean ) );\n");
    }
    if (asph) {
      const std::string asphSample = sampleOf("fsPhPaintAsph", *asph, "p", "wp.xz", true);
      body += "\tif ( m >= 19.5 ) {\n"
              "\t\tfloat grain = fsPhDetail( fsPhPaintAsph, " + asphSample + ", 0.35, fsPhPaintAsphMean );\n"
              "\t\tfloat wear = clamp( mix( 0.88, 1.06, clamp( grain, 0.55, 1.35 ) ), 0.84, 1.08 );\n"
              "\t\tfloat macro = 0.94 + 0.06 * fsPhNoise( wp.xz * 1.4 );\n"
              "\t\treturn stock * wear * macro;\n"
              "\t}\n";
    }
    code += "vec3 fsPhPaint( vec3 stock, float m, vec2 p, vec3 wp, float dist ) {\n" + body + "\treturn stock;\n}\n";
    std::string normBody = "\tvec4 d = vec4( dFdx( p ), dFdy( p ) );\n\tfloat far = smoothstep( 10.0, 60.0, dist ) * 0.55;\n\tif ( dist > 45.0 ) return n;\n";
    if (sett && sett->normal) {
      normBody += "\tif ( abs( m - 3.0 ) < 0.5 ) { vec3 t = " + sampleOf("fsPhPaintSettN", *sett, "p", "wp.xz", true) +
                  ".xyz * 2.0 - 1.0; return normalize( n + ( viewMatrix * vec4( t.x, 0.0, t.y, 0.0 ) ).xyz * 0.7 * ( 1.0 - far ) ); }\n";
    }
    code += "vec3 fsPhPaintNormal( vec3 n, float m, vec2 p, vec3 wp, float dist ) {\n" + normBody + "\treturn n;\n}\n";
    return code;
  }
  if (kind == "terrain") {
    const TileLook::Slot& grass = look.grass.on() ? look.grass : look.soil;
    const TileLook::Slot& soil = look.soil.on() ? look.soil : look.grass;
    if (!grass.on()) return "";
    code = std::string(LOOK_VARYING) + "uniform sampler2D fsPhGrass;\nuniform vec3 fsPhGrassMean;\nuniform sampler2D fsPhSoil;\nuniform vec3 fsPhSoilMean;\n" +
           (look.cheap ? LOOK_COMMON_CHEAP : LOOK_COMMON);
    code += "vec3 fsPhTerrain( vec3 c, vec2 p, vec3 wp ) {\n"
            "\tvec4 d = vec4( dFdx( p ), dFdy( p ) );\n"
            "\tfloat far = smoothstep( 12.0, 80.0, distance( wp, cameraPosition ) ) * 0.6;\n"
            "\tfloat green = clamp( ( c.g - max( c.r, c.b ) ) * 10.0, 0.0, 1.0 );\n"
            "\tfloat g = green > 0.001 ? fsPhDetail( fsPhGrass, " + sampleOf("fsPhGrass", grass, "p", "wp.xz", true) + ", 0.85, fsPhGrassMean ) : 1.0;\n"
            "\tfloat s = green < 0.999 ? fsPhDetail( fsPhSoil, " + sampleOf("fsPhSoil", soil, "p", "wp.xz", true) + ", 0.7, fsPhSoilMean ) : 1.0;\n"
            "\treturn c * mix( s, g, green );\n}\n";
    return code;
  }
  if (kind == "building") {
    // (the facade's colours are the eye's – fsFacade's result is made linear after it: the detail as the eye sees it, strength / 2.2)
    // (look-1: one sampler per texture – plaster and concrete walls share White Stucco 02)
    // (2.8.0/3.0.0: strictly enforce WebGL 2's 16-unit minimum: reserve 2 units when THA-7 uWinAtlas + uWinMask are active -> <= 14 samplers + 1 shadowMap)
    const bool hasWinAtlas = look.winAtlas && look.winMask;
    const size_t maxWallSamplers = hasWinAtlas ? (LOOK_GROUND_SAMPLERS - 1) : LOOK_GROUND_SAMPLERS;
    std::vector<std::pair<const Texture*, std::string>> samplers;
    const auto samplerOf = [&](const TexturePtr& t, const std::string& want, bool withMean) -> std::string {
      for (const auto& [tex, nm] : samplers)
        if (tex == t.get()) return nm;
      if (samplers.size() >= maxWallSamplers) return "";
      samplers.emplace_back(t.get(), want);
      code += "uniform sampler2D " + want + ";\n";
      if (withMean) code += "uniform vec3 " + want + "Mean;\n";
      return want;
    };
    const auto slot = [&](const TileLook::Slot& s, const char* name0, const std::string& when, double strength, double chromaMix = 0.36) {
      if (!s.on()) return std::string();
      const std::string name = samplerOf(s.colour, name0, true);
      if (name.empty()) return std::string();
      const std::string expr = "fsPhWallTint( " + name + ", " + sampleOf(name, s, "uvd.xy", "uvd.xy", false) + ", " + num(strength / 1.65) + ", " + num(chromaMix) + ", " + name + "Mean )";
      if (look.selectiveCourtyard)
        return "\tif ( " + when + " ) return mix( c, c * " + expr + ", fsYard );\n";
      return "\tif ( " + when + " ) return c * " + expr + ";\n";
    };
    const bool hasVariants = look.plaster2.on() || look.stone.on() || look.roofTiles2.on() || look.roofSlate.on();
    if (hasWinAtlas) {
      code += "uniform sampler2D uWinAtlas;\nuniform sampler2D uWinMask;\n";
    }
    if (hasVariants || hasWinAtlas) code += "varying float vFsBldgHash;\n";
    if (hasVariants && look.seed != 0) code += "uniform float fsPhSeed;\n";
    if (look.selectiveCourtyard) code += "varying float vFsCourtyard;\nuniform vec3 fsPhPlayerPos;\nuniform float fsPhYardRadius;\n";
    std::string body;
    if (look.selectiveCourtyard) {
      body += "\tfloat fsYard = 1.0;\n"
              "\tif ( vFsCourtyard > 0.5 ) {\n"
              "\t\tfsYard = 1.0 - smoothstep( fsPhYardRadius * 0.68, fsPhYardRadius, distance( wp.xz, fsPhPlayerPos.xz ) );\n"
              "\t\tif ( fsYard < 0.002 ) return c;\n"
              "\t}\n";
    }
    if (hasVariants) {
      body += look.seed != 0
                  ? "\tfloat bh = vFsBldgHash > 0.002 ? fract( vFsBldgHash + fsPhSeed * 0.6180339 ) : fsPhHash( floor( wp.xz / 14.0 ) + vec2( fsPhSeed, fsPhSeed * 1.618 ) );\n"
                  : "\tfloat bh = vFsBldgHash > 0.002 ? vFsBldgHash : fsPhHash( floor( wp.xz / 14.0 ) );\n";
    }
    body += slot(look.roofMetal, "fsPhRoofMetal", "style > 9.5", 0.9);
    body += slot(look.roofFlat, "fsPhRoofFlat", "style > 8.5 && style <= 9.5", 0.8);
    if (look.roofTiles2.on() && look.roofSlate.on()) {
      body += slot(look.roofSlate, "fsPhRoofSlate", "style > 7.5 && style <= 8.5 && bh < 0.34", 1.0);
      body += slot(look.roofTiles2, "fsPhRoofTiles2", "style > 7.5 && style <= 8.5 && bh < 0.67", 1.0);
    } else if (look.roofSlate.on()) {
      body += slot(look.roofSlate, "fsPhRoofSlate", "style > 7.5 && style <= 8.5 && bh < 0.45", 1.0);
    } else if (look.roofTiles2.on()) {
      body += slot(look.roofTiles2, "fsPhRoofTiles2", "style > 7.5 && style <= 8.5 && bh < 0.5", 1.0);
    }
    body += slot(look.roofTiles, "fsPhRoofTiles", "style > 7.5 && style <= 8.5", 1.0);
    body += slot(look.brick, "fsPhBrick", "style > 5.5 && style < 6.5", 0.9);
    if (look.plaster2.on()) body += slot(look.plaster2, "fsPhPlaster2", "style > 1.5 && style < 4.5 && bh > 0.55", 0.85);
    body += slot(look.concrete, "fsPhConcrete", "style > 1.5 && style < 4.5", 0.8);
    if (look.stone.on() && look.plaster2.on()) {
      body += slot(look.stone, "fsPhStone", "style < 7.5 && bh < 0.28", 0.95);
      body += slot(look.plaster2, "fsPhPlaster2", "style < 7.5 && bh < 0.64", 0.9);
    } else if (look.stone.on()) {
      body += slot(look.stone, "fsPhStone", "style < 7.5 && bh < 0.35", 0.95);
    } else if (look.plaster2.on()) {
      body += slot(look.plaster2, "fsPhPlaster2", "style < 7.5 && bh < 0.5", 0.9);
    }
    body += slot(look.plaster, "fsPhPlaster", "style < 7.5", 0.9);
    if (body.empty() && !hasWinAtlas) return "";
    // --- 2.6.x lane look (look-1): the walls' and roofs' normal maps – a tangent frame from the screen's derivatives
    //     of the wall's own metres (uvd.xy) and of the place `p` (the eye's space) ---
    std::string normals;
    const auto normalOf = [&](const TileLook::Slot& s, const char* name, const std::string& when) {
      if (!s.on() || !s.normal) return;
      const std::string nm = samplerOf(s.normal, std::string(name) + "N", false);
      if (nm.empty()) return;
      normals += "\tif ( " + when + " ) t = " + sampleOf(nm, s, "uvd.xy", "uvd.xy", false) + ".xyz * 2.0 - 1.0;\n\telse";
    };
    // Prioritize residential wall & roof tile normals first so concrete/plaster, brick & roofTiles always keep normals under the sampler cap.
    normalOf(look.concrete, "fsPhConcrete", "style > 1.5 && style < 4.5");
    normalOf(look.plaster, "fsPhPlaster", "style < 7.5");
    normalOf(look.brick, "fsPhBrick", "style > 5.5 && style < 6.5");
    normalOf(look.roofTiles, "fsPhRoofTiles", "style > 7.5 && style <= 8.5");
    normalOf(look.roofFlat, "fsPhRoofFlat", "style > 8.5 && style <= 9.5");
    normalOf(look.roofMetal, "fsPhRoofMetal", "style > 9.5");
    std::string wallNormal;
    if (!normals.empty())
      wallNormal = "vec3 fsPhWallNormal( vec3 n, vec3 p, float style, vec4 uvd, float dist ) {\n"
                   "\tstyle -= 16.0 * step( 15.5, style );\n"
                   "\tvec4 d = vec4( dFdx( uvd.xy ), dFdy( uvd.xy ) );\n"
                   "\tfloat fade = 1.0 - smoothstep( " + std::string(look.cheap ? "32.0, 145.0" : "52.0, 215.0") + ", dist );\n"
                   "\tif ( fade <= 0.001 ) return n;\n"
                   "\tfloat far = smoothstep( 40.0, 175.0, dist ) * 0.5;\n"
                   "\tvec3 q1 = cross( dFdy( p ), n ), q2 = cross( n, dFdx( p ) );\n"
                   "\tvec3 T = q1 * d.x + q2 * d.z, B = q1 * d.y + q2 * d.w;\n"
                   "\tfloat s = inversesqrt( max( max( dot( T, T ), dot( B, B ) ), 1e-12 ) );\n"
                   "\tvec3 t = vec3( 0.0, 0.0, 1.0 );\n" +
                   normals + " return n;\n"
                   "\treturn normalize( mix( n, mat3( T * s, B * s, n ) * t, fade * 0.90 ) );\n"
                   "}\n";
    // --- lane look: end ---
    return code + (look.cheap ? LOOK_COMMON_CHEAP : LOOK_COMMON) + "vec3 fsPhWall( vec3 c, float style, vec4 uvd, vec3 wp, float dist ) {\n\tvec4 d = vec4( dFdx( uvd.xy ), dFdy( uvd.xy ) );\n\tfloat far = smoothstep( 40.0, 175.0, dist ) * 0.5;\n\tfloat macro = 0.91 + 0.16 * fsPhNoise( wp.xz * 0.045 + vec2( wp.y * 0.07 ) );\n\tc *= mix( 1.0, macro, 0.55 );\n" + body + "\treturn c;\n}\n" + wallNormal;
  }
  if (kind == "struct") {
    // Bridges, tunnels, retaining walls, concrete parapets, stone walls, railings, and hedges (<= 4 samplers including fsPhAoMap).
    const TileLook::Slot& conc = look.concrete.on() ? look.concrete : (look.roofFlat.on() ? look.roofFlat : look.plaster);
    const TileLook::Slot& grass = look.grass.on() ? look.grass : look.soil;
    if (!conc.on() && !grass.on()) return "";
    code = (look.cheap ? LOOK_COMMON_CHEAP : LOOK_COMMON);
    if (conc.on()) {
      code += "uniform sampler2D fsPhStructConc;\nuniform vec3 fsPhStructConcMean;\n";
      if (!look.cheap && conc.normal) code += "uniform sampler2D fsPhStructConcN;\n";
    }
    if (grass.on()) code += "uniform sampler2D fsPhStructGrass;\nuniform vec3 fsPhStructGrassMean;\n";
    code += "void fsPhStructShade( inout vec3 col, inout vec3 nView, vec3 pView, vec3 wp, float dist ) {\n"
            "\tvec3 wn = normalize( inverseTransformDirection( nView, viewMatrix ) );\n"
            "\tvec2 pH = wp.xz;\n"
            "\tvec2 pV = vec2( wp.x + wp.z, wp.y );\n"
            "\tvec4 dH = vec4( dFdx( pH ), dFdy( pH ) );\n"
            "\tvec4 dV = vec4( dFdx( pV ), dFdy( pV ) );\n"
            "\tvec3 dpx = dFdx( pView );\n"
            "\tvec3 dpy = dFdy( pView );\n"
            "\tbool horiz = abs( wn.y ) > 0.55;\n"
            "\tvec2 p = horiz ? pH : pV;\n"
            "\tvec4 d = horiz ? dH : dV;\n"
            "\tfloat far = smoothstep( 14.0, 70.0, dist ) * 0.55;\n"
            "\tfloat lum = fsPhLum( col );\n"
            "\tfloat maxC = max( col.r, max( col.g, col.b ) );\n"
            "\tfloat minC = min( col.r, min( col.g, col.b ) );\n"
            "\tfloat chroma = maxC - minC;\n"
            "\tbool isHedge = col.g > col.r * 1.12 && col.g > col.b * 1.12;\n"
            "\tbool isMetal = !isHedge && ( ( col.b > col.r + 0.006 && chroma < 0.12 ) || ( lum < 0.38 && chroma < 0.08 ) );\n"
            "\tfloat underAo = mix( 0.60, 1.0, smoothstep( - 0.6, 0.15, wn.y ) );\n"
            "\tfsPhAo = fsPhAoGround( wp ) * underAo;\n"
            "\tif ( isHedge ) {\n";
    if (grass.on()) {
      code += "\t\tfloat det = fsPhDetail( fsPhStructGrass, " + sampleOf("fsPhStructGrass", grass, "p", "p", false) + ", 1.0, fsPhStructGrassMean );\n";
    } else {
      code += "\t\tfloat det = 0.90 + 0.20 * fsPhNoise( p * 3.5 );\n";
    }
    code += "\t\tfloat leaf = 0.90 + 0.20 * fsPhNoise( p * 3.8 );\n"
            "\t\tfloat crown = mix( 0.76, 1.08, smoothstep( - 0.25, 0.85, wn.y ) );\n"
            "\t\tcol *= det * leaf * crown;\n"
            "\t\tfsPhGrain = det;\n"
            "\t\tfsPhRough = 0.92;\n"
            "\t\tfsPhF0 = 0.03;\n"
            "\t} else if ( isMetal ) {\n"
            "\t\tfloat brush = 0.95 + 0.10 * fsPhNoise( p * 12.0 );\n"
            "\t\tcol *= 0.82 * brush;\n"
            "\t\tfsPhGrain = brush;\n"
            "\t\tfsPhRough = 0.34;\n"
            "\t\tfsPhF0 = 0.42;\n"
            "\t} else {\n";
    if (conc.on()) {
      code += "\t\tfloat det = fsPhDetail( fsPhStructConc, " + sampleOf("fsPhStructConc", conc, "p", "p", false) + ", 0.90, fsPhStructConcMean );\n";
    } else {
      code += "\t\tfloat det = 0.92 + 0.16 * fsPhNoise( p * 2.5 );\n";
    }
    code += "\t\tfloat macro = 0.93 + 0.14 * fsPhNoise( wp.xz * 0.24 + wp.y * 0.18 );\n"
            "\t\tfloat seamFade = ( 1.0 - smoothstep( 12.0, 42.0, dist ) ) * ( 1.0 - smoothstep( 0.35, 0.65, abs( wn.y ) ) );\n"
            "\t\tfloat jf = fract( pV.x / 2.4 );\n"
            "\t\tfloat seam = ( 1.0 - smoothstep( 0.004, 0.014, min( jf, 1.0 - jf ) ) ) * seamFade;\n"
            "\t\tfloat topLift = mix( 1.0, 1.05, smoothstep( 0.55, 0.95, wn.y ) );\n"
            "\t\tcol *= det * macro * topLift * ( 1.0 - 0.22 * seam );\n"
            "\t\tfsPhGrain = det;\n"
            "\t\tfsPhRough = clamp( 0.80 + ( 1.0 - clamp( det, 0.0, 2.0 ) ) * 0.22, 0.46, 0.98 );\n"
            "\t\tfsPhF0 = 0.04;\n";
    if (conc.on() && !look.cheap && conc.normal) {
      code += "\t\tfloat nFade = 1.0 - smoothstep( 10.0, 44.0, dist );\n"
              "\t\tif ( nFade > 0.001 ) {\n"
              "\t\t\tvec3 q1 = cross( dpy, nView ), q2 = cross( nView, dpx );\n"
              "\t\t\tvec3 T = q1 * d.x + q2 * d.z, B = q1 * d.y + q2 * d.w;\n"
              "\t\t\tfloat s = inversesqrt( max( max( dot( T, T ), dot( B, B ) ), 1e-12 ) );\n"
              "\t\t\tvec3 tn = " + sampleOf("fsPhStructConcN", conc, "p", "p", false) + ".xyz * 2.0 - 1.0;\n"
              "\t\t\tnView = normalize( mix( nView, mat3( T * s, B * s, nView ) * tn, nFade * 0.65 ) );\n"
              "\t\t}\n";
    }
    code += "\t}\n}\n";
    return code;
  }
  if (kind == "detail") {
    // Measured facade details (fdet): glass panes, frames, concrete sills/balconies/steps, wood doors, dark railings (<= 2 samplers).
    const TileLook::Slot& conc = look.concrete.on() ? look.concrete : (look.roofFlat.on() ? look.roofFlat : look.plaster);
    if (!conc.on()) return "";
    code = (look.cheap ? LOOK_COMMON_CHEAP : LOOK_COMMON);
    code += "uniform sampler2D fsPhDetConc;\nuniform vec3 fsPhDetConcMean;\n"
            "float fsPhDetGlass = 0.0;\nvec3 fsPhDetEmit = vec3( 0.0 );\n"
            "void fsPhDetailShade( inout vec3 col, vec3 nView, vec3 wp, float dist ) {\n"
            "\tvec3 wn = normalize( inverseTransformDirection( nView, viewMatrix ) );\n"
            "\tvec2 pH = wp.xz;\n"
            "\tvec2 pV = vec2( wp.x + wp.z, wp.y );\n"
            "\tvec4 dH = vec4( dFdx( pH ), dFdy( pH ) );\n"
            "\tvec4 dV = vec4( dFdx( pV ), dFdy( pV ) );\n"
            "\tbool horiz = abs( wn.y ) > 0.55;\n"
            "\tvec2 p = horiz ? pH : pV;\n"
            "\tvec4 d = horiz ? dH : dV;\n"
            "\tfloat far = smoothstep( 14.0, 65.0, dist ) * 0.5;\n"
            "\tfloat lum = fsPhLum( col );\n"
            "\tfloat maxC = max( col.r, max( col.g, col.b ) );\n"
            "\tfloat minC = min( col.r, min( col.g, col.b ) );\n"
            "\tfloat chroma = maxC - minC;\n"
            "\tfsPhDetGlass = 0.0;\n"
            "\tfsPhDetEmit = vec3( 0.0 );\n"
            "\tfsPhAo = mix( 0.62, 1.0, smoothstep( - 0.55, 0.15, wn.y ) );\n"
            "\tif ( col.b > col.g + 0.025 && col.g > col.r + 0.025 ) {\n"
            "\t\t// Measured window or shopfront glass pane\n"
            "\t\tvec2 cell = floor( wp.xz * 0.42 ) + floor( wp.y * 0.35 ) * 19.3;\n"
            "\t\tfloat rnd = fsPhHash( cell );\n"
            "\t\tfloat rndC = fsPhHash( cell + vec2( 17.3, 9.1 ) );\n"
            "\t\tfloat rndB = fsPhHash( cell + vec2( 31.7, 43.2 ) );\n"
            "\t\tfloat vGrad = fract( wp.y * 0.36 );\n"
            "\t\tfloat hGrad = fract( ( wp.x + wp.z ) * 0.42 );\n"
            "\t\tfloat dusk = smoothstep( 0.07, - 0.05, fsPhSunDir.y );\n"
            "\t\tcol *= mix( 0.24, 0.44, vGrad ) * mix( 1.0, 0.35, dusk );\n"
            "\t\tfsPhDetGlass = 1.0;\n"
            "\t\tfsPhRough = 0.06;\n"
            "\t\tfsPhF0 = 0.09;\n"
            "\t\tfloat lit = step( 0.54, rnd );\n"
            "\t\tvec3 lamp = rndC < 0.46 ? mix( vec3( 1.0, 0.48, 0.12 ), vec3( 1.0, 0.62, 0.22 ), rndC / 0.46 )\n"
            "\t\t          : ( rndC < 0.88 ? mix( vec3( 1.0, 0.68, 0.30 ), vec3( 0.96, 0.86, 0.64 ), ( rndC - 0.46 ) / 0.42 )\n"
            "\t\t          : vec3( 0.32, 0.56, 1.0 ) );\n"
            "\t\tfloat tvDim = rndC >= 0.88 ? 0.48 : 1.0;\n"
            "\t\tfloat vert = mix( 0.48, 1.06, smoothstep( 0.08, 0.80, vGrad ) ) * ( 1.0 - 0.26 * smoothstep( 0.84, 0.99, vGrad ) );\n"
            "\t\tfloat side = 0.72 + 0.28 * smoothstep( 0.0, 0.16, min( hGrad, 1.0 - hGrad ) );\n"
            "\t\tfsPhDetEmit = lamp * ( dusk * lit * mix( 0.36, 0.70, rndB ) * tvDim * vert * side );\n"
            "\t} else if ( col.b > col.r + 0.008 && lum < 0.38 ) {\n"
            "\t\t// Dark anthracite metal balcony railing or shopfront frame\n"
            "\t\tcol *= 0.86;\n"
            "\t\tfsPhRough = 0.32;\n"
            "\t\tfsPhF0 = 0.36;\n"
            "\t} else if ( lum > 0.82 && chroma < 0.06 ) {\n"
            "\t\t// Painted white PVC/wood window or door frame\n"
            "\t\tfsPhRough = 0.38;\n"
            "\t\tfsPhF0 = 0.05;\n"
            "\t} else if ( col.r > col.g + 0.04 && col.g > col.b + 0.03 ) {\n"
            "\t\t// Wooden door leaf\n"
            "\t\tfloat grain = 0.90 + 0.18 * fsPhNoise( vec2( pV.x * 14.0, wp.y * 2.2 ) );\n"
            "\t\tcol *= grain;\n"
            "\t\tfsPhRough = 0.48;\n"
            "\t\tfsPhF0 = 0.04;\n"
            "\t} else {\n"
            "\t\t// Concrete/stone window sill, balcony slab, plinth, or porch steps\n"
            "\t\tfloat det = fsPhDetail( fsPhDetConc, " + sampleOf("fsPhDetConc", conc, "p", "p", false) + ", 0.82, fsPhDetConcMean );\n"
            "\t\tcol *= det * mix( 1.0, 1.05, smoothstep( 0.55, 0.95, wn.y ) );\n"
            "\t\tfsPhGrain = det;\n"
            "\t\tfsPhRough = clamp( 0.78 + ( 1.0 - clamp( det, 0.0, 2.0 ) ) * 0.20, 0.46, 0.96 );\n"
            "\t\tfsPhF0 = 0.04;\n"
            "\t}\n}\n";
    return code;
  }
  return "";
}

void TileManager::lookOn(const MaterialPtr& material, int kind) {
  if (!material) return;
  auto it = std::find_if(looked_.begin(), looked_.end(), [&](const Looked& l) { return l.material.lock() == material; });
  const std::string key = look_ ? look_->key : std::string();
  if (it != looked_.end()) {
    // (its shader is still ours and of this look: nothing to do; somebody gave it another: that is what it has from now on)
    if (material->patch == it->mine && it->key == key) return;
    if (material->patch != it->mine) it->base = material->patch;
  } else {
    if (!look_) return;
    Looked l;
    l.material = material;
    l.base = material->patch;
    l.kind = kind;
    looked_.push_back(std::move(l));
    it = looked_.end() - 1;
  }
  it->key = key;
  it->mine = nullptr;
  const std::string name = kind == 0 ? "ground" : kind == 1 ? "terrain" : kind == 2 ? "building" : kind == 3 ? "paint" : kind == 4 ? "struct" : "detail";
  const bool allowNullBase = (kind == 4 || kind == 5);
  const std::string code = look_ && (it->base || allowNullBase) ? lookShader(*look_, name) : std::string();
  if (code.empty()) {
    // (off, or nothing of this kind is here: as it was)
    if (material->patch != it->base) {
      material->patch = it->base;
      material->needsUpdate();
    }
    it->mine = it->base;
    return;
  }
  auto mine = it->base ? std::make_shared<ShaderPatch>(*it->base) : std::make_shared<ShaderPatch>();
  mine->key = (it->base ? it->base->key : std::string()) + "|fsph:" + name + ":" + key;
  const TileLook& look = *look_;
  MeanBinding mb;
  mb.patch = mine;
  // --- 2.6.x lane look (look-1): the look's light (LOOK_LIGHT) on ground, terrain, buildings, paint, struct, and detail ---
  const bool wet = it->base && it->base->key.find("fs-wet") != std::string::npos;
  const bool needsAo = (kind != 2 && kind != 5);
  mine->after(ShaderPatch::Fragment, "lights_lambert_pars_fragment",
              std::string(kind == 2 ? "" : LOOK_GLOBALS) + (needsAo ? LOOK_AO : "") + LOOK_LIGHT +
                  (kind == 0 ? LOOK_GROUND_LIGHT : kind == 2 ? LOOK_WALL_LIGHT : kind == 3 ? LOOK_PAINT_LIGHT : ""));
  mine->replaceText(ShaderPatch::Fragment, LOOK_OUTGOING_STOCK,
                    kind == 2 ? LOOK_OUTGOING_BLDG : kind == 5 ? LOOK_OUTGOING_DETAIL : LOOK_OUTGOING);
  mine->replace(ShaderPatch::Fragment, "fog_fragment", LOOK_FOG);
  lookSkyUniforms(*mine, look);
  if (needsAo) mine->uniform("fsPhAoMap", aoMap_).uniform("fsPhAoAt", aoAt_);
  // --- lane look: end ---
  if (kind == 0) {
    mine->replaceText(ShaderPatch::Vertex, "flat varying float vFsMat;",
                      std::string("flat varying float vFsMat;\nattribute float aKerbAo;\n") + LOOK_GROUND_VARYING);
    mine->after(ShaderPatch::Vertex, "begin_vertex", LOOK_GROUND_VERTEX);
    // Strip redundant procedural fsGround() noise/seams for materials covered by Poly Haven textures.
    uint32_t coveredMats = 0;
    std::vector<const Texture*> seenTex;
    for (const TileLook::Ground& g : look.ground) {
      if (!g.on() || g.mats == 0) continue;
      if (std::find(seenTex.begin(), seenTex.end(), g.colour.get()) == seenTex.end()) {
        if (seenTex.size() >= LOOK_GROUND_SAMPLERS) continue;
        seenTex.push_back(g.colour.get());
      }
      coveredMats |= g.mats;
    }
    if (coveredMats != 0) {
      mine->replaceText(ShaderPatch::Fragment, "vec3 fsGround(float m, vec3 wp, float dist) {",
                        std::string(LOOK_GROUND_BASE) + "vec3 fsGround(float m, vec3 wp, float dist) {\n\tif ( " + matIs(coveredMats) +
                            " ) return fsPhGroundBase( m, wp, dist );");
    }
    mine->replaceText(ShaderPatch::Fragment, "void main() {", code + "void main() {");
    // (look-1: and how much lighter or darker than the stock colour the texture made it – its grain, for the roughness)
    mine->replaceText(ShaderPatch::Fragment, "diffuseColor.rgb = fsGround(vFsMat, vFsWorld, distance(vFsWorld, cameraPosition));",
                      "vec3 fsPhStock = fsGround(vFsMat, vFsWorld, distance(vFsWorld, cameraPosition));\n"
                      "diffuseColor.rgb = fsPhGround( fsPhStock, vFsMat, vFsPhLocal, vFsWorld, distance(vFsWorld, cameraPosition) );\n"
                      "fsPhGrain = fsPhLum( diffuseColor.rgb ) / max( fsPhLum( fsPhStock ), 0.001 );");
    mine->after(ShaderPatch::Fragment, "normal_fragment_maps",
                "normal = fsPhGroundNormal( normal, vFsMat, vFsPhLocal, vFsWorld, distance(vFsWorld, cameraPosition) );\n" +
                    std::string(wet ? "fsPhGroundLight( vFsMat, vFsWorld, uFsWet, smoothstep( 0.64, 0.74, fsWetNoise( vFsWetXZ * 0.23 ) ) * smoothstep( 0.55, 1.0, uFsWet ) );\n"
                                    : "fsPhGroundLight( vFsMat, vFsWorld, 0.0, 0.0 );\n"));
    for (size_t i = 0; i < look.ground.size(); i++) {
      if (!look.ground[i].on() || look.ground[i].mats == 0) continue;
      const std::string cName = "fsPhC" + std::to_string(i);
      mine->uniform(cName, uniform(look.ground[i].colour));
      bindMean(*mine, mb, cName + "Mean", look.ground[i].colour);
      if (look.ground[i].normal) mine->uniform("fsPhN" + std::to_string(i), uniform(look.ground[i].normal));
    }
  } else if (kind == 1) {
    mine->replaceText(ShaderPatch::Vertex, "varying vec3 vFsWorld;", std::string("varying vec3 vFsWorld;\n") + LOOK_VARYING);
    mine->after(ShaderPatch::Vertex, "begin_vertex", LOOK_VERTEX);
    mine->replaceText(ShaderPatch::Fragment, "void main() {", code + "void main() {");
    mine->replaceText(ShaderPatch::Fragment, "  diffuseColor *= vec4(fsCoverRGB, 1.0);", "  diffuseColor *= vec4(fsCoverRGB, 1.0);\n  diffuseColor.rgb = fsPhTerrain( diffuseColor.rgb, vFsPhLocal, vFsWorld );");
    // (look-1: grass and soil are rough; shaded near houses)
    mine->after(ShaderPatch::Fragment, "normal_fragment_maps", "fsPhRough = 0.95;\nfsPhAo = fsPhAoGround( vFsWorld );\n");
    const TexturePtr grassTex = (look.grass.on() ? look.grass : look.soil).colour;
    const TexturePtr soilTex = (look.soil.on() ? look.soil : look.grass).colour;
    mine->uniform("fsPhGrass", uniform(grassTex));
    bindMean(*mine, mb, "fsPhGrassMean", grassTex);
    mine->uniform("fsPhSoil", uniform(soilTex));
    bindMean(*mine, mb, "fsPhSoilMean", soilTex);
  } else if (kind == 2) {
    // (look-1: the light's globals before fsFacade, which sets the grain)
    const bool hasVariantsB = look.plaster2.on() || look.stone.on() || look.roofTiles2.on() || look.roofSlate.on();
    const bool hasWinAtlasB = look.winAtlas && look.winMask;
    if (look.selectiveCourtyard || hasVariantsB || hasWinAtlasB) {
      std::string attrDecl = "attribute vec4 astyle;";
      std::string attrCopy;
      if (look.selectiveCourtyard) {
        attrDecl += "\nattribute float aCourtyard;\nvarying float vFsCourtyard;";
        attrCopy += "vFsCourtyard = aCourtyard;\n";
        mine->uniform("fsPhPlayerPos", look.playerPos ? look.playerPos : playerPos_);
        mine->uniform("fsPhYardRadius", uniform(look.courtyardRadius));
      }
      if (hasVariantsB || hasWinAtlasB) {
        attrDecl += "\nattribute float aBldgHash;\nvarying float vFsBldgHash;";
        attrCopy += "vFsBldgHash = aBldgHash;\n";
      }
      mine->replaceText(ShaderPatch::Vertex, "attribute vec4 astyle;", attrDecl);
      mine->after(ShaderPatch::Vertex, "begin_vertex", attrCopy);
    }
    if (hasVariantsB && look.seed != 0) mine->uniform("fsPhSeed", uniform(look.seed));
    if (hasWinAtlasB) {
      mine->uniform("uWinAtlas", uniform(look.winAtlas));
      mine->uniform("uWinMask", uniform(look.winMask));
    }
    mine->replaceText(ShaderPatch::Fragment, "vec3 fsFacade(float style, vec3 base, vec4 uvd, vec3 wp, float dist, out float glass) {",
                      std::string(LOOK_GLOBALS) + LOOK_BLDG_EMIT_GLOBAL + code +
                          "vec3 fsFacade(float style, vec3 base, vec4 uvd, vec3 wp, float dist, out float glass) {\n  fsPhWinEmit = vec3( 0.0 );");
    mine->replaceText(ShaderPatch::Fragment,
                      "  float fine = 1.0 - smoothstep(25.0, 110.0, dist);\n"
                      "  float mid = 1.0 - smoothstep(120.0, 420.0, dist);",
                      "  float fine = 1.0 - smoothstep(95.0, 340.0, dist);\n"
                      "  float mid = 1.0 - smoothstep(420.0, 1150.0, dist);");
    mine->replaceText(ShaderPatch::Fragment, LOOK_FACADE_WINDOW_STOCK,
                      hasWinAtlasB ? LOOK_FACADE_WINDOW_ATLAS : LOOK_FACADE_WINDOW_PBR);
    // Strip redundant procedural fsFacade() noise/seams where the surface is covered by a Poly Haven texture.
    if (look.plaster.on() || look.concrete.on()) {
      mine->replaceText(ShaderPatch::Fragment, "  float grain = (fsNoise(wp.xz * 9.0 + wp.y * 7.0) - 0.5) * 0.06 * fine;",
                        look.selectiveCourtyard ? "  float grain = vFsCourtyard > 0.5 ? (fsNoise(wp.xz * 9.0 + wp.y * 7.0) - 0.5) * 0.06 * fine : 0.0;" : "  float grain = 0.0;");
    }
    if (!look.selectiveCourtyard && (look.roofTiles.on() || look.roofFlat.on() || look.roofMetal.on())) {
      std::string roofRepl = "  if (style > 7.5) {\n";
      if (!look.roofTiles.on()) {
        roofRepl += "    if (style < 8.5) {\n"
                    "      float row = fract(uvd.y / 0.33);\n"
                    "      float col = fract(uvd.x / 0.24 + 0.5 * floor(uvd.y / 0.33));\n"
                    "      c *= 0.86 + 0.14 * smoothstep(0.0, 0.25, row) * fine + (1.0 - fine) * 0.07;\n"
                    "      c *= 1.0 - 0.10 * step(col, 0.08) * fine;\n"
                    "    }\n";
      }
      if (!look.roofFlat.on()) {
        roofRepl += "    if (style >= 8.5 && style < 9.5) c *= 0.95 + 0.10 * fsNoise(wp.xz * 1.7);\n";
      }
      if (!look.roofMetal.on()) {
        roofRepl += "    if (style >= 9.5) c *= 0.92 + 0.08 * step(0.5, fract(uvd.x / 0.5)) * fine;\n";
      }
      roofRepl += "    return c;\n  }";
      mine->replaceText(ShaderPatch::Fragment,
                        "  if (style > 7.5) {\n"
                        "    // roofs: 8 tiles, 9 flat, 10 metal\n"
                        "    if (style < 8.5) {\n"
                        "      float row = fract(uvd.y / 0.33);\n"
                        "      float col = fract(uvd.x / 0.24 + 0.5 * floor(uvd.y / 0.33));\n"
                        "      c *= 0.86 + 0.14 * smoothstep(0.0, 0.25, row) * fine + (1.0 - fine) * 0.07;\n"
                        "      c *= 1.0 - 0.10 * step(col, 0.08) * fine;\n"
                        "    } else if (style < 9.5) {\n"
                        "      c *= 0.95 + 0.10 * fsNoise(wp.xz * 1.7);\n"
                        "    } else {\n"
                        "      c *= 0.92 + 0.08 * step(0.5, fract(uvd.x / 0.5)) * fine;\n"
                        "    }\n"
                        "    return c;\n"
                        "  }",
                        roofRepl);
    }
    if (look.brick.on()) {
      mine->replaceText(ShaderPatch::Fragment,
                        "  if (brick > 0.5) {\n"
                        "    float course = uvd.y / 0.0625;\n"
                        "    float bx = uvd.x / 0.25 + 0.5 * mod(floor(course), 2.0);\n"
                        "    vec2 bid = vec2(floor(bx), floor(course));\n"
                        "    float joint = max(1.0 - smoothstep(0.0, 0.09, fract(course)), 1.0 - smoothstep(0.0, 0.04, fract(bx)));\n"
                        "    c *= mix(1.0, 0.86 + 0.24 * fsHash(bid + floor(wp.xz)), fine);\n"
                        "    c = mix(c, vec3(0.62, 0.60, 0.56), joint * fine * 0.55);\n"
                        "    c *= 1.0 - 0.06 * fine * (fsNoise(wp.xz * 0.9 + wp.y * 0.7) - 0.5);\n"
                        "  }",
                        look.selectiveCourtyard
                            ? "  if (brick > 0.5 && vFsCourtyard > 0.5) {\n"
                              "    float course = uvd.y / 0.0625;\n"
                              "    float bx = uvd.x / 0.25 + 0.5 * mod(floor(course), 2.0);\n"
                              "    vec2 bid = vec2(floor(bx), floor(course));\n"
                              "    float joint = max(1.0 - smoothstep(0.0, 0.09, fract(course)), 1.0 - smoothstep(0.0, 0.04, fract(bx)));\n"
                              "    c *= mix(1.0, 0.86 + 0.24 * fsHash(bid + floor(wp.xz)), fine);\n"
                              "    c = mix(c, vec3(0.62, 0.60, 0.56), joint * fine * 0.55);\n"
                              "    c *= 1.0 - 0.06 * fine * (fsNoise(wp.xz * 0.9 + wp.y * 0.7) - 0.5);\n"
                              "  }"
                            : "  // Brickwork covered by a Poly Haven photo texture.");
    }
    mine->replaceText(ShaderPatch::Fragment, "  vec3 c = base + grain;", "  vec3 c = fsPhWall( base + grain, style, uvd, wp, dist );\n  fsPhGrain = fsPhLum( c ) / max( fsPhLum( base + grain ), 0.001 );");
    const std::pair<const char*, const TileLook::Slot*> slots[] = {
        {"fsPhRoofMetal", &look.roofMetal}, {"fsPhRoofFlat", &look.roofFlat}, {"fsPhRoofTiles", &look.roofTiles},
        {"fsPhBrick", &look.brick}, {"fsPhConcrete", &look.concrete}, {"fsPhPlaster", &look.plaster},
        {"fsPhPlaster2", &look.plaster2}, {"fsPhStone", &look.stone}, {"fsPhRoofTiles2", &look.roofTiles2}, {"fsPhRoofSlate", &look.roofSlate},
    };
    for (const auto& [name2, slot] : slots) {
      if (slot->on()) {
        mine->uniform(name2, uniform(slot->colour));
        bindMean(*mine, mb, std::string(name2) + "Mean", slot->colour);
      }
      if (slot->on() && slot->normal) mine->uniform(std::string(name2) + "N", uniform(slot->normal));
    }
    mine->after(ShaderPatch::Fragment, "normal_fragment_maps",
                std::string(code.find("fsPhWallNormal") != std::string::npos ? "normal = normalize( mix( fsPhWallNormal( normal, - vViewPosition, vFsStyle.x, vFsUvd, distance( vFsWorld, cameraPosition ) ), normal, fsGlass ) );\n" : "") +
                    "fsPhWallLight( vFsStyle.x, vFsUvd, fsGlass, diffuseColor.rgb );\n");
  } else if (kind == 3) {
    // Road markings (paintMat_) + compatibility with legacy GM_SETT gutters in .fsb.
    mine->replaceText(ShaderPatch::Vertex, "flat varying float vFsMat;", std::string("flat varying float vFsMat;\n") + LOOK_VARYING);
    mine->after(ShaderPatch::Vertex, "begin_vertex", LOOK_VERTEX);
    if (it->base->vertexSource.find("1.5e-5 * gl_Position.w") == std::string::npos) {
      mine->after(ShaderPatch::Vertex, "project_vertex", "gl_Position.z -= 1.5e-5 * gl_Position.w;\n");
    }
    const TileLook::Ground* asph = nullptr;
    const TileLook::Ground* sett = nullptr;
    for (const TileLook::Ground& g : look.ground) {
      if (!g.on() || g.mats == 0) continue;
      if (!asph && ((g.mats >> GM_ASPHALT) & 1u)) asph = &g;
      if (!sett && ((g.mats >> GM_SETT) & 1u)) sett = &g;
    }
    mine->replaceText(ShaderPatch::Fragment, "vec3 fsGround(float m, vec3 wp, float dist) {",
                      std::string("vec3 fsGround(float m, vec3 wp, float dist) {\n"
                                  "\tif ( m >= 19.5 ) return fsLin( m < 20.5 ? vec3( 0.95, 0.95, 0.93 ) : m < 21.5 ? vec3( 0.96, 0.79, 0.13 ) : m < 22.5 ? vec3( 0.74, 0.21, 0.17 ) : vec3( 0.16, 0.34, 0.74 ) );\n") +
                          (sett ? "\tif ( abs( m - 3.0 ) < 0.5 ) return fsLin( vec3( 0.43, 0.42, 0.41 ) );\n" : ""));
    mine->replaceText(ShaderPatch::Fragment, "void main() {", code + "void main() {");
    mine->replaceText(ShaderPatch::Fragment, "diffuseColor.rgb = fsGround(vFsMat, vFsWorld, distance(vFsWorld, cameraPosition));",
                      "vec3 fsPhStock = fsGround(vFsMat, vFsWorld, distance(vFsWorld, cameraPosition));\n"
                      "diffuseColor.rgb = fsPhPaint( fsPhStock, vFsMat, vFsPhLocal, vFsWorld, distance(vFsWorld, cameraPosition) );\n"
                      "fsPhGrain = fsPhLum( diffuseColor.rgb ) / max( fsPhLum( fsPhStock ), 0.001 );");
    mine->after(ShaderPatch::Fragment, "normal_fragment_maps",
                "normal = fsPhPaintNormal( normal, vFsMat, vFsPhLocal, vFsWorld, distance(vFsWorld, cameraPosition) );\n" +
                    std::string(wet ? "fsPhPaintLight( vFsMat, vFsWorld, uFsWet, smoothstep( 0.64, 0.74, fsWetNoise( vFsWetXZ * 0.23 ) ) * smoothstep( 0.55, 1.0, uFsWet ) );\n"
                                    : "fsPhPaintLight( vFsMat, vFsWorld, 0.0, 0.0 );\n"));
    if (asph) {
      mine->uniform("fsPhPaintAsph", uniform(asph->colour));
      bindMean(*mine, mb, "fsPhPaintAsphMean", asph->colour);
    }
    if (sett) {
      mine->uniform("fsPhPaintSett", uniform(sett->colour));
      bindMean(*mine, mb, "fsPhPaintSettMean", sett->colour);
      if (sett->normal) mine->uniform("fsPhPaintSettN", uniform(sett->normal));
    }
  } else if (kind == 4) {
    // Structures (bridges, tunnels, retaining walls, parapets, railings, sound barriers, hedges).
    mine->after(ShaderPatch::Vertex, "common", "varying vec3 vFsWorld;\n");
    mine->after(ShaderPatch::Vertex, "begin_vertex", "vFsWorld = ( modelMatrix * vec4( transformed, 1.0 ) ).xyz;\n");
    mine->after(ShaderPatch::Fragment, "common", "varying vec3 vFsWorld;\n");
    mine->replaceText(ShaderPatch::Fragment, "void main() {", code + "void main() {");
    mine->after(ShaderPatch::Fragment, "normal_fragment_maps",
                "fsPhStructShade( diffuseColor.rgb, normal, - vViewPosition, vFsWorld, distance( vFsWorld, cameraPosition ) );\n");
    const TileLook::Slot& conc = look.concrete.on() ? look.concrete : (look.roofFlat.on() ? look.roofFlat : look.plaster);
    const TileLook::Slot& grass = look.grass.on() ? look.grass : look.soil;
    if (conc.on()) {
      mine->uniform("fsPhStructConc", uniform(conc.colour));
      bindMean(*mine, mb, "fsPhStructConcMean", conc.colour);
      if (!look.cheap && conc.normal) mine->uniform("fsPhStructConcN", uniform(conc.normal));
    }
    if (grass.on()) {
      mine->uniform("fsPhStructGrass", uniform(grass.colour));
      bindMean(*mine, mb, "fsPhStructGrassMean", grass.colour);
    }
  } else if (kind == 5) {
    // Measured facade details (fdet: window glass/frames/sills, balcony slabs/railings, doors, steps).
    mine->after(ShaderPatch::Vertex, "common", "varying vec3 vFsWorld;\n");
    mine->after(ShaderPatch::Vertex, "begin_vertex", "vFsWorld = ( modelMatrix * vec4( transformed, 1.0 ) ).xyz;\n");
    mine->after(ShaderPatch::Fragment, "common", "varying vec3 vFsWorld;\n");
    mine->replaceText(ShaderPatch::Fragment, "void main() {", code + "void main() {");
    mine->after(ShaderPatch::Fragment, "normal_fragment_maps",
                "fsPhDetailShade( diffuseColor.rgb, normal, vFsWorld, distance( vFsWorld, cameraPosition ) );\n");
    const TileLook::Slot& conc = look.concrete.on() ? look.concrete : (look.roofFlat.on() ? look.roofFlat : look.plaster);
    if (conc.on()) {
      mine->uniform("fsPhDetConc", uniform(conc.colour));
      bindMean(*mine, mb, "fsPhDetConcMean", conc.colour);
    }
  }
  if (!mb.items.empty()) meanBindings().push_back(std::move(mb));
  it->mine = mine;
  material->patch = mine;
  material->needsUpdate();
}

void TileManager::setLook(std::shared_ptr<const TileLook> look) {
  {
    std::unique_lock<std::shared_mutex> cfgLock(configMutex_);
    look_ = std::move(look);
  }
  lookFollow();
}

void TileManager::lookFollow() {
  std::shared_lock<std::shared_mutex> cfgLock(configMutex_);
  refreshMeanBindings();
  if (!look_ && looked_.empty()) return;
  std::erase_if(looked_, [](const Looked& l) { return l.material.expired(); });
  lookOn(groundMat_, 0);
  lookOn(paintMat_, 3);
  lookOn(bldgMat_, 2);
  lookOn(structMat_, 4);
  lookOn(detailMat_, 5);
  for (auto& [key, tile] : tiles)
    for (const ObjectPtr& child : tile->group->children) {
      const std::shared_ptr<LOD> lod = std::dynamic_pointer_cast<LOD>(child);
      if (!lod || lod->levels.empty()) continue;
      if (const std::shared_ptr<Mesh> mesh = std::dynamic_pointer_cast<Mesh>(lod->levels[0].object)) lookOn(mesh->material, 1);
      break;
    }
  if (!look_) looked_.clear();
}

// --- 2.6.x lane look (look-1): what shades the ground near houses ---
void TileManager::lookFollow(double x, double z) {
  playerPos_->value = Vector3(x, 0, z);
  lookFollow();
  if (look_) lookAo(x, z);
}

/**
 * The map of what shades the ground (fsPhAoGround): the houses' footprints – their roofs seen from above – in a square
 * round the camera (512 cells of half a metre, a phone 256), blurred twice by a box of a metre: next to a wall about
 * half of it is house, in a corner three quarters.  Made anew when the camera has gone a quarter of the square or the
 * loaded tiles changed; between, nothing is done.
 */
void TileManager::lookAo(double x, double z) {
  const int N = look_ && look_->cheap ? 256 : 512;
  const double cell = 0.5, side = N * cell;
  size_t stamp = 1469598103934665603ull;
  for (const auto& [key, tile] : tiles)
    for (const ObjectPtr& c : tile->group->children)
      if (c->name == "bldg")
        if (const auto m = std::dynamic_pointer_cast<Mesh>(c); m && m->geometry && m->geometry->index)
          stamp = (stamp ^ reinterpret_cast<size_t>(m->geometry->index.get())) * 1099511628211ull;
  stamp ^= static_cast<size_t>(N);
  if (aoHave_ && stamp == aoStamp_ && std::abs(x - aoX_) < side / 4 && std::abs(z - aoZ_) < side / 4) return;
  aoHave_ = true;
  aoStamp_ = stamp;
  // (on whole cells: the map does not crawl as the camera moves)
  aoX_ = std::round(x / (cell * 8)) * cell * 8;
  aoZ_ = std::round(z / (cell * 8)) * cell * 8;
  const double x0 = aoX_ - side / 2, z0 = aoZ_ - side / 2;
  std::vector<float> in(static_cast<size_t>(N) * static_cast<size_t>(N), 0.0f);
  for (const auto& [key, tile] : tiles) {
    const TileHeader& h = tile->header;
    const double half = h.size / 2 + 50;
    if (h.cx + half < x0 || h.cx - half > x0 + side || h.cz + half < z0 || h.cz - half > z0 + side) continue;
    for (const ObjectPtr& c : tile->group->children) {
      if (c->name != "bldg") continue;
      const auto m = std::dynamic_pointer_cast<Mesh>(c);
      if (!m || !m->geometry || !m->geometry->index || !m->geometry->position()) continue;
      const BufferAttribute& pos = *m->geometry->position();
      const BufferAttribute& idx = *m->geometry->index;
      const size_t tris = idx.length() / 3;
      for (size_t t = 0; t < tris; t++) {
        double px[3], pz[3], py[3];
        for (int k = 0; k < 3; k++) {
          const size_t v = static_cast<size_t>(idx.at(t * 3 + static_cast<size_t>(k)));
          px[k] = h.cx + pos.at(v * 3) * POS_XZ_SCALE;
          py[k] = h.yBase + pos.at(v * 3 + 1) * POS_Y_SCALE;
          pz[k] = h.cz + pos.at(v * 3 + 2) * POS_XZ_SCALE;
        }
        // (a roof: its normal points up – the walls stand on its outline)
        const double ux = px[1] - px[0], uy = py[1] - py[0], uz = pz[1] - pz[0], vx = px[2] - px[0], vy = py[2] - py[0], vz = pz[2] - pz[0];
        const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        if (std::abs(ny) < 0.35 * std::sqrt(nx * nx + ny * ny + nz * nz) || std::abs(ny) < 1e-9) continue;
        const int i0 = std::max(0, static_cast<int>(std::floor((std::min({px[0], px[1], px[2]}) - x0) / cell)));
        const int i1 = std::min(N - 1, static_cast<int>(std::floor((std::max({px[0], px[1], px[2]}) - x0) / cell)));
        const int j0 = std::max(0, static_cast<int>(std::floor((std::min({pz[0], pz[1], pz[2]}) - z0) / cell)));
        const int j1 = std::min(N - 1, static_cast<int>(std::floor((std::max({pz[0], pz[1], pz[2]}) - z0) / cell)));
        if (i0 > i1 || j0 > j1) continue;
        const double area = (px[1] - px[0]) * (pz[2] - pz[0]) - (px[2] - px[0]) * (pz[1] - pz[0]);
        for (int j = j0; j <= j1; j++)
          for (int i = i0; i <= i1; i++) {
            const double cx = x0 + (i + 0.5) * cell, cz = z0 + (j + 0.5) * cell;
            double w[3];
            for (int k = 0; k < 3; k++) {
              const int a = (k + 1) % 3, b = (k + 2) % 3;
              w[k] = ((px[b] - px[a]) * (cz - pz[a]) - (cx - px[a]) * (pz[b] - pz[a])) * (area < 0 ? -1 : 1);
            }
            if (w[0] >= 0 && w[1] >= 0 && w[2] >= 0) in[static_cast<size_t>(j) * static_cast<size_t>(N) + static_cast<size_t>(i)] = 1.0f;
          }
      }
    }
  }
  // Two-pass separable box blur across rows and columns (independent per row/column via parallelFor).
  std::vector<float> tmp(in.size());
  const int R = 2;
  for (int pass = 0; pass < 2; pass++) {
    parallelFor(static_cast<size_t>(N), [&](size_t j) {
      float sum = 0;
      const size_t row = j * static_cast<size_t>(N);
      for (int i = -R; i <= R; i++) sum += in[row + static_cast<size_t>(std::clamp(i, 0, N - 1))];
      for (int i = 0; i < N; i++) {
        tmp[row + static_cast<size_t>(i)] = sum / (2 * R + 1);
        sum += in[row + static_cast<size_t>(std::min(N - 1, i + R + 1))] - in[row + static_cast<size_t>(std::max(0, i - R))];
      }
    }, 32);
    parallelFor(static_cast<size_t>(N), [&](size_t i) {
      float sum = 0;
      for (int j = -R; j <= R; j++) sum += tmp[static_cast<size_t>(std::clamp(j, 0, N - 1)) * static_cast<size_t>(N) + i];
      for (int j = 0; j < N; j++) {
        in[static_cast<size_t>(j) * static_cast<size_t>(N) + i] = sum / (2 * R + 1);
        sum += tmp[static_cast<size_t>(std::min(N - 1, j + R + 1)) * static_cast<size_t>(N) + i] - tmp[static_cast<size_t>(std::max(0, j - R)) * static_cast<size_t>(N) + i];
      }
    }, 32);
  }
  std::vector<uint8_t> bytes(in.size());
  parallelFor(in.size(), [&](size_t i) {
    bytes[i] = static_cast<uint8_t>(std::clamp(in[i], 0.0f, 1.0f) * 255.0f + 0.5f);
  }, 4096);
  if (!aoTex_ || aoTex_->width != N) {
    aoTex_ = dataTexture(std::move(bytes), N, N, PixelFormat::Red);
    aoTex_->magFilter = Filter::Linear;
    aoTex_->minFilter = Filter::Linear;
    aoTex_->generateMipmaps = false;
    aoMap_->value = aoTex_;
  } else {
    *aoTex_->data = std::move(bytes);
  }
  aoTex_->needsUpdate();
  aoAt_->value = Vector4(x0, z0, 1 / side, 1);
}

namespace {
const UniformPtr& fixedUniform(int which) {
  static const UniformPtr u[4] = {uniform(Vector3(0.4, 0.7, 0.3).normalize()), uniform(Color(0x3a74c6)), uniform(Color(0xc2d3e4)), uniform(Color(0xfff2d0))};
  return u[which];
}
}  // namespace

void TileManager::lookSkyUniforms(ShaderPatch& patch, const TileLook& look) {
  patch.uniform("fsPhSunDir", look.sunDir ? look.sunDir : fixedUniform(0));
  patch.uniform("fsPhZenith", look.zenith ? look.zenith : fixedUniform(1));
  patch.uniform("fsPhHorizon", look.horizon ? look.horizon : fixedUniform(2));
  patch.uniform("fsPhSunCol", look.sunColor ? look.sunColor : fixedUniform(3));
}
// --- lane look: end ---

size_t TileManager::looked() const {
  size_t n = 0;
  for (const Looked& l : looked_) {
    // paintMat_, structMat_, and detailMat_ follow the look without changing the legacy count (ground + bldg + terrain).
    if (l.kind >= 3) continue;
    const MaterialPtr m = l.material.lock();
    n += m && m->patch == l.mine && l.mine != l.base ? 1 : 0;
  }
  return n;
}

// --- lane t: end ---

}  // namespace fs
