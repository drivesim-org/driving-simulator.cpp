// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/buildings.ts @ v1.7.7 (+17: the map pipeline of the original's working tree)
/**
 * Buildings – the map build's mesher brought into the game (docs/EDITOR.md B1), so that a building
 * changed in the editor can be made anew the way the map's build makes it.
 *
 * Two ways a building is made, as in the original:
 *  - from a **model** (the official LoD2 models: every wall and roof polygon) – `addLod2Buildings`:
 *    walls with their facade numbers (u along the wall, v up it, the wall's length and its height to
 *    the eaves – the shader fits the rows and columns of windows to these), roof planes with their
 *    own axes, the footprints as collision rings, the measured details of walls (worldgen/facadedetail.h);
 *  - from a **footprint** raised to a height (OpenStreetMap outlines, buildings seen on the aerial
 *    pictures) – `extrude`: walls, and a gable or hip roof on a rectangle, else a flat lid.
 *
 * Translated: emit, styleFor, addLod2Buildings (with what was seen on site: colours, styles, roofs
 * made flat, models left out, measured walls), steepestRoofNy, flattenRoof, fallbackHeights, extrude,
 * ccw, probes, FootIndex, addOsmBuildings (with the buildings added from the aerial pictures), the
 * palettes.  Not translated: `lod2Units` (the reader of the pipeline's model files, which no game
 * has) and the readers of the observed lists (mapgen/observed.ts – here the lists are arguments).
 *
 * The names are the original's; everything lives in fs::gen.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "worldgen/facadedetail.h"
#include "worldgen/meshacc.h"

namespace fs::gen {

/** What a tile gets of the buildings (the original's TileData: bldg, fdet, bldgObs, collPts, collCnt). */
class BldgTile {
 public:
  const int ix;
  const int iz;
  /** buildings: style, r, g, b + (u, v, wallLength, wallHeight) */
  MeshAcc bldg{4, 4};
  /** the measured details of walls: r, g, b */
  MeshAcc fdet{3};
  /** the walls in `bldg` that have them: first corner, how many corners */
  std::vector<uint32_t> bldgObs;
  /** collision rings: flat x,z with per-ring vertex counts */
  std::vector<double> collPts;
  std::vector<uint32_t> collCnt;

  BldgTile(int ix_, int iz_) : ix(ix_), iz(iz_) {}
};

/** (the original's TileSet, for the buildings' part of a tile) */
class BldgTileSet {
 public:
  const double minX;
  const double minZ;
  const double size;
  const int nx;
  const int nz;
  /** in the order they were first asked for – as the original's Map */
  std::vector<std::unique_ptr<BldgTile>> tiles;

  BldgTileSet(double minX, double minZ, double maxX, double maxZ, double size);
  BldgTile& at(double x, double z);
  BldgTile* find(int ix, int iz);

 private:
  std::map<std::pair<int, int>, BldgTile*> byKey_;
};

struct Lod2Unit {
  std::string id;
  std::string fn;
  std::string roof;
  /** each: kind (0 wall, 1 roof, 2 footprint, 3 closure), then x, y, z of every corner */
  std::vector<std::vector<double>> polys;
};

struct BuildingStats {
  int lod2Units = 0;
  int osmFallback = 0;
  int triangles = 0;
  int footprints = 0;
};

/** what was seen on site of a model (mapgen/observed.ts Observed) */
struct Observed {
  std::optional<RGB> wall;
  std::optional<RGB> roof;
  /** the walls' face style instead of the one the building's use gives (BS) */
  std::optional<int> style;
  /** the roof is flat (the model's sloped roof is cut off at its eaves) */
  bool flat = false;
  /** where the flat roof lies between the model's eaves (0, the default) and its ridge (1) */
  std::optional<double> flatAt;
  /** the roof's face style (BS) */
  std::optional<int> roofStyle;
};

enum class RoofShape { flat, gable, hip };

/** a building seen on the aerial photographs that the models lack: its outline (world x, z), height and look */
struct ObservedAdd {
  std::string id;
  std::vector<XZ> pts;
  /** to the eaves (m) */
  double height = 0;
  RoofShape roof = RoofShape::flat;
  /** the ridge above the eaves (m; gable and hip roofs – without: by the building's width) */
  std::optional<double> ridge;
  std::optional<RGB> wall;
  std::optional<RGB> roofColour;
  std::optional<int> roofStyle;
};

struct ObservedEdits {
  std::vector<ObservedAdd> add;
  std::set<std::string> remove;
};

/** A building model's footprints and box (addLod2Buildings): where an OpenStreetMap footprint is not needed. */
struct Lod2Foot {
  double minX = 0, maxX = 0, minZ = 0, maxZ = 0;
  std::vector<std::vector<double>> rings;
};

