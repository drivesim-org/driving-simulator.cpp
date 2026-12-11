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
    u = s.uo + (a * c + b * sn) / m;
    v = s.vo + (-a * sn + b * c) / m;
  }
};

/** (2.8.0) Exact surface elevation of a ground/road mesh at (x, z) inside a small draped patch (NaN if no ground triangle covers it). */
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
  double sample(double x, double z, double fallback) const {
    double best = fallback;
    for (const Tri& t : tris) {
      const double d00 = (t.x1 - t.x0) * (t.z2 - t.z0) - (t.z1 - t.z0) * (t.x2 - t.x0);
      if (std::abs(d00) < 1e-9) continue;
      const double w1 = ((x - t.x0) * (t.z2 - t.z0) - (z - t.z0) * (t.x2 - t.x0)) / d00;
      const double w2 = ((t.x1 - t.x0) * (z - t.z0) - (t.z1 - t.z0) * (x - t.x0)) / d00;
      const double w0 = 1.0 - w1 - w2;
      if (w0 >= -1e-4 && w1 >= -1e-4 && w2 >= -1e-4) {
        const double y = w0 * t.y0 + w1 * t.y1 + w2 * t.y2;
        if (!(best == best) || y > best) best = y;
      }
    }
    return best;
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
  // the terrain inside an outline (and 2.8.0 draped texture patches): cut cleanly to the outline cell by cell
  for (const SurfaceUv& p : here) {
    const patch::SurfacePicture& s = p.s;
    if ((!s.terrain && !s.patch) || s.everywhere) continue;
    const double x0 = std::max(tx0, s.x0), z0 = std::max(tz0, s.z0), x1 = std::min(tx1, s.x1), z1 = std::min(tz1, s.z1);
    if (!(x1 > x0) || !(z1 > z0)) continue;
    double step = s.patch ? std::min(2.0, std::max(0.25, std::max(x1 - x0, z1 - z0))) : 2.0;
    while ((x1 - x0) * (z1 - z0) / (step * step) > 20000) step *= 2;
    GroundPatchSampler roadSampler;
    if (s.patch) {
      roadSampler.collect(tile, own, x0 - 0.5, z0 - 0.5, x1 + 0.5, z1 + 0.5);
      for (const auto& ov : tile.overlays)
        if (ov.first == "ground") roadSampler.collect(tile, ov.second, x0 - 0.5, z0 - 0.5, x1 + 0.5, z1 + 0.5);
    }
    const double lift = s.patch ? 0.024 : 0.04;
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
          const double px = std::clamp(poly[i * 2], tx0 + 0.01, tx1 - 0.01);
          const double pz = std::clamp(poly[i * 2 + 1], tz0 + 0.01, tz1 - 0.01);
          double y = heightAt(px, pz);
          if (s.patch) y = roadSampler.sample(poly[i * 2], poly[i * 2 + 1], y);
          ys[i] = y;
          whole = ys[i] == ys[i];
        }
        if (!whole) continue;
        for (size_t i = 0; i < n; i++) {
          o.pos.insert(o.pos.end(), {poly[i * 2], ys[i] + lift, poly[i * 2 + 1]});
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
/** (look-1) the textures the ground's shader may take: 16 units (WebGL 2's least) less the stock picture, the shadow map and the shade map */
constexpr size_t LOOK_GROUND_SAMPLERS = 13;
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
    "float fsPhDetail( sampler2D t, vec4 s, float strength ) {\n"
    "\treturn pow( max( fsPhLum( s.rgb ), 0.002 ) / max( fsPhLum( textureLod( t, vec2( 0.5 ), 12.0 ).rgb ), 0.02 ), strength );\n"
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
    const auto samplerOf = [&](const TexturePtr& t, const std::string& want) -> std::string {
      for (const auto& [tex, name] : samplers)
        if (tex == t.get()) return name;
      if (samplers.size() >= LOOK_GROUND_SAMPLERS) return "";
      samplers.emplace_back(t.get(), want);
      code += "uniform sampler2D " + want + ";\n";
      return want;
    };
    for (size_t i = 0; i < look.ground.size(); i++) {
      const TileLook::Ground& g = look.ground[i];
      if (!g.on() || g.mats == 0) continue;
      const std::string c = samplerOf(g.colour, "fsPhC" + std::to_string(i));
      if (c.empty()) continue;
      const std::string sample = sampleOf(c, g, "p", "wp.xz", true);
      // its colour at the stock colour's brightness (asphalt, paving: the picture's hue and grain, as light as the game's
      // own and as it varies over tens of metres – Clean Asphalt by its own colour was near black), or its detail over the
      // stock colour (a verge stays green)
      colours += "\tif ( " + matIs(g.mats) + " ) return " +
                 (g.detail ? "stock * fsPhDetail( " + c + ", " + sample + ", 0.85 );\n"
                           : sample + ".rgb * ( fsPhLum( stock ) / max( fsPhLum( textureLod( " + c + ", vec2( 0.5 ), 12.0 ).rgb ), 0.02 ) );\n");
    }
    for (size_t i = 0; i < look.ground.size(); i++) {
      const TileLook::Ground& g = look.ground[i];
      if (!g.on() || g.mats == 0 || !g.normal || g.detail) continue;
      const std::string nm = samplerOf(g.normal, "fsPhN" + std::to_string(i));
      if (nm.empty()) continue;
      normals += "\tif ( " + matIs(g.mats) + " ) { vec3 t = " + sampleOf(nm, g, "p", "wp.xz", true) +
                 ".xyz * 2.0 - 1.0; return normalize( n + ( viewMatrix * vec4( t.x, 0.0, t.y, 0.0 ) ).xyz * 0.7 * ( 1.0 - far ) ); }\n";
    }
    if (colours.empty()) return "";
    code = std::string(LOOK_VARYING) + (look.cheap ? LOOK_COMMON_CHEAP : LOOK_COMMON) + code;
    const char* head = "\tvec4 d = vec4( dFdx( p ), dFdy( p ) );\n\tfloat far = smoothstep( 10.0, 60.0, dist ) * 0.55;\n";
    code += "vec3 fsPhGround( vec3 stock, float m, vec2 p, vec3 wp, float dist ) {\n" + std::string(head) + colours + "\treturn stock;\n}\n";
    code += "vec3 fsPhGroundNormal( vec3 n, float m, vec2 p, vec3 wp, float dist ) {\n" + std::string(head) + (normals.empty() ? std::string() : std::string("\tif ( dist > 45.0 ) return n;\n") + normals) + "\treturn n;\n}\n";
    return code;
  }
  if (kind == "terrain") {
    const TileLook::Slot& grass = look.grass.on() ? look.grass : look.soil;
    const TileLook::Slot& soil = look.soil.on() ? look.soil : look.grass;
    if (!grass.on()) return "";
    code = std::string(LOOK_VARYING) + "uniform sampler2D fsPhGrass;\nuniform sampler2D fsPhSoil;\n" + (look.cheap ? LOOK_COMMON_CHEAP : LOOK_COMMON);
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
    // (look-1: one sampler per texture – plaster and concrete walls share White Stucco 02)
    // (2.8.0: strictly enforce LOOK_GROUND_SAMPLERS (13) so WebGL 2's 16-unit minimum is never exceeded even with building variants)
    std::vector<std::pair<const Texture*, std::string>> samplers;
    const auto samplerOf = [&](const TexturePtr& t, const std::string& want) -> std::string {
      for (const auto& [tex, nm] : samplers)
        if (tex == t.get()) return nm;
      if (samplers.size() >= LOOK_GROUND_SAMPLERS) return "";
      samplers.emplace_back(t.get(), want);
      code += "uniform sampler2D " + want + ";\n";
      return want;
    };
    const auto slot = [&](const TileLook::Slot& s, const char* name0, const std::string& when, double strength) {
      if (!s.on()) return std::string();
      const std::string name = samplerOf(s.colour, name0);
      if (name.empty()) return std::string();
      if (look.selectiveCourtyard)
        return "\tif ( " + when + " ) return mix( c, c * fsPhDetail( " + name + ", " + sampleOf(name, s, "uvd.xy", "uvd.xy", false) + ", " + num(strength / 2.2) + " ), fsYard );\n";
      return "\tif ( " + when + " ) return c * fsPhDetail( " + name + ", " + sampleOf(name, s, "uvd.xy", "uvd.xy", false) + ", " + num(strength / 2.2) + " );\n";
    };
    const bool hasVariants = look.plaster2.on() || look.stone.on() || look.roofTiles2.on() || look.roofSlate.on();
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
      body += look.seed != 0 ? "\tfloat bh = fsPhHash( floor( wp.xz / 14.0 ) + vec2( fsPhSeed, fsPhSeed * 1.618 ) );\n" : "\tfloat bh = fsPhHash( floor( wp.xz / 14.0 ) );\n";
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
    if (body.empty()) return "";
    // --- 2.6.x lane look (look-1): the walls' and roofs' normal maps – a tangent frame from the screen's derivatives
    //     of the wall's own metres (uvd.xy) and of the place `p` (the eye's space) ---
    std::string normals;
    const auto normalOf = [&](const TileLook::Slot& s, const char* name, const std::string& when) {
      if (!s.on() || !s.normal) return;
      const std::string nm = samplerOf(s.normal, std::string(name) + "N");
      if (nm.empty()) return;
      normals += "\tif ( " + when + " ) t = " + sampleOf(nm, s, "uvd.xy", "uvd.xy", false) + ".xyz * 2.0 - 1.0;\n\telse";
    };
    normalOf(look.roofMetal, "fsPhRoofMetal", "style > 9.5");
    normalOf(look.roofFlat, "fsPhRoofFlat", "style > 8.5 && style <= 9.5");
    normalOf(look.roofTiles, "fsPhRoofTiles", "style > 7.5 && style <= 8.5");
    normalOf(look.brick, "fsPhBrick", "style > 5.5 && style < 6.5");
    normalOf(look.concrete, "fsPhConcrete", "style > 1.5 && style < 4.5");
    normalOf(look.plaster, "fsPhPlaster", "style < 7.5");
    std::string wallNormal;
    if (!normals.empty())
      wallNormal = "vec3 fsPhWallNormal( vec3 n, vec3 p, float style, vec4 uvd, float dist ) {\n"
                   "\tstyle -= 16.0 * step( 15.5, style );\n"
                   "\tvec4 d = vec4( dFdx( uvd.xy ), dFdy( uvd.xy ) );\n"
                   "\tfloat fade = 1.0 - smoothstep( 12.0, 60.0, dist );\n"
                   "\tif ( fade <= 0.001 ) return n;\n"
                   "\tfloat far = smoothstep( 20.0, 90.0, dist ) * 0.5;\n"
                   "\tvec3 q1 = cross( dFdy( p ), n ), q2 = cross( n, dFdx( p ) );\n"
                   "\tvec3 T = q1 * d.x + q2 * d.z, B = q1 * d.y + q2 * d.w;\n"
                   "\tfloat s = inversesqrt( max( max( dot( T, T ), dot( B, B ) ), 1e-12 ) );\n"
                   "\tvec3 t = vec3( 0.0, 0.0, 1.0 );\n" +
                   normals + " return n;\n"
                   "\treturn normalize( mix( n, mat3( T * s, B * s, n ) * t, fade * 0.85 ) );\n"
                   "}\n";
    // --- lane look: end ---
    return code + (look.cheap ? LOOK_COMMON_CHEAP : LOOK_COMMON) + "vec3 fsPhWall( vec3 c, float style, vec4 uvd, vec3 wp, float dist ) {\n\tvec4 d = vec4( dFdx( uvd.xy ), dFdy( uvd.xy ) );\n\tfloat far = smoothstep( 20.0, 90.0, dist ) * 0.5;\n" + body + "\treturn c;\n}\n" + wallNormal;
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
  // --- 2.6.x lane look (look-1): the look's light (LOOK_LIGHT) on all three kinds ---
  const bool wet = it->base->key.find("fs-wet") != std::string::npos;
  mine->after(ShaderPatch::Fragment, "lights_lambert_pars_fragment",
              std::string(kind == 2 ? "" : LOOK_GLOBALS) + (kind == 2 ? "" : LOOK_AO) + LOOK_LIGHT + (kind == 0 ? LOOK_GROUND_LIGHT : kind == 2 ? LOOK_WALL_LIGHT : ""));
  mine->replaceText(ShaderPatch::Fragment, LOOK_OUTGOING_STOCK, LOOK_OUTGOING);
  mine->replace(ShaderPatch::Fragment, "fog_fragment", LOOK_FOG);
  lookSkyUniforms(*mine, look);
  if (kind != 2) mine->uniform("fsPhAoMap", aoMap_).uniform("fsPhAoAt", aoAt_);
  // --- lane look: end ---
  if (kind == 0) {
    mine->replaceText(ShaderPatch::Vertex, "flat varying float vFsMat;", std::string("flat varying float vFsMat;\n") + LOOK_VARYING);
    mine->after(ShaderPatch::Vertex, "begin_vertex", LOOK_VERTEX);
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
      mine->uniform("fsPhC" + std::to_string(i), uniform(look.ground[i].colour));
      if (look.ground[i].normal) mine->uniform("fsPhN" + std::to_string(i), uniform(look.ground[i].normal));
    }
  } else if (kind == 1) {
    mine->replaceText(ShaderPatch::Vertex, "varying vec3 vFsWorld;", std::string("varying vec3 vFsWorld;\n") + LOOK_VARYING);
    mine->after(ShaderPatch::Vertex, "begin_vertex", LOOK_VERTEX);
    mine->replaceText(ShaderPatch::Fragment, "void main() {", code + "void main() {");
    mine->replaceText(ShaderPatch::Fragment, "  diffuseColor *= vec4(fsCoverRGB, 1.0);", "  diffuseColor *= vec4(fsCoverRGB, 1.0);\n  diffuseColor.rgb = fsPhTerrain( diffuseColor.rgb, vFsPhLocal, vFsWorld );");
    // (look-1: grass and soil are rough; shaded near houses)
    mine->after(ShaderPatch::Fragment, "normal_fragment_maps", "fsPhRough = 0.95;\nfsPhAo = fsPhAoGround( vFsWorld );\n");
    mine->uniform("fsPhGrass", uniform((look.grass.on() ? look.grass : look.soil).colour));
    mine->uniform("fsPhSoil", uniform((look.soil.on() ? look.soil : look.grass).colour));
  } else {
    // (look-1: the light's globals before fsFacade, which sets the grain)
    if (look.selectiveCourtyard) {
      mine->replaceText(ShaderPatch::Vertex, "attribute vec4 astyle;", "attribute vec4 astyle;\nattribute float aCourtyard;\nvarying float vFsCourtyard;");
      mine->after(ShaderPatch::Vertex, "begin_vertex", "vFsCourtyard = aCourtyard;\n");
      mine->uniform("fsPhPlayerPos", look.playerPos ? look.playerPos : playerPos_);
      mine->uniform("fsPhYardRadius", uniform(look.courtyardRadius));
    }
    if ((look.plaster2.on() || look.stone.on() || look.roofTiles2.on() || look.roofSlate.on()) && look.seed != 0) mine->uniform("fsPhSeed", uniform(look.seed));
    mine->replaceText(ShaderPatch::Fragment, "vec3 fsFacade(float style, vec3 base, vec4 uvd, vec3 wp, float dist, out float glass) {", std::string(LOOK_GLOBALS) + code + "vec3 fsFacade(float style, vec3 base, vec4 uvd, vec3 wp, float dist, out float glass) {");
    mine->replaceText(ShaderPatch::Fragment, "  vec3 c = base + grain;", "  vec3 c = fsPhWall( base + grain, style, uvd, wp, dist );\n  fsPhGrain = fsPhLum( c ) / max( fsPhLum( base + grain ), 0.001 );");
    const std::pair<const char*, const TileLook::Slot*> slots[] = {
        {"fsPhRoofMetal", &look.roofMetal}, {"fsPhRoofFlat", &look.roofFlat}, {"fsPhRoofTiles", &look.roofTiles},
        {"fsPhBrick", &look.brick}, {"fsPhConcrete", &look.concrete}, {"fsPhPlaster", &look.plaster},
        {"fsPhPlaster2", &look.plaster2}, {"fsPhStone", &look.stone}, {"fsPhRoofTiles2", &look.roofTiles2}, {"fsPhRoofSlate", &look.roofSlate},
    };
    for (const auto& [name2, slot] : slots) {
      if (slot->on()) mine->uniform(name2, uniform(slot->colour));
      if (slot->on() && slot->normal) mine->uniform(std::string(name2) + "N", uniform(slot->normal));
    }
    mine->after(ShaderPatch::Fragment, "normal_fragment_maps",
                std::string(code.find("fsPhWallNormal") != std::string::npos ? "normal = normalize( mix( fsPhWallNormal( normal, - vViewPosition, vFsStyle.x, vFsUvd, distance( vFsWorld, cameraPosition ) ), normal, fsGlass ) );\n" : "") +
                    "fsPhWallLight( vFsStyle.x, vFsUvd, fsGlass, diffuseColor.rgb );\n");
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
  // (a box of 2 cells either side, twice, along x and z: a soft shade about two metres wide)
  std::vector<float> tmp(in.size());
  const int R = 2;
  for (int pass = 0; pass < 2; pass++) {
    for (int j = 0; j < N; j++) {
      float sum = 0;
      const size_t row = static_cast<size_t>(j) * static_cast<size_t>(N);
      for (int i = -R; i <= R; i++) sum += in[row + static_cast<size_t>(std::clamp(i, 0, N - 1))];
      for (int i = 0; i < N; i++) {
        tmp[row + static_cast<size_t>(i)] = sum / (2 * R + 1);
        sum += in[row + static_cast<size_t>(std::min(N - 1, i + R + 1))] - in[row + static_cast<size_t>(std::max(0, i - R))];
      }
    }
    for (int i = 0; i < N; i++) {
      float sum = 0;
      for (int j = -R; j <= R; j++) sum += tmp[static_cast<size_t>(std::clamp(j, 0, N - 1)) * static_cast<size_t>(N) + static_cast<size_t>(i)];
      for (int j = 0; j < N; j++) {
        in[static_cast<size_t>(j) * static_cast<size_t>(N) + static_cast<size_t>(i)] = sum / (2 * R + 1);
        sum += tmp[static_cast<size_t>(std::min(N - 1, j + R + 1)) * static_cast<size_t>(N) + static_cast<size_t>(i)] - tmp[static_cast<size_t>(std::max(0, j - R)) * static_cast<size_t>(N) + static_cast<size_t>(i)];
      }
    }
  }
  std::vector<uint8_t> bytes(in.size());
  for (size_t i = 0; i < in.size(); i++) bytes[i] = static_cast<uint8_t>(std::clamp(in[i], 0.0f, 1.0f) * 255.0f + 0.5f);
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
    const MaterialPtr m = l.material.lock();
    n += m && m->patch == l.mine && l.mine != l.base ? 1 : 0;
  }
  return n;
}

// --- lane t: end ---

}  // namespace fs
