// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Two-tier hierarchical backbone router for seamless all-Germany navigation.
 *
 * Tier 1 ("BBN1" compact binary format) holds the nationwide motorway, trunk,
 * primary, and secondary highway network as a RouteGraph-compatible directed
 * graph with a spatial portal index mapping world (x, z) coordinates to the
 * nearest backbone entry/exit ways.
 *
 * BackboneRouter keeps reusable A* scratch buffers (dist_, prev_, stamp_
 * generation counter, MinHeap) so cross-country queries (~900 km) perform
 * zero per-query heap allocations and complete in milliseconds.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

#include "platform/plat.h"
#include "world/routegraph.h"

namespace fs {

/** Spatial portal lookup result: a drivable backbone way near a world point. */
struct PortalHit {
  int way = -1;
  double dist = 0.0;
  double x = 0.0;
  double z = 0.0;
};

/** Tier-1 nationwide highway backbone graph + spatial portal lookup grid. */
struct BackboneGraph {
  static constexpr double PORTAL_CELL = 4000.0;

  RouteGraph graph;
  /** Optional global edge ID per backbone way (empty if not populated). */
  std::vector<int32_t> globalEdgeId;

  /** Rebuild reverse-turn index (firstIn/from/inTurn) on `graph`. */
  void rebuildReverseTurns();
  /** Rebuild the 4 km spatial portal hash grid from `graph` way endpoints. */
  void buildSpatialIndex();

  /** Nearest drivable backbone entry way (matching way start (x0, z0)) within `maxRadius` metres. */
  PortalHit nearestEntry(double x, double z, double maxRadius = 50000.0, bool allowMotorway = true) const;
  /** Nearest drivable backbone exit way (matching way end (x1, z1)) within `maxRadius` metres. */
  PortalHit nearestExit(double x, double z, double maxRadius = 50000.0, bool allowMotorway = true) const;
  /** Up to `maxCount` closest backbone ways sorted ascending by distance to (x, z). */
  std::vector<PortalHit> nearestPortals(double x, double z, size_t maxCount = 8, double maxRadius = 50000.0,
                                        bool allowMotorway = true, bool byStart = true) const;

 private:
  static uint64_t cellHash(int cx, int cz) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) | static_cast<uint64_t>(static_cast<uint32_t>(cz));
  }
  std::unordered_map<uint64_t, std::vector<uint32_t>> startGrid_;
  std::unordered_map<uint64_t, std::vector<uint32_t>> endGrid_;
};

/**
 * Encode a BackboneGraph into compact binary format "BBN1":
 *   20B header: magic "BBN1", u32 flags (bit 0 = globalEdgeId), u32 wayCount, u32 turnCount, u32 reserved
 *   Way arrays: len, secs, x0, z0, x1, z1 (f32), kind, cls (u8), first[n+1] (u32), optional globalEdgeId[n] (i32)
 *   Turn arrays: to (u32), turn (u8), across (f32)
 */
Bytes encodeBackbone(const BackboneGraph& bb);

/** Decode a "BBN1" binary buffer, rebuilding reverse turns and the spatial portal index. */
std::optional<BackboneGraph> decodeBackbone(const Bytes& bytes);

/**
 * Reusable zero-allocation A* router over Germany's Tier-1 backbone and
 * two-tier local-to-backbone-to-local route stitcher.
 */
class BackboneRouter {
 public:
  /** Admissible highway heuristic ceiling: 130 km/h in m/s. */
  static constexpr double HIGHWAY_SPEED_MPS = 130.0 / 3.6;

  struct TwoTierRoute {
    /** Ways in startLocalGraph from startWay to onRampLocalWay (excluding startWay, matching RouteGraph::quickest). */
    std::vector<int> localStartWays;
    /** Ways in backbone from onRampBackboneWay to offRampBackboneWay (inclusive). */
    std::vector<int> backboneWays;
    /** Ways in goalLocalGraph from offRampLocalWay to goalWay (inclusive of offRampLocalWay -> goalWay). */
    std::vector<int> localGoalWays;
    int onRampLocalWay = -1;
    int onRampBackboneWay = -1;
    int offRampBackboneWay = -1;
    int offRampLocalWay = -1;
    double totalSecs = 0.0;
    bool usedBackbone = false;
  };

