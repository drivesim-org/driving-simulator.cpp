// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/routegraph.ts @ v1.7.7
/**
 * Implementation of CSR `RouteGraph` construction (`routeGraphOf`), A* travel-time routing
 * (`quickestTimedOpt`), 6-stage counterfactual failure diagnosis (`diagnoseNoRoute`), and
 * strongly connected component detection (`mainWays`).
 *
 * Admissibility invariant: `quickestTimedOpt()` uses Euclidean distance divided by `36 m/s`
 * (129.6 km/h, matching the `min(limit, 36)` cap used when computing `g.secs[w]`), guaranteeing
 * the A* heuristic never overestimates actual travel time.
 */
#include "world/routegraph.h"

#include <cmath>
#include <stdexcept>
#include <unordered_map>

#include "core/js.h"
#include "world/lanes.h"
#include "world/types.h"
#include "world/world.h"

namespace fs {

RouteFor routeFor;

int wayOf(const Lane& lane) { return lane.edge->id * 2 + (lane.dir > 0 ? 0 : 1); }

namespace {

/**
 * Build the transposed CSR reverse-adjacency index (`firstIn`, `from`, `inTurn`) from
 * forward CSR arrays (`first`, `to`) in O(n + m) via counting sort.
 */
void turnsByWhereTheyLead(RouteGraph& g) {
  const size_t n = static_cast<size_t>(g.n);
  std::vector<uint32_t> count(n + 1, 0);
  for (size_t k = 0; k < g.to.size(); k++) count[g.to[k] + 1]++;
  for (size_t w = 0; w < n; w++) count[w + 1] += count[w];
  g.firstIn = count;
  g.from.assign(g.to.size(), 0);
  g.inTurn.assign(g.to.size(), 0);
  std::vector<uint32_t> fill(count.begin(), count.begin() + static_cast<long>(n));
  for (size_t w = 0; w < n; w++) {
    for (uint32_t k = g.first[w]; k < g.first[w + 1]; k++) {
      const uint32_t at = fill[g.to[k]]++;
      g.from[at] = static_cast<uint32_t>(w);
      g.inTurn[at] = k;
    }
  }
}

/** What a turn costs on top of the time it takes: seconds. */
double turnSeconds(const RouteGraph& g, int w, uint32_t k) {
  const int t = g.turn[k];
  if (t == TURN_LEFT) return 6;
  if (t == TURN_RIGHT) return 3;
  // turning round is for when there is no other way – least of all where the map ends
  if (t == TURN_UTURN) return g.kind[static_cast<size_t>(w)] & RG_TO_MAP_END ? 900 : 150;
  return 0;
}

}  // namespace

RouteGraph routeGraphOf(const LaneGraph& lanes, bool allowGaps) {
  const Sparse<Edge>& edges = lanes.world.edges;
  if (!allowGaps && edges.count() != edges.size()) throw std::runtime_error("routeGraphOf: the road network has gaps (it is loaded in pieces)");
  const size_t n = edges.size() * 2;
  RouteGraph g;
  g.n = static_cast<int>(n);
  g.len.assign(n, 0);
  g.secs.assign(n, 0);
  g.kind.assign(n, 0);
  g.cls.assign(n, 0);
  g.x0.assign(n, 0);
  g.z0.assign(n, 0);
  g.x1.assign(n, 0);
  g.z1.assign(n, 0);
  g.first.assign(n + 1, 0);
  std::vector<uint32_t>& to = g.to;
  std::vector<uint8_t>& turn = g.turn;
  std::vector<float>& across = g.across;
  for (size_t eid = 0; eid < edges.size(); eid++) {
    const Edge* edge = edges[static_cast<int>(eid)];
    if (!edge) {
      if (!allowGaps) throw std::runtime_error("routeGraphOf: the road network has gaps (it is loaded in pieces)");
      g.first[eid * 2] = static_cast<uint32_t>(to.size());
      g.first[eid * 2 + 1] = static_cast<uint32_t>(to.size());
      continue;
    }
    const Edge& e = *edge;
    const LaneGraph::EdgeLanes* el = lanes.edgeLanes[e.id];
    if (!el) {
      if (!allowGaps) throw std::runtime_error("routeGraphOf: a road without lanes");
      g.first[eid * 2] = static_cast<uint32_t>(to.size());
      g.first[eid * 2 + 1] = static_cast<uint32_t>(to.size());
      continue;
    }
    for (int d = 0; d < 2; d++) {
      const size_t w = static_cast<size_t>(e.id) * 2 + static_cast<size_t>(d);
      const std::vector<Lane*>& list = d == 0 ? el->fwd : el->back;
      g.first[w] = static_cast<uint32_t>(to.size());
      g.cls[w] = static_cast<uint8_t>(e.cls);
      const Node& a = d == 0 ? *e.a : *e.b;
      const Node& b = d == 0 ? *e.b : *e.a;
      g.x0[w] = static_cast<float>(a.x);
      g.z0[w] = static_cast<float>(a.z);
      g.x1[w] = static_cast<float>(b.x);
      g.z1[w] = static_cast<float>(b.z);
      if (list.empty()) continue;
      g.len[w] = static_cast<float>(jsMax(0.5, e.len));
      const double limit = jsMin(std::isfinite(list[0]->limit) ? list[0]->limit : 36, 36);
      g.secs[w] = static_cast<float>(static_cast<double>(g.len[w]) / jsMax(limit, 2));
      int kind = 0;
      if (e.access == ACCESS_PRIVATE || e.access == ACCESS_AGRICULTURAL) kind |= RG_NO_ENTRY;
      if (e.access == ACCESS_DESTINATION || (e.flags & EF_MINOR_SERVICE) != 0) kind |= RG_ACCESS_ONLY;
      if (e.tier < 2) kind |= RG_MINOR;
      if (e.laneW < 2.4) kind |= RG_NARROW;
      if (b.ctrl == CTRL_MAP_END) kind |= RG_TO_MAP_END;
      if (e.flags & EF_URBAN) kind |= RG_URBAN;
      if (e.flags & EF_ROUNDABOUT) kind |= RG_ROUNDABOUT;
      g.kind[w] = static_cast<uint8_t>(kind);
      // the turns of all its lanes: each way turned into once, by the gentlest of the paths there
      std::unordered_map<int, size_t> seen;
      for (const Lane* lane : list) {
        for (const Connector* c : lane->out) {
          const int t = wayOf(*c->to);
          if (t < 0 || static_cast<size_t>(t) >= n || !edges[t >> 1]) continue;
          auto at = seen.find(t);
          if (at == seen.end()) {
            seen[t] = to.size();
            to.push_back(static_cast<uint32_t>(t));
            turn.push_back(static_cast<uint8_t>(c->turn));
            across.push_back(static_cast<float>(c->len));
          } else if (c->turn == TURN_STRAIGHT && turn[at->second] != TURN_STRAIGHT) {
            turn[at->second] = static_cast<uint8_t>(c->turn);
          }
        }
      }
    }
  }
  g.first[n] = static_cast<uint32_t>(to.size());
  turnsByWhereTheyLead(g);
  return g;
}

std::optional<std::vector<int>> quickest(const RouteGraph& g, int start, int goal) {
  std::optional<TimedRoute> r = quickestTimed(g, start, goal);
  if (!r) return std::nullopt;
  return std::move(r->ways);
}

std::optional<std::vector<int>> quickestToEdge(const RouteGraph& g, int start, int edge) {
  return quickestToEdgeOpt(g, start, edge, RouteOptions{});
}

std::optional<std::vector<int>> quickestToEdgeOpt(const RouteGraph& g, int start, int edge, const RouteOptions& opt, const RouteFor* rf) {
  if (edge < 0) return std::nullopt;
  const size_t w = static_cast<size_t>(edge) * 2;
  if (w + 1 >= g.len.size()) return std::nullopt;
  std::optional<TimedRoute> a = g.len[w] > 0 ? quickestTimedOpt(g, start, edge * 2, opt, rf) : std::nullopt;
  std::optional<TimedRoute> b = g.len[w + 1] > 0 ? quickestTimedOpt(g, start, edge * 2 + 1, opt, rf) : std::nullopt;
  if (a && b) return a->secs <= b->secs ? std::move(a->ways) : std::move(b->ways);
  if (a) return std::move(a->ways);
  if (b) return std::move(b->ways);
  return std::nullopt;
}

std::optional<TimedRoute> quickestTimed(const RouteGraph& g, int start, int goal) {
  return quickestTimedOpt(g, start, goal, RouteOptions{});
}

/**
 * A* shortest-time search on `RouteGraph` from the end of `start` to the end of `goal`.
 *
 * Edge-cost formula (seconds):
 * `across[k] / 6.0` (junction crossing) + `secs[t]` (way travel time capped at 36 m/s)
 * + `turnSeconds(w, k)` (`+6` left, `+3` right, `+150` U-turn, `+900` map-end U-turn)
 * + `+240` (`RG_ACCESS_ONLY` through-penalty) + `+1800` (if `allowPrivateAccess` crosses `RG_NO_ENTRY`)
 * + dynamic `wayCost(t)`. Stale heap pops are discarded using `key > d + rest(w) + 1e-6`.
 */
std::optional<TimedRoute> quickestTimedOpt(const RouteGraph& g, int start, int goal, const RouteOptions& opt, const RouteFor* rf) {
  if (start < 0 || start >= g.n || goal < 0 || goal >= g.n) return std::nullopt;
  if (start == goal) return TimedRoute{};
  const RouteFor& curRf = rf ? *rf : routeFor;
  const size_t n = static_cast<size_t>(g.n);
  std::vector<double> dist(n, JS_INF);
  std::vector<int32_t> prev(n, -1);
  MinHeap heap;
  // straight-line time at motorway speed never overestimates
  // (Math.sqrt rather than Math.hypot: the same to the last bit as the WebAssembly – src/wasm/kernels.cpp)
  const double gx = g.x1[static_cast<size_t>(goal)];
  const double gz = g.z1[static_cast<size_t>(goal)];
  auto rest = [&](uint32_t w) -> double {
    const double dx = static_cast<double>(g.x1[w]) - gx;
    const double dz = static_cast<double>(g.z1[w]) - gz;
    return std::sqrt(dx * dx + dz * dz) / 36;
  };
  dist[static_cast<size_t>(start)] = 0;
  heap.push(static_cast<uint32_t>(start), rest(static_cast<uint32_t>(start)));
  while (heap.size > 0) {
    const double key = heap.topKey();
    const uint32_t w = heap.pop();
    if (static_cast<int>(w) == goal) break;
    const double d = dist[w];
    if (key > d + rest(w) + 1e-6) continue;
    for (uint32_t k = g.first[w]; k < g.first[w + 1]; k++) {
      const uint32_t t = g.to[k];
      const bool isGoal = static_cast<int>(t) == goal;
      const bool isNoEntry = (g.kind[t] & RG_NO_ENTRY) != 0;
      if (!isGoal && isNoEntry && !opt.allowPrivateAccess) continue;
      if (!opt.ignoreMotorway && curRf.noMotorway && !isGoal && g.cls[t] <= MOTORWAY_LINK) continue;
      if (!opt.ignoreNoUse && !isGoal && !g.no.empty() && (g.no[t] & curRf.noUse) != 0) continue;
      const double extra = (!opt.ignoreWayCost && curRf.wayCost) ? curRf.wayCost(static_cast<int>(t)) : 0;
      if (extra == JS_INF && !isGoal) continue;
      const double through = !isGoal && (g.kind[t] & RG_ACCESS_ONLY) != 0 ? 240 : 0;
      // Private-access fallback carries a steep +1800 s penalty per RG_NO_ENTRY way so A* never uses private roads as through-shortcuts.
      const double privPenalty = (!isGoal && isNoEntry) ? 1800.0 : 0.0;
      const double nd = d + static_cast<double>(g.across[k]) / 6 + static_cast<double>(g.secs[t]) + turnSeconds(g, static_cast<int>(w), k) + through + privPenalty + (extra == JS_INF ? 0 : extra);
      if (nd < dist[t]) {
        dist[t] = nd;
        prev[t] = static_cast<int32_t>(w);
        heap.push(t, nd + rest(t));
      }
    }
  }
  if (!std::isfinite(dist[static_cast<size_t>(goal)])) return std::nullopt;
  TimedRoute route;
  for (int w = goal; w != start; w = prev[static_cast<size_t>(w)]) {
    if (w < 0) return std::nullopt;
    route.ways.push_back(w);
  }
  std::vector<int> ways(route.ways.rbegin(), route.ways.rend());
  route.ways = std::move(ways);
  route.secs = dist[static_cast<size_t>(goal)];
  return route;
}

const char* routeFailKey(RouteFailReason r) {
  switch (r) {
    case RouteFailReason::None: return "";
    case RouteFailReason::OffRoad: return "routeWhy.offRoad";
    case RouteFailReason::NetLoading: return "routeWhy.netLoading";
    case RouteFailReason::NetFailed: return "routeWhy.netFailed";
    case RouteFailReason::DestNoRoad: return "routeWhy.destNoRoad";
    case RouteFailReason::MotorwayBan: return "routeWhy.motorway";
    case RouteFailReason::VehicleRestricted: return "routeWhy.restricted";
    case RouteFailReason::RoadClosed: return "routeWhy.closed";
    case RouteFailReason::PrivateAccess: return "routeWhy.private";
    case RouteFailReason::OneWayDeadEnd: return "routeWhy.oneWay";
    case RouteFailReason::Disconnected: return "routeWhy.disconnected";
  }
  return "routeWhy.disconnected";
}

/**
 * Identify why routing from `startWay` to `goalEdges` failed by testing progressively
 * relaxed counterfactual queries in deterministic diagnostic order:
 * 1. `MotorwayBan` -> 2. `VehicleRestricted` -> 3. `RoadClosed` -> 4. `PrivateAccess`
 * (and combinations with `allowPrivateAccess`) -> 5. `OneWayDeadEnd` (reverse start way or
 * undirected weakly-connected BFS reaching goal) -> 6. `Disconnected`.
 */
RouteFailReason diagnoseNoRoute(const RouteGraph& g, int startWay, const std::vector<int>& goalEdges, const RouteFor& rf) {
  if (goalEdges.empty()) return RouteFailReason::DestNoRoad;
  int targetEdge = -1;
  for (int e : goalEdges) {
    if (e >= 0 && static_cast<size_t>(e) * 2 + 1 < g.len.size() &&
        (g.len[static_cast<size_t>(e) * 2] > 0 || g.len[static_cast<size_t>(e) * 2 + 1] > 0)) {
      targetEdge = e;
      break;
    }
  }
  if (targetEdge < 0) return RouteFailReason::DestNoRoad;
  if (startWay < 0 || startWay >= g.n) return RouteFailReason::OffRoad;

  const auto reaches = [&](int fromWay, const RouteOptions& opt) -> bool {
    return quickestToEdgeOpt(g, fromWay, targetEdge, opt, &rf).has_value();
  };

  // 1. Motorway restriction (e.g. tractor or tour preference)
  if (rf.noMotorway && reaches(startWay, RouteOptions{.ignoreMotorway = true})) return RouteFailReason::MotorwayBan;
  // 2. Vehicle-class restriction (NoUse bits)
  if (rf.noUse != 0 && reaches(startWay, RouteOptions{.ignoreNoUse = true})) return RouteFailReason::VehicleRestricted;
  // 3. Active road closure / roadworks (wayCost == Infinity)
  if (rf.wayCost && reaches(startWay, RouteOptions{.ignoreWayCost = true})) return RouteFailReason::RoadClosed;
  // 4. Private / farm / courtyard roads (RG_NO_ENTRY)
  if (reaches(startWay, RouteOptions{.allowPrivateAccess = true})) return RouteFailReason::PrivateAccess;

  // Combined relaxation when private yard access is also required alongside a ban or closure
  if (rf.noMotorway && reaches(startWay, RouteOptions{.allowPrivateAccess = true, .ignoreMotorway = true})) return RouteFailReason::MotorwayBan;
  if (rf.noUse != 0 && reaches(startWay, RouteOptions{.allowPrivateAccess = true, .ignoreNoUse = true})) return RouteFailReason::VehicleRestricted;
  if (rf.wayCost && reaches(startWay, RouteOptions{.allowPrivateAccess = true, .ignoreWayCost = true})) return RouteFailReason::RoadClosed;

  // 5. Wrong direction, cul-de-sac without turnaround, or one-way restriction
  const int opp = startWay ^ 1;
  if (opp >= 0 && opp < g.n && g.len[static_cast<size_t>(opp)] > 0) {
    if (reaches(opp, RouteOptions{}) || reaches(opp, RouteOptions{.allowPrivateAccess = true})) {
      return RouteFailReason::OneWayDeadEnd;
    }
  }
  {
    const size_t n = static_cast<size_t>(g.n);
    const int goalA = targetEdge * 2;
    const int goalB = targetEdge * 2 + 1;
    const bool hasRev = g.firstIn.size() == n + 1 && g.from.size() == g.to.size();
    std::vector<uint32_t> tmpFirstIn;
    std::vector<uint32_t> tmpFrom;
    if (!hasRev) {
      tmpFirstIn.assign(n + 1, 0);
      for (uint32_t t : g.to) {
        if (t < n) tmpFirstIn[t + 1]++;
      }
      for (size_t w = 0; w < n; w++) tmpFirstIn[w + 1] += tmpFirstIn[w];
      tmpFrom.assign(g.to.size(), 0);
      std::vector<uint32_t> fill(tmpFirstIn.begin(), tmpFirstIn.begin() + static_cast<ptrdiff_t>(n));
      for (size_t w = 0; w < n; w++) {
        for (uint32_t k = g.first[w]; k < g.first[w + 1]; k++) {
          if (g.to[k] < n) tmpFrom[fill[g.to[k]]++] = static_cast<uint32_t>(w);
        }
      }
    }
    const std::vector<uint32_t>& firstIn = hasRev ? g.firstIn : tmpFirstIn;
    const std::vector<uint32_t>& from = hasRev ? g.from : tmpFrom;

    std::vector<uint8_t> vis(n, 0);
    std::vector<uint32_t> queue;
    queue.reserve(256);
    const auto push = [&](uint32_t v) {
      if (v < n && !vis[v]) {
        vis[v] = 1;
        queue.push_back(v);
      }
    };
    push(static_cast<uint32_t>(startWay));
    for (size_t head = 0; head < queue.size(); head++) {
      const uint32_t w = queue[head];
      if (static_cast<int>(w) == goalA || static_cast<int>(w) == goalB) return RouteFailReason::OneWayDeadEnd;
      const uint32_t wOpp = w ^ 1u;
      if (wOpp < n && g.len[wOpp] > 0) push(wOpp);
      for (uint32_t k = g.first[w]; k < g.first[w + 1]; k++) {
        const uint32_t t = g.to[k];
        if (t < n && g.len[t] > 0) push(t);
      }
      for (uint32_t p = firstIn[w]; p < firstIn[w + 1]; p++) {
        const uint32_t u = from[p];
        if (u < n && g.len[u] > 0) push(u);
      }
    }
  }

  // 6. Disconnected road network component
  return RouteFailReason::Disconnected;
}

/**
 * Compute the main strongly connected component of public ways (`!(kind & RG_NO_ENTRY)`):
 * seeds from the longest bidirectional primary/secondary/tertiary road (`cls` 4..8), runs a
 * forward DFS (`there`) and a reverse DFS over `firstIn`/`from` (`back`), and marks ways
 * reachable in both directions (`there[w] & back[w]`).
 */
std::vector<uint8_t> mainWays(const RouteGraph& g) {
  const size_t n = static_cast<size_t>(g.n);
  // from the longest of the bigger roads that can be driven both ways
  long seed = -1;
  for (size_t w = 0; w + 1 < n; w += 2) {
    if (g.cls[w] < 4 || g.cls[w] > 8 || g.len[w] == 0 || g.len[w + 1] == 0) continue;
    if (seed < 0 || g.len[w] > g.len[static_cast<size_t>(seed)]) seed = static_cast<long>(w);
  }
  std::vector<uint8_t> out(n, 0);
  if (seed < 0) return out;
  std::vector<uint8_t> there(n, 0);
  std::vector<uint8_t> back(n, 0);
  std::vector<uint32_t> stack = {static_cast<uint32_t>(seed)};
  there[static_cast<size_t>(seed)] = 1;
  while (!stack.empty()) {
    const uint32_t w = stack.back();
    stack.pop_back();
    for (uint32_t k = g.first[w]; k < g.first[w + 1]; k++) {
      const uint32_t v = g.to[k];
      if (!there[v] && (g.kind[v] & RG_NO_ENTRY) == 0) {
        there[v] = 1;
        stack.push_back(v);
      }
    }
  }
  stack.push_back(static_cast<uint32_t>(seed));
  back[static_cast<size_t>(seed)] = 1;
  while (!stack.empty()) {
    const uint32_t w = stack.back();
    stack.pop_back();
    for (uint32_t p = g.firstIn[w]; p < g.firstIn[w + 1]; p++) {
      const uint32_t v = g.from[p];
      if (!back[v] && (g.kind[v] & RG_NO_ENTRY) == 0) {
        back[v] = 1;
        stack.push_back(v);
      }
    }
  }
  for (size_t w = 0; w < n; w++) out[w] = there[w] & back[w];
  return out;
}

}  // namespace fs
