// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Collision (docs/EDITOR.md 5.8 "Collision", slice B3; lane F): what the vehicles, the traffic and the people on foot
 * do not go through, as the editor shows and changes it.
 *
 * What collides in a tile is made by the game when the tile comes (Game::onTile → the SceneryCollider): the
 * outlines of the buildings (`collPts` / `collCnt`), the walls (`collSeg`: fences, guard rails, the outlines of the
 * parked cars), a post for every sign, lamp, bollard, bench …, a trunk for every tree.  A patch changes that by
 *
 *  - the switch "col" of a thing – `{"op":"set","t":<its ref>,"v":{"col":0},"was":{"col":1}}` – for signs, the small
 *    things, trees, parked cars, buildings and the tile's walls (a wall's ref: `{"k":"wall","tile","n":<its place in
 *    collSeg>,"at":[its middle],"len":<its length>}`, found again by its middle and length after a rebuild);
 *  - shapes of its own (kind 'collider', patch/apply.h CollShape): an upright box or cylinder, on its own (an
 *    invisible barrier, a closed gate) or put round a thing (`of`) – moved, sized, turned, deleted like a thing.
 *
 * The applier keeps what the patches say per tile (PatchSet::collision); the functions here turn it into what the
 * collider takes, and into what the Collision layer draws and a tap selects.
 */
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/pick.h"
#include "patch/apply.h"
#include "render/tiles.h"
#include "sim/playerstate.h"

