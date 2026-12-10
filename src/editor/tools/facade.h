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
  // --- 2.6.0 ---
  /** the building is the map's own, kept: the wall is the map's – its windows where the map draws them */
  bool kept = false;
  /** … and has measured details of the map's (they stay; what is put on the wall lies among them) */
  bool measured = false;
  /** where along it other buildings stand against it (u0, u1): blank there */
  std::vector<std::array<double, 2>> against;
  /** what each storey band (WallBand) is made of – at the wall's start, and beyond its line */
  std::array<WallMaterial, 4> look;
  std::array<WallMaterial, 4> lookBeyond;
};

// --- 2.6.x lane editor: windows after a house is resized ---
/** A window, door, balcony or shop front put on a wall by hand that no longer fits the wall (moved corners, a resize, a lower house). */
struct WallMisfit {
  size_t wall = 0;
  /** 'one' | 'doors' | 'balc' | 'shops' and its place in that list of the wall's facade */
  std::string what;
  size_t k = 0;
  /** it would fit when moved along the wall (else it is larger than the wall) */
  bool movable = false;
};
/** What of the facade's own does not fit its wall now (each wall's length and height as the building is). */
std::vector<WallMisfit> wallMisfits(const BuildingSpec& spec);
/**
 * The selected building's facade made to fit its walls again – one step: what is put on a wall by hand and sticks
 * out is moved along the wall (and down) until it fits; what cannot fit (`dropAll`: everything that does not fit) is
 * taken away.  False: everything fits.
 */
bool fitWalls(Editor& ed, bool dropAll = false);
// --- 2.6.x lane editor: end ---

/** The wall view of a wall of the selected building (none: no building is selected, or there is no such wall). */
std::optional<WallView> wallView(const Editor& ed, size_t wall);

/** The wall of the selected building nearest a place (-1: none is selected). */
long wallAt(const Editor& ed, double x, double z);

/**
 * A tap on the wall view at (u, v) – metres along the wall from its first corner and up from its foot: `what` is
 * 'window' (one of its own, as large as the wall's windows by rule, its middle there), 'door' (1.0 × 2.1 m, the
 * wall's steps), 'balcony' (on the storey tapped – not the ground storey), 'shop' (4 m × 2.6 m), (2.6.0) 'garage' (a
 * garage's door, 2.5 × 2.1 m), 'steps' (one more step up to the door nearest the place) or 'erase' (what lies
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

// --- 2.6.0: the wall plain where a model is attached to it (asked by lane p: `TileObject::on` {k: "wall", b, w, u, v}) ---

/**
 * A rectangle of a building's wall made plain – u0 … u1 metres along the wall from its first corner, v0 … v1 up from
 * its foot: the window by rule, or the map's own window or measured detail, that overlaps it is not drawn (a model
 * attached to the wall – a window, a door of the library – stands there).  The building need not be selected; a
 * building of the map stays kept (its roof and other walls untouched; only that wall's windows become geometry, where
 * the map draws them).  Returned is the `set` on the building, to be put into the caller's own step beside the
 * object's `add` / `set` / `del` – undone with it, applied by every game, baked as drawn.  None: no such building or
 * wall, the rectangle is there already / under 5 cm.  One such operation per building in a step (each is worked out
 * from the building as it is now).  `unblankFacadeOp` takes the rectangle away again (the same numbers, to 5 cm).
 */
std::optional<patch::Op> blankFacadeOp(const Editor& ed, const patch::Ref& building, size_t wall, double u0, double u1, double v0, double v1);
std::optional<patch::Op> unblankFacadeOp(const Editor& ed, const patch::Ref& building, size_t wall, double u0, double u1, double v0, double v1);
/** … as one step of its own */
bool blankFacadeAt(Editor& ed, const patch::Ref& building, size_t wall, double u0, double u1, double v0, double v1);

// --- 2.6.0: what a wall is made of (the user's request 11: "sometimes houses have different wall materials") ---

/** a part of a wall's facade by its name: 'wall' (the wall's own), 'plinth' | 'ground' | 'upper' | 'gable' (a storey band), 'beyond' (past its line) */
WallMaterial wallPart(const WallFacade& f, const std::string& part);
/**
 * A part of a wall painted: what `with` says – a style, a colour, a picture ("-": none here) – over what the part
 * said; the rest of it stays.  One step; false: nothing changes, no such part, or no line for 'beyond'.
 */
bool paintWall(Editor& ed, size_t wall, const std::string& part, const WallMaterial& with);
/** a part as what lies under it again ('' : the whole wall – its own, its bands, its line) */
bool clearWallPaint(Editor& ed, size_t wall, const std::string& part);
/** a line up the wall `u` metres from its first corner (kept half a metre off its ends): beyond it the wall is of another material; u < 0: no line */
bool splitWall(Editor& ed, size_t wall, double u);
/** how high the wall's plinth band is (0.1 … 2 m; only where the plinth is painted) */
bool setPlinth(Editor& ed, size_t wall, double h);
/** every other wall of the building made of what this wall is made of (its own, its bands, its line at the same share of the length) – one step */
bool paintAllWalls(Editor& ed, size_t wall);

}  // namespace fs::ed
