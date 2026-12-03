// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2 (the world editor): where the roads of a junction end and how round its corners are, worked out anew.
 *
 * The map's build works these out once (`computeAllCuts`) and stores them with the roads (EdgeJson.ca, cb)
 * and the junction (NodeJson.fr); the game takes them from there.  A road made wider or narrower, or
 * given or losing a pavement, moves the corners of the junctions at its ends: the roads that meet there
 * have to end further out (or may end further in), and with them their stop lines, which lie at the
 * junction's rim unless the map knows of a line, a light or a crossing further out (ArmJson.sl).
 * The editor asks here what the build would have stored, and writes it into its patch beside the
 * change of the road.
 */
#pragma once

#include <vector>

#include "world/world.h"

namespace fs {

/** A road of the junction as it is going to be: how wide, with which pavements (left and right of a→b). */
struct RoadWidths {
  const Edge* edge = nullptr;
  double width = 0;
  double swL = 0;
  double swR = 0;
};

struct CutsAnew {
  /** per arm of the junction, in its order: how far from the junction the arm's road ends (m, to the centimetre) */
  std::vector<double> cut;
  /** per corner: its radius (NodeJson.fr, to the centimetre) */
  std::vector<double> fr;
};

/**
 * The cuts and corner radii of a junction that is whole, as `computeAllCuts` gives them – with the roads
 * named in `as` as wide as said there instead of as they are.  The world is left as it was.
 */
CutsAnew cutsAnew(Node& node, const std::vector<RoadWidths>& as = {});

/**
 * (lane C, R3) The same with the corners as round as `fr` says (per corner, m; as far as the roads leave room – a
 * corner of no convex shape stays sharp): the cuts follow.  The world is left as it was.  (In world.cpp: it needs the
 * corners' geometry of computeJunctionCuts.)
 */
CutsAnew cutsWithRadii(Node& node, const std::vector<double>& fr);

}  // namespace fs
