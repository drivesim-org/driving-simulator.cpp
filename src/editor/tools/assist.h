// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Assisted placing (2.6, lane p – docs/EDITOR.md 5.8.1; the user's request 2, second half): a thing that is put down
 * or moved does not stand in another thing or in a wall, and keeps a distance to its neighbours that is set per
 * axis – X, Y (up) and Z in metres.  Where the place asked for is not free the nearest one that is, is taken
 * (`nextFreePlace`: rings round the place, a quarter metre apart).  Switched off ("free"), a thing stands exactly
 * where it is put, and `tooNear` still says what it touches (drawn red by the screen).
 *
 * What is in the way: the boxes of the other objects (their models as they stand – lifted, tipped, sized), sign posts,
 * tree trunks, parked cars (editor/tools/place3d.h `boxOf`), and the outlines of the buildings that stand now.  A
 * thing fixed to a wall or standing on another (`on`) is not asked: it is meant to touch.
 *
 * Also here: several things put in a line – aligned, or with equal gaps.
 */
#pragma once

#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/pick.h"

namespace fs::ed {

inline constexpr const char* ASSIST_KEY = "fahrsim2.editor.assist";

struct AssistSettings {
  /** on: a thing put down goes to the nearest free place; off ("free"): where it is put */
  bool on = true;
  /** the distance kept to the neighbours along x, y (up) and z (m; 0: they may touch) */
  double x = 0.5;
  double y = 0;
  double z = 0.5;
  /** buildings' walls count as neighbours too */
  bool walls = true;
  /** a model that is being put down and tapped onto a wall is fixed to it (editor/tools/attach.h `placeOnWall`) */
  bool stick = true;
  /** the house's own window behind a model that is fixed to its wall is not drawn (editor/tools/attach.h, lane b's `blankFacadeOp`) */
  bool blank = true;
  std::string toText() const;
  static AssistSettings fromText(const std::string& text);
};

/** The settings in use (kept with the editor: `toolState["assist"]`; the first time: as kept on the device, else the defaults). */
AssistSettings assistOf(const Editor& ed);
/** … set, and kept on the device. */
void setAssist(Editor& ed, const AssistSettings& s);

/** What stands in the way of a thing with this record (`self`: not itself) – the things, and whether a building's wall does. */
struct InTheWay {
  std::vector<Thing> things;
  bool wall = false;
  bool any() const { return wall || !things.empty(); }
};
InTheWay tooNear(const Editor& ed, const std::string& kind, const Json& record, const patch::Ref& self, const AssistSettings& s);

/**
 * The nearest place where a thing with this record keeps the clearances: the record's x and z are set to it.  False:
 * none within `within` metres (the record is left as it was).
 */
bool nextFreePlace(const Editor& ed, const std::string& kind, Json& record, const patch::Ref& self, const AssistSettings& s, double within = 12);

/** The editor asks from now on where a thing may stand (Editor::placeAssist) – objects only; with the settings in use at that moment. */
void installAssist(Editor& ed);

/** "Next free place": the selected thing goes to the nearest place that keeps the clearances (one step; false: it stands free already, or there is none). */
bool moveToFree(Editor& ed);

/**
 * Several things in a line (one step; false: fewer than two, or nothing moves):
 *  'x' | 'z'  – all get the x (the z) of the first one selected: a row along the map's other axis;
 *  'line'     – all onto the straight line from the first to the last, where they are nearest to it;
 *  'gaps'     – onto that line with equal gaps between their boxes (the first and the last stay);
 *  'height'   – all at the first one's height above the ground.
 */
bool alignThings(Editor& ed, const std::vector<Thing>& things, const std::string& how);

}  // namespace fs::ed
