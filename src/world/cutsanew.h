// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Non-mutating junction cut-back and corner-fillet preview helpers (`cutsAnew`, `cutsWithRadii`)
 * used by the world editor when roads change width/sidewalks or players adjust corner radii.
 *
 * Pipeline role & callers (6 source files):
 * - Called by `editor/tools/road.cpp`, `editor/tools/junction_edit.cpp`, `editor/validate.cpp`,
 *   and `patch/worldrules.cpp`; `cutsWithRadii()` is implemented inside `world/world.cpp` to
 *   reuse its private `solveCorner()` and `desiredFilletRadius()` geometry helpers.
 *
 * Side-effect-free invariant: both functions snapshot `node.arms` and `node.fr`, run the
 * exact `computeJunctionCuts()` solver with the proposed widths or radii, round outputs to
 * whole centimetres, and restore `node` completely before returning.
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
