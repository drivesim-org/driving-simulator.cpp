// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Dimension lines of what is selected (2.6.0, lane x – docs/EDITOR.md 4.8 "Measuring", "as built (2.6.0, lane x)"):
 * while a sign or a thing of a tile's list is selected, how far it stands from the kerb of the nearest road, from the
 * nearest wall of a building and from the nearest other sign or thing – each a line from its middle to that place,
 * drawn over the picture with its length, and a row of its sheet where the distance is typed (or stepped by −/+): the
 * thing moves along the line until it stands that far away (one step, `Editor::moveTo`).
 */
#pragma once

#include <string>
#include <vector>

#include "editor/editor.h"

namespace fs::ed {

struct Dimension {
  /** 'kerb' (the edge of a road's carriageway) | 'wall' (a building's) | 'thing' (another sign or thing) */
  std::string kind;
  /** from the thing's middle (x1, z1) to the place it is measured to (x2, z2) */
  double x1 = 0, z1 = 0, x2 = 0, z2 = 0;
  /** how far (m) */
  double metres = 0;
  /** the road's name ('kerb'); the other's kind – 'sign', or the object's kind ('thing') */
  std::string what;
};

/** How far a measured line reaches round a thing (m). */
inline constexpr double DIMENSION_REACH = 15;

/** Can a thing of this kind have dimension lines (a sign, a thing of a tile's list, a tree)? */
bool dimensionKind(const std::string& kind);

/** The dimension lines of a thing: to the kerb, the wall and the other thing nearest to it (each within DIMENSION_REACH; none of a kind that is not there). */
std::vector<Dimension> thingDimensions(const Editor& ed, const Thing& t);

/** The selected thing moved along a dimension line until it is `metres` away (0 … 100; to the centimetre) – one step.  False: it is that already, or cannot be moved. */
bool setDimension(Editor& ed, const Dimension& d, double metres);

}  // namespace fs::ed
