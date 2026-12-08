// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The wall view (docs/EDITOR.md 5.8 "Facade", slice B2, 2.4.0): one wall of the selected building seen flat, in
 * metres – its storeys, the roof's line above its eaves, every window, door, balcony and shop front as the building
 * will have them (editor/tools/building.h `wallLayout`, the same code that makes them) – and the changes made on it:
 *
 *  - a tap puts a window, a door, a balcony (on the storey tapped) or a shop front where it was tapped, or takes away
 *    what lies there ("erase");
 *  - the windows by rule of this wall: how many columns (none: a blank wall), which storeys have them, their size;
 *  - the steps up to its doors; the wall back as the building's rule makes it.
 *
 * Each change is one step: a `set` of the building's member `fw` (and of `door`, `balc`, `shop` where what is taken
 * away is the building's one door, balcony or shop front) – undone and redone as one, kept in the patch, applied by
 * every game that loads it as any other change of the building (`remadeBuildings`).
 */
#pragma once

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "editor/tools/building.h"

namespace fs::ed {

class Editor;

/** what the wall view shows of one wall of the selected building */
struct WallView {
  /** the wall (its first corner's place in the outline) and how many walls there are */
  size_t wall = 0;
  size_t walls = 0;
  /** its length, its height to the eaves (m) */
  double length = 0;
  double height = 0;
  /** the roof's line above the eaves along it: (u in metres, the height above the eaves) – a gable, a pent roof's high wall */
  std::vector<std::array<double, 2>> top;
  /** its details as the building has them */
  WallLayout layout;
  /** what the wall says of its own */
  WallFacade facade;
  /** it stands against another building (a party wall: blank, whatever it says) */
  bool party = false;
  /** the windows' rule that holds on it (its own or the building's) */
  std::array<double, 4> win{};
  /** the colour of the wall ("#rrggbb") */
  std::string colour;
};

/** The wall view of a wall of the selected building (none: no building is selected, or there is no such wall). */
std::optional<WallView> wallView(const Editor& ed, size_t wall);

/** The wall of the selected building nearest a place (-1: none is selected). */
long wallAt(const Editor& ed, double x, double z);

/**
 * A tap on the wall view at (u, v) – metres along the wall from its first corner and up from its foot: `what` is
 * 'window' (one of its own, as large as the wall's windows by rule, its middle there), 'door' (1.0 × 2.1 m, the
 * wall's steps), 'balcony' (on the storey tapped – not the ground storey), 'shop' (4 m × 2.6 m) or 'erase' (what lies
 * there goes: a window, door, balcony or shop front the wall or the building has; a window by rule cannot be taken
 * alone – fewer columns or storeys do that).  One step; false: nothing changed (it did not fit, nothing was there).
 */
bool tapWall(Editor& ed, size_t wall, const std::string& what, double u, double v);

/** The wall's own facade changed by `edit` (false from it: nothing to change) – one step. */
bool changeWall(Editor& ed, size_t wall, const std::function<bool(WallFacade&, const BuildingSpec&)>& edit);

/** the columns of windows by rule on the wall (-1: as many as fit, 0: none) */
bool setWallColumns(Editor& ed, size_t wall, int cols);
/** the storeys that have windows by rule: from `first` (0 the ground storey) to `last` (-1: up to the eaves) */
bool setWallRows(Editor& ed, size_t wall, int first, int last);
/** the wall's windows' size by rule: width, height, sill, gap (none: the building's) */
bool setWallWindows(Editor& ed, size_t wall, const std::optional<std::array<double, 4>>& win);
/** the steps up to the wall's doors (0 … 6) */
bool setWallSteps(Editor& ed, size_t wall, int steps);
/** the wall as the building's rule makes it: what it says of its own goes, and the building's one door, balcony and shop front on it */
bool clearWall(Editor& ed, size_t wall);

}  // namespace fs::ed
