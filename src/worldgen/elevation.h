// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/elevation.ts @ v1.7.7 (+17)
/**
 * Road elevation from the 1 m terrain model.
 *
 * Every centreline vertex gets the terrain height, then the whole network is
 * relaxed at once: each sample is pulled towards the terrain (data term) and
 * towards the mean of its neighbours along the road (smoothness term), with
 * junction nodes shared between all incident roads.  Bridge and tunnel
 * samples have no data term, so decks become straight spans between their
 * abutments instead of following the valley floor.
 *
 * (The port, 2.4 – docs/EDITOR.md N1: the map's build runs it on the whole network; the world editor runs it on
 * the roads a player draws, with the heights of the map's roads they meet given (`ElevationPins`).  The graph is
 * the original's `RoadGraph` as far as this stage reads it; the terrain model's `heightAvg` a function.  The roads
 * of the map that a new deck crosses are given, so they cannot dip under it: `dipBelow` false raises the deck by
 * the whole deficit instead.)
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace fs::gen {

/** A junction of the graph: its place, and (written by the solver) its height and the slope of its plane. */
struct ElevNode {
  double x = 0;
  double z = 0;
  double y = 0;
  double gx = 0;
  double gz = 0;
};

/** A road of the graph: its junctions, class, EF flags, layer, centre line [x, y, z, …] (y written by the solver). */
struct ElevEdge {
  int a = 0;
  int b = 0;
  int c = 0;
  int f = 0;
  int ly = 0;
  int64_t o = 0;
  std::vector<double> p;
};

struct ElevGraph {
  std::vector<ElevNode> nodes;
  std::vector<ElevEdge> edges;
};

struct ElevationReport {
  double maxGrade = 0;
  int steepEdges = 0;
  int lowClearances = 0;
  int fixedClearances = 0;
};

/**
 * Heights that are given, not solved (mapgen/detailgraph.ts: the part of the
 * network rebuilt in the detail region meets the rest at the heights the rest
 * has): a node's height, or the heights of all points of an edge.
 */
struct ElevationPins {
  std::function<std::optional<double>(int i)> node;
  /** null or of another length than the edge's points: not given */
  std::function<const std::vector<double>*(int k)> edge;
};

/** The terrain model's mean height within `r` metres of a place (NaN: no terrain there) – Dgm.heightAvg. */
using HeightAvg = std::function<double(double x, double z, double r)>;

ElevationReport solveElevation(ElevGraph& graph, const HeightAvg& heightAvg, const ElevationPins* pin = nullptr, bool dipBelow = true);

/** An arm of a junction as the plane of the junction sees it: its direction away from the node, its slope that way, its weight. */
struct PlaneArm {
  double ux = 0;
  double uz = 0;
  double m = 0;
  double w = 0;
};

/**
 * The plane of a junction (its slope east and south) from the slopes of its
 * arms: the least-squares fit – except for what the arms do not say.  Arms
 * that (nearly) lie in one line, as at a joint in a road or where a track
 * leaves it, say nothing about the slope across them: fitted freely, a slight
 * bend with a slight change of grade tilted such a road sideways by a tenth,
 * a step of half a metre for the wheels on one side.  There the plane follows
 * the road and is level across it; and a lesser road that joins a greater one
 * tilts it by a few per cent at most.
 */
std::array<double, 2> fitJunctionPlane(const std::vector<PlaneArm>& arms);

}  // namespace fs::gen
