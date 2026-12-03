// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/streetpaint.ts @ v1.7.7 (+17)
/**
 * The smaller things on and beside the carriageway that the road mesh
 * (roadmesh.h) does not draw by itself:
 *
 * - shark teeth on the ramps of raised tables (the tables themselves are
 *   the carriageway lifted: src/world/roadfeatures.h);
 * - kerb build-outs (EdgeJson.bo – the road's `narrow`): a kerbed, planted bed
 *   narrowing the carriageway, a small tree in it, a red-white beacon post on
 *   its nose;
 * - mouths over a continuous pavement (EdgeJson.mk): the pavement of the
 *   road they meet runs on across them, behind a lowered kerb;
 * - zigzag lines (Zeichen 299) along a kerb (EdgeJson.zz, zs);
 * - text painted in the lanes (EdgeJson.rt), in block letters;
 * - cycle crossings (Radfahrerfurt) where a road's cycle lanes go on across
 *   the mouth of a side road: dashed edges, red between them where the
 *   lanes are red.
 *
 * All paint lies on the surface the physics uses (World::edgeY / planeY and
 * the lift of tables).
 *
 * (The port: the build-outs are taken from the road as the game has it – `Edge::narrow`, made from the
 * record's `bo` – where the map's build makes the same entries from the nodes of the road.  The crossing
 * ways mapped red, `addTaggedCrossings`, are drawn from OpenStreetMap's ways, which the game does not
 * have: they stay what the tiles hold.)
 */
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "world/world.h"
#include "worldgen/meshacc.h"

namespace fs::gen {

struct RoadMeshOnly;

struct StreetDetailStats {
  int tables = 0;
  int buildOuts = 0;
  int mouths = 0;
  int zigzags = 0;
  int texts = 0;
  int cycleCrossings = 0;
};

struct TextStrokes {
  /** [x0, y0, x1, y1, …] per stroke, x across (0…width), y along (0…1) */
  std::vector<std::vector<double>> strokes;
  double width = 0;
};

/** The strokes of a text laid out in a row. */
TextStrokes textStrokes(const std::string& text, double cell = 0.75, double gap = 0.3);

/** Everything of this module on the roads and junctions of a block (RoadMesher::build); `only`: of these roads and junctions. */
StreetDetailStats addStreetDetail(World& world, TileSet& ts, const RoadMeshOnly* only = nullptr);

// (the parts, for the game: one road, one junction at a time)
void streetDetailOf(World& world, TileSet& ts, const Edge& e, StreetDetailStats& stats);
void streetDetailAt(World& world, TileSet& ts, const Node& n, StreetDetailStats& stats);

}  // namespace fs::gen
