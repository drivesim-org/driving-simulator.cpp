// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/median.ts @ v1.7.7 (+17)
/**
 * The space between the two carriageways of a dual road, filled with what
 * lies there (median:contents on a carriageway – Edge::median, MEDIAN_ bits):
 * grass, parking bays, a hedge, trees.
 *
 * The other carriageway is found by looking across, every 4 m, to the left
 * of the direction of travel: the nearest road running the other way.  The
 * gap between the two kerbs (or pavements) is the median.  Where both
 * carriageways say what is in it, each fills its half and the one with the
 * smaller way id puts the hedge and the trees; where only one says it, it
 * fills the whole gap.
 *
 * (The port: the cars parked in the median are not placed – they are things of the tiles' lists, which
 * the game keeps as the map has them; the original's `addMedians` also puts them into the tiles.)
 */
#pragma once

#include <optional>

#include "world/world.h"
#include "worldgen/meshacc.h"

namespace fs::gen {

/** One look across: where the median lies at a station of the carriageway (distances from its centreline). */
struct MedianCut {
  double s = 0;
  /** point on the centreline and the unit normal towards the median */
  double x = 0;
  double z = 0;
  double nx = 0;
  double nz = 0;
  /** from the own kerb / pavement edge to the other's */
  double g0 = 0;
  double g1 = 0;
  /** road heights at both sides */
  double y0 = 0;
  double y1 = 0;
  const Edge* partner = nullptr;
};

struct MedianStats {
  double km = 0;
  int trees = 0;
  double hedgeKm = 0;
};

/** The side (+1 left of a→b, −1 right) towards the median: the left of the direction of travel. */
int medianSide(const Edge& e);

/** Look across from station `s` of `e` for the other carriageway, up to `reach` metres. */
std::optional<MedianCut> lookAcross(const World& world, const Edge& e, double s, double reach = 60);

/** The median of one carriageway that says what is in it (the original's loop of `addMedians`, for one road). */
void medianOf(const World& world, TileSet& ts, const Edge& e, MedianStats& stats);

/** Fill the medians of every carriageway that says what is in it; `only`: of these roads. */
MedianStats addMedians(const World& world, TileSet& ts, const std::function<bool(const Edge&)>& only = nullptr);

}  // namespace fs::gen
