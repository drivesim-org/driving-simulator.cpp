// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Fast O(1) invalidation filter (`GoneRoads`) built from a `WorldChange` during chunk
 * eviction (`World::remove`) or live editor replacement (`World::replaceBegin`).
 *
 * Pipeline role & callers (7 source files):
 * - Broadcast synchronously by `game/game_roadsgone.cpp` and `sim/follow.h` to every active
 *   simulation subsystem (`sim/traffic.cpp`, `sim/autodriver.cpp`, `sim/cyclists.cpp`,
 *   `sim/emergency.cpp`, `sim/rules.cpp`) while departing `Edge`/`Node`/`Lane`/`Connector`
 *   pointers are still valid in the deferred graveyard, allowing agents to detach cleanly.
 *
 * Transitive invalidation predicates:
 * - `lane(l)` is gone iff `l->edge` is in `edges`.
 * - `path(c)` (junction connector) is gone iff `c->node` is in `nodes` OR either endpoint lane is gone.
 * - `arm(a)` is gone iff `a->edge` is in `edges` OR `a->node` is in `nodes`.
 */
#pragma once

#include <unordered_set>

#include "world/lanes.h"
#include "world/world.h"

namespace fs {

struct GoneRoads {
  std::unordered_set<const Edge*> edges;
  std::unordered_set<const Node*> nodes;

  GoneRoads() = default;
  explicit GoneRoads(const WorldChange& c) : edges(c.edges.begin(), c.edges.end()), nodes(c.nodes.begin(), c.nodes.end()) {}

  bool empty() const { return edges.empty() && nodes.empty(); }
  bool road(const Edge* e) const { return e && edges.count(e) > 0; }
  bool junction(const Node* n) const { return n && nodes.count(n) > 0; }
  /** a lane goes with its road */
  bool lane(const Lane* l) const { return l && edges.count(l->edge) > 0; }
  /** a path through a junction goes with the junction's area, and with the road at either end of it */
  bool path(const Connector* c) const { return c && (nodes.count(c->node) > 0 || lane(c->from) || lane(c->to)); }
  /** an arm belongs to its road; what it is at its junction (its place in the round, its role) is made anew with the junction */
  bool arm(const Arm* a) const { return a && (edges.count(a->edge) > 0 || nodes.count(a->node) > 0); }
};

}  // namespace fs
