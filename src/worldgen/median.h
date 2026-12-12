// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/median.ts @ v1.7.7 (+17)
/**
 * @file median.h
 * @brief Procedural dual-carriageway median strip meshing (grass, paving, parking, hedges, trees).
 *
 * Bridges the physical gap between opposing one-way carriageways whenever OSM tags populate
 * `Edge::median` (`MEDIAN_GRASS`, `MEDIAN_PARKING`, `MEDIAN_HEDGE`, `MEDIAN_TREES`,
 * `MEDIAN_PAVED`).
 *
 * ### Partner Discovery & Ownership Sharing
 * Every `<= 4 m` along a one-way carriageway, `lookAcross()` casts a lateral ray to the left of
 * travel direction (`medianSide()`) up to `reach` meters (`60 m` default) to locate the nearest
 * same-layer opposing one-way edge. When both opposing carriageways specify `Edge::median`, each
 * emits only its own half of the ground surface (`[g0, mid]`) and only the carriageway with the
 * smaller `Edge::osm` ID places the central hedge and trees so nothing is duplicated. When only
 * one carriageway carries `Edge::median`, it spans the full gap `[g0, g1]`.
 *
 * ### Pipeline Placement & Callers
 * Called from offline mapgen and incremental editor regeneration (`editor/tools/roadregen.cpp`,
 * `editor/tools/streetthings.cpp`). Parked cars inside median parking bays remain part of the
 * tile parked-car lists rather than being re-spawned here during runtime rebuilds.
 */
#pragma once

#include <optional>

#include "world/world.h"
#include "worldgen/meshacc.h"

namespace fs::gen {

/**
 * Cross-sectional sample of the gap between a one-way carriageway and its opposing partner at
 * station `s`, measured outward from the source edge's centerline along `(nx, nz)`.
 */
struct MedianCut {
  double s = 0;
  /** Source carriageway centerline point `(x, z)` and unit normal `(nx, nz)` pointing toward the median. */
  double x = 0;
  double z = 0;
  double nx = 0;
  double nz = 0;
  /** Lateral distances (m) from source centerline to own outer kerb/sidewalk edge (`g0`) and partner's edge (`g1`). */
  double g0 = 0;
  double g1 = 0;
  /** Surface elevations (m, including `KERB_H` where sidewalks exist) at `g0` (`y0`) and `g1` (`y1`). */
  double y0 = 0;
  double y1 = 0;
  /** Nearest opposing one-way carriageway intersected by the lateral ray. */
  const Edge* partner = nullptr;
};

/** Summary metrics accumulated by `medianOf` and `addMedians`. */
struct MedianStats {
  double km = 0;
  int trees = 0;
  double hedgeKm = 0;
};

/**
 * Returns the lateral side (`+1` = left of a->b, `-1` = right of a->b) facing the median of a
 * one-way carriageway: always the left side of the direction of travel under right-hand traffic.
 */
int medianSide(const Edge& e);

/**
 * Casts a lateral ray from station `s` of `e` toward `medianSide(e)` up to `reach` meters,
 * returning the nearest same-layer opposing one-way carriageway cut if the remaining kerb-to-kerb
 * median width `g1 - g0` is at least `0.8 m`.
 */
std::optional<MedianCut> lookAcross(const World& world, const Edge& e, double s, double reach = 60);

/**
 * Samples and meshes all contiguous median runs belonging to a single one-way edge `e`
 * (`Layer::ground` surface/kerb, `Layer::struct_` hedge + `collSeg`, and `TileData::trees`).
 */
void medianOf(const World& world, TileSet& ts, const Edge& e, MedianStats& stats);

/**
 * Emits medians across every qualifying one-way edge in `world` (optionally filtered by `only`).
 */
MedianStats addMedians(const World& world, TileSet& ts, const std::function<bool(const Edge&)>& only = nullptr);

}  // namespace fs::gen
