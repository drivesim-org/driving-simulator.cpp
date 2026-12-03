// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The junction view and the strip along a road without their screens (docs/EDITOR.md 5.5 (c) and (d), slice R3;
 * lane C): what the inspector shows of a junction and of the things along a road, and what a patch writes for a
 * change of them.  The changes themselves are Editor's (editor/tools/junction_edit.cpp).
 *
 * A junction's record for the inspector is its record as the world has it (World::nodeRecord – `t`, `arms` with
 * their roles `r` and stop lines `sl`, `fr`, `x`, `z`); a change of a role or a stop line writes the whole `arms`
 * list, a corner the whole `fr` list – as the map's files hold them.
 *
 * Along a road (EdgeJson): crossings `x` (zebra, unmarked), calming `cm` (CALM kinds, world/roadfeatures.h) and
 * build-outs `bo` (world/narrowing.h) – each list written whole, in the order of its stations.
 */
#pragma once

#include <string>
#include <vector>

#include "editor/pick.h"
#include "patch/apply.h"
#include "platform/json.h"
#include "world/world.h"

namespace fs::ed {

class Editor;

/** A junction as a Thing (kind 'node'); `patches`: for a junction a patch made, the patch's name for it. */
Thing junctionThing(const Node& n, const patch::PatchSet* patches);

/** The name of the road of an arm ('' none) – its name, else its number. */
std::string armName(const Arm& arm);

/** The control a junction gets with these roles of its arms (its own for lights, a roundabout, a merge). */
int controlFor(int ctrl, const std::vector<ArmJson>& arms, const Node& n);

/** Is a turn from arm `from` into arm `to` of a junction forbidden? */
bool turnBanned(const World& w, const Node& n, int from, int to);

/** The road's `bn` with the turn from it over `via` into `to` forbidden (`banned`) or allowed again. */
std::vector<int> bansWith(const std::vector<int>& bn, int via, int to, bool banned);

/** The plate that says a role to who comes ('' none: right before left, a minor road, lights). */
std::string rolePlate(int role);

/**
 * The signs of the junction's arms as `arms` (its roles, as they are going to be) want them, where the tiles of the
 * place are loaded: a post of the priority family (205, 206, 301, 306) at an arm that says another role gets the
 * plate it wants (or loses it, where the arm is right before left now – a post with nothing else on it goes); an
 * arm with a role and no such post gets one, on the right of who comes, a few metres before the line.
 */
std::vector<patch::Op> junctionSignOps(const Editor& ed, const Node& n, const std::vector<ArmJson>& arms);

/** Something along a road (5.5 (d)). */
struct RoadFeature {
  /** 'zebra' | 'crossing' | 'signal' (lights: shown, not changed here) | 'hump' | 'table' | 'bump' | 'cushion' | 'buildout' */
  std::string kind;
  /** its place among the entries of its list (`x`, `cm`, `bo`) */
  int index = 0;
  /** metres from the road's start (a) */
  double s = 0;
  /** a build-out: +1 left of a → b, −1 right */
  int side = 0;
};
/** Everything along a road, by its stations. */
std::vector<RoadFeature> roadFeatures(const Edge& e);
/** The list (`x` | `cm` | `bo`) a kind of thing along a road is kept in ('' none). */
std::string featureList(const std::string& kind);

/** The road's lists as Json, as its record holds them (`x`: objects; `cm`, `bo`: numbers). */
Json crossingsJson(const Edge& e);
Json calmingJson(const Edge& e);
Json buildOutsJson(const Edge& e);

/** The crossing of an arm of a junction: the index in its road's `x` of the crossing next to the junction (within the arm's first 15 m past its end) – -1: none. */
int armCrossing(const Arm& arm);

}  // namespace fs::ed
