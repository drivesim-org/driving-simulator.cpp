// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2: what the world editor asks of the tiles (docs/EDITOR.md 4.9, 6.2): a loaded tile's lists made
 * anew from the lists of its file, and triangles masked out of its baked meshes.  (In a file of its
 * own: render/tiles.cpp is built with less optimisation in the browser build – CMakeLists.txt.)
 */
#include <algorithm>

#include "render/tiles.h"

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
    tile.header.signs = tile.data.header.signs;
    tile.header.objects = tile.data.header.objects;
  }
  for (const TileListener& l : listeners_) l(tile, true);
  return true;
}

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
  const auto it = tiles.find(key);
  if (it == tiles.end()) return 0;
  LoadedTile& tile = *it->second;
  std::shared_ptr<Mesh> mesh;
  for (const ObjectPtr& child : tile.group->children)
    if (child->name == layer) mesh = std::dynamic_pointer_cast<Mesh>(child);
  if (!mesh || !mesh->geometry || !mesh->geometry->index || !mesh->geometry->position()) return 0;
  BufferGeometry& g = *mesh->geometry;
  // the whole index back first
  auto full = std::find_if(tile.fullIndex.begin(), tile.fullIndex.end(), [&](const auto& e) { return e.first == layer; });
  if (full != tile.fullIndex.end()) {
    g.setIndex(full->second);
    if (!gone) tile.fullIndex.erase(full);
  }
  if (!gone) return 0;
  if (full == tile.fullIndex.end()) tile.fullIndex.emplace_back(layer, g.index);
  const TileHeader& h = tile.header;
  size_t taken = 0;
  // (the mesh's corners are whole numbers round the tile's middle: tilefmt.h POS_XZ_SCALE, POS_Y_SCALE)
  AttrPtr kept = maskedIndex(*g.position(), *g.index, [&](double x, double y, double z) { return gone(h.cx + x * POS_XZ_SCALE, h.yBase + y * POS_Y_SCALE, h.cz + z * POS_XZ_SCALE); }, &taken);
  if (taken > 0) g.setIndex(kept);
  return taken;
}

}  // namespace fs
