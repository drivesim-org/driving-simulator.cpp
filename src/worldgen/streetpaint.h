// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/streetpaint.ts @ v1.7.7 (+17)
/**
 * @file streetpaint.h
 * @brief Secondary carriageway paint, build-out beds, continuous-pavement mouths, and cycle crossings.
 *
 * Complements `RoadMesher` (`worldgen/roadmesh.h`) with detailed road-surface paint and
 * traffic-calming street furniture that sit on top of the base road ribbon and junction deck:
 * - **Table ramp shark teeth** (`CALM_TABLE` up-ramps in each approaching direction).
 * - **Kerb build-outs** (`Edge::narrow` / `EdgeJson::bo`): kerbed verge beds via `kerbedBox`,
 *   low shrub volumes, clearance-checked trees/shrubs inserted into `TileData::trees`, and
 *   1 m red/white striped beacon posts (`BO_BEACON`).
 * - **Continuous-pavement mouths** (`flushMouth`): 3 cm lowered kerb and sidewalk strip running
 *   across side-road entries with a 0.4 m ramp down to the minor carriageway.
 * - **Zigzag no-parking lines** (German Zeichen 299, `Edge::zigzag` / `Edge::zigzagRuns`).
 * - **Single-stroke road text** (`Edge::roadTexts`) and **bus-lane paint** (`"BUS"` every 60 m
 *   plus optional `BL_RED` undercoat).
 * - **Cycle crossings** (`Radfahrerfurt`) across junctions where opposite arms both carry
 *   `CYCLE_LANE` across a non-service side road.
 *
 * ### Pipeline & Ownership Notes
 * Invoked at the end of `RoadMesher::build()` for whole blocks and per-edge / per-node by the
 * editor regeneration tools (`editor/tools/roadregen.h`, `editor/tools/streetthings.cpp`).
 * Heights follow `World::edgeY` (+ `calmLift`) and `World::planeY` to stay flush with physics.
 * Tagged OSM crossing ways from offline mapgen are not regenerated at runtime because the game
 * does not load raw OSM ways; those remain baked in the shipped tiles.
 */
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "world/world.h"
#include "worldgen/meshacc.h"

namespace fs::gen {

struct RoadMeshOnly;

/** Counts of secondary street-detail features emitted by `addStreetDetail` / `streetDetailOf` / `streetDetailAt`. */
struct StreetDetailStats {
  int tables = 0;
  int buildOuts = 0;
  int mouths = 0;
  int zigzags = 0;
  int texts = 0;
  int cycleCrossings = 0;
};

/**
 * Polyline stroke layout for a block-letter pavement inscription in normalized height `[0, 1]`.
 */
struct TextStrokes {
  /** Flattened `[x0, y0, x1, y1, ...]` polylines per stroke; `x` spans `[0, width]` across the lane, `y` spans `[0, 1]` along driving direction. */
  std::vector<std::vector<double>> strokes;
  /** Total horizontal advance width of the laid-out string in cell units. */
  double width = 0;
};

/**
 * Converts UTF-8 `text` (uppercasing ASCII `a-z` and expanding `ß` to `SS`) into single-stroke
 * block-letter polylines with glyph width `cell` and inter-character spacing `gap`.
 */
TextStrokes textStrokes(const std::string& text, double cell = 0.75, double gap = 0.3);

/**
 * Emits all edge- and node-level secondary street details across `world` into `ts` (optionally
 * filtered by `only`). Called at the end of `RoadMesher::build()`.
 */
StreetDetailStats addStreetDetail(World& world, TileSet& ts, const RoadMeshOnly* only = nullptr);

// Per-primitive entry points used by incremental editor regeneration (`editor/tools/streetthings.cpp`).
/** Emits table shark teeth, build-outs, kerb zigzags, road texts, and bus-lane paint for a single edge `e`. */
void streetDetailOf(World& world, TileSet& ts, const Edge& e, StreetDetailStats& stats);
/** Emits continuous-pavement mouth bands and junction cycle crossings (`Radfahrerfurt`) for a single node `n`. */
void streetDetailAt(World& world, TileSet& ts, const Node& n, StreetDetailStats& stats);

}  // namespace fs::gen
