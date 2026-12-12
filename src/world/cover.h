// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/cover.ts @ v1.7.7
/**
 * Terrain landcover raster taxonomy (`Cover`, `COVER_COLORS[18]`, `COVER_NAMES[18]`) stored
 * per-cell in `.fsb` tile `cov` sections (`250 x 250` u8 @ 2 m) and `far.bin.gz` coarse cover grids.
 *
 * Pipeline role & callers (13 source files + 22 tests):
 * - Drives off-road tyre physics and mud/water detection (`sim/ground.cpp`, `game/wading.cpp`),
 *   wildlife spawning (`sim/wildlife.cpp`), procedural grass/seasonal foliage tinting and tile/far
 *   terrain shading (`render/grass.cpp`, `render/season.cpp`, `render/tiles.cpp`, `render/tiles_patch.cpp`,
 *   `render/far.cpp`), editor landcover rules (`patch/apply.cpp`, `patch/worldrules.cpp`), and
 *   blank canvas map generation (`world/newmap.cpp`).
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fs {

enum Cover : int {
  COVER_MEADOW = 0,
  COVER_FARMLAND = 1,
  COVER_GRASS = 2,
  COVER_FOREST = 3,
  COVER_SCRUB = 4,
  COVER_RESIDENTIAL = 5,
  COVER_COMMERCIAL = 6,
  COVER_INDUSTRIAL = 7,
  COVER_FARMYARD = 8,
  COVER_ALLOTMENT = 9,
  COVER_ORCHARD = 10,
  COVER_CEMETERY = 11,
  COVER_RAILWAY = 12,
  COVER_BARE = 13,
  COVER_PITCH = 14,
  COVER_ASPHALT = 15,
  COVER_PAVED = 16,
  COVER_WATER = 17,
};

/** Base colours (sRGB hex) per cover class – the renderer adds detail noise. */
extern const uint32_t COVER_COLORS[18];
extern const char* const COVER_NAMES[18];

}  // namespace fs
