// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 lane x (docs/EDITOR.md 4.8 "Selection outline", F3's leftover): what is selected shown in three dimensions –
 * the edges of the box (a round thing: of the cylinder) it stands in, drawn over the picture through the camera.
 * The ring at its foot stays (the shell's mark); this says how large and how high the thing is, which a mark on the
 * ground cannot: a model's bounds, a house's height, a collision shape from its foot to its top.
 *
 * Roads, areas, junctions and the ground have outlines of their own (their tools draw them) and get none here.
 */
#pragma once
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "engine/engine.h"
#include "platform/dom.h"

namespace fs::ed {

/** A thing's box in the world: its footprint's corners (x, z, … – four of a box, twelve of a round thing), from y0 up to y1. */
struct SelBox {
  std::vector<double> xz;
  double y0 = 0;
  double y1 = 0;
};

/** The box of a thing as it stands (none: a road, an area, the ground – nothing with a height of its own). */
std::optional<SelBox> selectionBox(const Editor& ed, const Thing& t);

/**
 * Its edges as the `d` of an SVG path in the page's pixels: the foot, the top and the uprights (a round thing: four
 * of them).  Empty: a corner is behind the camera or far outside the picture.
 */
std::string selectionPath(const SelBox& box, const Camera& cam, const dom::Rect& canvas, const dom::Rect& ui);

}  // namespace fs::ed
