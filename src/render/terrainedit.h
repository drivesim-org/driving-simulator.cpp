// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Slice R5 (lane C; docs/EDITOR.md 4.9 "terrain"): a loaded tile's terrain made anew after its heights changed –
 * by a patch (TileManager::retile hands the tile's sections to the applier again, patch/terrain.h) or by a brush's
 * preview while a finger moves (editor/tools/terrain.h).  The terrain's mesh is not built again: its corners are
 * moved where they are (one array of positions and one of normals per tile, shared by its three detail levels), and
 * the physics' ground (`TileManager::heightAt`), the water on it and the grass read the tile's heights.
 */
#pragma once

#include <vector>

#include "render/tiles.h"

namespace fs {

/** The tile's heights made anew from its grid of heights (the section `hgt` and the header); true: they changed (the mesh followed). */
bool reheightTile(LoadedTile& tile);
/** The terrain's mesh made to follow `tile.heights` (changed by somebody) – all of it, or the rows and columns i0…i1, j0…j1 of the grid (and their neighbours). */
void refreshTerrainMesh(LoadedTile& tile, int i0 = 0, int j0 = 0, int i1 = 1 << 20, int j1 = 1 << 20);
/** The heights of the tile as its file has them – before any patch (the applier keeps them behind the grid). */
std::vector<float> fileHeights(const LoadedTile& tile);

}  // namespace fs
