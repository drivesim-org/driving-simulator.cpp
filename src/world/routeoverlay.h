// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Mutable, undoable editor delta overlay (`RouteOverlay`) over a loaded `RouteGraph`
 * (`world/routegraph.h`).
 *
 * Pipeline role & callers (5 source files + 5 tests):
 * - Owned by the runtime game / map editor (`game/game.cpp`, `game/game_editor.cpp`,
 *   `game/game_trips.cpp`) and patch baker (`editor/bake.cpp`) to synchronize road-network
 *   edits (new roads, deleted roads, changed speed limits, one-way flips, `NoUse` bans,
 *   altered junction turns) into the global `net.bin` `RouteGraph` without mutating on-disk files.
 *
 * Invariants & performance:
 * - Mutates per-way attributes (`len`, `secs`, `kind`, `cls`, `no`, endpoints) in place on
 *   `RouteGraph` while saving the pre-edit snapshot in `was_` so `restore(way)` reverts cleanly.
 * - Buffers modified turn adjacency lists in `turns_` and rebuilds the forward and reverse
 *   CSR arrays in one pass on `flush()` (cheap for discrete edits, never called per-frame).
 * - Editor-added roads are allocated strictly past `baseWays_` via `appendEdge()`, preserving
 *   all original edge indices referenced by `buslines.json.gz`, `signs.json.gz`, and `net.bin`.
 */
#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "world/routegraph.h"

namespace fs {

struct Edge;
class LaneGraph;

/** A turn at the end of a way. */
struct WayTurn {
  uint32_t to = 0;
  /** TURN */
  uint8_t turn = 0;
  /** metres through the junction */
  float across = 0;
  bool operator==(const WayTurn&) const = default;
};

/** A way as the overlay puts it into the graph. */
struct WayRecord {
  /** 0: not to be driven in this direction */
  float len = 0;
  float secs = 0;
  /** RG bits, the road's class, NoUse bits */
  uint8_t kind = 0;
  uint8_t cls = 0;
  uint8_t no = 0;
  float x0 = 0, z0 = 0, x1 = 0, z1 = 0;
  /** the turns at its end – used only with `turnsKnown` (else: as they are) */
  std::vector<WayTurn> turns;
  bool turnsKnown = false;
};

class RouteOverlay {
 public:
  explicit RouteOverlay(RouteGraph& graph);

  /** how many ways the map's own file has: the ways from here on are of roads a patch made */
  int baseWays() const { return baseWays_; }
  /** how many ways the graph has now (R2: with those of the roads patches made) */
  int ways() const { return g_.n; }

  /** The way as the graph has it now. */
  WayRecord record(int way) const;
  /** A way is changed (one beyond the graph's end: the graph grows).  The turns take effect with `flush`. */
  void put(int way, const WayRecord& rec);
  /** A way is again what it was before the first `put` (a way the overlay added: not to be driven). */
  void restore(int way);
  /** Both ways of a road are shut (a road a patch took away). */
  void closeEdge(int edge);
  /** The number of a new road: the next after all the graph has. */
  int appendEdge();
  /** Make the lists of turns anew if a `put` changed one.  Returns whether it did. */
  bool flush();

  /**
   * A road that is loaded, as its lanes are now: both its ways, and the turns of every way that
   * arrives at a junction at one of its ends (they may lead into it now, or no longer).  At an end
   * whose junction is not whole (its piece of the map is not loaded) the turns stay as they are.
   * Call `flush` afterwards.
   */
  void follow(const LaneGraph& lanes, const Edge& e);

  bool has(int edge) const { return touched_.count(edge) > 0; }
  /** how many roads the overlay changed */
  size_t count() const { return touched_.size(); }

 private:
  RouteGraph& g_;
  int baseWays_ = 0;
  /** what a changed way was (with its turns) */
  std::unordered_map<int, WayRecord> was_;
  /** the lists of turns that wait for `flush` */
  std::unordered_map<int, std::vector<WayTurn>> turns_;
  std::unordered_map<int, bool> touched_;

  void grow(int ways);
  std::vector<WayTurn> turnsOf(int way) const;
};

}  // namespace fs
