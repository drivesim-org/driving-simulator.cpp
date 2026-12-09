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

#include "core/geom.h"
#include "render/assetmodels.h"
#include "render/coveredge.h"
#include "render/facadedetail.h"
#include "render/terrainedit.h"
#include "render/tiles.h"
#include "world/cover.h"
#include "world/grid.h"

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
  const bool onGround = skin && layer.size() > 7 && layer.compare(layer.size() - 2, 2, "#s") == 0;
  const std::string skinId = skin ? layer.substr(5, layer.size() - 5 - (onGround ? 2 : 0)) : std::string();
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
  m->name = onGround ? "skin:" + skinId : layer;
  if (layer == "ground" || onGround) m->receiveShadow = true;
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
    u = (a * c + b * sn) / m;
    v = (-a * sn + b * c) / m;
  }
};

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
    if (o.first.rfind("skin:", 0) == 0 && o.first.size() > 7 && o.first.compare(o.first.size() - 2, 2, "#s") == 0) mine.push_back(o.first);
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
  std::map<std::string, SkinOut> out;
  Surfaced state;
  std::shared_ptr<Mesh> own = ownMesh(tile, "ground");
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
        if (s.mats == 0 || (!s.everywhere && (mx < s.x0 || mx > s.x1 || mz < s.z0 || mz > s.z1))) continue;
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
  // the terrain inside an outline: a mesh of the picture laid on it, cut to the outline cell by cell
  for (const SurfaceUv& p : here) {
    const patch::SurfacePicture& s = p.s;
    if (!s.terrain || s.everywhere) continue;
    const double x0 = std::max(tx0, s.x0), z0 = std::max(tz0, s.z0), x1 = std::min(tx1, s.x1), z1 = std::min(tz1, s.z1);
    if (!(x1 > x0) || !(z1 > z0)) continue;
    double step = 2;
    while ((x1 - x0) * (z1 - z0) / (step * step) > 20000) step *= 2;
    SkinOut& o = out[s.asset];
    for (double cz = std::floor(z0 / step) * step; cz < z1; cz += step)
      for (double cx = std::floor(x0 / step) * step; cx < x1; cx += step) {
        // (a cell belongs to the tile its middle lies in: the neighbours' meshes meet without lying twice)
        const double ax = std::max(cx, tx0), bx = std::min(cx + step, tx1), az = std::max(cz, tz0), bz = std::min(cz + step, tz1);
        if (!(bx > ax) || !(bz > az)) continue;
        std::vector<double> poly = clipAxis(s.ring, true, ax, true);
        poly = clipAxis(poly, true, bx, false);
        poly = clipAxis(poly, false, az, true);
        poly = clipAxis(poly, false, bz, false);
        const size_t n = poly.size() / 2;
        if (n < 3) continue;
        const uint32_t first = static_cast<uint32_t>(o.pos.size() / 3);
        bool whole = true;
        std::vector<double> ys(n);
        for (size_t i = 0; i < n && whole; i++) {
          // (asked a hair inside the tile: a place on its rim is the neighbour's, which need not be here)
          ys[i] = heightAt(std::clamp(poly[i * 2], tx0 + 0.01, tx1 - 0.01), std::clamp(poly[i * 2 + 1], tz0 + 0.01, tz1 - 0.01));
          whole = ys[i] == ys[i];
        }
        if (!whole) continue;
        for (size_t i = 0; i < n; i++) {
          o.pos.insert(o.pos.end(), {poly[i * 2], ys[i] + 0.04, poly[i * 2 + 1]});
          double u, w;
          p.at(poly[i * 2], poly[i * 2 + 1], u, w);
          o.uv.insert(o.uv.end(), {u, w});
        }
        for (size_t i = 1; i + 1 < n; i++) {
          const double area2 = (poly[i * 2] - poly[0]) * (poly[(i + 1) * 2 + 1] - poly[1]) - (poly[(i + 1) * 2] - poly[0]) * (poly[i * 2 + 1] - poly[1]);
          if (std::abs(area2) < 1e-6) continue;
          // (seen from above: the triangle's front is its upper side)
          const uint32_t b = first + static_cast<uint32_t>(area2 < 0 ? i : i + 1), c = first + static_cast<uint32_t>(area2 < 0 ? i + 1 : i);
          o.idx.insert(o.idx.end(), {first, b, c});
          state.triangles++;
        }
      }
  }
  for (const auto& [asset, o] : out)
    if (!o.idx.empty()) overlay(tile.key, "skin:" + asset + "#s", o.pos, o.idx, o.uv);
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