/** (the original's arguments after `stats`, each with its default: nothing seen, nothing left out, everything fresh) */
struct Lod2Options {
  /** the measured details of walls: building id → its walls */
  const std::map<std::string, std::vector<ObservedWall>>* facades = nullptr;
  /** the models that are no longer there */
  const std::set<std::string>* remove = nullptr;
  /** is the model at (x, z) built as the map build does it now, or as the published map had it? */
  std::function<bool(double x, double z)> freshAt;
  /** what was seen on site (observed-buildings.json), and the list the published map was built with */
  const std::map<std::string, Observed>* observed = nullptr;
  const std::map<std::string, Observed>* published = nullptr;
};

/** (the models' polygons may be changed: a roof seen flat is cut off at the eaves) */
std::vector<Lod2Foot> addLod2Buildings(std::vector<Lod2Unit>& units, BldgTileSet& ts, BuildingStats& stats, const Lod2Options& options = {});

/**
 * Make a model's roof flat: every point from its eaves (the lowest point of
 * its roof planes) up is put at one height – `at` of the way from the eaves
 * (0) to the ridge (1).  The roof planes become one flat roof, the walls end
 * there (gables shrink to nothing).
 */
void flattenRoof(std::vector<std::vector<double>>& polys, double at = 0);

/** How a footprint is raised (extrude). */
struct Extrusion {
  double base = 0;
  /** to the eaves (m) */
  double wall = 0;
  /** ridge above the eaves (m; 0: flat) */
  double ridge = 0;
  RoofShape roof = RoofShape::flat;
  int style = 0;
  RGB wallCol{0, 0, 0};
  /** the roof's colour and face style (none: by the roof and the style) */
  std::optional<RGB> roofCol;
  std::optional<int> roofStyle;
  double seed = 0;
  /** (the game's editor, not the original's: the ridge along the ring's first side (0) or its second (1); none: along the longer, as the original) */
  std::optional<int> ridgeAxis;
};

/**
 * Raise a footprint (counter-clockwise seen from above, flat [x,z,…]) to a
 * building: walls, and a gable or hip roof on a rectangle, else a flat lid;
 * its footprint as a collision ring.
 */
void extrude(BldgTileSet& ts, const std::vector<double>& ring, const Extrusion& o, BuildingStats& stats);

/** A footprint turned counter-clockwise (seen from above); its area (m², ≥ 0). */
double ccw(std::vector<double>& ring);

/** the seed of the building whose middle is (cx, cz): which of a palette's colours it gets */
double buildingSeed(double cx, double cz);
/** the colour of a palette that `seed` picks: 'house' | 'commercial' | 'garage' | 'public' walls; 'tile' | 'flat' | 'metal' | 'low' roofs (seed + 7, as the build does it) */
RGB paletteWall(int style, double seed, bool osm = false);
RGB paletteRoof(const char* which, double seed);
/** (the game's editor: the colours to choose from) a palette whole – 'house' | 'commercial' | 'garage' | 'public' walls, 'tile' | 'flat' | 'metal' | 'low' roofs */
const std::vector<RGB>& palette(const std::string& which);

/** what the footprint of an OpenStreetMap way with a `building` tag gives: to the eaves, the ridge above, the walls' style */
struct FallbackHeights {
  double wall = 0, ridge = 0;
  int style = 0;
};
FallbackHeights fallbackHeights(const std::map<std::string, std::string>& tags, double area);

/** a way of OpenStreetMap as the mesher needs it (osm.ts OWay + wayCoords + isClosedWay) */
struct OsmBuildingWay {
  int64_t id = 0;
  std::map<std::string, std::string> tags;
  /** flat x, z – the last corner is the first again where the way is closed */
  std::vector<double> coords;
  bool closed = true;
};

struct OsmOptions {
  /** the footprints of the models (from addLod2Buildings; null: there are none – inside the municipality nothing is made) */
  const std::vector<Lod2Foot>* lod2 = nullptr;
  ObservedEdits edits;
  /** only the footprints and added buildings whose middle this says yes to */
  std::function<bool(double x, double z)> keep;
};

/**
 * OpenStreetMap footprints where there is no building model, then the buildings seen on the aerial
 * photographs that neither has ("add"); "remove" leaves out footprints ("w<OSM id>").
 */
void addOsmBuildings(const std::vector<OsmBuildingWay>& ways, BldgTileSet& ts, const std::function<double(double x, double z)>& terrain, const std::function<bool(double x, double z)>& inWorld,
                     const std::vector<std::vector<double>>& municipality, BuildingStats& stats, const OsmOptions& options = {});

}  // namespace fs::gen
