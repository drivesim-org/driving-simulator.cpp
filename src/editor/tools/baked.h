// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The baked things of a tile that a patch can take away (docs/EDITOR.md 4.7, 4.9; slice S3): a tile's
 * buildings and its road paint are triangles without names – four meshes per tile –, so they cannot be
 * changed, but they can be taken out of the picture by masking triangles (TileManager::mask):
 *
 *  - a **building** is known by the outline the tile keeps of it for the collisions (`collPts` /
 *    `collCnt`: one ring per building).  A ref names it by its tile, the ring's place in the list, the
 *    ring's middle and its girth; its triangles are those of the layer "bldg" whose middle lies in the
 *    ring or on it (of a wall that lies on a neighbour's outline too only the side that faces out of this
 *    outline goes: the neighbour keeps its own).
 *  - **road paint** has nothing of its own: what is taken away is all the paint within a few metres of
 *    a place – the layer "mark" inside a circle (`at` its middle, `len` its radius).
 *
 * `del` takes them away in every game (and a building's outline out of the collisions), `hide` only
 * where the set hides (the editor).  Nothing here changes a tile's data: the masks are made from the
 * operations whenever a tile comes or a step was made.
 */
#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "editor/pick.h"
#include "patch/apply.h"
#include "render/tiles.h"

namespace fs::ed {

class RoadRegen;

/** 'building' | 'paint' | 'path' (R4: a path the map's build drew into the ground – editor/tools/footpath.h) */
bool bakedKind(const std::string& kind);

/** The tiles an operation on such a thing acts in: a building's own tile, every tile a patch of paint reaches into (the first: where its middle lies). */
std::vector<std::string> bakedTiles(const patch::Ref& ref);

/** how many buildings a tile has an outline of */
size_t buildingCount(const LoadedTile& tile);
/** the outline of a tile's building (x, z, …; empty: there is no such one) */
std::vector<double> buildingRing(const LoadedTile& tile, size_t ring);
/** A building of a loaded tile as a Thing, met at (x, y, z) – its ref says tile, ring, middle and girth. */
Thing buildingThing(const LoadedTile& tile, size_t ring, double x, double y, double z);
/** The building of a tile that stands at a place: the one whose outline holds it, else the nearest outline within `reach` metres (-1: none); not those of `skip`. */
long buildingAt(const LoadedTile& tile, double x, double z, double reach = 1.5, const std::vector<size_t>& skip = {});
/** The building a ref names (-1: it is not there, -2: more than one could be meant); `sameBuild`: the ref's number is of this build of the map. */
long findBuilding(const LoadedTile& tile, const patch::Ref& ref, bool sameBuild);
/** The road paint within `radius` metres of a place, as a Thing of kind 'paint'. */
Thing paintThing(double x, double y, double z, double radius);

/** What the patches in use take out of a tile's baked picture. */
struct BakedGone {
  /** the buildings: their place in the tile's list of outlines, and whether for good (`del`) */
  std::vector<size_t> rings;
  std::vector<bool> ringsForGood;
  /** paint: x, z, radius */
  std::vector<std::array<double, 3>> paint;
  /** (R4) the paths of the ground (editor/tools/footpath.h): their refs */
  std::vector<patch::Ref> paths;
  bool empty() const { return rings.empty() && paint.empty() && paths.empty(); }
};
/** … for a loaded tile, as the operations say now. */
BakedGone bakedGone(const patch::PatchSet& set, const LoadedTile& tile);
/** Is the building / the paint a ref names taken away by an operation in use? */
bool bakedIsGone(const patch::PatchSet& set, const LoadedTile& tile, const patch::Ref& ref);

/**
 * The tile's picture follows the operations: the triangles of its buildings and of its paint that are
 * taken away are masked out, the others are back.  `roads`: the roads made anew keep their own mask of
 * the paint.  `all`: also where nothing is taken away (something may have been brought back); else only
 * where something is.  The set's report says what became of every `del` (applied, or its target is gone).
 */
void maskBaked(TileManager& tiles, patch::PatchSet& set, LoadedTile& tile, const RoadRegen* roads = nullptr, bool all = false);
/**
 * The outlines the collisions are made of, without the buildings deleted for good (as the tile's
 * `collPts`, `collCnt`, `collSkip`).  False: none is deleted – the tile's own are to be used.
 * `keepSwitchedOff` (2.4, N6 – the bake): a building whose collision a patch switched off keeps its outline, every side
 * of it skipped (`collSkip`), so that the baked tile still knows the building by it (picking, later patches).
 */
bool bakedRings(const patch::PatchSet& set, const LoadedTile& tile, std::vector<float>& pts, std::vector<uint16_t>& cnt, std::vector<uint8_t>& skip, bool keepSwitchedOff = false);

}  // namespace fs::ed