namespace fs::ed {

// --- what collides in a tile (Game::onTile) -----------------------------------------------------------------------

/** Has a thing of a tile's list no collision ('sign' | 'object' | 'tree' | 'parked', its `ed`)? */
bool collisionOff(const patch::PatchSet* set, const std::string& tile, const std::string& kind, int32_t ed);
/**
 * The walls of a tile (x1, z1, x2, z2, y per wall – what the game made of `collSeg`) without those a patch switched
 * off: found in the tile's own `collSeg` by the ref, and taken out of `walls` where one of the same place is.  False:
 * none is switched off (`out` untouched).
 */
bool wallsWithCollision(const patch::PatchSet& set, LoadedTile& tile, const std::vector<float>& walls, std::vector<float>& out);
/** The patches' shapes of a tile for the collider: a box's four sides as walls (x1, z1, x2, z2, y), a cylinder as a post (x, y, z, r). */
void shapePrims(const patch::TileCollision& c, std::vector<float>& walls, std::vector<double>& posts);
/**
 * (2.6, lane s) … with their heights, as the collider takes them (sim/collision.h CollisionSource::tallWalls, tallPosts):
 * x1, z1, x2, z2, y0, y1 per side of a box and x, z, r, y0, y1 per cylinder – y0 the shape's foot (its ground and its
 * `up`), y1 its top (y0 + h).  What does not reach into that goes past: a car under a beam, somebody on foot too.
 */
void shapeTall(const patch::TileCollision& c, std::vector<double>& walls, std::vector<double>& posts);
/** … the same shapes as the traffic sees what stands in its way: standing, for good (PlayerState::parked) – not those the cars go under (their foot 2.5 m and more above the ground) */
std::vector<PlayerState> shapeBlocks(const patch::TileCollision& c);
/** The buildings of a tile a patch switched collision off for: their outlines' places in the tile's list, and new ones by their names. */
struct BuildingsOff {
  std::vector<size_t> rings;
  std::vector<std::string> made;
  bool empty() const { return rings.empty() && made.empty(); }
};
BuildingsOff buildingsWithoutCollision(const patch::PatchSet& set, const LoadedTile& tile);
/** The report of the operations on the collisions of a tile's buildings and walls: applied, or orphaned (no such one). */
void reportCollision(patch::PatchSet& set, LoadedTile& tile);

// --- the things of the editor ----------------------------------------------------------------------------------

/** A shape of a tile as a Thing of kind 'collider' (its ref: the patch's name for it, its place, its tile). */
Thing shapeThing(const patch::CollShape& s, const std::string& tile);
/** A wall of a tile's `collSeg` (its place in it) as a Thing of kind 'wall'. */
Thing wallThing(LoadedTile& tile, size_t i, const patch::PatchSet* set);
/** The place in a tile's `collSeg` of the wall a ref names (-1: none). */
long findWall(LoadedTile& tile, const patch::Ref& ref, bool sameBuild);
/** A shape or a wall a ref names as it is now (pick.h findThing asks this for 'collider' and 'wall'). */
std::optional<Thing> findCollision(const patch::Ref& ref, const PickWorld& w);
/** Does it have a switch of its own (a placed thing, a building, a wall)? */
bool switchable(const Thing& t);
/** Does it collide now (a shape always)? */
bool hasCollision(const PickWorld& w, const Thing& t);

/** Collision on or off for all of them that have a switch and are not so already – one step (false: nothing to do). */
bool setCollision(Editor& ed, const std::vector<Thing>& things, bool on);
/** The box or cylinder that stands round a thing as it is (a post, a trunk, a bench, a car, a building's outline): its size and place. */
patch::CollShape shapeRound(const Thing& t, const PickWorld& w);
// --- 2.6, lane s: a thing's own collision as a shape one can change (the user's request 12) ---
/**
 * How a thing collides as it stands: the shapes a patch put round it (`of` names it) if there are any, else the one
 * the game makes for it – a post, a trunk, a car's box, a building's outline as a box, a model's bounds (shapeRound).
 * `own`: it is the game's (nothing of it can be changed until "Edit collision" makes a shape of it).
 */
struct ThingCollision {
  std::vector<patch::CollShape> shapes;
  bool own = true;
  /** it does not collide at all (switched off, no shape round it) */
  bool none = false;
};
ThingCollision collisionOf(const PickWorld& w, const Thing& t);
/** The shapes put round a thing, as Things of kind 'collider' (the tiles near it are searched). */
std::vector<Thing> shapesOf(const PickWorld& w, const Thing& t);
/**
 * "Edit collision": the shape of a thing in hand.  One is put round it if there is none – as it collides now (a
 * model: its bounds) –, and the thing's own collision is switched off in the same step, so that one obstacle stands
 * there, not two; the Collision layer is shown and the shape selected.  False: the thing has no place.
 */
bool editCollision(Editor& ed, const Thing& t);
/** Another shape for the thing a shape was put round (beside it, of its size) – one step, selected afterwards. */
bool addShapeBeside(Editor& ed, const Thing& shape);
// --- 2.6, lane s: end ---

/** A shape put into the world (`s.p` is made) – one step; it is selected afterwards.  False: no place. */
bool addShape(Editor& ed, patch::CollShape s);
/** A shape's members changed (x, z, yaw, w, l, h, shape) – into another tile as del + add; one step. */
bool changeShape(Editor& ed, const Thing& shape, const Json& members, const std::string& label = "ed.step.collision");
bool removeShape(Editor& ed, const Thing& shape);

// --- what the Collision layer shows --------------------------------------------------------------------------

/** A line of the Collision layer: a ring, a wall, a post's circle, a shape's outline (x, z, …). */
struct CollDraw {
  std::vector<double> xz;
  bool closed = true;
  /** switched off (drawn dashed) */
  bool off = false;
  /** 'building' | 'wall' | 'post' | 'shape' */
  std::string kind;
  /** a patch's shape (drawn in its own colour) */
  bool own = false;
};
/** What collides within `radius` of a place – the nearest first, at most `max` lines; also what is switched off. */
std::vector<CollDraw> collisionNear(const PickWorld& w, double x, double z, double radius, size_t max = 400);
/** The shape (inside it, or within `reach` of its outline) or wall (within `reach`) at a place – a shape first. */
std::optional<Thing> collisionAt(const PickWorld& w, double x, double z, double reach);
/** The four corners of a box (x, z, …), or a cylinder's circle (16 corners). */
std::vector<double> shapeOutline(const patch::CollShape& s);

}  // namespace fs::ed
