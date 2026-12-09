// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/parking.ts @ v1.7.7 (+17) – the bays of a road's parking strips, and the cars in them (2.6: `carsOf`)
/**
 * Parking along the streets: where the bays of a side's strip lie (between the junctions'
 * clearances, not at crossings and bus stops), for their painted lines and – in the map's
 * build – the cars that stand in them.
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

/** The angle of a diagonal bay against the road (rad). */
inline constexpr double DIAGONAL_ANGLE = (60 * 3.141592653589793) / 180;

/** How far apart the bays are along the road, by ORIENT. */
double bayPitch(int orient);

/** A mapped thing on a road as the map's build knows it (tools/mapgen/roads.ts EdgeFeature): what keeps parking away. */
struct EdgeFeature {
  /** 'signal' | 'give_way' | 'stop' | 'crossing' | 'level_crossing' | 'bump' | 'barrier' | 'bus_stop' | 'sign' */
  std::string kind;
  /** station along the edge from node a */
  double s = 0;
  /** traffic_calming=… of a 'bump' */
  std::string calming;
};

/** One bay: from s0 to s1 along the road (for a diagonal bay: its edge on the side of the lanes; its kerb side lies further on in the direction of travel). */
struct Bay {
  double s0 = 0;
  double s1 = 0;
  /** a kerbed tree bulb stands here instead of a car (parking:<side>:trees, or a mapped tree in the strip): the OSM node, or -1 */
  std::optional<double> tree;
};

/** A mapped tree standing in a parking strip: the side of the road and its station. */
struct StripTree {
  int side = 1;
  double s = 0;
  double osm = 0;
};

/** The parking of one side of a road: its layout and its bays. */
struct SideParking {
  int side = 1;
  const RoadSideJson* xs = nullptr;
  SideLayout lay;
  int orient = 0;
  /** distances from the centreline to the inner and outer edge of the strip */
  double inner = 0;
  double outer = 0;
  /** which way the traffic beside the bays goes: +1 along a→b, −1 against */
  int along = 1;
  std::vector<Bay> bays;
};

/**
 * The stretches along a road (stations) where parking is allowed: between the
 * ends' clearances, without the stretches around crossings, bus stops and barriers.
 */
std::vector<std::array<double, 2>> parkingRuns(const Edge& e, const std::vector<EdgeFeature>& features = {});

/** The bays of one side (null: no parking there). `side` +1: left of a→b, −1: right.  `trees`: the mapped trees in the road's strips. */
std::optional<SideParking> sideParking(const Edge& e, int side, const std::vector<EdgeFeature>& features = {}, const std::vector<StripTree>& trees = {});

/** A number in [0, 1) from a few whole numbers, the same on every build (tools/mapgen/parking.ts mix01). */
double parkMix01(std::initializer_list<double> v);

/**
 * The cars standing in the bays of one side (tools/mapgen/parking.ts carsOf): each bay is taken or not by the
 * street's share (`pq`; absent: 60–80 %), the car in the middle of it, on the road's surface (on the kerb where the
 * strip is).  2.6, lane s: the game makes them for a strip a patch laid or changed (editor/tools/parking.h).
 */
std::vector<ParkedCar> carsOf(const World& world, const Edge& e, const SideParking& p);

// --- 2.6 lane n ---
/** Does a zigzag line (Zeichen 299; Edge::zigzag, zigzagRuns) run along the stretch s0 … s1 of this side of the road?  No car of `carsOf` stands there. */
bool bayOnZigzag(const Edge& e, int side, double s0, double s1);
// --- lane n: end ---

}  // namespace fs::gen
