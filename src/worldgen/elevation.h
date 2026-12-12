// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/elevation.ts @ v1.7.7 (+17)
/**
 * Coupled road-network vertical profile solver (`solveElevation`) and regularized junction-
 * plane slope fitter (`fitJunctionPlane`).
 *
 * Pipeline role & callers (2 source files + 1 test):
 * - Runs both in the offline map pipeline and in the live world editor (`editor/tools/roadnet_edit.cpp`)
 *   whenever players draw/edit roads, with optional boundary constraints (`ElevationPins`) pinning
 *   junctions/edges where edited subgraphs meet the surrounding baked map.
 *
 * Mathematical model & clearance invariants:
 * - **DEM sampling & coupled smoothing**: samples terrain heights (`heightAvg`, r = 1.5 m,
 *   fallback 6 m) sorted by 1 km tiles for cache locality, then solves a global sparse linear
 *   system balancing DEM fidelity `lambda = 1 / (1 + 2*(L/spacing)^2)` (`L = 22/13/9 m` by road
 *   class) against along-road Laplacian smoothness via over-relaxed Gauss-Seidel (SOR).
 * - **Bridge/tunnel spanning**: structural edges (`EF_BRIDGE | EF_TUNNEL`) and abutment nodes
 *   set `lambda = 0`, while non-structural approaches fade `lambda` smoothly to 0 over `[8..26 m]`
 *   before abutments so spans bridge cleanly between embankments instead of dipping into valleys.
 * - **Grade-separation clearance**: detects 2D crossings between bridges and lower-layer roads
 *   (`f.ly < e.ly`) in a 60 m spatial grid and enforces vertical headroom (`5.4 m` for `tier >= 2`
 *   roads including deck thickness, `3.6 m` for minor roads/tracks) over 2 pin-and-resolve rounds
 *   (dipping the lower road up to `1.6 m` when `dipBelow == true`, lifting the deck for the rest).
 * - **Junction plane eigen-fit (`fitJunctionPlane`)**: clamps cross-road tilt to `0` (`l2/l1 < 0.12`)
 *   or `4%` (`l2/l1 < 0.6`) and total gradient magnitude to `14%`, preventing spurious roll steps
 *   on gently curving junctions.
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
