// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/buildings.ts @ v1.7.7 (+17: the map pipeline of the original's working tree)
/**
 * @file buildings.h
 * @brief LoD2 architectural building mesher, OSM/aerial footprint extruder, and color palettes.
 *
 * Shared building geometry generator used both by offline map generation and by the in-game
 * world editor (`editor/tools/building*.h`, `ui/editor/building.cpp`, `ui/editor/facade.cpp`)
 * whenever a building's paint, roof, footprint, or facade details are modified.
 *
 * ### Two Meshing Pipelines
 * 1. **Official LoD2 CityGML/ALKIS models (`addLod2Buildings`)**: emits every wall, roof, and
 *    closure polygon with per-vertex facade shader attributes `(u, v, wallLength, wallHeight)`
 *    for procedural window grids, records footprint polygons as 2D collision rings, applies
 *    on-site overrides (`Observed`, `flattenRoof`), classifies low-pitch roofs (`< 15 deg`),
 *    and attaches measured wall geometry (`worldgen/facadedetail.h`) while recording suppressed
 *    wall vertex ranges in `BldgTile::bldgObs`.
 * 2. **2D Footprint extrusion (`extrude`, `addOsmBuildings`)**: raises counter-clockwise XZ
 *    outlines (OSM fallback buildings outside LoD2 coverage and aerial-photo additions
 *    `ObservedAdd`) into wall quads anchored `-1.6 m` into terrain, rectangular gable or hip
 *    roofs (or earcut flat lids for arbitrary polygons), and footprint collision rings.
 *
 * All tile buckets use `BldgTileSet` with deterministic insertion ordering matching the offline
 * TypeScript pipeline.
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

/**
 * Per-tile accumulator holding all building meshes, explicit facade-detail geometry, procedural
 * window-suppression spans, and 2D building footprint collision rings for grid cell `(ix, iz)`.
 */
class BldgTile {
 public:
  const int ix;
  const int iz;
  /** Primary building mesh: 4 integer attrs `(style, r, g, b)` + 4 float facade attrs `(u, v, wallLength, wallHeight)`. */
  MeshAcc bldg{4, 4};
  /** Measured facade-detail geometry (`worldgen/facadedetail.h`): 3 integer attrs `(r, g, b)`. */
  MeshAcc fdet{3};
  /** Pairs `[firstVertex, vertexCount]` in `bldg` denoting measured walls where the facade shader suppresses procedural windows. */
  std::vector<uint32_t> bldgObs;
  /** Flattened 2D collision footprint rings `[x0, z0, x1, z1, ...]` with per-ring vertex counts in `collCnt`. */
  std::vector<double> collPts;
  std::vector<uint32_t> collCnt;

  BldgTile(int ix_, int iz_) : ix(ix_), iz(iz_) {}
};

/**
 * Spatial tile grid partitioning generated buildings by centroid `(cx, cz)`.
 * Preserves first-touch insertion order in `tiles` to mirror the TypeScript `Map` iteration order.
 */
class BldgTileSet {
 public:
  const double minX;
  const double minZ;
  const double size;
  const int nx;
  const int nz;
  /** Owned tile buckets in deterministic first-insertion order. */
  std::vector<std::unique_ptr<BldgTile>> tiles;

  /** Constructs a tile grid covering `[minX, maxX] x [minZ, maxZ]` at tile pitch `size` (m). */
  BldgTileSet(double minX, double minZ, double maxX, double maxZ, double size);
  /** Returns (lazily allocating) the `BldgTile` containing world XZ coordinate `(x, z)`, clamped to grid bounds. */
  BldgTile& at(double x, double z);
  /** Looks up an existing tile by grid indices `(ix, iz)`, returning `nullptr` if untouched. */
  BldgTile* find(int ix, int iz);

 private:
  std::map<std::pair<int, int>, BldgTile*> byKey_;
};

/**
 * Raw LoD2 CityGML/ALKIS building unit fed into `addLod2Buildings`.
 */