  /** Pre-allocate scratch buffers for a backbone of `wayCount` ways so subsequent queries perform zero heap allocations. */
  void prepare(size_t wayCount);

  /** Route from `startWay` to `goalWay` on `bb` using zero-allocation stamped A*. */
  std::optional<TimedRoute> route(const BackboneGraph& bb, int startWay, int goalWay, const RouteFor* opts = nullptr);

  /** Route between two world coordinates on `bb` via their nearest spatial portals. */
  std::optional<TimedRoute> routeCoords(const BackboneGraph& bb, double startX, double startZ, double goalX, double goalZ,
                                        const RouteFor* opts = nullptr);

  /**
   * Two-tier hierarchical route stitching:
   *   localStart -> nearest backbone on-ramp -> backbone highway route -> nearest backbone off-ramp -> localGoal.
   */
  std::optional<TwoTierRoute> routeTwoTier(const RouteGraph& startLocalGraph, int startWay,
                                           const RouteGraph& goalLocalGraph, int goalWay,
                                           const BackboneGraph& backbone, const RouteFor* opts = nullptr);

  /** Number of heap pops executed by the most recent `route()` call (diagnostics). */
  size_t lastExpanded() const { return lastExpanded_; }
  /** Scratch buffer capacity (in ways). */
  size_t preparedCapacity() const { return dist_.size(); }

 private:
  std::vector<double> dist_;
  std::vector<int32_t> prev_;
  std::vector<uint32_t> stamp_;
  uint32_t gen_ = 0;
  MinHeap heap_{4096};
  size_t lastExpanded_ = 0;
};

/** One GPS/HUD/minimap waypoint along a seamless local + Tier-1 backbone route. */
struct SeamlessWaypoint {
  double x = 0.0;
  double z = 0.0;
  uint8_t cls = 0;
  bool onBackbone = false;
  int way = -1;
};

/** Result of cross-region / long-distance seamless route planning. */
struct SeamlessRoute {
  /** Ways in the local start RouteGraph (excluding startWay, compatible with Navigator::setWays). */
  std::vector<int> localWays;
  /** Ways in BackboneGraph::graph along the Tier-1 highway corridor (empty for short local routes). */
  std::vector<int> backboneWays;
  /** Optional ways in the local goal RouteGraph when both endpoints are locally loaded. */
  std::vector<int> localGoalWays;
  /** Ordered world-space GPS waypoints (local + backbone + goal) for HUD, minimap, and BigMap. */
  std::vector<SeamlessWaypoint> waypoints;
  /** Flat polyline [x0, z0, x1, z1, ...] in world metres for direct HUD / BigMap drawing. */
  std::vector<float> line;
  /** Total estimated route length (metres) and travel time (seconds). */
  double totalMetres = 0.0;
  double totalSecs = 0.0;
  /** True when the Tier-1 nationwide highway backbone was used. */
  bool usedBackbone = false;
};

/**
 * Plan a seamless route between two world positions:
 *   - Uses `localGraph` directly for short trips (<= `localMaxDist`, default 16 km) inside the loaded road window.
 *   - Seamlessly falls back to `BackboneRouter::routeTwoTier(...)` or `routeCoords(...)` when the destination lies
 *     beyond `localMaxDist` or is unreachable in `localGraph`, emitting HUD/minimap/GPS waypoints and polyline.
 */
std::optional<SeamlessRoute> planSeamlessRoute(const RouteGraph* localGraph, int startLocalWay, double startX,
                                               double startZ, const RouteGraph* goalLocalGraph, int goalLocalWay,
                                               double goalX, double goalZ, const BackboneGraph* backbone,
                                               BackboneRouter& router, const RouteFor* opts = nullptr,
                                               double localMaxDist = 16000.0);

}  // namespace fs
