// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Footpaths and pavements of their own, and the ground's cover painted (docs/EDITOR.md 5.5 "Pedestrian ways of
 * their own", 5.7 "No grass"; lane B, slice R4).
 *
 *  - **The paths the map's build drew into the ground** (ts:`tools/mapgen/paths.ts`: footways, cycle paths, paths
 *    of their own – strips of their width in the tile's `ground` mesh, no roads of the network) are found by
 *    their triangles: a tap onto one follows its strip both ways from there (`bakedPathAt`) and gives its middle
 *    line, its width and its material.  As a thing (kind `path`) a patch names it by that line (`at`), its width
 *    (`len`) and its material (`code`): a `del` takes the triangles of that material within the strip out of the
 *    tiles' pictures in every game (`pathGone`, a mask – baked.h), `hide` only in the editor.
 *  - **"Make it a path one can change"**: the strip goes and a footway of the network (lane A's `addRoad`, kind
 *    `footway`/`path`: a strip between two pavements level with it, closed to everything that drives) is laid
 *    along its middle line, as wide as it was and of its material – one step.  From then on its line is changed
 *    as a road's is, its width and surface by the footpath's rows, and the people on foot walk it (they walk the
 *    pavements of roads).
 *  - **New footpaths and pavements drawn anywhere** are such footways (`footpathRecord` gives the members).
 *  - **The ground's cover painted**: a stroke of a finger with a brush's width becomes an `area` with the rule
 *    `cover` (lane C's applier writes the tiles' cover raster) – its outline is the stroke made wide
 *    (`strokeOutline`).
 */
#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "editor/pick.h"
#include "patch/apply.h"
#include "render/tiles.h"
#include "world/world.h"

namespace fs::ed {

/** Is a ground material one the map's build draws paths in (ts:paths.ts pathMaterial)? */
bool pathGroundMaterial(int material);

/** A path of the ground: its middle line (x, z, …), how wide it is (m), its ground material (GM_*). */
struct BakedPath {
  std::vector<double> line;
  double width = 0;
  int material = -1;
  double length() const;
};

/**
 * The path drawn into the ground at a place – its strip followed from there both ways as far as it goes (or 400 m).
 * None: no path of the ground there (as the tiles show their ground now: one taken away is not found again).
 * `world`: the roads (a strip on a road is the road's; null: not asked).
 */
std::optional<BakedPath> bakedPathAt(const TileManager& tiles, World* world, double x, double z);

/** The path as a thing (kind 'path'), met at (x, y, z). */
Thing pathThing(const BakedPath& path, double x, double y, double z);
/** … and back from a thing's ref. */
BakedPath pathOfRef(const patch::Ref& ref);

/** The tiles a path's ref reaches into. */
std::vector<std::string> pathTiles(const patch::Ref& ref);

/**
 * Is the triangle of a tile's ground with the middle (x, z) and the material `mat` one of the path a ref names?
 * (Its material, inside the strip – half its width and a little more beside the line, not beyond its ends.)
 */
bool inPathStrip(const patch::Ref& ref, double x, double z, int mat);

/** The middles (x, z, as TileManager::mask is asked with them) of the triangles of a tile's own ground that these paths' refs take away. */
std::vector<std::array<double, 2>> pathTrianglesGone(const LoadedTile& tile, const std::vector<patch::Ref>& paths);

/** The ground's material as a road's surface (SURF_*) and its pavements' material (GM_*), for a footway of that material. */
int surfaceOfGround(int material);

/**
 * The members of a footway's record (lane A's `addRoad` kind `footway`) for a width in all (m) and a ground material:
 * the strip in its middle and the two pavements level with it share the width, both of that material.
 */
Json footpathMembers(double width, int material);

/** Is a road one of the footways the editor makes (closed to everything that drives, its pavements level with it)? */
bool isFootpath(const Edge& e);
/** … its width in all and its material (that of its pavements) */
double footpathWidth(const Edge& e);
int footpathMaterial(const Edge& e);

/**
 * The outline of a stroke (x, z, … as the finger went) made `width` metres wide – both sides of it and round ends,
 * without the loops a tight bend would make on its inner side.  Fewer than three corners: none.
 */
std::vector<double> strokeOutline(const std::vector<double>& stroke, double width);

}  // namespace fs::ed
