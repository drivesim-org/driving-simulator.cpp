// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/types.ts @ v1.7.7
/**
 * Lookup tables for the road-network model (`world/types.h`):
 * - `ROAD_CLASSES[15]`: canonical OSM `highway=*` class names indexed by `RoadClass` (0..14).
 * - `CLASS_TIER[15]`:   implicit StVO priority hierarchy (motorway=7 down to service/track=0;
 *   `< 2` triggers StVO section 10 universal yield; `*_link` classes rank below their parent
 *   road so ramps yield at merges).
 * - `CLASS_LANE_WIDTH[15]`: fallback German/European lane width (metres) when OSM omits `width`.
 * - `SURF_GRIP[7]` & `SURF_ROLLING[7]`: physics tyre friction and rolling-resistance multipliers
 *   indexed by `Surf` (`SURF_ASPHALT` .. `SURF_GRASS`), read by `sim/ground.cpp`.
 */
#include "world/types.h"

namespace fs {

const char* const ROAD_CLASSES[15] = {
    "motorway", "motorway_link", "trunk", "trunk_link", "primary",
    "primary_link", "secondary", "secondary_link", "tertiary",
    "tertiary_link", "unclassified", "residential", "living_street",
    "service", "track",
};

const double CLASS_TIER[15] = {7, 2.5, 6, 2.5, 5, 4.5, 4, 3.5, 3, 2.5, 2, 2, 1, 0, 0};

const double CLASS_LANE_WIDTH[15] = {
    3.75, 3.75, 3.5, 3.5, 3.5, 3.5, 3.25, 3.5, 3.1, 3.4, 2.85, 2.75, 2.6, 2.6, 2.4,
};

const double SURF_GRIP[7] = {1.0, 0.97, 0.92, 0.82, 0.62, 0.52, 0.42};

const double SURF_ROLLING[7] = {1.0, 1.0, 1.25, 1.6, 2.2, 3.0, 4.0};

}  // namespace fs
