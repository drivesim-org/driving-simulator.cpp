// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2 (the world editor, docs/EDITOR.md 6.2 – there is no file of the original that this translates).
 *
 * The road network of the whole map as a route planner sees it (routegraph.h; read from
 * net.bin) says what the map's build knew.  Where a patch of the editor changed a road – its
 * limit, who may use it, the directions it can be driven in, closed altogether – or made a
 * new one, this overlay puts the change into that graph, way by way: the routes, the tours
 * and the drawn ways then lead over an opened road and round a closed one.
 *
 * The graph is changed in place (its arrays are the game's own; the file's data stays as it
 * is), and the overlay remembers what a way was, so that a change can be taken back.  A way
 * whose turns change makes the lists of turns anew (`flush`) – cheap enough for an edit, not
 * something to do every frame.
 *
 * Roads a patch makes get numbers after the map's own (`appendEdge`): the files that name
 * roads by their number (bus lines, the sign overlay) stay valid.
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
