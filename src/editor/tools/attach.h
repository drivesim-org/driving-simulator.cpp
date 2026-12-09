// SPDX-License-Identifier: AGPL-3.0-only
/**
 * "Attach to" (2.6, lane p – docs/EDITOR.md 5.8.1; the user's request 2: windows, doors, balconies, steps that are
 * plain models): a model fixed to a wall of a building – turned to it, its back flush on it (the model's back face
 * by its bounds; `depth` off the wall, negative let into it), at a height above the wall's foot –, put on top of
 * another thing or on a roof, and put on the ground again.
 *
 * The object's record keeps both: where it is (x, z, dy, yaw – what every game draws) and what it is fixed to
 * (`on`: TileObject / ObjectAnchor).  When the building is moved, turned, resized or made higher – or the thing under
 * it moved –, the things fixed to it go with it in the same step (`followOps`, put into the editor by `installAttach`).
 */
#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/pick.h"
#include "editor/tools/building.h"

namespace fs::ed {

/** What a building a ref names is now (its outline, height, facade): as made anew by the patches, else measured from the map's. */
std::optional<BuildingSpec> buildingSpecOf(const PickWorld& w, const patch::Ref& ref);

/** What a place on a wall clings to. */
struct WallSnap {
  /** the storeys: their floors, and a window's sill above them (0.9 m) */
  bool storeys = true;
  /** the wall's window grid: the columns of its windows, and its middle */
  bool grid = true;
  /** the things already fixed to the wall: their middles and, side by side, their edges */
  bool others = true;
  /** how near (m) something has to be */
  double reach = 0.3;
};
/**
 * A place on a wall as the snapping puts it, for a thing `width` metres wide and `height` high whose lowest point goes
 * to `v`: it stays on the wall (not over its ends, not under its foot, not above the eaves where it fits under them).
 */
WallHit snapOnWall(const PickWorld& w, WallHit hit, double width, double height, const WallSnap& snap = {}, const patch::Ref& self = patch::Ref());

/**
 * The selected object is fixed to a wall at a place on it: turned to look out of the wall, its back `depth` metres off
 * it, its middle `at.u` along the wall, its lowest point `at.v` above the wall's foot.  One step.
 */
bool attachToWall(Editor& ed, const WallHit& at, double depth = 0);
/** The same with the place snapped first (`snapOnWall` with the object's own width and height). */
bool attachToWallSnapped(Editor& ed, const WallHit& at, double depth = 0, const WallSnap& snap = {});
/**
 * A model of the library put onto a wall at once (the library's "Put down" with a tap on a house): made, turned to
 * the wall and fixed to it as `attachToWallSnapped` does – one step of the session; selected afterwards.
 */
bool placeOnWall(Editor& ed, const std::string& asset, const WallHit& at, double size = 1, double depth = 0, const WallSnap& snap = {});
/**
 * Where an object would be if it were fixed to a wall there (`attachToWallSnapped` without the step): the object as
 * its record would be – for the ghost that is drawn while it is dragged.  None: it cannot be.
 */
std::optional<TileObject> previewOnWall(Editor& ed, const Thing& t, const WallHit& at, double depth = 0, const WallSnap& snap = {});
/** … and if it were put at (x, z), free of what it was fixed to: its record with that place and the ground there. */
TileObject previewAt(Editor& ed, const Thing& t, double x, double z);
/** A thing fixed to a wall moved on it: `du` metres along, `dv` up. */
bool slideOnWall(Editor& ed, double du, double dv);
/** … its back `depth` metres off the wall (negative: let into it). */
bool setWallDepth(Editor& ed, double depth);
/** The selected object put on top of another thing (where it is, if it is over it; else over its middle). */
bool attachOnTop(Editor& ed, const Thing& under);
/** … on the roof of a building at (x, z): on its eaves' height (a flat roof's top). */
bool attachToRoof(Editor& ed, const Thing& building, double x, double z);
/** The selected object stands free again; `toGround`: and on the ground (its height above it 0, not tipped). */
bool detach(Editor& ed, bool toGround = true);

/**
 * The part of its wall a thing fixed to a wall covers: u0, u1 metres along the wall from its first corner, v0, v1 up
 * from its foot (its width and height by its bounds).  None: it is fixed to no wall.
 */
std::optional<std::array<double, 4>> wallRectOf(const TileObject& o);
/**
 * A thing fixed to a wall is about to leave its place there (it is moved on the wall, taken off it, deleted): the
 * house's own window it hid is drawn again – lane b's `unblankFacadeOp`, put into the step that is made next
 * (`Editor::nextStep`).  Called by `Editor::place` and `Editor::remove`; nothing where nothing was hidden.
 */
void leavingWall(Editor& ed, const Thing& t);

/** The things fixed to a building or a thing (`on.b` names it). */
std::vector<Thing> attachedTo(const PickWorld& w, const patch::Ref& ref);

/**
 * The operations that take the things fixed to what `ops` changed along (a building's outline or height set; a
 * thing moved): none where nothing is fixed to them.
 */
std::vector<patch::Op> followOps(Editor& ed, const std::vector<patch::Op>& ops);
/** The editor's steps take the fixed things along from now on (Editor::followers). */
void installAttach(Editor& ed);

}  // namespace fs::ed
