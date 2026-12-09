// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Bulk filling (2.6, lane g – docs/EDITOR.md 5.8.2 "Random from a set"): one operation `fill` of a patch that the
 * applier makes into many things – models drawn at random from a set, turned, tipped and sized at random, put down
 * in a volume (an outline on a floor, a height) without one reaching into another or out of the volume: on the floor,
 * stacked (each dropped onto what lies below it: settling by the boxes, no physics), or only onto the tops of what
 * stands there (shelves, tables).  The same operation gives the same things in every game: everything it needs is in
 * its record – the seed, each model's bounds, the boxes of what stood in the volume when it was made.
 *
 *   {"op": "fill", "id": "…", "k": "object", "p": [x, z, …  the outline],
 *    "v": {"x", "z" (its middle), "y" (the floor; none: the ground at each place), "h" (the volume's height; 0: open),
 *          "set": [{"a": asset, "w": weight, "b": [min x, y, z, max x, y, z]}, …], "n": how many, "seed",
 *          "yaw": [from, to], "tilt": radians at most, "s": [from, to], "on": "floor" | "stack" | "tops", "gap": metres,
 *          "ob": [[cx, cy, cz, hx, hy, hz, yaw], …  what stands there]}}
 *
 * The things it makes are objects of kind 'model' with `f` = "<patch id>:<the fill's id>", named
 * "<patch id>:<the fill's id>#<i>" – each can be changed or taken away by a later operation like any thing a patch made.
 *
 * (New in 2.6: there is no file of the original.)
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <vector>

#include "patch/format.h"
#include "patch/object3d.h"
#include "world/tilefmt.h"

namespace fs::patch {

/** the most things one filling makes */
inline constexpr int FILL_MAX = 2000;

struct FillItem {
  /** the model (an asset) */
  std::string a;
  /** how often it is drawn against the others (1: as often as any) */
  double w = 1;
  /** its bounds as imported (min x, y, z, max x, y, z) */
  std::array<double, 6> box{-0.5, 0, -0.5, 0.5, 1, 0.5};
};

struct FillSet {
  std::vector<FillItem> items;
  /** how many things (at most; fewer where no more fit) */
  int count = 40;
  uint32_t seed = 1;
  /** each turned at random between … and … (radians) */
  double yaw0 = 0;
  double yaw1 = 6.2832;
  /** tipped at random by up to this (radians; 0: all upright) */
  double tilt = 0;
  /** sized at random between … and … (1: as imported) */
  double s0 = 1;
  double s1 = 1;
  /** 'floor' (side by side on the floor) | 'stack' (on the floor and on each other) | 'tops' (only on what stands there) */
  std::string on = "floor";
  /** the air kept between two things, and to the volume's edge (m) */
  double gap = 0.05;
  /** the volume: its outline (x, z, …), its floor (NaN: the ground at each place) and its height (0: open upwards) */
  std::vector<double> outline;
  double y = std::numeric_limits<double>::quiet_NaN();
  double h = 0;
  /** what stood in the volume when the filling was made: nothing is put into these – but, stacking, onto them */
  std::vector<ObjectBox> obstacles;
};

/** The record of a filling (`v` of its operation) and its outline (`p`) made into an operation `fill` with that id. */
Op fillOp(const FillSet& f, const std::string& id);
/** A `fill` read (false: it is none, has no outline or nothing to choose from). */
bool fillFrom(const Op& o, FillSet& out);
/**
 * The things of a filling, in the order they are put down: the same for the same record.  `p`: "<patch id>:<its id>"
 * (their `f`); `ground(x, z)`: the ground's height where the filling names no floor (null or NaN there: no thing).
 */
std::vector<TileObject> expandFill(const FillSet& f, const std::string& p, const std::function<double(double x, double z)>& ground = nullptr);
/** The upright box round a box, as seen from above (for "does it stand over that?"): level axes, endless in height. */
ObjectBox planBox(const ObjectBox& b);
/** The box of one thing of a filling (its model's bounds from the set). */
ObjectBox fillBox(const FillSet& f, const TileObject& o);

}  // namespace fs::patch