const char* const LOOK_VARYING = "varying vec2 vFsPhLocal;\n";
const char* const LOOK_VERTEX = "vFsPhLocal = ( modelMatrix * vec4( position, 0.0 ) ).xz;\n";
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
 * `fsPhDetail`: the picture's *detail* – its brightness over its mean (its smallest copy): 1 on average, so the
 * colour stays the map's (a verge green, a house its own colour), and only the light and dark of the picture is
 * added.  `strength` is an exponent: 1 the picture's own contrast in linear light.
 */
const char* const LOOK_COMMON =
    "float fsPhHash( vec2 p ) { p = fract( p * vec2( 123.34, 456.21 ) ); p += dot( p, p + 45.32 ); return fract( p.x * p.y ); }\n"
    "float fsPhNoise( vec2 p ) {\n"
    "\tvec2 i = floor( p ); vec2 f = fract( p ); f = f * f * ( 3.0 - 2.0 * f );\n"
    "\treturn mix( mix( fsPhHash( i ), fsPhHash( i + vec2( 1.0, 0.0 ) ), f.x ), mix( fsPhHash( i + vec2( 0.0, 1.0 ) ), fsPhHash( i + vec2( 1.0, 1.0 ) ), f.x ), f.y );\n"
    "}\n"
    "vec4 fsPhPair( sampler2D t, vec2 uv, vec2 w, vec2 dx, vec2 dy ) {\n"
    "\tfloat k = fsPhNoise( w ) * 8.0; float i = floor( k );\n"
    "\tvec4 a = textureGrad( t, uv + sin( vec2( 3.0, 7.0 ) * i ), dx, dy );\n"
    "\tvec4 b = textureGrad( t, uv + sin( vec2( 3.0, 7.0 ) * ( i + 1.0 ) ), dx, dy );\n"
    "\treturn mix( a, b, smoothstep( 0.2, 0.8, fract( k ) ) );\n"
    "}\n"
    "vec4 fsPhTex( sampler2D t, vec2 p, float k, float kFar, vec2 w, float far, vec4 d ) {\n"
    "\tvec4 c = fsPhPair( t, p * k, w, d.xy * k, d.zw * k );\n"
    "\tif ( far > 0.001 ) c = mix( c, fsPhPair( t, p * kFar, w * 0.31 + 41.0, d.xy * kFar, d.zw * kFar ), far );\n"
    "\treturn c;\n"
    "}\n"
    "vec4 fsPhFlat( sampler2D t, vec2 p, float k, vec4 d ) { return textureGrad( t, p * k, d.xy * k, d.zw * k ); }\n"
    "float fsPhLum( vec3 c ) { return dot( c, vec3( 0.2126, 0.7152, 0.0722 ) ); }\n"
    "float fsPhDetail( sampler2D t, vec4 s, float strength ) {\n"
    "\treturn pow( max( fsPhLum( s.rgb ), 0.002 ) / max( fsPhLum( textureLod( t, vec2( 0.5 ), 12.0 ).rgb ), 0.02 ), strength );\n"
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

}  // namespace

