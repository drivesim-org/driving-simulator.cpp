// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Several things together (2.6, lane p – docs/EDITOR.md 5.8.1; the user's request 3): what is selected moved by a
 * typed offset (dx, dy up, dz), turned round its middle, made larger or smaller from its middle – each one step –,
 * and kept as a named group: a tap on one of a group selects all of it.
 *
 * (Selecting several exists since S3 – the bar's "Select several": a tap adds, a box, a lasso, all like this one –
 * and moving them by a drag; editor/tools/object.h.  Here is what was missing, and buildings and collision shapes
 * in a box selection.)
 */
#pragma once

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/pick.h"

namespace fs::ed {

/** The middle of several things: of their places (x, the height of their origins, z). */
std::array<double, 3> middleOf(const std::vector<Thing>& things);

/** All moved by (dx, dz) on the map and lifted by dy (objects only: other things stand on the ground).  One step. */
bool offsetThings(Editor& ed, const std::vector<Thing>& things, double dx, double dy, double dz);
/** All turned round their middle by `degrees` (anticlockwise seen from above): their places go round it, and they turn with it.  One step. */
bool turnThings(Editor& ed, const std::vector<Thing>& things, double degrees);
/** All made `factor` times as large from their middle: their places move apart (together), models and trees grow (shrink).  One step. */
bool scaleThings(Editor& ed, const std::vector<Thing>& things, double factor);

/** The things become a group of that name ('' they are single things again) – objects only.  One step. */
bool nameGroup(Editor& ed, const std::vector<Thing>& things, const std::string& name);
/** The name of the group a thing belongs to ('' none). */
std::string groupOf(const Thing& t);
/** The things of a group in the loaded tiles. */
std::vector<Thing> groupMembers(const PickWorld& w, const std::string& name);
/** A name no group of the loaded tiles has yet ("group 1", "group 2" …: `word` and a number). */
std::string freeGroupName(const PickWorld& w, const std::string& word);
/** If the one thing selected belongs to a group, the whole group is selected (it stays the first).  True: it grew. */
bool selectGroup(Editor& ed);

/** The buildings and the patches' collision shapes whose middle lies in an outline on the ground (x, z, …) – for a box selection. */
std::vector<Thing> solidsInArea(const PickWorld& w, const std::vector<double>& outline, size_t max = 200);
/** … within `radius` of a place, whose middle `inside` takes (asked with x, the ground's height, z): a box drawn on the screen. */
std::vector<Thing> solidsInside(const PickWorld& w, double x, double z, double radius, const std::function<bool(double x, double y, double z)>& inside, size_t max = 200);

}  // namespace fs::ed
