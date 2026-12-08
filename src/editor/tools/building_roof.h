// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The roofs of buildings made anew (docs/EDITOR.md 5.8 "Buildings", slice B1, 2.4.0): beside the map's own
 * three (flat, gable, hip – raised by the map's mesher, worldgen/buildings `extrude`, so that a house changed only
 * in its size looks as the map's build would make it), a half-hipped roof, a pent (shed) roof, a mansard roof and
 * a pyramid roof, and eaves that reach out over the walls (an overhang) on any of them.
 *
 * The four-cornered roofs are worked out in the outline's own frame: s along the ridge (0 … 1 from the ridge's
 * first corner), t across it (0 … 1); each roof is the lowest of a few planes h(s, t) – a gable roof two, a hipped
 * one four, a mansard eight – so that the planes meet in their ridges, hips and valleys by themselves, and an
 * overhang is the same planes over a frame grown by the overhang on every side.  The walls go up to the roof's
 * line along them (a gable end, a half-hip's cut gable, a pent roof's high wall).  A pyramid roof stands on any
 * convex outline: one plane from each side to the point above the middle.
 *
 * The walls carry the facade numbers as the map's (u along the wall, v up it, the wall's length, its height to the
 * eaves): the shader's windows stay below the eaves; what a gable reaches above them is plain wall.
 */
#pragma once

#include <array>
#include <string>
#include <vector>

#include "worldgen/buildings.h"

namespace fs::ed {

/** every roof form the editor offers, in the order of its buttons */
const std::vector<std::string>& roofForms();
/** is it one of them? */
bool knownRoof(const std::string& form);
/** the forms the map's mesher raises itself (`gen::extrude`) */
bool mapRoof(const std::string& form);
/** can an outline (x, z, … counter-clockwise) have that roof?  flat: any; pyramid: a convex one; the others: four corners */
bool roofFits(const std::vector<double>& ring, const std::string& form);
/** is the outline convex (every corner turning the same way)? */
bool convexRing(const std::vector<double>& ring);

/**
 * The building raised: walls and the roof of `form` on `ring` (counter-clockwise), the outline as a collision ring.
 * `o.ridge` is the roof's height above the eaves, `o.ridgeAxis` the way the ridge runs (0 along the first side,
 * 1 along the second; a pent roof: 2 and 3 are the same ways with the high side across), `overhang` how far the
 * eaves reach out over the walls (m; 0 … 1.5).  The map's own forms without an overhang are `gen::extrude` itself.
 * A form the outline cannot have is raised with a flat roof.
 */
void raiseBuilding(gen::BldgTileSet& ts, const std::vector<double>& ring, const gen::Extrusion& o, const std::string& form, double overhang, gen::BuildingStats& stats);

/**
 * The roof's line along a wall of a four-cornered outline (the wall by its first corner's place): (w, the height
 * above the eaves), w from 0 at its first corner to 1 at its second – what of the wall stands above the eaves (a
 * gable).  Flat roofs, pyramids and the eaves' sides: [(0, 0), (1, 0)].
 */
std::vector<std::array<double, 2>> roofLine(const std::vector<double>& ring, const std::string& form, double ridge, int dir, size_t wall);

/** how high a roof of that form may rise above the eaves of an outline (m) – steeper than that, it is lowered */
double roofLimit(const std::vector<double>& ring, const std::string& form, int axis);

}  // namespace fs::ed
