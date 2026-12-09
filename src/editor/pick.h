// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What a ray into the world meets, for the editor (docs/EDITOR.md 4.3): not only where, but
 * which thing – a sign post, a lamp, a tree (found by simple shapes round the things of the
 * loaded tiles' lists), a road (the tile's surface, then World::surfaceAt), a building, the
 * ground – with the reference a patch names it by.
 */
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "patch/apply.h"
#include "render/tiles.h"
#include "world/world.h"

namespace fs::ed {

/** Something of the world as the editor holds it. */
struct Thing {
  /** 'sign' | 'object' | 'tree' | 'parked' | 'edge' | 'building' | 'ground' */
  std::string kind;
  /** how a patch names it (empty kind: it cannot be changed – a building, the ground, a sign the game put there itself) */
  patch::Ref ref;
  /** where it is (a road: where it was met) */
  double x = 0;
  double y = 0;
  double z = 0;
  /** its record now, by the map's own member names (what the inspector shows and `was` is taken from) */
  Json record;
  /** a few words for it: its top plate, its kind, the road's name */
  std::string label;
  /** a thing of a tile's list: the tile, and its `ed` there */
  std::string tile;
  int32_t ed = patch::ED_UNKNOWN;

  bool editable() const { return !ref.empty(); }
};

/** Which kinds may be met (the layers that are shown and not locked). */
struct PickFilter {
  bool signs = true;
  bool objects = true;
  bool trees = true;
  bool roads = true;
  bool buildings = true;
  /** (lane B) the parked cars */
  bool cars = true;
};

struct PickWorld {
  TileManager* tiles = nullptr;
  World* world = nullptr;
  const patch::PatchSet* patches = nullptr;
};

/** The first thing a ray (from `origin` along the unit vector `dir`) meets within `max` metres. */
std::optional<Thing> pickThing(const Vector3& origin, const Vector3& dir, const PickWorld& w, const PickFilter& filter = {}, double max = 2500);

/** The thing a ref names, as it is in the loaded tiles (or on the loaded roads) now – none: it is not there (any more). */
std::optional<Thing> findThing(const patch::Ref& ref, const PickWorld& w);

/** A sign, an object or a tree of a loaded tile as a Thing (`i`: its place in the tile's list now). */
Thing signThing(const LoadedTile& tile, size_t i, const patch::PatchSet* patches);
Thing objectThing(const LoadedTile& tile, size_t i, const patch::PatchSet* patches);
Thing treeThing(LoadedTile& tile, size_t i, const patch::PatchSet* patches);
/** (lane B) A parked car of a loaded tile as a Thing (kind 'parked'). */
Thing carThing(LoadedTile& tile, size_t i, const patch::PatchSet* patches);
/** A road as a Thing, met at (x, y, z). */
Thing edgeThing(const Edge& e, double x, double y, double z);

// --- 2.6 lane p: a wall of a building, met by a ray or named (docs/EDITOR.md 5.8.1 "Attach"; editor/tools/attach.cpp) ---
/** A place on a wall of a building. */
struct WallHit {
  /** the building (kind 'building'; its ref names it in a patch – of the map, made anew, or a patch's own) */
  Thing building;
  /** the wall: its first corner's place in the building's outline (counter-clockwise seen from above); how many walls the outline has */
  int wall = -1;
  int walls = 0;
  /** the wall's two ends (x, z), its length, its height to the eaves and the height (y) of its foot */
  double ax = 0, az = 0, bx = 0, bz = 0;
  double len = 0;
  double height = 0;
  double foot = 0;
  /** the place: metres along the wall from its first corner, and up from its foot */
  double u = 0;
  double v = 0;
  /** … in the world */
  double x = 0, y = 0, z = 0;
  /** the way the wall looks: out of the building, level (a unit vector) */
  double nx = 0, nz = 0;
  /** the storey the place is on (0 the ground storey) and a storey's height there (m) */
  int storey = 0;
  double storeyH = 2.9;
  /** the yaw of a thing that stands with its back to the wall (TileObject::yaw: its −z looks along the wall's normal) */
  double yaw = 0;
};
/** The wall a ray meets first (none: it meets no building, or one whose outline is not known). */
std::optional<WallHit> pickWall(const Vector3& origin, const Vector3& dir, const PickWorld& w, double max = 2500);
/** A place on wall `wall` of a building – `u` metres along it, `v` up from its foot (none: no such building or wall in the loaded tiles). */
std::optional<WallHit> wallPlace(const PickWorld& w, const patch::Ref& building, int wall, double u, double v);
/** The wall of a building nearest a place on the ground (x, z), at height y. */
std::optional<WallHit> wallNear(const PickWorld& w, const Thing& building, double x, double y, double z);
// --- 2.6 lane p: end ---

/** How far a ray passes from an upright post (from its foot up by `height`), and how far along the ray that is. */
double rayPostDistance(const Vector3& origin, const Vector3& dir, double x, double y, double z, double height, double& along);

}  // namespace fs::ed