std::string TileManager::lookShader(const TileLook& look, const std::string& kind) {
  std::string code;
  if (kind == "ground") {
    std::string colours, normals;
    for (size_t i = 0; i < look.ground.size(); i++) {
      const TileLook::Ground& g = look.ground[i];
      if (!g.on() || g.mats == 0) continue;
      const std::string n = std::to_string(i);
      code += "uniform sampler2D fsPhC" + n + ";\n";
      const std::string sample = sampleOf("fsPhC" + n, g, "p", "wp.xz", true);
      // its colour at the stock colour's brightness (asphalt, paving: the picture's hue and grain, as light as the game's
      // own and as it varies over tens of metres – Clean Asphalt by its own colour was near black), or its detail over the
      // stock colour (a verge stays green)
      colours += "\tif ( " + matIs(g.mats) + " ) return " +
                 (g.detail ? "stock * fsPhDetail( fsPhC" + n + ", " + sample + ", 0.85 );\n"
                           : sample + ".rgb * ( fsPhLum( stock ) / max( fsPhLum( textureLod( fsPhC" + n + ", vec2( 0.5 ), 12.0 ).rgb ), 0.02 ) );\n");
      if (g.normal && !g.detail) {
        code += "uniform sampler2D fsPhN" + n + ";\n";
        normals += "\tif ( " + matIs(g.mats) + " ) { vec3 t = " + sampleOf("fsPhN" + n, g, "p", "wp.xz", true) +
                   ".xyz * 2.0 - 1.0; return normalize( n + ( viewMatrix * vec4( t.x, 0.0, t.y, 0.0 ) ).xyz * 0.7 * ( 1.0 - far ) ); }\n";
      }
    }
    if (colours.empty()) return "";
    code = std::string(LOOK_VARYING) + LOOK_COMMON + code;
    const char* head = "\tvec4 d = vec4( dFdx( p ), dFdy( p ) );\n\tfloat far = smoothstep( 10.0, 60.0, dist ) * 0.55;\n";
    code += "vec3 fsPhGround( vec3 stock, float m, vec2 p, vec3 wp, float dist ) {\n" + std::string(head) + colours + "\treturn stock;\n}\n";
    code += "vec3 fsPhGroundNormal( vec3 n, float m, vec2 p, vec3 wp, float dist ) {\n" + std::string(head) + normals + "\treturn n;\n}\n";
    return code;
  }
  if (kind == "terrain") {
    const TileLook::Slot& grass = look.grass.on() ? look.grass : look.soil;
    const TileLook::Slot& soil = look.soil.on() ? look.soil : look.grass;
    if (!grass.on()) return "";
    code = std::string(LOOK_VARYING) + "uniform sampler2D fsPhGrass;\nuniform sampler2D fsPhSoil;\n" + LOOK_COMMON;
    code += "vec3 fsPhTerrain( vec3 c, vec2 p, vec3 wp ) {\n"
            "\tvec4 d = vec4( dFdx( p ), dFdy( p ) );\n"
            "\tfloat far = smoothstep( 12.0, 80.0, distance( wp, cameraPosition ) ) * 0.6;\n"
            "\tfloat green = clamp( ( c.g - max( c.r, c.b ) ) * 10.0, 0.0, 1.0 );\n"
            "\tfloat g = green > 0.001 ? fsPhDetail( fsPhGrass, " + sampleOf("fsPhGrass", grass, "p", "wp.xz", true) + ", 0.85 ) : 1.0;\n"
            "\tfloat s = green < 0.999 ? fsPhDetail( fsPhSoil, " + sampleOf("fsPhSoil", soil, "p", "wp.xz", true) + ", 0.7 ) : 1.0;\n"
            "\treturn c * mix( s, g, green );\n}\n";
    return code;
  }
  if (kind == "building") {
    // (the facade's colours are the eye's – fsFacade's result is made linear after it: the detail as the eye sees it, strength / 2.2)
    const auto slot = [&](const TileLook::Slot& s, const char* name, const std::string& when, double strength) {
      if (!s.on()) return std::string();
      code += std::string("uniform sampler2D ") + name + ";\n";
      return "\tif ( " + when + " ) return c * fsPhDetail( " + name + ", " + sampleOf(name, s, "uvd.xy", "uvd.xy", false) + ", " + num(strength / 2.2) + " );\n";
    };
    std::string body;
    body += slot(look.roofMetal, "fsPhRoofMetal", "style > 9.5", 0.9);
    body += slot(look.roofFlat, "fsPhRoofFlat", "style > 8.5 && style <= 9.5", 0.8);
    body += slot(look.roofTiles, "fsPhRoofTiles", "style > 7.5 && style <= 8.5", 1.0);
    body += slot(look.brick, "fsPhBrick", "style > 5.5 && style < 6.5", 0.9);
    body += slot(look.concrete, "fsPhConcrete", "style > 1.5 && style < 4.5", 0.8);
    body += slot(look.plaster, "fsPhPlaster", "style < 7.5", 0.9);
    if (body.empty()) return "";
    return code + LOOK_COMMON + "vec3 fsPhWall( vec3 c, float style, vec4 uvd, vec3 wp, float dist ) {\n\tvec4 d = vec4( dFdx( uvd.xy ), dFdy( uvd.xy ) );\n\tfloat far = smoothstep( 20.0, 90.0, dist ) * 0.5;\n" + body + "\treturn c;\n}\n";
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
  const std::string name = kind == 0 ? "ground" : kind == 1 ? "terrain" : "building";
  const std::string code = look_ && it->base ? lookShader(*look_, name) : std::string();
  if (code.empty()) {
    // (off, or nothing of this kind is here: as it was)
    if (material->patch != it->base) {
      material->patch = it->base;
      material->needsUpdate();
    }
    it->mine = it->base;
    return;
  }
  auto mine = std::make_shared<ShaderPatch>(*it->base);
  mine->key = it->base->key + "|fsph:" + name + ":" + key;
  const TileLook& look = *look_;
  if (kind == 0) {
    mine->replaceText(ShaderPatch::Vertex, "flat varying float vFsMat;", std::string("flat varying float vFsMat;\n") + LOOK_VARYING);
    mine->after(ShaderPatch::Vertex, "begin_vertex", LOOK_VERTEX);
    mine->replaceText(ShaderPatch::Fragment, "void main() {", code + "void main() {");
    mine->replaceText(ShaderPatch::Fragment, "diffuseColor.rgb = fsGround(vFsMat, vFsWorld, distance(vFsWorld, cameraPosition));",
                      "diffuseColor.rgb = fsPhGround( fsGround(vFsMat, vFsWorld, distance(vFsWorld, cameraPosition)), vFsMat, vFsPhLocal, vFsWorld, distance(vFsWorld, cameraPosition) );");
    mine->after(ShaderPatch::Fragment, "normal_fragment_maps", "normal = fsPhGroundNormal( normal, vFsMat, vFsPhLocal, vFsWorld, distance(vFsWorld, cameraPosition) );\n");
    for (size_t i = 0; i < look.ground.size(); i++) {
      if (!look.ground[i].on() || look.ground[i].mats == 0) continue;
      mine->uniform("fsPhC" + std::to_string(i), uniform(look.ground[i].colour));
      if (look.ground[i].normal) mine->uniform("fsPhN" + std::to_string(i), uniform(look.ground[i].normal));
    }
  } else if (kind == 1) {
    mine->replaceText(ShaderPatch::Vertex, "varying vec3 vFsWorld;", std::string("varying vec3 vFsWorld;\n") + LOOK_VARYING);
    mine->after(ShaderPatch::Vertex, "begin_vertex", LOOK_VERTEX);
    mine->replaceText(ShaderPatch::Fragment, "void main() {", code + "void main() {");
    mine->replaceText(ShaderPatch::Fragment, "  diffuseColor *= vec4(fsCoverRGB, 1.0);", "  diffuseColor *= vec4(fsCoverRGB, 1.0);\n  diffuseColor.rgb = fsPhTerrain( diffuseColor.rgb, vFsPhLocal, vFsWorld );");
    mine->uniform("fsPhGrass", uniform((look.grass.on() ? look.grass : look.soil).colour));
    mine->uniform("fsPhSoil", uniform((look.soil.on() ? look.soil : look.grass).colour));
  } else {
    mine->replaceText(ShaderPatch::Fragment, "vec3 fsFacade(float style, vec3 base, vec4 uvd, vec3 wp, float dist, out float glass) {", code + "vec3 fsFacade(float style, vec3 base, vec4 uvd, vec3 wp, float dist, out float glass) {");
    mine->replaceText(ShaderPatch::Fragment, "  vec3 c = base + grain;", "  vec3 c = fsPhWall( base + grain, style, uvd, wp, dist );");
    const std::pair<const char*, const TileLook::Slot*> slots[] = {{"fsPhRoofMetal", &look.roofMetal}, {"fsPhRoofFlat", &look.roofFlat}, {"fsPhRoofTiles", &look.roofTiles}, {"fsPhBrick", &look.brick}, {"fsPhConcrete", &look.concrete}, {"fsPhPlaster", &look.plaster}};
    for (const auto& [name2, slot] : slots)
      if (slot->on()) mine->uniform(name2, uniform(slot->colour));
  }
  it->mine = mine;
  material->patch = mine;
  material->needsUpdate();
}

void TileManager::setLook(std::shared_ptr<const TileLook> look) {
  look_ = std::move(look);
  lookFollow();
}

void TileManager::lookFollow() {
  if (!look_ && looked_.empty()) return;
  std::erase_if(looked_, [](const Looked& l) { return l.material.expired(); });
  lookOn(groundMat_, 0);
  lookOn(bldgMat_, 2);
  for (auto& [key, tile] : tiles)
    for (const ObjectPtr& child : tile->group->children) {
      const std::shared_ptr<LOD> lod = std::dynamic_pointer_cast<LOD>(child);
      if (!lod || lod->levels.empty()) continue;
      if (const std::shared_ptr<Mesh> mesh = std::dynamic_pointer_cast<Mesh>(lod->levels[0].object)) lookOn(mesh->material, 1);
      break;
    }
  if (!look_) looked_.clear();
}

size_t TileManager::looked() const {
  size_t n = 0;
  for (const Looked& l : looked_) {
    const MaterialPtr m = l.material.lock();
    n += m && m->patch == l.mine && l.mine != l.base ? 1 : 0;
  }
  return n;
}

// --- lane t: end ---

}  // namespace fs
