// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Slice R5 (lane C; docs/EDITOR.md 3.3 `raster`, 4.9 "terrain", 5.8 "Terrain"): the terrain's heights changed by a
 * patch.
 *
 * A change of the ground is an operation `raster` on one tile's grid of heights (the `hgt` section of the tile, n × n
 * points 5 m apart): the change in centimetres of every point of a rectangle of that grid,
 *
 *   {"op":"raster","t":{"k":"tile","tile":"343_400"},"k":"hgt","v":{"i":12,"j":40,"w":9,"h":7,"d":"<base64>"}}
 *
 * `d` is the rectangle's numbers (whole centimetres, int16, row by row) stored in the tiles' coding CODING_GRID
 * (world/tilefmt.h encodeSection); in the container (`*.fspatch`) they are the section `hgt:<tile>:<n>` and the
 * operation says `"in":"hgt:<tile>:<n>"` instead of `d` (patch/format.cpp packPatch, readPatch).  Changes of the same
 * points add up – of several operations, of several patches (docs/EDITOR.md 3.4: "deltas add for heights").
 *
 * The applier (PatchSet::applyTile) adds them to the tile's heights before the tile is built: the terrain, the
 * physics' ground, the water on it and everything that stands on the ground (signs, lamps, trees, parked cars – by
 * as much as the ground under them moved) follow; the heights as the file has them are kept behind the grid in the
 * same section, so that a tile can be made anew when the patches change (TileManager::retile).
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "patch/format.h"

namespace fs::patch {

/** One operation's change of a rectangle of a tile's grid of heights. */
struct HeightPatch {
  /** the tile ("343_400") */
  std::string tile;
  /** the rectangle: its first column and row, how many columns and rows */
  int i = 0;
  int j = 0;
  int w = 0;
  int h = 0;
  /** the change of each point, in centimetres, row by row (w × h) */
  std::vector<int16_t> cm;

  bool empty() const { return w <= 0 || h <= 0; }
};

/** Is it an operation on a tile's heights? */
bool isHeightOp(const Op& o);
/** The operation that makes the change (`d` in base64; null: the change is nothing). */
Op heightOp(const HeightPatch& p);
/** The change an operation makes (false: it is none, or broken – `why`). */
bool heightOf(const Op& o, HeightPatch& out, std::string* why = nullptr);

/**
 * A change of a whole tile (n × n metres, row by row; 0 where nothing changes) as the smallest rectangle round what
 * changes by a centimetre or more; empty when nothing does.
 */
HeightPatch heightPatchOf(const std::string& tile, int n, const std::vector<float>& metres);
/** … added to a grid of n × n changes in metres (points outside the grid are left out). */
void addHeights(const HeightPatch& p, int n, std::vector<float>& metres);

/**
 * The operations on heights of a list folded into one per tile (in the place of the first of them): the changes
 * add up.  Points whose change came to nothing drop out; a tile whose change is nothing loses its operation.
 */
void compactHeights(std::vector<Op>& ops);

/** (format.cpp) the bytes of `d` moved into the container's sections ("hgt:<tile>:<n>") – and back */
void heightsToSections(PatchDoc& doc);
void heightsFromSections(PatchDoc& doc);
/** Does a document carry changes of heights (it is then saved as a container – docs/EDITOR.md 3.1)? */
bool hasHeights(const PatchDoc& doc);

/** The height at a place of a grid of n × n points `size` metres across round (cx, cz) – the triangles the game draws (tilefmt.h tileGround). */
double gridHeight(const std::vector<float>& g, int n, double cx, double cz, double size, double x, double z);

}  // namespace fs::patch
