// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Areas with rules in the editor (docs/EDITOR.md 5.7; lane C, S7): an outline drawn on the
 * ground and what holds inside it – a zone 30 / 20 / 10 / walking pace / 5 with its limit, the
 * built-up area, street lights, how much traffic and how many people there are, lights that
 * fail more often or never, no trees.  An area is an `area` operation of a patch; as a thing of
 * the editor it is named by the patch that made it ("<patch id>:<its id>").
 *
 * Changing an area's rules writes the area anew (the old one deleted, a new one with the same
 * outline), so that every game reads one plain operation; inside one patch the pair folds away
 * when the patch is saved.
 */
#pragma once

#include <string>
#include <vector>

#include "editor/pick.h"
#include "patch/arearules.h"
#include "world/world.h"

namespace fs::ed {

/** An area as a Thing (kind 'area'): its record has `rule` (the rules) and `p` (the outline). */
Thing areaThing(const patch::AreaRule& a);

/** A few words for an area's rules, without a language: "30", "30 · ×0.5" ('' no rule that has a number to show). */
std::string areaNumbers(const Json& rule);

/** Is it an outline an area can have: at least three corners, none of them twice in a row, an area of 4 m² or more? */
bool outlineOk(const std::vector<double>& ring);
/** (2.8.0) Same for a small draped texture patch (e.g. a 40×40 cm tile fragment): edges >= 0.10 m, area >= 0.01 m². */
bool patchOutlineOk(const std::vector<double>& ring);

/** A sign to put up where a road crosses the edge of a zone. */
struct ZoneSign {
  double x = 0, z = 0;
  /** the way its plates face (SignPost::yaw) */
  double yaw = 0;
  std::vector<std::string> plates;
};

/**
 * The signs of a zone: where a loaded road crosses the outline, the zone's sign for those who drive in – on
 * their right, before the edge – and its end for those who drive out.  By the area's rule `zone`: 30 → 274.1 /
 * 274.2, walking pace (7) → 325.1 / 325.2, 20, 10 and 5 → the limit's own sign 274-n and its end 278-n.  None
 * for an area without a zone.
 */
std::vector<ZoneSign> zoneSigns(const World& world, const std::vector<double>& ring, const Json& rule);

/** The roads of the world whose middle lies in an outline (those an area's rules reach), by their numbers. */
std::vector<int> roadsIn(const World& world, const std::vector<double>& ring);

}  // namespace fs::ed
