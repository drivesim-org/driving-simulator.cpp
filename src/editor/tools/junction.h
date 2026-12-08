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
  /** 'zebra' | 'crossing' | 'signal' (lights: shown, not changed here) | 'hump' | 'table' | 'bump' | 'cushion' | 'buildout'
   *  | (2.4, lane e) 'text' (a road text, `rt`) | 'zigzag' (zigzag lines over a stretch, `zs`) | 'driveway' (the kerb lowered, a side's `dw`) */
  std::string kind;
  /** its place among the entries of its list (`x`, `cm`, `bo`, `rt`, `zs`; driveways: the left side's first, then the right side's) */
  int index = 0;
  /** metres from the road's start (a) – of a stretch its middle */
  double s = 0;
  /** a build-out, zigzags, a driveway: +1 left of a → b, −1 right (zigzags on both sides: 0); a road text: +1 read going a → b, −1 going b → a */
  int side = 0;
  // --- 2.4 (lane e) ---
  /** a stretch (zigzags, a driveway): how long it is (m) */
  double len = 0;
  /** a road text: its words */
  std::string text;
  // --- lane e: end ---
};
/** Everything along a road, by its stations. */
std::vector<RoadFeature> roadFeatures(const Edge& e);
/** The list (`x` | `cm` | `bo`) a kind of thing along a road is kept in ('' none). */
std::string featureList(const std::string& kind);

/** The road's lists as Json, as its record holds them (`x`: objects; `cm`, `bo`: numbers). */
Json crossingsJson(const Edge& e);
Json calmingJson(const Edge& e);
Json buildOutsJson(const Edge& e);

// --- 2.4 (lane e): road texts, zigzags over a stretch, driveways along the strip; the words of a road text ---
/** The road's texts `rt` ([[text, station, ±1], …]), its zigzag stretches `zs` ([from, to, side bits, …]) and the driveways of a side (`dw` of `xl` (+1) / `xr` (−1): [from, to, …]) as its record holds them. */
Json roadTextsJson(const Edge& e);
Json zigzagsJson(const Edge& e);
Json drivewaysJson(const Edge& e, int side);
/**
 * What a road's record is to have for a road text, zigzag stretch or driveway (`kind` 'text' | 'zigzag' |
 * 'driveway') added at station `s` ('add'; `side` as RoadFeature's – a driveway only where that side has a raised kerb
 * and a pavement), moved to `s` ('move'), made `s` metres long ('size') or taken away ('del'): the members to set
 * (`v`) and what they were (`was`).  False: nothing changes.
 */
bool alongChange(const Edge& e, const std::string& op, const std::string& kind, int index, double s, int side, Json& v, Json& was);
/** The same for the words (and the way it is read) of road text `index`. */
bool roadTextChange(const Edge& e, int index, const std::string& text, int dir, Json& v, Json& was);
/** The texts a road text is offered with (as roads in Germany have them painted). */
const std::vector<std::string>& roadTextChoices();
// --- lane e: end ---

/** The crossing of an arm of a junction: the index in its road's `x` of the crossing next to the junction (within the arm's first 15 m past its end) – -1: none. */
int armCrossing(const Arm& arm);

}  // namespace fs::ed
