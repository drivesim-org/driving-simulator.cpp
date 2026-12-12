// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Implementation of `RouteOverlay` (`world/routeoverlay.h`): dynamic way-array growth (`grow`),
 * snapshot-backed updates (`put`/`restore`/`closeEdge`/`appendEdge`), batch CSR forward+reverse
 * adjacency reconstruction (`flush`), and live synchronization from `LaneGraph` (`follow`).
 */
#include "world/routeoverlay.h"

#include <cmath>
#include <unordered_map>

#include "core/js.h"
#include "world/lanes.h"
#include "world/world.h"

namespace fs {

RouteOverlay::RouteOverlay(RouteGraph& graph) : g_(graph), baseWays_(graph.n) {}

void RouteOverlay::grow(int ways) {
  if (ways <= g_.n) return;
  const size_t n = static_cast<size_t>(ways);
  g_.len.resize(n, 0);
  g_.secs.resize(n, 0);
  g_.kind.resize(n, 0);
  g_.cls.resize(n, 0);
  g_.x0.resize(n, 0);
  g_.z0.resize(n, 0);
  g_.x1.resize(n, 0);
  g_.z1.resize(n, 0);
  if (!g_.no.empty()) g_.no.resize(n, 0);
  // (no turns at the end of the new ways, none into them)
  const uint32_t end = g_.first.empty() ? 0 : g_.first.back();
  g_.first.resize(n + 1, end);
  const uint32_t endIn = g_.firstIn.empty() ? 0 : g_.firstIn.back();
  g_.firstIn.resize(n + 1, endIn);
  g_.n = ways;
}

std::vector<WayTurn> RouteOverlay::turnsOf(int way) const {
  std::vector<WayTurn> out;
  const size_t w = static_cast<size_t>(way);
  for (uint32_t k = g_.first[w]; k < g_.first[w + 1]; k++) out.push_back(WayTurn{g_.to[k], g_.turn[k], g_.across[k]});
  return out;
}

WayRecord RouteOverlay::record(int way) const {
  WayRecord r;
  if (way < 0 || way >= g_.n) return r;
  const size_t w = static_cast<size_t>(way);
  r.len = g_.len[w];
  r.secs = g_.secs[w];
  r.kind = g_.kind[w];
  r.cls = g_.cls[w];
  r.no = g_.no.empty() ? 0 : g_.no[w];
  r.x0 = g_.x0[w];
  r.z0 = g_.z0[w];
  r.x1 = g_.x1[w];
  r.z1 = g_.z1[w];
  const auto waiting = turns_.find(way);
  r.turns = waiting != turns_.end() ? waiting->second : turnsOf(way);
  r.turnsKnown = true;
  return r;
}

void RouteOverlay::put(int way, const WayRecord& rec) {
  if (way < 0) return;
  if (way >= g_.n) {
    grow((way | 1) + 1);
    // (a way the overlay added was nothing before)
    was_.emplace(way, WayRecord{.turnsKnown = true});
  }
  was_.emplace(way, record(way));
  touched_[way >> 1] = true;
  const size_t w = static_cast<size_t>(way);
  g_.len[w] = rec.len;
  g_.secs[w] = rec.secs;
  g_.kind[w] = rec.kind;
  g_.cls[w] = rec.cls;
  if (rec.no != 0 && g_.no.empty()) g_.no.assign(static_cast<size_t>(g_.n), 0);
  if (!g_.no.empty()) g_.no[w] = rec.no;
  g_.x0[w] = rec.x0;
  g_.z0[w] = rec.z0;
  g_.x1[w] = rec.x1;
  g_.z1[w] = rec.z1;
  if (!rec.turnsKnown) return;
  const auto waiting = turns_.find(way);
  if (waiting != turns_.end()) {
    waiting->second = rec.turns;
  } else if (turnsOf(way) != rec.turns) {
    turns_[way] = rec.turns;
  }
}

void RouteOverlay::restore(int way) {
  const auto it = was_.find(way);
  if (it == was_.end()) return;
  const WayRecord rec = it->second;
  put(way, rec);
  was_.erase(way);
  if (!was_.count(way ^ 1)) touched_.erase(way >> 1);
}

void RouteOverlay::closeEdge(int edge) {
  for (int d = 0; d < 2; d++) {
    const int way = edge * 2 + d;
    if (way >= g_.n) continue;
    WayRecord r = record(way);
    r.len = 0;
    r.secs = 0;
    r.turns.clear();
    put(way, r);
  }
}

int RouteOverlay::appendEdge() {
  const int edge = g_.n / 2;
  grow(g_.n + 2);
  for (int d = 0; d < 2; d++) was_.emplace(edge * 2 + d, WayRecord{.turnsKnown = true});
  touched_[edge] = true;
  return edge;
}

/**
 * Rebuild both forward CSR (`first`, `to`, `turn`, `across`) and reverse CSR (`firstIn`,
 * `from`, `inTurn`) across the entire `RouteGraph` if any way had turn modifications queued
 * in `turns_`. Drops any stale turn pointing past `g_.n`. Returns `true` if a rebuild occurred.
 */
bool RouteOverlay::flush() {
  if (turns_.empty()) return false;
  const size_t n = static_cast<size_t>(g_.n);
  std::vector<uint32_t> first(n + 1, 0);
  std::vector<uint32_t> to;
  std::vector<uint8_t> turn;
  std::vector<float> across;
  to.reserve(g_.to.size() + 16);
  turn.reserve(g_.to.size() + 16);
  across.reserve(g_.to.size() + 16);
  for (size_t w = 0; w < n; w++) {
    first[w] = static_cast<uint32_t>(to.size());
    const auto changed = turns_.find(static_cast<int>(w));
    if (changed != turns_.end()) {
      for (const WayTurn& t : changed->second) {
        // (a turn into a way that is not there cannot be taken)
        if (t.to >= n) continue;
        to.push_back(t.to);
        turn.push_back(t.turn);
        across.push_back(t.across);
      }
    } else {
      for (uint32_t k = g_.first[w]; k < g_.first[w + 1]; k++) {
        to.push_back(g_.to[k]);
        turn.push_back(g_.turn[k]);
        across.push_back(g_.across[k]);
      }
    }
  }
  first[n] = static_cast<uint32_t>(to.size());
  g_.first = std::move(first);
  g_.to = std::move(to);
  g_.turn = std::move(turn);
  g_.across = std::move(across);
  turns_.clear();
  // the turns by where they lead (as routegraph.cpp makes them)
  std::vector<uint32_t> count(n + 1, 0);
  for (size_t k = 0; k < g_.to.size(); k++) count[g_.to[k] + 1]++;
  for (size_t w = 0; w < n; w++) count[w + 1] += count[w];
  g_.firstIn = count;
  g_.from.assign(g_.to.size(), 0);
  g_.inTurn.assign(g_.to.size(), 0);
  std::vector<uint32_t> fill(count.begin(), count.begin() + static_cast<long>(n));
  for (size_t w = 0; w < n; w++) {
    for (uint32_t k = g_.first[w]; k < g_.first[w + 1]; k++) {
      const uint32_t at = fill[g_.to[k]]++;
      g_.from[at] = static_cast<uint32_t>(w);
      g_.inTurn[at] = k;
    }
  }
  return true;
}

/**
 * Synchronize both directed ways of loaded edge `e` from `LaneGraph` into `RouteOverlay`,
 * then refresh the outgoing turns of every neighboring way terminating at `e.a` or `e.b`
 * (when those junctions are non-stub) so newly opened or removed turns take effect on `flush()`.
 */
void RouteOverlay::follow(const LaneGraph& lanes, const Edge& e) {
  // a way of a loaded road as its lanes say (what routeGraphOf works out for it)
  const auto wayOfRoad = [&](const Edge& road, int d, bool withTurns) {
    const int way = road.id * 2 + d;
    WayRecord r = way < g_.n ? record(way) : WayRecord{};
    r.turnsKnown = false;
    const LaneGraph::EdgeLanes* el = lanes.edgeLanes[road.id];
    const Node& a = d == 0 ? *road.a : *road.b;
    const Node& b = d == 0 ? *road.b : *road.a;
    r.cls = static_cast<uint8_t>(road.cls);
    r.x0 = static_cast<float>(a.x);
    r.z0 = static_cast<float>(a.z);
    r.x1 = static_cast<float>(b.x);
    r.z1 = static_cast<float>(b.z);
    static const std::vector<Lane*> none;
    const std::vector<Lane*>& list = !el ? none : d == 0 ? el->fwd : el->back;
    if (list.empty()) {
      r.len = 0;
      r.secs = 0;
      r.kind = 0;
      r.no = 0;
      r.turns.clear();
      r.turnsKnown = true;
      return r;
    }
    r.len = static_cast<float>(jsMax(0.5, road.len));
    const double limit = jsMin(std::isfinite(list[0]->limit) ? list[0]->limit : 36, 36);
    r.secs = static_cast<float>(static_cast<double>(r.len) / jsMax(limit, 2));
    int kind = 0;
    // (closed to everything is, to a planner, what a private road is: not to be driven through)
    if (road.access == ACCESS_PRIVATE || road.access == ACCESS_AGRICULTURAL || (road.no & NO_ALL) != 0) kind |= RG_NO_ENTRY;
    if (road.access == ACCESS_DESTINATION || (road.flags & EF_MINOR_SERVICE) != 0) kind |= RG_ACCESS_ONLY;
    if (road.tier < 2) kind |= RG_MINOR;
    if (road.laneW < 2.4) kind |= RG_NARROW;
    if (b.ctrl == CTRL_MAP_END) kind |= RG_TO_MAP_END;
    if (road.flags & EF_URBAN) kind |= RG_URBAN;
    if (road.flags & EF_ROUNDABOUT) kind |= RG_ROUNDABOUT;
    r.kind = static_cast<uint8_t>(kind);
    r.no = static_cast<uint8_t>(road.no);
    // (the junction it arrives at is not whole: what is known of its turns stays)
    if (!withTurns || b.stub) return r;
    r.turns.clear();
    r.turnsKnown = true;
    std::unordered_map<int, size_t> seen;
    for (const Lane* lane : list) {
      for (const Connector* c : lane->out) {
        const int t = wayOf(*c->to);
        const auto at = seen.find(t);
        if (at == seen.end()) {
          seen[t] = r.turns.size();
          r.turns.push_back(WayTurn{static_cast<uint32_t>(t), static_cast<uint8_t>(c->turn), static_cast<float>(c->len)});
        } else if (c->turn == TURN_STRAIGHT && r.turns[at->second].turn != TURN_STRAIGHT) {
          r.turns[at->second].turn = static_cast<uint8_t>(c->turn);
        }
      }
    }
    return r;
  };
  for (int d = 0; d < 2; d++) put(e.id * 2 + d, wayOfRoad(e, d, true));
  // the ways that arrive at its ends: what they may turn into
  for (const Node* n : {e.a, e.b}) {
    if (!n || n->stub) continue;
    for (const Arm* arm : n->arms) {
      const Edge& road = *arm->edge;
      if (&road == &e) continue;
      for (int d = 0; d < 2; d++) {
        const Node* end = d == 0 ? road.b : road.a;
        if (end != n) continue;
        const int way = road.id * 2 + d;
        if (way >= g_.n) continue;
        // (only its turns: the road itself is as it was – unless the overlay holds it already)
        WayRecord now = record(way);
        const WayRecord fresh = wayOfRoad(road, d, true);
        if (!fresh.turnsKnown) continue;
        if (has(road.id)) {
          put(way, fresh);
        } else if (now.turns != fresh.turns && now.len > 0) {
          now.turns = fresh.turns;
          put(way, now);
          // (not a road the overlay changed: only what leads on from it)
        }
      }
    }
  }
}

}  // namespace fs
