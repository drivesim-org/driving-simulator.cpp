// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.1.8: Bikeable Footpath, Pedestrian Zone & Cycleway Network Enrichment (`world/osmpaths.h`).
 *
 * Prebuilt road-network files (`net.bin.gz`) focus on motorable carriageways and tracks, omitting
 * standalone OSM `highway=footway`, `path`, `pedestrian`, and `cycleway` links through parks,
 * residential greenways, and shortcuts that cyclists legally and practically ride every day.
 *
 * This module:
 *  1. Queries OpenStreetMap Overpass API (with localStorage caching and offline graceful fallback)
 *     for bikeable pedestrian/park/cycle paths within the active city or zone bounding box, strictly
 *     filtering out steps, sidewalks/crossings, private yards, impassable trails, and `bicycle=no`.
 *  2. Exposes lightweight world polylines (`OsmPathNetwork`) for crisp dashed map rendering in both
 *     2D CPU canvas and GLES 3.0 GPU map modes.
 *  3. Merges those paths seamlessly into an augmented `RouteGraph` (`OsmAugmentedGraph`) tagged with
 *     `RG_BIKE_FOOTPATH` and `NO_MOTOR | NO_BUS`, snapping intersections onto the existing road
 *     network so bicycle/e-bike/foot planners route over them and count them as unique street coverage.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/task.h"
#include "world/routegraph.h"

namespace fs {

/** One bikeable pedestrian / park / cycleway polyline in local world coordinates. */
struct OsmPathWay {
  int64_t osmId = 0;
  /** "footway" | "path" | "pedestrian" | "cycleway" | "bridleway" */
  std::string kind;
  std::string name;
  std::string surface;
  bool bikeDesignated = false;
  /** Flat local world coordinates [x0, z0, x1, z1, ...]. */
  std::vector<float> pts;
  float minX = 0;
  float minZ = 0;
  float maxX = 0;
  float maxZ = 0;
};

/** Collection of fetched or cached bikeable footpaths covering a world bounding box. */
struct OsmPathNetwork {
  int version = 0;
  double minX = 0;
  double minZ = 0;
  double maxX = 0;
  double maxZ = 0;
  std::vector<OsmPathWay> ways;

  bool empty() const { return ways.empty(); }
  bool coversBox(double qMinX, double qMinZ, double qMaxX, double qMaxZ, double marginM = 200.0) const {
    if (ways.empty()) return false;
    return minX <= qMinX + marginM && maxX >= qMaxX - marginM && minZ <= qMinZ + marginM && maxZ >= qMaxZ - marginM;
  }
};

/** Base `RouteGraph` augmented with stitched `RG_BIKE_FOOTPATH` edges and their full polylines. */
struct OsmAugmentedGraph {
  RouteGraph graph;
  /** Number of edges originating from the base road network (`edgeId >= baseEdgeCount` are OSM paths). */
  int baseEdgeCount = 0;
  /** Full world polylines [x0, z0, ...] indexed by `(edgeId - baseEdgeCount)`. */
  std::vector<std::vector<float>> extraEdgePolys;
  /** Optional street/path names indexed by `(edgeId - baseEdgeCount)`. */
  std::vector<std::string> extraEdgeNames;
};

/** Build a compact Overpass QL query string for bikeable footpaths/pedestrian/cycleway ways inside lat/lon bbox. */
std::string overpassBikeablePathsQuery(double southLat, double westLon, double northLat, double eastLon);

/**
 * Parse an Overpass JSON response (`out geom;`) into bikeable `OsmPathWay` polylines in local world
 * coordinates, discarding non-bikeable paths (`bicycle=no`, `steps`, `sidewalk`, `crossing`, private, etc.).
 */
std::vector<OsmPathWay> parseOverpassBikeablePaths(
    const std::string& jsonText,
    const std::function<std::pair<double, double>(double lat, double lon)>& worldFromLatLon);

/** Load / save compact cached bikeable paths in device localStorage (keyed by rounded lat/lon area). */
std::optional<OsmPathNetwork> loadCachedOsmPaths(const std::string& cacheKey);
void saveCachedOsmPaths(const std::string& cacheKey, const OsmPathNetwork& net);

/**
 * Fetch bikeable OSM paths for a WGS84 bounding box via Overpass API (trying primary and backup mirrors),
 * transparently checking and populating the local device cache when `cacheKey` is non-empty.
 */
Task<std::optional<OsmPathNetwork>> fetchOverpassBikeablePaths(
    double southLat,
    double westLon,
    double northLat,
    double eastLon,
    std::function<std::pair<double, double>(double lat, double lon)> worldFromLatLon,
    std::string cacheKey = "");

/**
 * Merge `paths` into `base`, snapping junctions between paths (<= 3.5 m) and onto non-motorway
 * road junctions of `base` (<= 18 m for path endpoints, <= 10 m for intermediate crossings).
 * All added ways carry `RG_BIKE_FOOTPATH | RG_MINOR | RG_NARROW` and `NO_MOTOR | NO_BUS`.
 */
OsmAugmentedGraph augmentRouteGraphWithOsmPaths(const RouteGraph& base, const OsmPathNetwork& paths);

}  // namespace fs
