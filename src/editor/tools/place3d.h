// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A thing's place in 3D, for the editor's tools (2.6, lane p – docs/EDITOR.md 5.8.1): its record read as the object
 * it is, the box it fills (patch/object3d.h, with the shapes of the game's own small things), and the operations
 * that give it another place – a `set`, or `del` + `add` where it goes into another tile – as attach.h, assist.h,
 * group.h and the inspector's "Position" box (ui/editor/position.h) all write them.
 */
#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/pick.h"
#include "patch/object3d.h"

namespace fs::ed {

/** A thing's record as the object it is (a thing of another kind: its place and yaw only). */
TileObject objectOf(const Thing& t);
/** The bounds of an object's shape in its own metres: its model's, or the shape of the game's own thing of its kind. */
std::array<double, 6> shapeBounds(const TileObject& o);
/**
 * The box a placed thing fills: an object (its model, lifted, tipped, sized), a sign's post, a tree's trunk, a
 * parked car.  None: it has no place of its own (a road, a building, the ground).
 */
std::optional<patch::ObjectBox> boxOf(const Thing& t);
/** … of a record that is not in the world yet (`kind`: 'object' | 'sign' | 'tree' | 'parked') */
std::optional<patch::ObjectBox> boxOf(const std::string& kind, const Json& record);

/**
 * The operations that give a placed thing other members of its place – x, z, yaw and, an object's, dy, pitch, roll,
 * s, sx, sy, sz, on, g (null: the member goes): one `set` – or, where x / z take it into another tile, `del` + `add`
 * (`after`: its ref then).  `y` (the ground there) follows a move.  Empty: nothing changes.
 */
std::vector<patch::Op> placeOps(Editor& ed, const Thing& t, const Json& members, patch::Ref* after = nullptr);

/** What the "Position" box shows a place relative to. */
enum class PlaceFrame {
  /** the map: x east, z south, the height as the map counts it (metres above sea level) */
  Map,
  /** the ground here: x, z as the map, the height above the ground the thing stands on */
  Ground,
  /** the wall it is fixed to: along the wall, up from its foot, off the wall */
  Wall,
  /** the thing selected before (or copied): the difference to it */
  Previous,
};

/** A place as the box shows it: three lengths (m) and the three angles (degrees) – what they mean depends on the frame. */
struct Place3d {
  /** Map / Ground: x, height, z.  Wall: along, up (to its lowest point), off.  Previous: dx, dy (the difference of the heights above the ground), dz. */
  std::array<double, 3> at{0, 0, 0};
  /** yaw, pitch, roll in degrees (yaw 0 … 360) */
  std::array<double, 3> turn{0, 0, 0};
  /** its size along its own x, y, z (1: as imported) */
  std::array<double, 3> size{1, 1, 1};
  /** the frame it is said in (Wall falls back to Ground when the thing is fixed to no wall; Previous to Map with none) */
  PlaceFrame frame = PlaceFrame::Map;
};
/** The selected thing's place in a frame (`previous`: the place it is compared with – x, height above ground, z). */
Place3d placeIn(const Editor& ed, const Thing& t, PlaceFrame frame, const std::optional<std::array<double, 3>>& previous = std::nullopt);
/**
 * One value of the selected thing's place set (`part` 0 … 2 of `at`, 3 … 5 of `turn`, 6 … 8 of `size`) to `value`, in a
 * frame – one step.  False: nothing changes, or the value cannot be (a size not above 0).
 */
bool setPlaceValue(Editor& ed, PlaceFrame frame, int part, double value, const std::optional<std::array<double, 3>>& previous = std::nullopt);

/** The selected thing's place copied (kept with the editor: `toolState["position.clip"]`); false: nothing selected that has one. */
bool copyPlace(Editor& ed);
/** … and given to the selected thing: `where` – its x, z and height; `turned` – its angles; `sized` – its size.  One step. */
bool pastePlace(Editor& ed, bool where = true, bool turned = true, bool sized = true);
bool hasPlaceCopy(const Editor& ed);

}  // namespace fs::ed