struct Lod2Unit {
  std::string id;
  /** ALKIS building function code (e.g. `"31001_1000"` residential, `"53001_*"` bridge, `"51009_*"` outbuilding). */
  std::string fn;
  /** ALKIS roof type code (`"1000"` = flat roof). */
  std::string roof;
  /** Surface polygons: `poly[0]` = kind (`0` wall, `1` roof, `2` footprint, `3` closure), followed by flat `(x, y, z)` vertex triples. */
  std::vector<std::vector<double>> polys;
};

/** Aggregate counts accumulated across `addLod2Buildings`, `extrude`, and `addOsmBuildings`. */
struct BuildingStats {
  int lod2Units = 0;
  int osmFallback = 0;
  int triangles = 0;
  int footprints = 0;
};

/** On-site visual overrides for a single LoD2 building model (from `observed-buildings.json` or editor patches). */
struct Observed {
  std::optional<RGB> wall;
  std::optional<RGB> roof;
  /** Explicit wall facade style (`BS_WALL_*`) overriding ALKIS `styleFor()`. */
  std::optional<int> style;
  /** When true, truncates the model's pitched roof into a flat roof via `flattenRoof()`. */
  bool flat = false;
  /** Normalized truncation height between model eaves (`0`, default) and ridge (`1`) when `flat` is true. */
  std::optional<double> flatAt;
  /** Explicit roof style (`BS_ROOF_*`) overriding automatic flat/metal/tile inference. */
  std::optional<int> roofStyle;
};

/** Roof geometry shape supported by `extrude()` (gable and hip apply to 4-vertex rectangles; arbitrary polygons get flat lids). */
enum class RoofShape { flat, gable, hip };

/** Aerial-surveyed or editor-placed building outline supplementing missing LoD2/OSM footprints. */
struct ObservedAdd {
  std::string id;
  std::vector<XZ> pts;
  /** Wall height from ground base to eaves (m). */
  double height = 0;
  RoofShape roof = RoofShape::flat;
  /** Ridge rise above eaves (m) for gable/hip roofs; defaults to `3.5 m` (clamped by roof span) when omitted. */
  std::optional<double> ridge;
  std::optional<RGB> wall;
  std::optional<RGB> roofColour;
  std::optional<int> roofStyle;
};

/** Combined additions and removals (`"w<osmId>"` or LoD2 IDs) applied during building generation. */
struct ObservedEdits {
  std::vector<ObservedAdd> add;
  std::set<std::string> remove;
};

/** Bounding box and 2D footprint rings of an emitted LoD2 model, used by `addOsmBuildings` to suppress overlapping OSM footprints. */
struct Lod2Foot {
  double minX = 0, maxX = 0, minZ = 0, maxZ = 0;
  std::vector<std::vector<double>> rings;
};

/** Optional overrides, measured facade maps, demolition sets, and freshness predicates passed to `addLod2Buildings`. */
struct Lod2Options {
  /** Map from LoD2 building ID to measured wall details emitted via `emitWallDetail()`. */
  const std::map<std::string, std::vector<ObservedWall>>* facades = nullptr;
  /** Set of demolished LoD2 building IDs skipped wherever `freshAt` returns true. */
  const std::set<std::string>* remove = nullptr;
  /** Spatial predicate selecting whether `(x, z)` uses current (`observed`) or baseline (`published`) overrides; defaults to always true. */
  std::function<bool(double x, double z)> freshAt;
  /** Current on-site override map (`freshAt == true`) and baseline published map (`freshAt == false`). */
  const std::map<std::string, Observed>* observed = nullptr;
  const std::map<std::string, Observed>* published = nullptr;
};

/**
 * Meshes all non-bridge LoD2 building units inside `ts` and returns footprint records for every
 * unit read (including boundary neighbors) so `addOsmBuildings` can deduplicate OSM overlays.
 * Note: `units` is mutable because `Seen::flat` invokes `flattenRoof()` in place.
 */
std::vector<Lod2Foot> addLod2Buildings(std::vector<Lod2Unit>& units, BldgTileSet& ts, BuildingStats& stats, const Lod2Options& options = {});

/**
 * Truncates a LoD2 model's sloped roof onto a horizontal plane at fraction `at` between its
 * lowest roof eave (`0`) and highest ridge (`1`), clamping all non-footprint vertices at or above
 * `eave - 0.05 m` so gable triangles collapse cleanly into the flat roof level.
 */
