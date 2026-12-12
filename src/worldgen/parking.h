// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/parking.ts @ v1.7.7 (+17) – the bays of a road's parking strips, and the cars in them (2.6: `carsOf`)
/**
 * @file parking.h
 * @brief Street-side parking run calculation, bay subdivision, tree-bulb assignment, and parked-car placement.
 *
 * Computes the exact station intervals and individual bays along each side of an edge after
 * honoring junction setbacks (German StVO 5 m rule at real intersections), pedestrian crossings,
 * bus stops (`+/-15 m`), traffic-calming features, and Zeichen 299 no-parking zigzags.
 *
 * ### Shared Source of Truth & Callers
 * Multiple subsystems consume `sideParking()` so paint, tree bulbs, and static cars stay aligned:
 * - `worldgen/roadmesh.cpp` (`sideMarkings`): paints inner borders and parallel/diagonal bay lines.
 * - `worldgen/roadside.cpp` (`treeBulbsOf`): converts `Bay::tree` entries into kerbed tree beds.
 * - `editor/tools/parking.cpp`: regenerates `ParkedCar` lists via `carsOf()` when patches edit parking.
 */
#pragma once

#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

#include "world/parked.h"
#include "world/world.h"
#include "world/xsection.h"

namespace fs::gen {

/** Slant angle (`60 deg`, in radians) of diagonal (`ORIENT_DIAGONAL`) parking bays relative to the road tangent. */
inline constexpr double DIAGONAL_ANGLE = (60 * 3.141592653589793) / 180;

/**
 * Returns longitudinal bay pitch (m) along the edge for a `ORIENT_*` constant:
 * `2.5 m` perpendicular, `2.5 / sin(60 deg) ~= 2.887 m` diagonal, `5.8 m` parallel.
 */
double bayPitch(int orient);

/**
 * Mapped roadside feature (imported from `tools/mapgen/roads.ts` `EdgeFeature`) that carves a
 * no-parking exclusion interval out of `parkingRuns()`.
 */
struct EdgeFeature {
  /** Feature discriminator: `'signal' | 'give_way' | 'stop' | 'crossing' | 'level_crossing' | 'bump' | 'barrier' | 'bus_stop' | 'sign'`. */
  std::string kind;
  /** Station (m) along the edge measured from node `a`. */
  double s = 0;
  /** OSM `traffic_calming` subtype when `kind == "bump"` (`"table"`, `"choker"`, `"chicane"`, `"island"`, etc.). */
  std::string calming;
};

/**
 * Single parking bay interval `[s0, s1]` along the edge's lane-side boundary.
 * For diagonal bays, the kerb-side boundary shifts forward by `slant * along`.
 */
struct Bay {
  double s0 = 0;
  double s1 = 0;
  /** When engaged, a kerbed tree bulb occupies this bay instead of a parked car (OSM node ID, or `-1` for synthetic `pt` spacing). */
  std::optional<double> tree;
};

/** Mapped OSM tree located inside a road's parking strip, snapped to a bay by `sideParking()`. */
struct StripTree {
  int side = 1;
  double s = 0;
  double osm = 0;
};

/** Complete resolved parking layout and bay sequence for one side (`+1` left, `-1` right) of an edge. */
struct SideParking {
  int side = 1;
  const RoadSideJson* xs = nullptr;
  SideLayout lay;
  int orient = 0;
  /** Lateral distances (m) from centerline to lane-side (`inner`) and kerb/outer (`outer`) boundaries of the strip. */
  double inner = 0;
  double outer = 0;
  /** Adjacent lane travel direction: `+1` along a->b, `-1` along b->a (governs diagonal bay slant and car heading). */
  int along = 1;
  std::vector<Bay> bays;
};

/**
 * Computes maximal parking-eligible station intervals `[r0, r1]` (length `>= 1 m`) along `e`
 * between `endClearance(*e.armA)` and `e.len - endClearance(*e.armB)`, subtracting exclusion
 * windows around crossings, bus stops, barriers, signals, and traffic-calming features.
 */
std::vector<std::array<double, 2>> parkingRuns(const Edge& e, const std::vector<EdgeFeature>& features = {});

/**
 * Subdivides `parkingRuns()` into centered bays for `side` (`+1` left, `-1` right), scheduling
 * periodic tree bulbs (`RoadSideJson::pt`) and snapping explicit `trees` within `3 m`. Returns
 * `std::nullopt` when the side has no active parking strip.
 */
std::optional<SideParking> sideParking(const Edge& e, int side, const std::vector<EdgeFeature>& features = {}, const std::vector<StripTree>& trees = {});

/**
 * Deterministic 32-bit FNV-1a-derived hash mapping integer-floored inputs into `[0, 1)`, matching
 * JS `Math.floor(x) | 0` semantics so offline mapgen and runtime editor rebuilds yield identical layouts.
 */
double parkMix01(std::initializer_list<double> v);

/**
 * Populates deterministic `ParkedCar` instances across the non-tree, non-zigzag bays of `p`.
 *
 * Uses `RoadSideJson::pq` (or deterministic `60..80%`) occupancy, weighted vehicle classes
 * (`PARKED_MODELS`), 12-color palette, kerb height lift (`PARK_ON_KERB` / `PARK_HALF_ON_KERB`),
 * diagonal midpoint shift, overhang rejection (`across > depth + 0.02 m`), and DriveSim yaw
 * `atan2(-dx, -dz)`. Called by `editor/tools/parking.cpp`.
 */
std::vector<ParkedCar> carsOf(const World& world, const Edge& e, const SideParking& p);

// --- 2.6 lane n ---
/**
 * Returns true if a Zeichen 299 no-parking zigzag (`Edge::zigzag` or any interval in
 * `Edge::zigzagRuns` matching `side`'s bitmask `1 = left, 2 = right`) overlaps `[s0, s1]`.
 */
bool bayOnZigzag(const Edge& e, int side, double s0, double s1);
// --- lane n: end ---

}  // namespace fs::gen
