// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Parking areas and bays in the editor (docs/EDITOR.md 5.8 "Parking"; lane B, slice R4) – their bays come from
 * the rule (patch/parking.h); here is what the tiles show of them: the bays' lines, the wheelchair of a bay for
 * the disabled and the word BUS of a bus bay, painted on the ground, put into each tile as its overlay "pmark"
 * (paint's material: the same white as the roads').  The ground under them is asphalt by the cover raster, the
 * cars and signs are the tiles' lists – both by the applier.
 */
#pragma once

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "patch/apply.h"
#include "patch/parking.h"
#include "render/tiles.h"
#include "world/world.h"

namespace fs::ed {

/** The paint of the parking areas of a set in a tile: x, y, z per corner, the triangles, a material (GM_PAINT_*) per corner. */
struct BayPaint {
  std::vector<double> pos;
  std::vector<uint32_t> idx;
  std::vector<double> a8;
  bool empty() const { return idx.empty(); }
};
/** … for the tile whose middle is (cx, cz), `size` wide; `ground(x, z)` the terrain's height there (the paint lies a little above it). */
BayPaint bayPaint(const patch::PatchSet& set, double cx, double cz, double size, const std::function<double(double x, double z)>& ground);

/** The tile's picture of the parking areas made anew (none any more: the overlay goes). */
void paintParking(TileManager& tiles, const patch::PatchSet& set, LoadedTile& tile);

/** A parking rule (`parking` of an area's rule) as the editor makes a new one: what the bays are for, how they stand. */
Json parkingRule(const std::string& kind, int angle, bool one);

/**
 * A single bay at a kerb: where a road's kerb is near the place (within 8 m), along it on the side of the place,
 * its long side at the kerb; else square to the way the view looks (`yaw`).  Its outline (four corners).
 */
std::vector<double> bayOutline(const World* world, double x, double z, const std::string& kind, double viewYaw);

/** How many bays of each kind an area has: car, bus, disabled. */
std::array<int, 3> bayCounts(const std::vector<double>& ring, const Json& parking);

}  // namespace fs::ed
