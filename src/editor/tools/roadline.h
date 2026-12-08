// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A road's middle line moved sideways (docs/EDITOR.md 5.5 (b), slice R3's leftovers – 2.4, lane e): "shift the whole
 * road" and "align it to the picture" – the line moved left or right while its ends stay at its junctions (it
 * eases over into its new place over the first and last metres past each junction's area) –, and "widen / narrow to
 * the picture" – a kerb dragged onto the picture from the air: the carriageway as wide as the kerbs are apart now,
 * its middle line between them.
 */
#pragma once

#include <vector>

namespace fs::ed {

/** How far a line moved sideways eases over from each end: past the junction's area (`cut`, m) another 6 m. */
double shiftRamp(double cut);

/**
 * The line (x, y, z, …) moved `d` metres to its left (negative: right) – wholly between `rampA` metres from its
 * start and `rampB` metres from its end, less and less from there to its ends, which stay where they are.  Points
 * are put in where the easing begins (a straight road of two points gets four).  Heights stay.
 */
std::vector<double> shiftedLine(const std::vector<double>& line, double d, double rampA, double rampB);

/** How far (x, z) lies to the left (+) or right (−) of the line, where it comes nearest. */
double sideOf(const std::vector<double>& line, double x, double z);

/** The line (x, y, z, …) moved `off` to its left as (x, z, …) – a kerb drawn over the picture. */
std::vector<double> kerbLine(const std::vector<double>& line, double off);

/**
 * A kerb dragged: the carriageway `width` wide whose kerb on `side` (+1 left, −1 right) moved `by` metres outwards
 * (negative: inwards) – its new width (at least `minWidth`) and how far its middle line moves to the left.
 */
struct KerbMove {
  double width = 0;
  double shift = 0;
};
KerbMove kerbMoved(double width, int side, double by, double minWidth);

}  // namespace fs::ed
