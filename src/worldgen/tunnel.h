// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4 (the world editor, docs/EDITOR.md N2 – the original has no file this translates: its map has tunnels only as a
 * flag on a road, under a terrain without holes).  What a road below the ground needs to be seen and driven:
 *
 *  - the **opening in the terrain**: the terrain's triangles over the road's footprint that lie above the road are
 *    taken out where the road runs in a cutting (below the ground, not in a tunnel) and where a tunnel lies so near
 *    the surface that the ground over it would be thinner than the cover a tube needs (`terrainOpen`);
 *  - the **walls** of a cutting on both sides, from below the road to the ground beside it;
 *  - the **tube** of a tunnel (walls and a ceiling `TUNNEL_CLEAR` over the road, seen from inside) and a **portal**
 *    where the ground closes over it: a concrete face from the tube's top to the ground above;
 *  - their collision walls (a car does not drive into the side of a cutting or a tube).
 *
 * Everything in the struct layer (r, g, b), as the bridges' structures of worldgen/roadmesh.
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
