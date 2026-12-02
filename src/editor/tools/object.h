// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The things that stand in the world – signs, lamps and the other small things, trees, parked
 * cars – taken many at a time (docs/EDITOR.md 4.4, 4.7, 4.8; slice S3): found by where they are
 * (inside a box or a lasso on the screen, inside an outline on the ground, near a place), by
 * what they are (the same kind with the same attribute); deleted, hidden for now, changed or
 * moved together as one step; copied and put down elsewhere, repeated along a line or as a
 * pattern of rows; and trees planted into an area – a wood of a density and of kinds.
 *
 * Everything here makes plain operations (`add`, `set`, `del`, `hide`) – a pattern is stored as
 * its result, so every game applies it.
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/pick.h"

namespace fs::ed {

/** the most things one step makes or takes (a wood of a hectare, densely planted, is about 600 trees) */
inline constexpr size_t BULK_MAX = 3000;

/** Is it a thing with a place of its own in a tile's list ('sign' | 'object' | 'tree' | 'parked')? */
bool placedKind(const std::string& kind);

// --- what is selected -----------------------------------------------------------------------------------------

/** Everything that is selected, as it is in the world now (a thing that is gone is left out). */
std::vector<Thing> chosen(const Editor& ed);
/** These are selected (the last one as the editor's `selected`); `add`: beside what is selected already. */
void choose(Editor& ed, std::vector<Thing> things, bool add = false);

/** The things selected beside the first, as they are in the world now (after a step made the tiles anew). */
void refreshChosen(Editor& ed);

// --- finding ------------------------------------------------------------------------------------------------

/** The things of the loaded tiles whose place `inside` takes (asked with each thing's foot), of the kinds the filter lets through – at most `max`. */
std::vector<Thing> thingsInside(const PickWorld& w, const PickFilter& filter, const std::function<bool(double x, double y, double z)>& inside, size_t max = BULK_MAX);
/** … inside an outline on the ground (x, z, …). */
std::vector<Thing> thingsInArea(const PickWorld& w, const PickFilter& filter, const std::vector<double>& outline, size_t max = BULK_MAX);
/** … within `radius` metres of a place, the nearest first (the list of things here). */
std::vector<Thing> thingsNear(const PickWorld& w, const PickFilter& filter, double x, double z, double radius, size_t max = 200);
/**
 * The things that are like one: of its kind and with its attribute – a sign's top plate, what kind
 * of object, the kind of tree, the car's model – within `radius` metres of it (0: in every loaded tile).
 */
std::vector<Thing> thingsLike(const PickWorld& w, const Thing& like, double radius = 0, size_t max = BULK_MAX);
/** What makes two things alike, in a few words ("274-50", "lamp", the kind of tree) – what `thingsLike` compares. */
std::string likeness(const Thing& t);

// --- many at once: each one step (false: nothing to do) --------------------------------------------------

/** Deleted for good. */
bool removeThings(Editor& ed, const std::vector<Thing>& things);
/** Deleted for now: gone in the editor, not in the game (the operation `hide`; undo brings them back). */
bool hideThings(Editor& ed, const std::vector<Thing>& things);
// (both take the baked things too – a building, the road paint round a place: editor/tools/baked.h)

// --- hidden for now: the list ----------------------------------------------------------------------------------

/** Something an operation `hide` of one of the player's own patches keeps out of the editor's picture. */
struct HiddenThing {
  /** the patch that holds the operation: the work in progress, or a finished one kept on the device */
  std::string patch;
  /** what is hidden, as the operation names it */
  patch::Ref ref;
  /** where it is (NaN: the operation does not say) */
  double x = 0;
  double z = 0;
};
/** Everything hidden "for now", the last hidden first. */
std::vector<HiddenThing> hiddenThings(const Editor& ed);
/** "Bring back": the things are there again – their `hide` is taken out of its patch (not a step: nothing to undo).  How many. */
int showHidden(Editor& ed, const std::vector<HiddenThing>& things);
/** "Delete for good": there again, then deleted as one step (undo: they are there, not hidden). */
bool deleteHidden(Editor& ed, const std::vector<HiddenThing>& things);
/** A member set on every thing that has such a property (a number, or with `by` a number added to what each has). */
bool setThings(Editor& ed, const std::vector<Thing>& things, const std::string& key, const Json& value, bool by = false);
/** All moved by the same way. */
bool moveThings(Editor& ed, const std::vector<Thing>& things, double dx, double dz);
/** A plate replaced on every sign that carries it ("274-50" → "274-30"). */
bool replacePlate(Editor& ed, const std::vector<Thing>& things, const std::string& from, const std::string& to);

// --- copies -------------------------------------------------------------------------------------------------

/** A thing as it is copied: its kind and record, and where it stood from the middle of what was copied. */
struct Clip {
  std::string kind;
  Json v;
  double dx = 0;
  double dz = 0;
};
std::vector<Clip> copyThings(const std::vector<Thing>& things);
/** The copies put down round a place, turned by `turn` (radians). */
bool pasteThings(Editor& ed, const std::vector<Clip>& clips, double x, double z, double turn = 0);
/** Copies of the things every `spacing` metres along the line from where they stand to (x, z) – a row of lamps, of bollards, of trees. Returns how many rows of copies were made. */
int repeatAlong(Editor& ed, const std::vector<Thing>& things, double x, double z, double spacing);
/**
 * Copies of the things every `spacing` metres along the road they stand at (the nearest within 40 m), both ways as
 * far as that road goes between its junctions – each as far from the road's middle as the things are, and turned
 * with the road.  `side`: 0 on their side, 1 on the other side, 2 on both in turn (the copies across the road are
 * turned round: a lamp's arm, a sign's face still look at the road).  Returns how many places (0: no road near).
 */
int repeatAlongRoad(Editor& ed, const std::vector<Thing>& things, double spacing, int side);
/** … only towards a place on the road and as far as it (where the player tapped the line's end) */
int repeatAlongRoad(Editor& ed, const std::vector<Thing>& things, double spacing, int side, double toX, double toZ);
/** Copies as a pattern: `columns` × `rows` places `dx` and `dz` metres apart (the first is the things themselves), the rows turned by `turn`. */
int repeatGrid(Editor& ed, const std::vector<Thing>& things, int columns, int rows, double dx, double dz, double turn = 0);

// --- trees --------------------------------------------------------------------------------------------------

struct TreeFill {
  /** how far apart, about: 4 m a dense wood, 7 m a light one, 12 m single trees */
  double spacing = 7;
  /** the kinds to take, each as often as it is named (0 broadleaf, 1 conifer, 2 shrub, 3 fruit tree) */
  std::vector<int> kinds = {0};
  /** their heights, from … to (m) */
  double low = 8;
  double high = 16;
  /** the same seed plants the same wood */
  uint32_t seed = 1;
  /** not on a road (its carriageway and pavements) */
  bool offRoads = true;
};
/** Trees planted into an outline on the ground (x, z, …): scattered evenly, none nearer than half the spacing to another. Returns how many (0: none – no step). */
int fillTrees(Editor& ed, const std::vector<double>& outline, const TreeFill& fill);
/** The places `fillTrees` would plant at (x, z, …) – the same for the same outline and seed. */
std::vector<double> treePlaces(const std::vector<double>& outline, double spacing, uint32_t seed);

}  // namespace fs::ed
