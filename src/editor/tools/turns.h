// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Turn lanes and the control of a junction without their screens (docs/EDITOR.md 5.5 (a), (c) – the 2.3.0 leftovers
 * of R2/R3; lane A).
 *
 * **Turn lanes.**  Which way each lane of a road's direction may go at the junction ahead is the road's `tf` (lanes
 * driven a → b) and `tb` (b → a) – OpenStreetMap's turn:lanes: one entry per lane, from the left as who drives sees
 * them, separated by "|", each "left", "through", "right" or several of them with ";" ("none" or empty: no arrow).
 * The lane graph (world/lanes.cpp `parseTurns`) leads each lane only where its entry says, the mesher paints the
 * arrows (worldgen/roadmesh.cpp `arrows`), the traffic and the autopilot follow the paths, the rule monitor says so
 * when the player turns where the arrows of the lane do not point (`laneArrow`).  A change writes the whole member
 * with `was`; the entries of the other lanes stay as they were written (words this editor does not offer –
 * "slight_left", "merge_to_right", "reverse" – too).
 *
 * **The control of a junction.**  Signs (a road with priority, the others give way), right before left, or lights –
 * a junction's `t` (CTRL), the roles of its arms and, for lights, a controller (`sc`) and each arm's group `g`.
 * Lights a junction gets are a new controller (an `add` of kind `signal`, `"node"`: the junction it serves – the
 * applier gives it its number and the junction its `sc`) with the programme the map's build gives a junction it
 * makes lights for (ts:tools/mapgen/control.ts, step 3); its programme is changed in the lights' own sheet (S4).
 * Lights taken away: the junction's `sc` is −1 again – the controller stays in the map's files, unused (a crossing
 * near it whose light it serves keeps it).
 */
#pragma once

#include <string>
#include <vector>

#include "platform/json.h"
#include "world/world.h"

namespace fs::ed {

/** The ways a lane may go (bits, as the lane graph has them). */
inline constexpr int TURN_BIT_STRAIGHT = 1;
inline constexpr int TURN_BIT_LEFT = 2;
inline constexpr int TURN_BIT_RIGHT = 4;

/** The arrows of each lane of a direction from turn:lanes, from the left (0: none); `lanes` entries – all 0 where the list does not fit. */
std::vector<int> laneTurns(const std::string& spec, int lanes);
/** The words of one lane's entry ("left;through"; "none" for 0). */
std::string turnWords(int bits);
/** The list with lane `lane` (from the left) given `bits`; the others as they were ('' where no lane has an arrow any more). */
std::string withLaneTurns(const std::string& spec, int lanes, int lane, int bits);
/** The list a usual junction would have: the left lane left (with three lanes or more only left, else also straight on), the right one right (and straight on), the others straight on – for `lanes` lanes, with the ways there are (bits). */
std::string usualTurns(int lanes, int ways);

/** The lanes of an arm that come into the junction: the road's member they are written in ("tf" | "tb") and how many. */
struct ArmLanes {
  std::string key;
  int lanes = 0;
  std::string spec;
};
ArmLanes armLanes(const Arm& arm);
/** The ways there are from an arm (TURN_BIT_* of the turns the junction has from it; forbidden ones left out). */
int armWays(const World& w, const Node& n, const Arm& from);

/** The controls the junction view offers, in its order: "signs" | "rbl" | "lights" (and "roundabout" – shown, not made). */
const std::vector<std::string>& controlKinds();
/** What a junction is now, in those words ('' none of them: a merge, the end of the map …). */
std::string controlOf(const Node& n);

/** The roles of a junction's arms for signs: the pair of arms that makes the best road through has priority, the others give way (ts:control.ts pickPriorityPair; a lower class: ROLE_MINOR is not used – they give way). */
std::vector<int> priorityRoles(const Node& n);
/** The group of each arm under lights (−1: no light – it is not driven into the junction): the roads along the most important one 0, those across 1 (ts:control.ts step 3). */
std::vector<int> lightGroups(const Node& n);
/** The controller the map's build makes for a junction (its programme, offset, place) – as the record's Json. */
Json defaultController(const Node& n, const std::vector<int>& groups);

}  // namespace fs::ed
