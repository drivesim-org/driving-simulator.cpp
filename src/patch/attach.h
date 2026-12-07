// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The patches of a map put to work: those its index lists (map.json "patches", docs/EDITOR.md
 * 3.6) are read and the set is hooked into the loader, so that every chunk of the road network
 * passes through it.  (The tiles' side is hooked by whoever makes the TileManager:
 * `tiles->patchTile = [set](UnpackedTile& t) { set->applyTile(t); }`.)
 */
#pragma once

#include <memory>

#include "core/task.h"
#include "patch/apply.h"
#include "world/loader.h"

namespace fs::patch {

/**
 * Reads the listed patches that are `on` (one that cannot be read is left out with a warning) into
 * `set`, in their order and before the player's own that the set holds already (others it held are dropped), and sets `map->patchChunk`.  To be
 * awaited before the first chunk is asked for.
 */
Task<void> attach(std::shared_ptr<MapLoader> map, std::shared_ptr<PatchSet> set);

/**
 * (lane H, N7) A road tapered by a world rule at a joint of a chunk read now, whose copy from its other end's chunk is
 * in the world already (without the taper): put in anew (MapLoader::edit) once its joint is whole – a moment later, not
 * while the others are still being told of what came.  `attach` calls it; whoever hooks a set into a loader otherwise too.
 */
void watchLateTapers(const std::shared_ptr<MapLoader>& map, const std::shared_ptr<PatchSet>& set);

}  // namespace fs::patch
