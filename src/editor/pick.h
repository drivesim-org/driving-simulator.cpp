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

/** How far a ray passes from an upright post (from its foot up by `height`), and how far along the ray that is. */
double rayPostDistance(const Vector3& origin, const Vector3& dir, double x, double y, double z, double height, double& along);

}  // namespace fs::ed
