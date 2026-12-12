// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Procedural tunnel barrels, portals, ceiling luminaires, cutting retaining walls, and terrain
 * cutout predicates (`belowGround`, `tunnelOf`, `terrainOpen`) for roads running below ground.
 *
 * Pipeline role & callers (5 source files + 3 tests):
 * - Called during live editor road creation and tile regeneration (`editor/tools/newroad.cpp`,
 *   `newroad_edit.cpp`, `roadregen.cpp`, `roadregen.h`).
 * - Coordinates with terrain mesh generation via `terrainOpen()`: punches holes in terrain
 *   triangles covering open cuttings (`gm > roadY + CUTTING_DEPTH (0.35 m)`) and shallow tunnel
 *   approaches where earth overburden falls below `TUNNEL_CLEAR (5.2 m) + TUNNEL_COVER (1.2 m) = 6.4 m`.
 *
 * Geometry & clearance invariants:
 * - Walls stand at `wallOffset = edge.width / 2 + max(swL, swR) + 1.0 m`, sampled every `4 m`.
 * - Tunnel barrels (`EF_TUNNEL`) emit double-sided walls and ceiling slabs at `y + 5.2 m` into
 *   `Layer::struct_`, vehicle collision segments into `TileData::collSeg`, unlit warm ceiling
 *   lamp strips (`1.5 m x 0.28 m` every `12 m`) into `TileData::glow`, and concrete portal
 *   headwalls wherever `covered` transitions across the `6.4 m` overburden threshold.
 */
#pragma once

#include <functional>

#include "world/world.h"
#include "worldgen/meshacc.h"

namespace fs::gen {

/** the height inside a tube, from the road to the ceiling (m) */
constexpr double TUNNEL_CLEAR = 5.2;
/** how much ground a tube needs over it before the terrain stays closed (m) */
constexpr double TUNNEL_COVER = 1.2;
/** how far below the ground a road has to lie before the terrain is opened over it (m) */
constexpr double CUTTING_DEPTH = 0.35;
/** how far below the ground its middle has to lie somewhere for a road to be one in a cutting at all (m) */
constexpr double CUTTING_LEAST = 1.0;

struct TunnelStats {
  int tunnels = 0;
  int portals = 0;
  /** stations of the roads' walls (cuttings and tubes) */
  int walls = 0;
  /** 2.5.0 (lane z): the lamps under the tubes' ceilings */
  int lamps = 0;
};

/** 2.5.0 (lane z): how far apart a tunnel's lamps hang along it (m), on both sides under its ceiling */
inline constexpr double TUNNEL_LAMP_EVERY = 12;

/** How far from a road's middle its walls stand (the carriageway, the pavement, a metre of shoulder). */
double wallOffset(const Edge& e);

/** Is this road a tunnel, or does its middle lie a metre or more below the ground somewhere (a cutting; `ground`: the terrain's height, NaN unknown)? */
bool belowGround(const Edge& e, const std::function<double(double x, double z)>& ground);

/** The walls, tube and portals of a road below the ground (nothing where it is not). */
void tunnelOf(const Edge& e, TileSet& ts, const std::function<double(double x, double z)>& ground, TunnelStats& stats);

/** Is the terrain at (x, y, z) – the middle of one of its triangles – inside the opening this road makes in it? */
bool terrainOpen(const Edge& e, double x, double y, double z, const std::function<double(double x, double z)>& ground);

}  // namespace fs::gen
