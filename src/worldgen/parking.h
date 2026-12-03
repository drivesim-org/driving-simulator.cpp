// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/parking.ts @ v1.7.7 (+17) – the bays of a road's parking strips (the cars in them: later)
/**
 * Parking along the streets: where the bays of a side's strip lie (between the junctions'
 * clearances, not at crossings and bus stops), for their painted lines and – in the map's
 * build – the cars that stand in them.
 */
#pragma once

#include <optional>
#include <string>
#include <vector>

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

}  // namespace fs::gen