void flattenRoof(std::vector<std::vector<double>>& polys, double at = 0);

/** Extrusion parameters controlling wall height, roof profile, facade style, palette seed, and optional ridge orientation. */
struct Extrusion {
  /** Base terrain elevation (m); wall bottoms sink `-1.6 m` below `base` to stay grounded on slopes. */
  double base = 0;
  /** Wall height from `base` to eaves (m). */
  double wall = 0;
  /** Ridge height above eaves (m; `0` produces a flat roof). */
  double ridge = 0;
  RoofShape roof = RoofShape::flat;
  int style = 0;
  RGB wallCol{0, 0, 0};
  /** Optional roof color and `BS_ROOF_*` style; inferred from roof shape and wall style when omitted. */
  std::optional<RGB> roofCol;
  std::optional<int> roofStyle;
  double seed = 0;
  /** Editor-only ridge axis override (`0` = parallel to edge 0-1, `1` = parallel to edge 1-2); defaults to the longer rectangle side. */
  std::optional<int> ridgeAxis;
};

/**
 * Extrudes a counter-clockwise 2D XZ ring into `ts`, generating grounded walls, a gable/hip roof
 * (for 4-vertex rectangles) or earcut flat roof lid, and a 2D collision footprint ring.
 */
void extrude(BldgTileSet& ts, const std::vector<double>& ring, const Extrusion& o, BuildingStats& stats);

/** Ensures `ring` (`[x0, z0, ...]`) is counter-clockwise (north-up XZ) in place and returns its unsigned area (`m^2`). */
double ccw(std::vector<double>& ring);

/** Computes a deterministic integer-hashed color palette seed from building centroid `(cx, cz)`. */
double buildingSeed(double cx, double cz);
/** Selects a deterministic wall RGB color from the palette for `style` and `seed` (`osm` selects the OSM fallback palette mapping). */
RGB paletteWall(int style, double seed, bool osm = false);
/** Selects a deterministic roof RGB color (`"tile"`, `"metal"`, `"low"`, or `"flat"`) using `seed + 7`. */
RGB paletteRoof(const char* which, double seed);
/** Returns the full RGB palette vector by name (`"house"`, `"commercial"`, `"garage"`, `"public"`, `"tile"`, `"metal"`, `"low"`, `"flat"`) for editor pickers. */
const std::vector<RGB>& palette(const std::string& which);

/** Default eave height, ridge rise, and `BS_WALL_*` style derived from OSM `building=*` tags and footprint area. */
struct FallbackHeights {
  double wall = 0, ridge = 0;
  int style = 0;
};
/** Infers `FallbackHeights` from OSM tags (`building`, `building:levels`, `height`, `roof:shape`) and footprint area (`m^2`). */
FallbackHeights fallbackHeights(const std::map<std::string, std::string>& tags, double area);

/** Minimal OSM closed-way representation consumed by `addOsmBuildings`. */
struct OsmBuildingWay {
  int64_t id = 0;
  std::map<std::string, std::string> tags;
  /** Flat `[x0, z0, ...]` world coordinates (repeating the opening vertex at the end when `closed == true`). */
  std::vector<double> coords;
  bool closed = true;
};

/** Filtering, LoD2 deduplication, and aerial-edit inputs for `addOsmBuildings`. */
struct OsmOptions {
  /** LoD2 footprints from `addLod2Buildings`; when null, all OSM footprints inside `municipality` are suppressed. */
  const std::vector<Lod2Foot>* lod2 = nullptr;
  ObservedEdits edits;
  /** Optional spatial keep filter applied to building centroids. */
  std::function<bool(double x, double z)> keep;
};

/**
 * Extrudes OSM building footprints not covered by LoD2 models or `edits.add` (excluding
 * `"w<id>"` removals and underground/tiny structures), followed by every `ObservedAdd` outline.
 */
void addOsmBuildings(const std::vector<OsmBuildingWay>& ways, BldgTileSet& ts, const std::function<double(double x, double z)>& terrain, const std::function<bool(double x, double z)>& inWorld,
                     const std::vector<std::vector<double>>& municipality, BuildingStats& stats, const OsmOptions& options = {});

}  // namespace fs::gen
