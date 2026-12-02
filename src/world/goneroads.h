// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2: what is being taken out of the road network, asked by whoever keeps roads, lanes or paths through
 * junctions – the cars, the cyclists, the rule monitor, a vehicle that drives itself.
 *
 * The world and the lanes keep what they take out only until the next piece goes (world.h, lanes.h).  When a
 * chunk of the map leaves, far behind the player, nobody is on it.  The editor changes roads under
 * everybody, and often several times before the simulation takes its next step: so everybody is told as the
 * roads go (sim/follow.h, the map's listeners) and lets go at once of what is named here – nothing is found
 * out later by looking at something that may be gone.
 *
 * Made from the `WorldChange` a removal gives (`World::remove`, `replaceBegin`) while what went can still be
 * looked at: the roads that went, with their lanes; the junctions that lost their area, with every path
 * through them.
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
