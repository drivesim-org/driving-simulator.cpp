// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The far view follows the ground patches changed (2.6.0, lane n; docs/EDITOR.md 5.11): a hill raised in the editor
 * is seen from far away – where no tile is loaded and the far view (render/far.h, the region's far.bin.gz: a point
 * every 100 m) stands for the ground – without a bake.  The far points inside a tile whose heights a patch changes
 * are lifted by the change at their place, as the bake works the far view out from the tiles it writes
 * (editor/bake.cpp FarWork::tile: the point's height is the tile's ground there).
 */
#pragma once

#include <cstddef>
#include <unordered_map>

#include "patch/apply.h"
#include "spatial/far.h"
#include "world/loader.h"

namespace fs {

/**
 * How much the patches' changes of heights raise the ground at the far view's points (by the points' numbers: row ×
 * width + column; metres; only those that change by a centimetre or more).  `terrainN`: the points across a tile's
 * heights (the tiles' headers say it – the patches' rectangles count in them).
 */
std::unordered_map<size_t, double> farLiftOf(const FarGround& f, const TileGrid& grid, int terrainN, patch::PatchSet& set);

}  // namespace fs
