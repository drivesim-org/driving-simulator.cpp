// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2: what the world editor asks of the tiles (docs/EDITOR.md 4.9, 6.2): a loaded tile's lists made
 * anew from the lists of its file, and triangles masked out of its baked meshes.  (In a file of its
 * own: render/tiles.cpp is built with less optimisation in the browser build – CMakeLists.txt.)
 */
#include <algorithm>

#include "render/assetmodels.h"
#include "render/coveredge.h"
#include "render/facadedetail.h"
#include "render/terrainedit.h"
#include "render/tiles.h"
#include "world/cover.h"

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
    if (patchTile) patchTile(tile.data);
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

/** (lane B) the triangles that stay: `gone(x, y, z, nx, ny, nz)` asked with each one's middle and its normal (by its winding, not of unit length) */
AttrPtr maskedFaces(const BufferAttribute& position, const BufferAttribute& index, const std::function<bool(double x, double y, double z, double nx, double ny, double nz)>& gone, size_t* taken) {
  const size_t n = index.length() / 3;
  std::vector<uint32_t> kept;
  kept.reserve(n * 3);
  size_t out = 0;
  for (size_t t = 0; t < n; t++) {
    const size_t a = static_cast<size_t>(index.at(t * 3)), b = static_cast<size_t>(index.at(t * 3 + 1)), c = static_cast<size_t>(index.at(t * 3 + 2));
    const double ax = position.at(a * 3), ay = position.at(a * 3 + 1), az = position.at(a * 3 + 2);
    const double bx = position.at(b * 3), by = position.at(b * 3 + 1), bz = position.at(b * 3 + 2);
    const double cx = position.at(c * 3), cy = position.at(c * 3 + 1), cz = position.at(c * 3 + 2);
    const double ux = bx - ax, uy = by - ay, uz = bz - az, vx = cx - ax, vy = cy - ay, vz = cz - az;
    if (gone((ax + bx + cx) / 3, (ay + by + cy) / 3, (az + bz + cz) / 3, uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx)) {
      out++;
      continue;
    }
    kept.insert(kept.end(), {static_cast<uint32_t>(a), static_cast<uint32_t>(b), static_cast<uint32_t>(c)});
  }
  if (taken) *taken = out;
  if (index.type == AttrType::U16) return std::make_shared<BufferAttribute>(std::vector<uint16_t>(kept.begin(), kept.end()), 1);
  return std::make_shared<BufferAttribute>(std::move(kept), 1);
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
    // (the squares' meshes are placed so that their corners are those of the tile's other meshes: round its middle)
    AttrPtr kept = maskedFaces(
        *g.position(), *g.index,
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
  for (size_t t = 0; t < n; t++) {
    const size_t a = static_cast<size_t>(index.at(t * 3)), b = static_cast<size_t>(index.at(t * 3 + 1)), c = static_cast<size_t>(index.at(t * 3 + 2));
    const double x = (position.at(a * 3) + position.at(b * 3) + position.at(c * 3)) / 3;
    const double y = (position.at(a * 3 + 1) + position.at(b * 3 + 1) + position.at(c * 3 + 1)) / 3;
    const double z = (position.at(a * 3 + 2) + position.at(b * 3 + 2) + position.at(c * 3 + 2)) / 3;
    if (gone(x, y, z)) {
      out++;
      continue;
    }
    kept.insert(kept.end(), {static_cast<uint32_t>(a), static_cast<uint32_t>(b), static_cast<uint32_t>(c)});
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
  const std::shared_ptr<Mesh> mesh = ownMesh(tile, layer);
  if (!mesh) return 0;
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
    kept = maskedFaces(
        *g.position(), *whole,
        [&](double x, double y, double z, double nx, double ny, double nz) {
          return gone(h.cx + x * POS_XZ_SCALE, h.yBase + y * POS_Y_SCALE, h.cz + z * POS_XZ_SCALE, nx * POS_Y_SCALE * POS_XZ_SCALE, ny * POS_XZ_SCALE * POS_XZ_SCALE, nz * POS_XZ_SCALE * POS_Y_SCALE);
        },
        &taken);
    if (taken == 0) kept = whole;
  }
  // (2.4, lane t: what this mask left is kept – `remask` puts the second mask over it again)
  const std::string mk = key + "\n" + layer;
  if (taken > 0) lastMask_[mk] = {whole, kept};
  else lastMask_.erase(mk);
  // (those of tiles no longer loaded go now and then)
  if (lastMask_.size() > 64)
    for (auto e = lastMask_.begin(); e != lastMask_.end();) e = tiles.count(e->first.substr(0, e->first.find('\n'))) ? std::next(e) : lastMask_.erase(e);
  return taken + maskAlsoOver(tile, layer, g, whole, kept);
}

// (2.4, lane t) the second mask over what the last `mask` left (or the whole index)
size_t TileManager::maskAlsoOver(LoadedTile& tile, const std::string& layer, BufferGeometry& g, const AttrPtr& whole, const AttrPtr& left) {
  auto full = std::find_if(tile.fullIndex.begin(), tile.fullIndex.end(), [&](const auto& e) { return e.first == layer; });
  AttrPtr now = left;
  size_t taken = 0;
  if (maskAlso) {
    const TileHeader& h = tile.header;
    const std::function<bool(const std::string&, double, double, double)>& also = maskAlso;
    AttrPtr more = maskedFaces(
        *g.position(), *left, [&](double x, double y, double z, double, double, double) { return also(layer, h.cx + x * POS_XZ_SCALE, h.yBase + y * POS_Y_SCALE, h.cz + z * POS_XZ_SCALE); }, &taken);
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
  const std::shared_ptr<Mesh> mesh = ownMesh(tile, layer);
  if (!mesh) return;
  BufferGeometry& g = *mesh->geometry;
  auto full = std::find_if(tile.fullIndex.begin(), tile.fullIndex.end(), [&](const auto& e) { return e.first == layer; });
  const AttrPtr whole = full != tile.fullIndex.end() ? full->second : g.index;
  // (what the last mask left – only if it was made of this tile's mesh as it is now: a tile read again has another)
  const auto had = lastMask_.find(key + "\n" + layer);
  const AttrPtr left = had != lastMask_.end() && had->second.first == whole ? had->second.second : whole;
  maskAlsoOver(tile, layer, g, whole, left);
}

bool TileManager::overlay(const std::string& key, const std::string& layer, const std::vector<double>& pos, const std::vector<uint32_t>& idx, const std::vector<double>& a8) {
  const auto it = tiles.find(key);
  if (it == tiles.end()) return false;
  LoadedTile& tile = *it->second;
  const auto had = std::find_if(tile.overlays.begin(), tile.overlays.end(), [&](const auto& e) { return e.first == layer; });
  if (had != tile.overlays.end()) {
    // (one of the tile's own parts goes: what the listeners hung behind them moves up)
    const auto at = std::find(tile.group->children.begin(), tile.group->children.end(), ObjectPtr(had->second));
    if (at != tile.group->children.end() && static_cast<size_t>(at - tile.group->children.begin()) < tile.ownParts) tile.ownParts--;
    tile.group->remove(had->second);
    if (had->second->geometry) had->second->geometry->dispose();
    tile.overlays.erase(had);
  }
  if (idx.empty() || pos.empty()) return true;
  // (lane B, B1: buildings made anew – "bldg": eight numbers per corner in `a8`: style, r, g, b, then u, v, the wall's
  // length and its height in metres – the facades' numbers, editor/tools/building.h)
  // (… and "fdet": the details of their facades – windows, doors, steps, balconies – r, g, b per corner, in the material
  // of the measured details of the map's walls: render/facadedetail.h)
  // (lane B, R4: "pmark" – the paint of parking areas, beside the roads' own: editor/tools/parking.h)
  // (B4: "skin:<asset>" – an imported picture on the walls and roofs of buildings made anew: u, v per corner in `a8`,
  // editor/tools/building.cpp overlayRemade; its material is the picture's – render/assetmodels.h)
  const bool skin = layer.rfind("skin:", 0) == 0;
  const MaterialPtr mat = skin ? AssetModels::get().skin(layer.substr(5)) : layer == "ground" ? groundMat_ : layer == "mark" || layer == "pmark" ? paintMat_ : layer == "struct" || layer == "rails" /* 2.4, lane t: tracks drawn anew */ ? structMat_ : layer == "bldg" ? (facades_ ? bldgMat_ : plainMat_) : layer == "fdet" ? detailMat_ : layer == "glow" /* 2.5.0, lane z: a tunnel's lamps */ ? glowMat_ : nullptr;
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
    g->setAttribute("astyle", std::make_shared<BufferAttribute>(std::move(bytes), 4));
    g->setAttribute("auvd", std::make_shared<BufferAttribute>(std::move(uvd), 4));
  } else g->setAttribute("amat", std::make_shared<BufferAttribute>(std::move(bytes), 1));
  g->computeVertexNormals();
  g->computeBoundingSphere();
  auto m = make<Mesh>(g, mat);
  m->position.set(h.cx, h.yBase, h.cz);
  m->scale.set(POS_XZ_SCALE, POS_Y_SCALE, POS_XZ_SCALE);
  m->updateMatrix();
  m->matrixAutoUpdate = false;
  m->name = layer;
  if (layer == "ground") m->receiveShadow = true;
  else if (layer == "mark" || layer == "pmark") m->renderOrder = 1;
  else m->castShadow = m->receiveShadow = true;
  // among the tile's own parts (behind them hangs what the listeners put there – retile takes that away)
  tile.group->add(m);
  if (tile.ownParts > 0 && tile.ownParts < tile.group->children.size()) {
    std::vector<ObjectPtr>& c = tile.group->children;
    std::rotate(c.begin() + static_cast<long>(tile.ownParts), c.end() - 1, c.end());
    tile.ownParts++;
  }
  tile.overlays.emplace_back(layer, m);
  return true;
}

}  // namespace fs
