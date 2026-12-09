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
 *   wt, rt (B4) an imported picture on the walls / on the roof (an asset's id, patch/assets.h; none: the map's look)
 *   tm     (B4) how many metres of wall or roof one picture covers
 *   ov     (2.4.0) how far the eaves reach out over the walls (m; none: 0, as the map's)
 *   fw     (B2, 2.4.0) the facade wall by wall: {"<wall>": {"win": [w, h, sill, gap], "cols": n, "rows": [first, last],
 *          "one": [[u, v, w, h] …], "doors": [[u, w, h, steps] …], "balc": [[u, storey, w, depth] …],
 *          "shops": [[u, w, h] …], (2.6.0) "blank": [[u0, v0, u1, v1] …]}} – a wall is named by its first corner's place in `p`, u is the middle along it
 *          from that corner, v up from its foot (WallFacade); (2.6.0) what the wall is made of: "st", "wc", "wt" of its
 *          own, "bands": {"plinth" | "ground" | "upper" | "gable": {"st", "wc", "wt"}} (the plinth's also "h"), and
 *          "split": [u, {"st", "wc", "wt"}] – what the wall is made of beyond a line u metres along it (WallMaterial)
 *   keep   (2.6.0) 1: the building is the map's own – its measured walls and roof as the tile has them, moved, turned
 *          and made larger or higher with its outline (editor/tools/building_keep.h); what is added to it – details,
 *          materials, pictures – is put on those walls.  None: made anew from the members above (the map's extrusion)
 *
 * `roof` is one of editor/tools/building_roof.h `roofForms()`: the map's flat, gable and hip roofs, and half-hipped,
 * pent, mansard and pyramid roofs; `dir` 2 and 3 are a pent roof's two ways with its high side across.
 *
 * What a building is before any `set` names a member is measured from the baked triangles of its
 * outline (`measureBuilding`); the editor writes every member with the first change, so a patch says
 * the whole building and does not depend on the measuring.  The `set`s of all patches in use apply in
 * their order, member by member.
 */
#pragma once

#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <memory>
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

/**
 * (B2, 2.4.0) One wall's facade as it is drawn in the wall view – what the building's rule (`win`) and its one door,
 * balcony and shop front (`door`, `balc`, `shop`) do not say: windows by a rule of this wall's own, how many columns
 * and which storeys have them, windows of their own, more doors (with steps), balconies storey by storey, shop
 * fronts.  Places are in wall metres: u the middle along the wall from its first corner, v up from its foot.
 */
/**
 * (2.6.0) What a wall – or a part of one – is made of, where that is not what lies under it (the building's `st`, `wc`,
 * `wt`; then the wall's own; then, beyond a split, that part's; then the storey band's).
 */
struct WallMaterial {
  /** the style (BS: 0 house … 6 brick; -1: as under it) */
  int st = -1;
  /** the colour ("#rrggbb"; '': as under it) */
  std::string wc;
  /** an imported picture (an asset's id; "-": none here, though there is one under it; '': as under it) */
  std::string wt;
  bool empty() const { return st < 0 && wc.empty() && wt.empty(); }
  bool operator==(const WallMaterial& o) const { return st == o.st && wc == o.wc && wt == o.wt; }
};

/** (2.6.0) the storey bands of a wall, from its foot up */
enum WallBand : size_t { BAND_PLINTH = 0, BAND_GROUND = 1, BAND_UPPER = 2, BAND_GABLE = 3, BAND_COUNT = 4 };
/** their names in a record: "plinth", "ground", "upper", "gable" */
const char* wallBandName(size_t band);

struct WallFacade {
  /** windows by rule on this wall: width, height, sill, gap (none: the building's) */
  std::optional<std::array<double, 4>> win;
  /** columns of windows (-1: as many as fit by the gap; 0: none – a blank wall) */
  int cols = -1;
  /** the storeys that have windows: the first (0 the ground storey) and the last (-1: up to the eaves) */
  int from = 0;
  int to = -1;
  /** windows of their own: u, v (the sill above the foot), width, height */
  std::vector<std::array<double, 4>> one;
  /** doors: u, width, height, steps (0 … 6) */
  std::vector<std::array<double, 4>> doors;
  /** balconies: u, storey (1 …), width, depth */
  std::vector<std::array<double, 4>> balc;
  /** shop fronts on the ground storey: u, width, height */
  std::vector<std::array<double, 3>> shops;
  /**
   * (2.6.0) rectangles of the wall that stay plain: u0, v0, u1, v1 – no window by rule and none of the map's own is
   * drawn where one overlaps it (a model attached to the wall stands there: facade.h `blankFacadeOp`)
   */
  std::vector<std::array<double, 4>> blank;
  // --- 2.6.0: what it is made of ---
  /** the wall's own material */
  WallMaterial mat;
  /** per storey band (WallBand): the plinth (its foot, `plinth` metres high), the ground storey, the storeys above, the gable above the eaves */
  std::array<WallMaterial, 4> band;
  double plinth = 0.5;
  /** a line up the wall, metres from its first corner (-1: none), and what the wall is made of beyond it */
  double split = -1;
  WallMaterial beyond;
  /** does it say what it is made of? */
  bool painted() const {
    for (const WallMaterial& b : band)
      if (!b.empty()) return true;
    return !mat.empty() || (split >= 0 && !beyond.empty());
  }
  bool empty() const { return !win && cols < 0 && from == 0 && to < 0 && one.empty() && doors.empty() && balc.empty() && shops.empty() && blank.empty() && !painted(); }
  /** does it have anything drawn as geometry (then the shader's window grid is not drawn on the building) */
  bool detailed() const { return win || cols >= 0 || from != 0 || to >= 0 || !one.empty() || !doors.empty() || !balc.empty() || !shops.empty() || !blank.empty(); }
};

/**
 * (2.6.0) What the walls of a kept building are in the map, wall by wall of its outline – read from the tile's own
 * mesh when the building is looked at or drawn (never part of a record).
 */
struct KeptWalls {
  /** the wall's foot above the building's (the lowest ground at its corners) – on a slope the walls stand at different heights */
  std::vector<double> foot;
  /** it has measured details of the map's (its real windows and doors as geometry) */
  std::vector<char> measured;
  /** the windows the map's shader draws on it (u0, v0, u1, v1 in wall metres): what is added to the wall lies among them */
  std::vector<std::vector<std::array<double, 4>>> windows;
};

struct BuildingSpec {
  /** the outline: x, z, … counter-clockwise */
  std::vector<double> p;
  double h = 6;
  double r = 0;
  /** 'flat' | 'gable' | 'hip' | 'halfhip' | 'pent' | 'mansard' | 'pyramid' (building_roof.h) */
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
  /** (B2) a shop front on the ground storey of a wall: the wall, the middle along it, its width, its height (the windows of that storey there give way) */
  std::optional<std::array<double, 4>> shop;
  // --- B4: imported pictures (patch/assets.h): on the walls, on the roof ('' none) and how many metres one covers ---
  std::string wt;
  std::string rt;
  double tm = 3;
  // --- 2.4.0 ---
  /** the eaves out over the walls (m) */
  double ov = 0;
  /** (B2) the facade wall by wall (by the wall's first corner's place in `p`) */
  std::map<size_t, WallFacade> fw;
  // --- 2.6.0 ---
  /** the map's own building kept: its walls and roof as the tile has them (building_keep.h) */
  bool keep = false;
  /** (kept; not recorded) what its walls are in the map */
  std::shared_ptr<const KeptWalls> kept;
  /** (not recorded) per wall the stretches along it where another building stands against it: u0, u1 in wall metres – blank there */
  std::map<size_t, std::vector<std::array<double, 2>>> against;
  /** does the facade have geometry of its own (then the shader draws no window grid on its walls) */
  bool detailed() const {
    bool any = win || door || balc || shop;
    for (const auto& w : fw) any = any || w.second.detailed();
    return any;
  }
  /** (2.6.0) does a wall have geometry of its own – a kept building's walls are each by themselves */
  bool detailedWall(size_t wall) const {
    const size_t n = p.size() / 2;
    const auto here = [&](const std::optional<std::array<double, 4>>& q) { return q && n && static_cast<size_t>(std::max(0.0, q->at(0))) % n == wall; };
    if (win || here(door) || here(balc) || here(shop)) return true;
    const auto it = fw.find(wall);
    return it != fw.end() && it->second.detailed();
  }
  /** (2.6.0) is anything of it painted wall by wall? */
  bool painted() const {
    for (const auto& w : fw)
      if (w.second.painted()) return true;
    return false;
  }
};

/** (2.6.0) a wall's height to the eaves from its own foot (a kept building's walls on a slope; else the building's `h`) */
double wallHeight(const BuildingSpec& spec, size_t wall);
/** (2.6.0) what a place of a wall is made of: u along it, `band` the storey band there – style, colour, picture ('' none) */
WallMaterial wallMaterialAt(const BuildingSpec& spec, size_t wall, double u, size_t band);
/** (2.6.0) the storey band of a height above a wall's foot (`H` its height to the eaves) */
size_t wallBandAt(const WallFacade* f, double v, double H);
/** (2.6.0) the windows the map's shader draws on a wall of that style, length and height (u0, v0, u1, v1; none: the style has none) */
std::vector<std::array<double, 4>> shaderWindows(int style, double L, double H);

/** the windows a facade has by rule when it has none said but a door or a balcony: 1.1 × 1.3 m, sill 0.9 m, 1.4 m apart */
std::array<double, 4> defaultWindows();

/**
 * The details of one wall of a building made anew, as the measured details of the map's walls are said
 * (gen::ObservedWall: u along the wall from its first corner, v up from its foot): windows by rule in whole columns
 * centred on the wall, on every storey (2.9 m) below the eaves, none where the door or a balcony's door is – none
 * overlaps another or is cut by the wall's ends or the eaves; the door, raised by its steps; the balconies.
 */
gen::ObservedWall wallDetails(const BuildingSpec& spec, size_t wall, double length, double height);

/** (B2) a wall's details laid out, and what each is: which item of the spec it comes from (for the wall view's taps) */
struct WallLayout {
  gen::ObservedWall w;
  /** per door of `w.doors`: its steps, and where it comes from: 'door' (the building's), 'doors:<i>' (the wall's), 'balc' (a balcony's door) */
  std::vector<int> steps;
  std::vector<std::string> doorFrom;
  /** per window: '' by rule (the grid), 'one:<i>' one of the wall's own */
  std::vector<std::string> winFrom;
  /** per balcony: 'balc' (the building's) or 'balc:<i>' */
  std::vector<std::string> balcFrom;
  /** per shop front: 'shop' or 'shops:<i>' */
  std::vector<std::string> shopFrom;
  /** the storeys below the eaves */
  int storeys = 1;
};
WallLayout wallLayout(const BuildingSpec& spec, size_t wall, double length, double height);

/**
 * The walls of an outline that stand against another building (a terraced house's party walls): wall i (from corner i
 * to i + 1) lies along the outline of one of `others` for most of its length.  Such a wall has no windows, no door,
 * no balcony – what stands against it would hide them, and above a lower neighbour a party wall is blank.
 */
std::vector<bool> partyWalls(const std::vector<double>& p, const std::vector<std::vector<double>>& others);
/** (2.6.0) `others` without the building's own outline (as it is, as the map lists it unsimplified, or as a neighbouring tile lists it again) */
void dropOwnOutline(std::vector<std::vector<double>>& others, const std::vector<double>& p);
/**
 * (2.6.0) … and where along each wall the other buildings stand against it: per wall the stretches (u0, u1 in metres
 * from its first corner), joined where they touch.  A wall is blank only there; beside its neighbour – a longer wall, a
 * house set back – it has its windows.
 */
std::map<size_t, std::vector<std::array<double, 2>>> wallsAgainst(const std::vector<double>& p, const std::vector<std::vector<double>>& others);

/**
 * An outline cut back where it reaches into other buildings (`others`): the part inside each of them is cut off along
 * the side of that building that leaves the most of it – a house moved or made larger against its neighbour ends at
 * the neighbour's wall instead of standing in it.  Empty: less than half of it would be left.
 */
std::vector<double> clipToNeighbours(const std::vector<double>& p, const std::vector<std::vector<double>>& others);

/** (2.6.0) the steps up to the doors of a laid-out wall that have any, into a mesh of details (A → B the wall's foot, `base` its height) */
void emitWallSteps(gen::MeshAcc& fdet, const WallLayout& lay, const gen::XZ& A, const gen::XZ& B, double base);

/** (B2) one wall's facade from its record in `fw`, and back (only what is not the default) */
WallFacade wallFacadeOf(const Json& record);
Json wallFacadeRecord(const WallFacade& f);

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
bool makeBuilding(const BuildingSpec& spec, const std::function<double(double x, double z)>& ground, gen::BldgTileSet& ts, const std::vector<std::vector<double>>& others = {});

/** the place in a tile's list of a building a patch added (it has no outline of the map's) */
inline constexpr size_t NEW_BUILDING = static_cast<size_t>(-1);

/** A building of a tile that the patches in use make anew – one of the map's changed, or a new one a patch adds. */
struct Remade {
  /** its outline's place in the tile's list (NEW_BUILDING: a new one) */
  size_t ring = 0;
  BuildingSpec spec;
  /** a new one: the name the patch gives it ("<patch id>:<the add's id>") */
  std::string made;
  bool fresh() const { return ring == NEW_BUILDING; }
};
/**
 * The buildings of a tile that `set`s of the patches in use change, each with what it is now.  `report`: the
 * operations' reports are written (applied, or orphaned when there is no such building).
 */
std::vector<Remade> remadeBuildings(patch::PatchSet& set, const LoadedTile& tile, bool report = false);
std::vector<Remade> remadeBuildings(const patch::PatchSet& set, const LoadedTile& tile);
/** … without those of the map that an operation in use hides or deletes (what stands in the world now) */
std::vector<Remade> standingRemade(const patch::PatchSet& set, const LoadedTile& tile);

/**
 * The outlines of the buildings that stand near a place now (within `reach` of the box x0 … x1, z0 … z1), in the
 * loaded tiles: the map's that are not changed, hidden or deleted, and those made anew or added – without the one
 * `self` names (a ref; empty: none left out).
 */
std::vector<std::vector<double>> standingOutlines(const TileManager& tiles, const patch::PatchSet& set, double x0, double z0, double x1, double z1, const patch::Ref& self);

/** A building a patch added, as a Thing of kind 'building' (its ref: `p` the patch's name for it, the tile that lists it, its middle) */
Thing newBuildingThing(const LoadedTile& tile, const Remade& m, double y);
/** A building made anew (of the map's, or a new one) as a Thing, at its middle now. */
Thing remadeThing(const LoadedTile& tile, const Remade& m, double y);
/**
 * The tile's overlay of buildings made anew: these (none: the overlay goes).  `ground`: the terrain (null: the
 * tile's own heights).  `set`: the patches in use – a wall that stands against another building is blank.
 */
void overlayRemade(TileManager& tiles, LoadedTile& tile, const std::vector<Remade>& remade, const std::function<double(double x, double z)>& ground = nullptr, const patch::PatchSet* set = nullptr);

/** The building made anew whose new outline holds a place – or lies within `reach` of it (-1: none). */
long remadeAt(const std::vector<Remade>& remade, double x, double z, double reach = 1.0);

// --- a new house (B1): its outline drawn by taps on the ground or on the picture from the air ---

/**
 * The outline of a new house from the places tapped (x, z, …): counter-clockwise, made plain; a corner whose two sides
 * are within 10° of a right angle is put at the right angle; three corners with a right angle between them are a
 * rectangle (the fourth corner added).  Empty: not an outline (fewer than three corners, crossing itself, under 4 m²).
 */
std::vector<double> houseOutline(const std::vector<double>& taps);
/** Where the next tap of an outline goes: at the right angle to the last side if it is within 10° of it (x, z). */
std::array<double, 2> snapCorner(const std::vector<double>& taps, double x, double z);
/**
 * A new house on that outline: so many storeys, the roof's form ('flat' | 'gable' | 'hip'; pitched only on four
 * corners), the walls and the roof in the colours the map's build gives a house there.  One step; the house is
 * selected.  False: no outline, its tile is not loaded, or it would stand inside other buildings.
 */
bool addBuilding(Editor& ed, const std::vector<double>& outline, int storeys, const std::string& roof);

// --- the editor's changes of a building (each one step; false: nothing to change, or it cannot be) ---

/** (2.6.0) What a building is now, by its ref (none: no such building in a loaded tile). */
std::optional<BuildingSpec> buildingOf(const Editor& ed, const patch::Ref& building);
/**
 * (2.6.0) The `set` that gives a building – selected or not – those members, for a step of the caller's own (the first
 * change of a building of the map writes all of them and `keep`).  None: nothing of it would change.
 */
std::optional<patch::Op> buildingChangeOp(const Editor& ed, const patch::Ref& building, const Json& members);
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
/** along which side of the outline the ridge runs now: 0 its first, 1 its second; a pent roof 0 … 3 (-1: no ridge – flat, a pyramid) */
int ridgeAxisOf(const BuildingSpec& spec);
/**
 * The roof's form (building_roof.h `roofForms`); a pitched one gets a ridge as the map's build gives it if it has
 * none (no higher than the form allows: `roofLimit`).  False: the outline cannot have it (`roofFits`).
 */
bool setRoofForm(Editor& ed, const std::string& form);
/** the ridge turned to run along the other pair of sides (a pent roof: its high side a quarter round) */
bool turnRidge(Editor& ed);
/** (2.4.0) the eaves out over the walls: `ov` metres (0 … 1.5) */
bool setOverhang(Editor& ed, double ov);

// --- the facade (B1, item 4) ---
/** the wall of the outline nearest a place (its first corner's place) and how far along it the place is (m); false: no outline */
bool nearestWall(const BuildingSpec& spec, double x, double z, size_t& wall, double& u);
/** a door on the wall nearest a place, where it is along it (as wide and high as before, else 1.0 × 2.1 m) */
bool placeDoor(Editor& ed, double x, double z);
/** a balcony on every upper storey of the wall nearest a place (as before, else 2.5 m wide, 1.2 m deep) */
bool placeBalcony(Editor& ed, double x, double z);
/** (B2) a shop front on the ground storey of the wall nearest a place (as before, else 4 m wide, 2.6 m high) */
bool placeShop(Editor& ed, double x, double z);

// --- 2.6.0: the map's own building kept, and rows of houses ---
/** is the selected building one of the map's (not one a patch added)? */
bool mapBuilding(const Editor& ed);
/**
 * The selected building of the map as the map has it again in its shape: its measured outline, heights and roof
 * (`keep`), what was added to it – details, materials, pictures – stays.  False: it is so already, or it is a new one.
 */
bool keepBuilding(Editor& ed);
/**
 * A row of houses: `count` more of the selected house, wall to wall along the side `wall` of its outline faces (each a
 * new building with the house's whole record; the walls between them are party walls).  One step; false: no house, no
 * such wall, or the first of them would stand in another building.  At most 24.
 */
bool rowOfHouses(Editor& ed, size_t wall, int count);

/** storeys: the walls' height as the map's build gives it for so many (2.9 m each, 0.4 m more) */
double storeysHeight(int storeys);
int storeysOf(double h);

}  // namespace fs::ed
