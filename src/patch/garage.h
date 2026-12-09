// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A garage as a thing (2.6, lane g – docs/EDITOR.md 5.8.2): an object of kind 'garage' whose member `p` says what it
 * is – how many bays, their size, the roof, the door's kind and size, the colours and pictures – and whose `op`
 * (world/tilefmt.h ObjectOpens) says how its doors open and whether they are open when the game starts.  One piece of
 * arithmetic for the picture (render/garages.h), the collisions and the doors in play (game/openables.h), the
 * editor's pick and boxes (patch/object3d.h `objectBounds`) and the filling of its inside (patch/fillset.h).
 *
 * Its own metres: the origin in the middle of its footprint on the ground, the doors in the wall at −z (the way a
 * thing looks: TileObject::yaw), x across the bays.
 *
 * (New in 2.6: there is no file of the original.)
 */
#pragma once

#include <array>
#include <string>
#include <vector>

#include "world/tilefmt.h"

namespace fs::patch {

/** how thick a garage's walls are, and its floor above the ground (m) */
inline constexpr double GARAGE_WALL = 0.2;
inline constexpr double GARAGE_FLOOR = 0.02;

struct GarageSpec {
  /** how many bays side by side (1 a single garage, 2 a double one, more: a row) – each with a door of its own */
  int n = 1;
  /** a bay inside: across, deep, and high to the eaves (m) */
  double w = 3.0;
  double d = 6.0;
  double h = 2.5;
  /** 'flat' | 'mono' (one slope, falling to the back) | 'gable' (the ridge from front to back over each … over the whole row) */
  std::string roof = "flat";
  /** 'up' (up-and-over, one panel) | 'sectional' | 'roller' | 'leaves' (two leaves) */
  std::string door = "up";
  /** the door's opening: across and high (m) */
  double dw = 2.5;
  double dh = 2.1;
  /** the colours of the walls, the doors and the roof ("#rrggbb") */
  std::string wc = "#d8d2c4";
  std::string dc = "#7d848c";
  std::string rc = "#4b4c50";
  /** pictures (texture assets, "a-…") on the walls and on the doors – '' none: the colour */
  std::string wt;
  std::string dt;
  /** a lamp under the ceiling of each bay */
  bool lamp = true;
  /** false: only the door in its frame – a garage's door on the wall of a house (the house is its body) */
  bool body = true;
};

/** Is it a garage (an object of kind 'garage')? */
inline bool isGarage(const TileObject& o) { return o.k == "garage"; }
/** What `p` says ("n=2;w=3;door=roller;…": members that are missing or cannot be are as GarageSpec has them; sizes kept within what stands). */
GarageSpec garageFrom(const std::string& p);
/** … and written (only what differs from the usual garage). */
std::string garageText(const GarageSpec& g);
/** The kinds of door and of roof there are, in the order they are offered. */
const std::vector<std::string>& garageDoorKinds();
const std::vector<std::string>& garageRoofKinds();

/** Its sizes outside: across all bays, from the doors to the back, to the eaves and to its highest point (m). */
double garageWidth(const GarageSpec& g);
double garageDepth(const GarageSpec& g);
double garageTop(const GarageSpec& g);
/** Where door `bay` (0 the first, at −x) has its middle: x of its own metres. */
double garageDoorX(const GarageSpec& g, int bay);
/** z of the doors' plane (the outside of the front wall). */
double garageFrontZ(const GarageSpec& g);
/** The box it fills in its own metres (min x, y, z, max x, y, z) – as a model's bounds. */
std::array<double, 6> garageBounds(const GarageSpec& g);
/** The room inside bay `bay` (-1: the whole inside, from the first bay's wall to the last one's): min x, y, z, max x, y, z of its own metres. */
std::array<double, 6> garageInside(const GarageSpec& g, int bay = -1);

/** How a garage's doors open – what goes into the thing's `op`: the kind's way, its time, `open` as chosen. */
ObjectOpens garageOpens(const GarageSpec& g, bool open);

/** A wall for the collisions in the garage's own metres: from (x1, z1) to (x2, z2), standing from y0 up to y1. */
struct GarageWall {
  double x1 = 0, z1 = 0, x2 = 0, z2 = 0, y0 = 0, y1 = 0;
};
/** The walls that never move: the back, the sides, the walls between the bays, the front beside and above the doors. */
std::vector<GarageWall> garageWalls(const GarageSpec& g);
/**
 * What door `bay` stops when it is `v` open (0 shut … 1 open): the panel across the opening from its lower edge up
 * (a door that goes up), or the two leaves where they stand now.  Fully open: nothing.
 */
std::vector<GarageWall> garageDoorWalls(const GarageSpec& g, int bay, double v);
/** How high the lower edge of a door that goes up is when it is `v` open (m above the floor). */
double garageDoorEdge(const GarageSpec& g, double v);

/** A garage wall as the collisions take it (sim/collision.h tallWalls: x1, z1, x2, z2, y0, y1 in the world), for the thing `o`. */
void garageWallInto(const TileObject& o, const GarageWall& w, std::vector<double>& tallWalls);

}  // namespace fs::patch
