// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Buildings made anew (docs/EDITOR.md 4.8 "buildings made anew", slice B1): a building of the map is baked
 * triangles (the tile's mesh "bldg"); one that is changed is taken out of the picture by the mask of its
 * outline (editor/tools/baked.h) and made anew by the map's own mesher (worldgen/buildings.h `extrude`)
 * as an overlay mesh of its tile – walls with their facade numbers, so the shader lays the windows out
 * anew to the walls' new lengths and heights (whole windows only, none cut or overlapping) – and its
 * new outline goes into the collisions in place of the old one.
 *
 * A change is a `set` on the building's ref (`{"k":"building","tile","n","at","len"}` – the outline of the
 * map, which stays the building's name however it is changed).  Its members:
 *
 *   p      the outline: x, z, … (world metres, counter-clockwise seen from above)
 *   h      the walls' height to the eaves (m)
 *   r      the ridge above the eaves (m; 0: a flat roof)
 *   roof   "flat" | "gable" | "hip"
 *   dir    the ridge along the outline's first side (0) or its second (1); -1 or none: along the longer
 *   st     the walls' style (BS: 0 house, 1 garage, 2 commercial, 3 public, 4 church, 5 plain, 6 brick)
 *   rs     the roof's style (8 tiles, 9 flat, 10 metal; none: by the roof)
 *   wc, rc the walls' and the roof's colour ("#rrggbb"; no rc: by the roof's style, as the map's build picks it)
 *
 * What a building is before any `set` names a member is measured from the baked triangles of its
 * outline (`measureBuilding`); the editor writes every member with the first change, so a patch says
 * the whole building and does not depend on the measuring.  The `set`s of all patches in use apply in
 * their order, member by member.
 */
#pragma once

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "editor/pick.h"
#include "editor/session.h"
#include "patch/apply.h"
#include "render/tiles.h"
#include "worldgen/buildings.h"

namespace fs::ed {

class Editor;

struct BuildingSpec {
  /** the outline: x, z, … counter-clockwise */
  std::vector<double> p;
  double h = 6;
  double r = 0;
  /** 'flat' | 'gable' | 'hip' */
  std::string roof = "flat";
  int dir = -1;
  int st = 0;
  /** -1: by the roof */
  int rs = -1;
  std::string wc = "#e9e1cf";
  /** '': by the roof's style */
  std::string rc;
  // --- the facade (B1, item 4): windows, a door, steps, balconies as geometry (worldgen/facadedetail.h) ---
  /** windows by rule on every wall: width, height, sill above each storey's floor, the gap between two (none: the shader's grid) */
  std::optional<std::array<double, 4>> win;
  /** a door: the wall (its first corner's place in `p`), the middle along it (m from that corner), width, height */
  std::optional<std::array<double, 4>> door;
  /** steps up to the door (0 … 6, 17 cm each) */
  int steps = 0;
  /** a balcony on every storey above the ground of a wall: the wall, the middle along it, width, depth */
  std::optional<std::array<double, 4>> balc;
  /** does the facade have geometry of its own (then the shader draws no window grid on its walls) */
  bool detailed() const { return win || door || balc; }
};

/** the windows a facade has by rule when it has none said but a door or a balcony: 1.1 × 1.3 m, sill 0.9 m, 1.4 m apart */
std::array<double, 4> defaultWindows();

/**
 * The details of one wall of a building made anew, as the measured details of the map's walls are said
 * (gen::ObservedWall: u along the wall from its first corner, v up from its foot): windows by rule in whole columns
 * centred on the wall, on every storey (2.9 m) below the eaves, none where the door or a balcony's door is – none
 * overlaps another or is cut by the wall's ends or the eaves; the door, raised by its steps; the balconies.
 */
gen::ObservedWall wallDetails(const BuildingSpec& spec, size_t wall, double length, double height);

/** The members of a record (a `set`'s `v`) over a spec: what the record says replaces what the spec had. */
void specMembers(BuildingSpec& spec, const Json& v);
/** The spec as a record – every member. */
Json specRecord(const BuildingSpec& spec);

/** An outline made plain: corners on a straight line between their neighbours and sides shorter than 0.3 m out; counter-clockwise. */
std::vector<double> plainRing(std::vector<double> ring);

/** The ground under a place of a loaded tile, from its own heights (NaN: outside it). */
double tileGroundAt(const LoadedTile& tile, double x, double z);

/** What a building of the map is: its outline (made plain) and what its baked triangles say of its height, roof and colours. */
BuildingSpec measureBuilding(const LoadedTile& tile, size_t ring);

/**
 * The building raised by the map's mesher (gen::extrude) into the tiles of `ts`: `ground` gives the terrain
 * under its corners (the lowest is its foot).  False: the outline is not one (fewer than three corners, no ground).
 */
bool makeBuilding(const BuildingSpec& spec, const std::function<double(double x, double z)>& ground, gen::BldgTileSet& ts);

/** A building of a tile that the patches in use make anew. */
struct Remade {
  /** its outline's place in the tile's list */
  size_t ring = 0;
  BuildingSpec spec;
};
/**
 * The buildings of a tile that `set`s of the patches in use change, each with what it is now.  `report`: the
 * operations' reports are written (applied, or orphaned when there is no such building).
 */
std::vector<Remade> remadeBuildings(patch::PatchSet& set, const LoadedTile& tile, bool report = false);
std::vector<Remade> remadeBuildings(const patch::PatchSet& set, const LoadedTile& tile);

/**
 * The tile's overlay of buildings made anew: these (none: the overlay goes).  `ground`: the terrain (null: the
 * tile's own heights).
 */
void overlayRemade(TileManager& tiles, LoadedTile& tile, const std::vector<Remade>& remade, const std::function<double(double x, double z)>& ground = nullptr);

/** The building made anew whose new outline holds a place – or lies within `reach` of it (-1: none). */
long remadeAt(const std::vector<Remade>& remade, double x, double z, double reach = 1.0);

// --- the editor's changes of a building (each one step; false: nothing to change, or it cannot be) ---

/** What the selected building is now (none: no building is selected, or its tile is not loaded). */
std::optional<BuildingSpec> buildingNow(const Editor& ed);
/** Members of the selected building set (the first change writes all of them). */
bool changeBuilding(Editor& ed, const Json& members, const std::string& label);
/** moved by (dx, dz) */
bool moveBuilding(Editor& ed, double dx, double dz);
/** turned round its middle (degrees, anticlockwise seen from above) */
bool turnBuilding(Editor& ed, double degrees);
/** made longer / wider by `by` metres along its long side (`across` false) or across it – the middle stays; no side shorter than 2 m */
bool resizeBuilding(Editor& ed, bool across, double by);
/** one corner of its outline moved to a place (x, z); false: the outline would cross itself */
bool moveCorner(Editor& ed, size_t corner, double x, double z);
// --- the roof (B1) ---
/** Can the outline have a pitched roof?  The map's mesher raises gable and hip roofs on four corners only. */
bool canPitch(const BuildingSpec& spec);
/** along which side of the outline the ridge runs now: 0 its first, 1 its second (-1: no ridge) */
int ridgeAxisOf(const BuildingSpec& spec);
/** the roof's form ('flat' | 'gable' | 'hip'); a pitched one gets a ridge as the map's build gives it if it has none */
bool setRoofForm(Editor& ed, const std::string& form);
/** the ridge turned to run along the other pair of sides */
bool turnRidge(Editor& ed);

// --- the facade (B1, item 4) ---
/** the wall of the outline nearest a place (its first corner's place) and how far along it the place is (m); false: no outline */
bool nearestWall(const BuildingSpec& spec, double x, double z, size_t& wall, double& u);
/** a door on the wall nearest a place, where it is along it (as wide and high as before, else 1.0 × 2.1 m) */
bool placeDoor(Editor& ed, double x, double z);
/** a balcony on every upper storey of the wall nearest a place (as before, else 2.5 m wide, 1.2 m deep) */
bool placeBalcony(Editor& ed, double x, double z);

/** storeys: the walls' height as the map's build gives it for so many (2.9 m each, 0.4 m more) */
double storeysHeight(int storeys);
int storeysOf(double h);

}  // namespace fs::ed
