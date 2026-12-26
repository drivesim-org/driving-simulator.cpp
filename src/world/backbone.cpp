// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Implementation of `BackboneGraph` (`BBN1` binary encode/decode, 4 km Chebyshev-ring spatial
 * portal lookup), `BackboneRouter` (generation-stamped zero-allocation A* and two-tier
 * on-ramp/off-ramp stitcher), and `planSeamlessRoute` (3-tier local/stitched/backbone planner).
 */
#include "world/backbone.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_set>

#include "core/js.h"
#include "spatial/grid.h"
#include "world/lanes.h"
#include "world/types.h"

namespace fs {

namespace {

inline void appendU32LE(Bytes& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

inline void appendI32LE(Bytes& out, int32_t v) {
  appendU32LE(out, static_cast<uint32_t>(v));
}

inline void appendF32LE(Bytes& out, float v) {
  uint32_t bits = 0;
  std::memcpy(&bits, &v, sizeof(bits));
  appendU32LE(out, bits);
}

inline uint32_t readU32LE(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

inline float readF32LE(const uint8_t* p) {
  const uint32_t bits = readU32LE(p);
  float v = 0.0f;
  std::memcpy(&v, &bits, sizeof(v));
  return v;
}

inline double turnPenaltySeconds(const RouteGraph& g, int w, uint32_t k) {
  const int t = g.turn[k];
  if (t == TURN_LEFT) return 6.0;
  if (t == TURN_RIGHT) return 3.0;
  if (t == TURN_UTURN) return (g.kind[static_cast<size_t>(w)] & RG_TO_MAP_END) ? 900.0 : 150.0;
  return 0.0;
}

inline int portalCellOf(double v) {
  return static_cast<int>(std::floor(v / BackboneGraph::PORTAL_CELL));
}

/** Find the drivable way in `g` whose start (if matchStart) or end (if !matchStart) is closest to (x, z). */
int nearestLocalWay(const RouteGraph& g, double x, double z, bool matchStart, bool allowMotorway, int noUse, double maxDist = 25000.0) {
  int best = -1;
  double bestD2 = maxDist * maxDist;
  for (int w = 0; w < g.n; w++) {
    const size_t wu = static_cast<size_t>(w);
    if (g.len[wu] <= 0.0f) continue;
    if ((g.kind[wu] & RG_NO_ENTRY) != 0) continue;
    if (!allowMotorway && g.cls[wu] <= MOTORWAY_LINK) continue;
    if (!g.no.empty() && (g.no[wu] & noUse) != 0) continue;
    const double px = matchStart ? static_cast<double>(g.x0[wu]) : static_cast<double>(g.x1[wu]);
    const double pz = matchStart ? static_cast<double>(g.z0[wu]) : static_cast<double>(g.z1[wu]);
    const double dx = px - x;
    const double dz = pz - z;
    const double d2 = dx * dx + dz * dz;
    if (d2 < bestD2) {
      bestD2 = d2;
      best = w;
    }
  }
  return best;
}

}  // namespace

void BackboneGraph::rebuildReverseTurns() {
  const size_t n = static_cast<size_t>(std::max(0, graph.n));
  std::vector<uint32_t> count(n + 1, 0);
  for (size_t k = 0; k < graph.to.size(); k++) {
    if (graph.to[k] < n) count[graph.to[k] + 1]++;
  }
  for (size_t w = 0; w < n; w++) count[w + 1] += count[w];
  graph.firstIn = count;
  graph.from.assign(graph.to.size(), 0);
  graph.inTurn.assign(graph.to.size(), 0);
  std::vector<uint32_t> fill(count.begin(), count.begin() + static_cast<ptrdiff_t>(n));
  for (size_t w = 0; w < n; w++) {
    for (uint32_t k = graph.first[w]; k < graph.first[w + 1]; k++) {
      const uint32_t dst = graph.to[k];
      if (dst >= n) continue;
      const uint32_t at = fill[dst]++;
      graph.from[at] = static_cast<uint32_t>(w);
      graph.inTurn[at] = k;
    }
  }
}

void BackboneGraph::buildSpatialIndex() {
  startGrid_.clear();
  endGrid_.clear();
  const size_t n = static_cast<size_t>(std::max(0, graph.n));
  if (n == 0) return;
  for (size_t w = 0; w < n; w++) {
    if (graph.len[w] <= 0.0f) continue;
    if ((graph.kind[w] & RG_NO_ENTRY) != 0) continue;
    const uint64_t hk0 = cellHash(portalCellOf(graph.x0[w]), portalCellOf(graph.z0[w]));
    startGrid_[hk0].push_back(static_cast<uint32_t>(w));
    const uint64_t hk1 = cellHash(portalCellOf(graph.x1[w]), portalCellOf(graph.z1[w]));
    endGrid_[hk1].push_back(static_cast<uint32_t>(w));
  }
}

/**
 * Find up to `maxCount` closest drivable backbone ways within `maxRadius` metres of `(x, z)`
 * using an expanding Chebyshev-ring search over the 4 km `startGrid_`/`endGrid_` hash tables.
 *
 * Exact early-exit invariant: once `maxCount` candidates are collected, partial selection
 * (`std::nth_element`) tracks the `maxCount`-th distance `worstFound`, terminating as soon as
 * the minimum possible distance to ring `r`, `(r - 1) * PORTAL_CELL`, exceeds `worstFound`.
 * Falls back to a linear scan if `buildSpatialIndex()` has not yet been called.
 */
std::vector<PortalHit> BackboneGraph::nearestPortals(double x, double z, size_t maxCount, double maxRadius,
                                                     bool allowMotorway, bool byStart) const {
  std::vector<PortalHit> hits;
  if (maxCount == 0 || graph.n <= 0 || maxRadius <= 0.0) return hits;

  const auto& grid = byStart ? startGrid_ : endGrid_;
  const auto& pxArr = byStart ? graph.x0 : graph.x1;
  const auto& pzArr = byStart ? graph.z0 : graph.z1;

  const double maxR2 = maxRadius * maxRadius;
  const auto consider = [&](uint32_t w) {
    if (graph.len[w] <= 0.0f) return;
    if ((graph.kind[w] & RG_NO_ENTRY) != 0) return;
    if (!allowMotorway && graph.cls[w] <= MOTORWAY_LINK) return;
    const double px = static_cast<double>(pxArr[w]);
    const double pz = static_cast<double>(pzArr[w]);
    const double dx = px - x;
    const double dz = pz - z;
    const double d2 = dx * dx + dz * dz;
    if (d2 <= maxR2) hits.push_back(PortalHit{static_cast<int>(w), std::sqrt(d2), px, pz});
  };

  if (grid.empty()) {
    // Fallback linear scan if caller forgot to call buildSpatialIndex().
    for (int w = 0; w < graph.n; w++) consider(static_cast<uint32_t>(w));
  } else {
    const int cx0 = portalCellOf(x);
    const int cz0 = portalCellOf(z);
    const int maxRing = std::max(1, static_cast<int>(std::ceil(maxRadius / PORTAL_CELL)));
    double worstFound = std::numeric_limits<double>::infinity();
    for (int r = 0; r <= maxRing; r++) {
      // Once the inner ring edge exceeds our maxCount-th best hit, no outer ring can improve the result.
      if (hits.size() >= maxCount && r > 0 && (static_cast<double>(r - 1) * PORTAL_CELL) > worstFound) break;
      for (int dz = -r; dz <= r; dz++) {
        for (int dx = -r; dx <= r; dx++) {
          if (r > 0 && std::abs(dx) < r && std::abs(dz) < r) continue;
          auto it = grid.find(cellHash(cx0 + dx, cz0 + dz));
          if (it == grid.end()) continue;
          for (const uint32_t w : it->second) consider(w);
        }
      }
      if (hits.size() >= maxCount) {
        std::nth_element(hits.begin(), hits.begin() + static_cast<ptrdiff_t>(maxCount), hits.end(),
                         [](const PortalHit& a, const PortalHit& b) { return a.dist < b.dist; });
        hits.resize(maxCount);
        worstFound = 0.0;
        for (const PortalHit& h : hits) worstFound = std::max(worstFound, h.dist);
      }
    }
  }

  std::sort(hits.begin(), hits.end(), [](const PortalHit& a, const PortalHit& b) {
    if (a.dist != b.dist) return a.dist < b.dist;
    return a.way < b.way;
  });
  if (hits.size() > maxCount) hits.resize(maxCount);
  return hits;
}

PortalHit BackboneGraph::nearestEntry(double x, double z, double maxRadius, bool allowMotorway) const {
  const auto hits = nearestPortals(x, z, 1, maxRadius, allowMotorway, true);
  return hits.empty() ? PortalHit{} : hits[0];
}

PortalHit BackboneGraph::nearestExit(double x, double z, double maxRadius, bool allowMotorway) const {
  const auto hits = nearestPortals(x, z, 1, maxRadius, allowMotorway, false);
  return hits.empty() ? PortalHit{} : hits[0];
}

Bytes encodeBackbone(const BackboneGraph& bb) {
  const RouteGraph& g = bb.graph;
  const uint32_t n = static_cast<uint32_t>(std::max(0, g.n));
  const uint32_t m = static_cast<uint32_t>(g.to.size());
  const bool hasGlobal = (bb.globalEdgeId.size() == static_cast<size_t>(n) && n > 0);
  const uint32_t flags = hasGlobal ? 1u : 0u;

  const size_t totalBytes = 20u + static_cast<size_t>(n) * (30u + (hasGlobal ? 4u : 0u)) + 4u + static_cast<size_t>(m) * 9u;
  Bytes out;
  out.reserve(totalBytes);
  out.push_back('B');
  out.push_back('B');
  out.push_back('N');
  out.push_back('1');
  appendU32LE(out, flags);
  appendU32LE(out, n);
  appendU32LE(out, m);
  appendU32LE(out, 0u);

  for (uint32_t i = 0; i < n; i++) appendF32LE(out, g.len[i]);
  for (uint32_t i = 0; i < n; i++) appendF32LE(out, g.secs[i]);
  for (uint32_t i = 0; i < n; i++) out.push_back(g.kind[i]);
  for (uint32_t i = 0; i < n; i++) out.push_back(g.cls[i]);
  for (uint32_t i = 0; i < n; i++) appendF32LE(out, g.x0[i]);
  for (uint32_t i = 0; i < n; i++) appendF32LE(out, g.z0[i]);
  for (uint32_t i = 0; i < n; i++) appendF32LE(out, g.x1[i]);
  for (uint32_t i = 0; i < n; i++) appendF32LE(out, g.z1[i]);
  for (uint32_t i = 0; i <= n; i++) appendU32LE(out, i < g.first.size() ? g.first[i] : m);
  if (hasGlobal) {
    for (uint32_t i = 0; i < n; i++) appendI32LE(out, bb.globalEdgeId[i]);
  }
  for (uint32_t k = 0; k < m; k++) appendU32LE(out, g.to[k]);
  for (uint32_t k = 0; k < m; k++) out.push_back(k < g.turn.size() ? g.turn[k] : 0u);
  for (uint32_t k = 0; k < m; k++) appendF32LE(out, k < g.across.size() ? g.across[k] : 0.0f);
  return out;
}

/**
 * Decode and validate a `"BBN1"` binary buffer into a `BackboneGraph`.
 *
 * Structural validation before returning: verifies 20-byte header + exact byte length
 * `20 + n*(30 + 4*hasGlobal) + 4 + m*9`, checks CSR monotonicity (`first[0] == 0`,
 * `first[n] == m`, `first[i] <= first[i+1]`), checks all `to[k] < n`, then rebuilds
 * reverse CSR arrays (`rebuildReverseTurns()`) and 4 km portal grids (`buildSpatialIndex()`).
 */
std::optional<BackboneGraph> decodeBackbone(const Bytes& bytes) {
  if (bytes.size() < 20) return std::nullopt;
  if (bytes[0] != 'B' || bytes[1] != 'B' || bytes[2] != 'N' || bytes[3] != '1') return std::nullopt;
  const uint32_t flags = readU32LE(bytes.data() + 4);
  const uint32_t n = readU32LE(bytes.data() + 8);
  const uint32_t m = readU32LE(bytes.data() + 12);
  const bool hasGlobal = (flags & 1u) != 0u;

  const uint64_t expected = 20ull + static_cast<uint64_t>(n) * (30ull + (hasGlobal ? 4ull : 0ull)) + 4ull + static_cast<uint64_t>(m) * 9ull;
  if (bytes.size() < expected) return std::nullopt;

  BackboneGraph bb;
  RouteGraph& g = bb.graph;
  g.n = static_cast<int>(n);
  g.len.resize(n);
  g.secs.resize(n);
  g.kind.resize(n);
  g.cls.resize(n);
  g.x0.resize(n);
  g.z0.resize(n);
  g.x1.resize(n);
  g.z1.resize(n);
  g.first.resize(static_cast<size_t>(n) + 1u);
  if (hasGlobal) bb.globalEdgeId.resize(n);
  g.to.resize(m);
  g.turn.resize(m);
  g.across.resize(m);

  const uint8_t* p = bytes.data() + 20;
  for (uint32_t i = 0; i < n; i++, p += 4) g.len[i] = readF32LE(p);
  for (uint32_t i = 0; i < n; i++, p += 4) g.secs[i] = readF32LE(p);
  if (n > 0) {
    std::memcpy(g.kind.data(), p, n);
    p += n;
    std::memcpy(g.cls.data(), p, n);
    p += n;
  }
  for (uint32_t i = 0; i < n; i++, p += 4) g.x0[i] = readF32LE(p);
  for (uint32_t i = 0; i < n; i++, p += 4) g.z0[i] = readF32LE(p);
  for (uint32_t i = 0; i < n; i++, p += 4) g.x1[i] = readF32LE(p);
  for (uint32_t i = 0; i < n; i++, p += 4) g.z1[i] = readF32LE(p);
  for (uint32_t i = 0; i <= n; i++, p += 4) g.first[i] = readU32LE(p);
  if (hasGlobal) {
    for (uint32_t i = 0; i < n; i++, p += 4) bb.globalEdgeId[i] = static_cast<int32_t>(readU32LE(p));
  }
  for (uint32_t k = 0; k < m; k++, p += 4) g.to[k] = readU32LE(p);
  if (m > 0) {
    std::memcpy(g.turn.data(), p, m);
    p += m;
  }
  for (uint32_t k = 0; k < m; k++, p += 4) g.across[k] = readF32LE(p);

  if (g.first[0] != 0 || g.first[n] != m) return std::nullopt;
  for (uint32_t i = 0; i < n; i++) {
    if (g.first[i] > g.first[i + 1]) return std::nullopt;
  }
  for (uint32_t k = 0; k < m; k++) {
    if (g.to[k] >= n) return std::nullopt;
  }

  bb.rebuildReverseTurns();
  bb.buildSpatialIndex();
  return bb;
}

void BackboneRouter::prepare(size_t wayCount) {
  if (dist_.size() < wayCount) {
    dist_.assign(wayCount, JS_INF);
    prev_.assign(wayCount, -1);
    stamp_.assign(wayCount, 0u);
    gen_ = 0u;
  }
}

/**
 * Zero-allocation generation-stamped A* over `BackboneGraph::graph` (`startWay -> goalWay`).
 *
 * Uses `HIGHWAY_SPEED_MPS = 130/3.6` (~36.11 m/s) for an admissible Euclidean heuristic;
 * incrementing `gen_` invalidates previous `stamp_[]` entries in O(1) (clearing `stamp_`
 * only on `uint32_t` wraparound). Cost function matches `routegraph.cpp::quickestTimedOpt`.
 */
std::optional<TimedRoute> BackboneRouter::route(const BackboneGraph& bb, int startWay, int goalWay, const RouteFor* opts) {
  lastExpanded_ = 0;
  const RouteGraph& g = bb.graph;
  if (startWay < 0 || startWay >= g.n || goalWay < 0 || goalWay >= g.n) return std::nullopt;
  if (startWay == goalWay) return TimedRoute{};

  const size_t n = static_cast<size_t>(g.n);
  if (dist_.size() < n) prepare(n);

  // Advance generation counter so visited-state reset is O(1) with zero heap allocations.
  if (++gen_ == 0u) {
    std::fill(stamp_.begin(), stamp_.end(), 0u);
    gen_ = 1u;
  }
  const uint32_t curGen = gen_;
  heap_.clear();

  const RouteFor& rf = opts ? *opts : routeFor;
  const double gx = static_cast<double>(g.x1[static_cast<size_t>(goalWay)]);
  const double gz = static_cast<double>(g.z1[static_cast<size_t>(goalWay)]);
  constexpr double INV_SPEED = 1.0 / HIGHWAY_SPEED_MPS;

  const auto heuristic = [&](uint32_t w) -> double {
    const double dx = static_cast<double>(g.x1[w]) - gx;
    const double dz = static_cast<double>(g.z1[w]) - gz;
    return std::sqrt(dx * dx + dz * dz) * INV_SPEED;
  };

  const uint32_t s = static_cast<uint32_t>(startWay);
  stamp_[s] = curGen;
  dist_[s] = 0.0;
  prev_[s] = -1;
  heap_.push(s, heuristic(s));

  const bool hasNo = !g.no.empty() && rf.noUse != 0;
  const bool hasCost = static_cast<bool>(rf.wayCost);

  while (heap_.size > 0) {
    const double key = heap_.topKey();
    const uint32_t w = heap_.pop();
    lastExpanded_++;
    if (static_cast<int>(w) == goalWay) break;
    const double d = dist_[w];
    if (key > d + heuristic(w) + 1e-6) continue;

    const uint32_t kEnd = g.first[w + 1];
    for (uint32_t k = g.first[w]; k < kEnd; k++) {
      const uint32_t t = g.to[k];
      const bool isGoal = (static_cast<int>(t) == goalWay);
      if (!isGoal && (g.kind[t] & RG_NO_ENTRY) != 0) continue;
      if (rf.noMotorway && !isGoal && g.cls[t] <= MOTORWAY_LINK) continue;
      if (!isGoal && hasNo && (g.no[t] & rf.noUse) != 0) continue;
      const double extra = hasCost ? rf.wayCost(static_cast<int>(t)) : 0.0;
      if (extra == JS_INF && !isGoal) continue;
      const double through = (!isGoal && (g.kind[t] & RG_ACCESS_ONLY) != 0) ? 240.0 : 0.0;
      const double nd = d + static_cast<double>(g.across[k]) / 6.0 + static_cast<double>(g.secs[t]) +
                        turnPenaltySeconds(g, static_cast<int>(w), k) + through + (extra == JS_INF ? 0.0 : extra);
      if (stamp_[t] != curGen || nd < dist_[t]) {
        stamp_[t] = curGen;
        dist_[t] = nd;
        prev_[t] = static_cast<int32_t>(w);
        heap_.push(t, nd + heuristic(t));
      }
    }
  }

  const size_t goalIdx = static_cast<size_t>(goalWay);
  if (stamp_[goalIdx] != curGen || !std::isfinite(dist_[goalIdx])) return std::nullopt;

  TimedRoute result;
  result.secs = dist_[goalIdx];
  for (int w = goalWay; w != startWay; w = prev_[static_cast<size_t>(w)]) {
    if (w < 0) return std::nullopt;
    result.ways.push_back(w);
  }
  std::reverse(result.ways.begin(), result.ways.end());
  return result;
}

std::optional<TimedRoute> BackboneRouter::routeCoords(const BackboneGraph& bb, double startX, double startZ,
                                                      double goalX, double goalZ, const RouteFor* opts) {
  const RouteFor& rf = opts ? *opts : routeFor;
  const bool allowMotorway = !rf.noMotorway;
  const auto entries = bb.nearestPortals(startX, startZ, 4, 50000.0, allowMotorway, true);
  const auto exits = bb.nearestPortals(goalX, goalZ, 4, 50000.0, allowMotorway, false);
  std::optional<TimedRoute> best;
  for (const PortalHit& e : entries) {
    for (const PortalHit& x : exits) {
      auto r = route(bb, e.way, x.way, opts);
      if (!r) continue;
      if (!best || r->secs < best->secs) best = std::move(r);
    }
  }
  return best;
}

/**
 * Two-tier hierarchical route stitcher (`localStart -> backbone -> localGoal`):
 * 1. For same-graph trips under 8 km, evaluates a direct local `quickestTimed()` baseline.
 * 2. Selects up to 6 nearest backbone entry portals near start and 6 exit portals near goal,
 *    routing local approach legs (`startWay -> onRampLocalWay`) and local egress legs
 *    (`offRampLocalWay -> goalWay`), then minimizes total travel time across all `(on, off)` pairs.
 */
std::optional<BackboneRouter::TwoTierRoute> BackboneRouter::routeTwoTier(const RouteGraph& startLocalGraph, int startWay,
                                                                         const RouteGraph& goalLocalGraph, int goalWay,
                                                                         const BackboneGraph& backbone,
                                                                         const RouteFor* opts) {
  if (startWay < 0 || startWay >= startLocalGraph.n || goalWay < 0 || goalWay >= goalLocalGraph.n) return std::nullopt;

  const RouteFor& rf = opts ? *opts : routeFor;
  const bool allowMotorway = !rf.noMotorway;

  // Same-graph short trips can run directly on the local graph.
  std::optional<TwoTierRoute> best;
  const double sx = static_cast<double>(startLocalGraph.x1[static_cast<size_t>(startWay)]);
  const double sz = static_cast<double>(startLocalGraph.z1[static_cast<size_t>(startWay)]);
  const double gx = static_cast<double>(goalLocalGraph.x0[static_cast<size_t>(goalWay)]);
  const double gz = static_cast<double>(goalLocalGraph.z0[static_cast<size_t>(goalWay)]);

  if (&startLocalGraph == &goalLocalGraph && std::hypot(gx - sx, gz - sz) < 8000.0) {
    if (auto direct = quickestTimed(startLocalGraph, startWay, goalWay)) {
      TwoTierRoute r;
      r.localStartWays = std::move(direct->ways);
      r.totalSecs = direct->secs;
      r.usedBackbone = false;
      best = std::move(r);
    }
  }

  // Candidate on-ramps near start and off-ramps near goal.
  const auto startPortals = backbone.nearestPortals(sx, sz, 6, 50000.0, allowMotorway, true);
  const auto goalPortals = backbone.nearestPortals(gx, gz, 6, 50000.0, allowMotorway, false);
  if (startPortals.empty() || goalPortals.empty()) return best;

  struct LocalLeg {
    int localWay = -1;
    int backboneWay = -1;
    std::vector<int> ways;
    double secs = 0.0;
  };

  std::vector<LocalLeg> onRamps;
  for (const PortalHit& p : startPortals) {
    const int lw = nearestLocalWay(startLocalGraph, p.x, p.z, false, allowMotorway, rf.noUse);
    if (lw < 0) continue;
    auto leg = quickestTimed(startLocalGraph, startWay, lw);
    if (!leg) continue;
    onRamps.push_back(LocalLeg{lw, p.way, std::move(leg->ways), leg->secs});
  }

  std::vector<LocalLeg> offRamps;
  for (const PortalHit& p : goalPortals) {
    const int lw = nearestLocalWay(goalLocalGraph, p.x, p.z, true, allowMotorway, rf.noUse);
    if (lw < 0) continue;
    auto leg = quickestTimed(goalLocalGraph, lw, goalWay);
    if (!leg) continue;
    std::vector<int> fullGoal;
    fullGoal.reserve(leg->ways.size() + 1u);
    fullGoal.push_back(lw);
    fullGoal.insert(fullGoal.end(), leg->ways.begin(), leg->ways.end());
    const double entrySecs = static_cast<double>(goalLocalGraph.secs[static_cast<size_t>(lw)]);
    offRamps.push_back(LocalLeg{lw, p.way, std::move(fullGoal), leg->secs + entrySecs});
  }

  for (const LocalLeg& on : onRamps) {
    for (const LocalLeg& off : offRamps) {
      auto bbRoute = route(backbone, on.backboneWay, off.backboneWay, opts);
      if (!bbRoute) continue;
      const double entrySecs = static_cast<double>(backbone.graph.secs[static_cast<size_t>(on.backboneWay)]);
      const double total = on.secs + entrySecs + bbRoute->secs + off.secs;
      if (best && total >= best->totalSecs) continue;

      TwoTierRoute r;
      r.localStartWays = on.ways;
      r.backboneWays.reserve(bbRoute->ways.size() + 1u);
      r.backboneWays.push_back(on.backboneWay);
      r.backboneWays.insert(r.backboneWays.end(), bbRoute->ways.begin(), bbRoute->ways.end());
      r.localGoalWays = off.ways;
      r.onRampLocalWay = on.localWay;
      r.onRampBackboneWay = on.backboneWay;
      r.offRampBackboneWay = off.backboneWay;
      r.offRampLocalWay = off.localWay;
      r.totalSecs = total;
      r.usedBackbone = true;
      best = std::move(r);
    }
  }

  return best;
}

namespace {

struct ScopedRouteFor {
  bool active = false;
  RouteFor saved;
  explicit ScopedRouteFor(const RouteFor* opts) {
    if (opts) {
      saved = routeFor;
      routeFor = *opts;
      active = true;
    }
  }
  ~ScopedRouteFor() {
    if (active) routeFor = saved;
  }
};

void pushWaypoint(SeamlessRoute& out, double x, double z, uint8_t cls, bool onBackbone, int way) {
  if (!std::isfinite(x) || !std::isfinite(z)) return;
  if (!out.waypoints.empty()) {
    const SeamlessWaypoint& prev = out.waypoints.back();
    const double d = std::hypot(x - prev.x, z - prev.z);
    if (d < 0.5) return;
    out.totalMetres += d;
  }
  out.waypoints.push_back(SeamlessWaypoint{x, z, cls, onBackbone, way});
  out.line.push_back(static_cast<float>(x));
  out.line.push_back(static_cast<float>(z));
}

void appendWaysToRoute(SeamlessRoute& out, const RouteGraph& g, const std::vector<int>& ways, bool onBackbone,
                       int leadWay = -1) {
  const auto emitWay = [&](int w) {
    if (w < 0 || w >= g.n) return;
    const size_t wu = static_cast<size_t>(w);
    const uint8_t c = wu < g.cls.size() ? g.cls[wu] : 0;
    pushWaypoint(out, static_cast<double>(g.x0[wu]), static_cast<double>(g.z0[wu]), c, onBackbone, w);
    pushWaypoint(out, static_cast<double>(g.x1[wu]), static_cast<double>(g.z1[wu]), c, onBackbone, w);
  };
  if (leadWay >= 0) emitWay(leadWay);
  for (int w : ways) emitWay(w);
}

int nearestWayEndpoint(const RouteGraph& g, double x, double z, bool allowMotorway, int noUse, double maxDist) {
  const int byStart = nearestLocalWay(g, x, z, true, allowMotorway, noUse, maxDist);
  const int byEnd = nearestLocalWay(g, x, z, false, allowMotorway, noUse, maxDist);
  if (byStart < 0) return byEnd;
  if (byEnd < 0) return byStart;
  const double ds = std::hypot(static_cast<double>(g.x0[static_cast<size_t>(byStart)]) - x,
                               static_cast<double>(g.z0[static_cast<size_t>(byStart)]) - z);
  const double de = std::hypot(static_cast<double>(g.x1[static_cast<size_t>(byEnd)]) - x,
                               static_cast<double>(g.z1[static_cast<size_t>(byEnd)]) - z);
  return ds <= de ? byStart : byEnd;
}

}  // namespace

/**
 * High-level 3-tier seamless route planner producing HUD/minimap/GPS `SeamlessRoute` output:
 * - Tier 1: Direct local `RouteGraph` search when `directDist <= localMaxDist` (default 16 km)
 *   and both endpoints lie on the same loaded local graph.
 * - Tier 2a: Full two-tier stitching via `routeTwoTier()` when both start and goal local graphs exist.
 * - Tier 2b: One-sided stitching (`localStart -> on-ramp -> backbone -> nearest exit portal`)
 *   when the destination sits in an unloaded distant macro-cell (scoring tail access at 50 km/h).
 * - Tier 2c: Pure Tier-1 backbone coordinate routing when no local start way is available.
 * Deduplicates consecutive waypoints closer than 0.5 m via `pushWaypoint()`.
 */
std::optional<SeamlessRoute> planSeamlessRoute(const RouteGraph* localGraph, int startLocalWay, double startX,
                                               double startZ, const RouteGraph* goalLocalGraph, int goalLocalWay,
                                               double goalX, double goalZ, const BackboneGraph* backbone,
                                               BackboneRouter& router, const RouteFor* opts, double localMaxDist) {
  ScopedRouteFor scopedOpts(opts);
  const RouteFor& rf = opts ? *opts : routeFor;
  const bool allowMotorway = !rf.noMotorway;
  const double directDist = std::hypot(goalX - startX, goalZ - startZ);

  int sWay = -1;
  if (localGraph && localGraph->n > 0) {
    if (startLocalWay >= 0 && startLocalWay < localGraph->n && localGraph->len[static_cast<size_t>(startLocalWay)] > 0.0f) {
      sWay = startLocalWay;
    } else {
      sWay = nearestWayEndpoint(*localGraph, startX, startZ, allowMotorway, rf.noUse, 500.0);
    }
  }

  const RouteGraph* effGoalGraph = goalLocalGraph ? goalLocalGraph : localGraph;
  int gWay = -1;
  if (effGoalGraph && effGoalGraph->n > 0) {
    if (goalLocalWay >= 0 && goalLocalWay < effGoalGraph->n && effGoalGraph->len[static_cast<size_t>(goalLocalWay)] > 0.0f) {
      gWay = goalLocalWay;
    } else {
      gWay = nearestWayEndpoint(*effGoalGraph, goalX, goalZ, allowMotorway, rf.noUse, 500.0);
    }
  }

  // 1. Short trip within the loaded local road window: solve directly on local RouteGraph.
  if (directDist <= localMaxDist && localGraph && effGoalGraph == localGraph && sWay >= 0 && gWay >= 0) {
    if (sWay == gWay) {
      SeamlessRoute r;
      r.usedBackbone = false;
      r.totalSecs = static_cast<double>(localGraph->secs[static_cast<size_t>(sWay)]);
      appendWaysToRoute(r, *localGraph, {}, false, sWay);
      return r;
    }
    if (auto direct = quickestTimed(*localGraph, sWay, gWay)) {
      SeamlessRoute r;
      r.usedBackbone = false;
      r.localWays = std::move(direct->ways);
      r.totalSecs = direct->secs;
      appendWaysToRoute(r, *localGraph, r.localWays, false, sWay);
      return r;
    }
  }

  // 2. Long-distance (> localMaxDist) or locally unreachable destination: use Tier-1 nationwide backbone.
  if (!backbone || backbone->graph.n <= 0) return std::nullopt;
  const BackboneGraph& bb = *backbone;

  // 2a. Both local start and local goal graphs are available: full two-tier stitching.
  if (localGraph && effGoalGraph && sWay >= 0 && gWay >= 0) {
    if (auto stitched = router.routeTwoTier(*localGraph, sWay, *effGoalGraph, gWay, bb, opts)) {
      SeamlessRoute r;
      r.localWays = std::move(stitched->localStartWays);
      r.backboneWays = std::move(stitched->backboneWays);
      r.localGoalWays = std::move(stitched->localGoalWays);
      r.totalSecs = stitched->totalSecs;
      r.usedBackbone = stitched->usedBackbone;
      appendWaysToRoute(r, *localGraph, r.localWays, false, sWay);
      if (r.usedBackbone) {
        appendWaysToRoute(r, bb.graph, r.backboneWays, true);
        appendWaysToRoute(r, *effGoalGraph, r.localGoalWays, false);
      }
      return r;
    }
  }

  // 2b. Only local start graph is loaded (goal lies in an unloaded macro-cell far away):
  //     stitch localStart -> on-ramp -> backbone -> nearest exit portal to (goalX, goalZ).
  constexpr double APPROACH_SPEED_MPS = 50.0 / 3.6;
  const auto startPortals = bb.nearestPortals(startX, startZ, 6, 50000.0, allowMotorway, true);
  const auto goalPortals = bb.nearestPortals(goalX, goalZ, 6, 50000.0, allowMotorway, false);
  if (startPortals.empty() || goalPortals.empty()) return std::nullopt;

  if (localGraph && sWay >= 0) {
    struct LocalEntry {
      int localWay = -1;
      int bbWay = -1;
      std::vector<int> ways;
      double secs = 0.0;
    };
    std::vector<LocalEntry> entries;
    for (const PortalHit& p : startPortals) {
      const int lw = nearestLocalWay(*localGraph, p.x, p.z, false, allowMotorway, rf.noUse, 25000.0);
      if (lw < 0) continue;
      if (lw == sWay) {
        entries.push_back(LocalEntry{lw, p.way, {}, 0.0});
      } else if (auto leg = quickestTimed(*localGraph, sWay, lw)) {
        entries.push_back(LocalEntry{lw, p.way, std::move(leg->ways), leg->secs});
      }
    }

    std::optional<SeamlessRoute> best;
    double bestScore = std::numeric_limits<double>::infinity();
    for (const LocalEntry& on : entries) {
      for (const PortalHit& ex : goalPortals) {
        auto bbRoute = router.route(bb, on.bbWay, ex.way, opts);
        if (!bbRoute) continue;
        const double entrySecs = static_cast<double>(bb.graph.secs[static_cast<size_t>(on.bbWay)]);
        const double tailSecs = ex.dist / APPROACH_SPEED_MPS;
        const double score = on.secs + entrySecs + bbRoute->secs + tailSecs;
        if (score >= bestScore) continue;
        bestScore = score;

        SeamlessRoute r;
        r.localWays = on.ways;
        r.backboneWays.reserve(bbRoute->ways.size() + 1u);
        r.backboneWays.push_back(on.bbWay);
        r.backboneWays.insert(r.backboneWays.end(), bbRoute->ways.begin(), bbRoute->ways.end());
        r.totalSecs = on.secs + entrySecs + bbRoute->secs;
        r.usedBackbone = true;
        appendWaysToRoute(r, *localGraph, r.localWays, false, sWay);
        appendWaysToRoute(r, bb.graph, r.backboneWays, true);
        if (ex.dist > 5.0) pushWaypoint(r, goalX, goalZ, RESIDENTIAL, false, -1);
        best = std::move(r);
      }
    }
    if (best) return best;
  }

  // 2c. Pure Tier-1 backbone coordinate routing (nearest start portal -> nearest exit portal).
  std::optional<SeamlessRoute> best;
  double bestScore = std::numeric_limits<double>::infinity();
  for (const PortalHit& e : startPortals) {
    for (const PortalHit& x : goalPortals) {
      auto bbRoute = router.route(bb, e.way, x.way, opts);
      if (!bbRoute) continue;
      const double entrySecs = static_cast<double>(bb.graph.secs[static_cast<size_t>(e.way)]);
      const double score = (e.dist + x.dist) / APPROACH_SPEED_MPS + entrySecs + bbRoute->secs;
      if (score >= bestScore) continue;
      bestScore = score;

      SeamlessRoute r;
      r.backboneWays.reserve(bbRoute->ways.size() + 1u);
      r.backboneWays.push_back(e.way);
      r.backboneWays.insert(r.backboneWays.end(), bbRoute->ways.begin(), bbRoute->ways.end());
      r.totalSecs = entrySecs + bbRoute->secs;
      r.usedBackbone = true;
      if (e.dist > 5.0) pushWaypoint(r, startX, startZ, RESIDENTIAL, false, -1);
      appendWaysToRoute(r, bb.graph, r.backboneWays, true);
      if (x.dist > 5.0) pushWaypoint(r, goalX, goalZ, RESIDENTIAL, false, -1);
      best = std::move(r);
    }
  }
  return best;
}

}  // namespace fs
