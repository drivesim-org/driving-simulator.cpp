// SPDX-License-Identifier: AGPL-3.0-only
/**
 * DriveSim 3.0.3 Zone Analyzer, Transport-Aware & Cyclist-Safe Multi-Day Route Planner,
 * Dynamic Recalculator, and Saved Plans Store.
 *
 * Capabilities:
 *  - Zone definition via map bounding box or place/center + radius, with instant road-km
 *    breakdown by road class (motorway, main, residential, cycleways, footpaths/tracks, tramways)
 *    and remaining uncovered km.
 *  - Multi-day partitioning of a zone's road network from a fixed departure point into D daily
 *    tours with minimal inter-day overlap and maximum unique-street coverage.
 *  - Transport-aware routing profiles: car, bicycle, foot, tram, motorcycle, bus.
 *  - Configurable Cyclist Safety Mode: penalizes multi-lane arterial crossings and high-speed
 *    roads while explicitly preferring safe bridges/underpasses/signals/cycle infrastructure
 *    (allowing safe bridges to be reused without penalty instead of dangerous crossings).
 *  - Dynamic mid-trip recalculation from the user's actual GPS or chosen map point that marks
 *    already-covered streets and re-optimizes both the active day and all remaining future days.
 *  - Offline-first device persistence (localStorage) with optional DriveSim account sync.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/task.h"
#include "geo/gpstracker.h"
#include "geo/gpx.h"
#include "game/tour.h"
#include "platform/json.h"
#include "spatial/far.h"
#include "world/netfile.h"
#include "world/osmpaths.h"
#include "world/routegraph.h"
#include "world/types.h"
#include "world/world.h"

namespace fs {

/** Supported transport modes: "car" | "bicycle" | "ebike" | "foot" | "tram" | "motorcycle" | "bus" */
using TransportMode = std::string;

/** One polygon (outer ring + optional enclave/hole rings) in local world coordinates [x0, z0, ...]. */
struct ZonePolygon {
  std::vector<double> outer;
  std::vector<std::vector<double>> holes;
};

/** Geographic zone on the map: circle (center + radius), axis-aligned box, or administrative polygon(s). */
struct PlanZone {
  /** "circle" | "box" | "polygon" */
  std::string kind = "circle";
  std::string name;
  double cx = 0;
  double cz = 0;
  double radiusM = 2000;
  double minX = 0;
  double minZ = 0;
  double maxX = 0;
  double maxZ = 0;
  /** Administrative boundary polygon(s) in local world coordinates (used when kind == "polygon"). */
  std::vector<ZonePolygon> polygons;
  /** OSM administrative class/type (e.g. "city", "municipality", "town", "village", "suburb", "estimated"). */
  std::string adminLevel;
  /** Boundary origin ("osm" | "offline"). */
  std::string boundarySource;
  /** Polygon area in square kilometres (computed by finalizePolygonZone). */
  double areaSqKm = 0;

  bool valid() const {
    if (kind == "box") return maxX > minX + 10.0 && maxZ > minZ + 10.0;
    if (kind == "polygon") {
      if (polygons.empty() || maxX <= minX + 10.0 || maxZ <= minZ + 10.0) return false;
      for (const ZonePolygon& p : polygons)
        if (p.outer.size() >= 6) return true;
      return false;
    }
    return radiusM >= 50.0;
  }
};

/** Configurable road-category inclusion filters for zone analysis and planning. */
struct ZoneFilters {
  bool includeMotorway = false;
  bool includeExpress = false;
  bool includeMain = true;
  bool includeResidential = true;
  bool includeCycleways = true;
  bool includeFootpaths = false;
  /** Public service roads & access drives (default ON, configurable). */
  bool includeService = true;
  /** Public parking aisles & minor service bays tagged RG_ACCESS_ONLY on SERVICE (default ON, configurable). */
  bool includeParkingAisles = true;
  bool includeTracks = false;
  bool excludeAlreadyDriven = true;
  /** Require multi-point segment overlap (not just midpoint proximity) when excluding already-driven streets. */
  bool strictEdgeOverlapMatch = true;
  /** 3.1.8 / 3.1.9: optionally allow entering dead-end streets / cul-de-sacs with clean tip turnarounds (enabled by default in 3.1.9). */
  bool includeDeadEnds = true;
  /** Automatically stitch disconnected road/parking stubs within `disconnectedStitchRadiusM` of the main network. */
  bool stitchDisconnectedStubs = true;
  /** Maximum geometric gap (metres, 0..40) for auto-stitching disconnected road/parking stubs. */
  double disconnectedStitchRadiusM = 16.0;
  /** Allow bicycle/e-bike/foot turnaround on one-way calm parking/service dead-end traps. */
  bool allowOneWayDeadEndUturn = true;
  /** 3.3.1: Allow bicycle/e-bike/foot along motor-restricted streets & open service zones (e.g. ZOB, commercial lots) unless barred for bikes. */
  bool includeMotorRestrictedForBike = true;
  /**
   * 3.3.4: Repeat policy of the planner – how hard overlapping (repeated) road km are punished:
   * "minimize" (default, as before) | "balanced" | "tolerant" (fewer, simpler routes; repeats welcome) | "custom".
   * "custom" uses `repeatWeight` (penalty scale per repeated km, 0 = free .. 4 = very costly) and
   * `repeatFreeShare` (share of a route's km, 0 .. 0.6, that may repeat without any penalty).
   */
  /** 3.3.5: Cyclists / pedestrians may take the pavement along main streets where one exists (their crossing / speed risk is eased; check local rules). */
  bool mainViaSidewalk = false;
  /** 3.3.5: Farm roads (highway=track) by surface: "any" | "avoidSoft" (gravel / dirt / grass count much less) | "pavedOnly" (asphalt, concrete, paving only). */
  std::string trackSurface = "any";
  /** 3.3.5: The farm-road surface rule applies only to the first N routes of a multi-day plan (0 = to every route). */
  int trackSurfaceDays = 0;
  /**
   * 3.3.6: How hard new routes keep away from roads already driven (own tracks, imported GPX files, earlier routes), in percent of the
   * usual penalty: 0 = off, 100 = as before (multi-day plans), above 100 = also single tours avoid them.
   */
  int knownAvoidPct = 100;
  /**
   * 3.3.6 (GitHub issue #17): compose the first `mixRoutes` routes of a multi-day plan by road type: wanted shares (percent, they
   * add up to 100) of farm roads, main roads and ordinary streets, and for each type where along the route it should lie
   * ("start" | "any" | "end").
   */
  bool mixOn = false;
  int mixFarmPct = 40;
  int mixMainPct = 20;
  int mixSidePct = 40;
  std::string mixFarmAt = "any";
  std::string mixMainAt = "any";
  std::string mixSideAt = "any";
  int mixRoutes = 1;
  std::string repeatMode = "minimize";
  double repeatWeight = 1.0;
  double repeatFreeShare = 0.0;
};

/** 3.3.4: Resolved repeat-penalty parameters of a ZoneFilters repeat policy (penalty = weight * max(0, repeatKm - freeShare * routeKm)). */
struct RepeatTune {
  double weight = 1.0;
  double freeShare = 0.0;
};

/** 3.3.6: Is `a` the same ride as `b` (the same number of points, ends and length): importing a GPX file twice adds nothing. */
bool sameImportedTrack(const GpsTrackRecord& a, const GpsTrackRecord& b);

/** 3.3.6: Thin an imported track to one point per `minStepM` metres (always keeps the ends and the points where the time or the counted flag changes). */
void thinImportedTrack(GpsTrackRecord& rec, double minStepM = 8.0);

/** 3.3.6: Road type of every edge of `g` for the road-type mix: 0 farm road (highway=track), 1 main road, 2 ordinary street. */
std::shared_ptr<std::vector<uint8_t>> buildRoadMixCategories(const RouteGraph& g, const World* world);

/** 3.3.6: Set the road-type mix of `f` (when `f.mixOn`) on `opt`: the wanted shares and places, and the wishes steering the walk. */
bool applyRoadMix(TourOptions& opt, const ZoneFilters& f, const std::shared_ptr<std::vector<uint8_t>>& cats);

/** 3.3.4: Resolve `f.repeatMode` (+ custom values) into concrete objective parameters (clamped: weight 0..4, freeShare 0..0.6). */
RepeatTune resolveRepeatTune(const ZoneFilters& f);

/** Configurable cyclist safety scoring weights (0..10 scale). */
struct BikeSafetyConfig {
  bool enabled = true;
  /** Penalty weight for crossing or turning across multi-lane / major arterials (0..10). */
  double avoidMultiLaneCrossings = 8.0;
  /** Preference weight for safe bridges, tunnels/underpasses, signals, and roundabouts (0..10). */
  double preferSafeCrossings = 8.0;
  /** Preference weight for bicycle roads, cycle lanes, calm residential & living streets (0..10). */
  double preferCycleInfra = 7.0;
  /** Penalty weight for high-speed rural/arterial roads without cycle infrastructure (0..10). */
  double avoidHighSpeed = 7.0;
  /** Allow reusing safe bridges/underpasses across days or loops without repetition penalty. */
  bool allowSafeBridgeRepeat = true;
  /** Roads above this posted speed (km/h) without cycle infrastructure incur high-speed risk. */
  double maxSafeSpeedKmh = 50.0;
};

/** 3.0.4: Configurable "Go Home" navigator settings (saved home location + routing flexibility). */
struct HomeConfig {
  bool hasHome = false;
  SpawnJson spot;
  /** "fastest" | "shortest" | "balanced" | "unique" */
  std::string priority = "balanced";
  /** 0..10 preference for new / not-yet-driven streets on the way home. */
  double uniqueWeight = 6.0;
  /** 0..10 weight for cyclist & road safety scoring on the way home. */
  double safetyWeight = 8.0;
  /** Maximum allowed detour ratio over the direct/fastest safe route (1.05 .. 2.0). */
  double maxDetourFactor = 1.35;
};

/** 3.0.5: User-marked area/street to avoid during route planning (blacklist). */
struct AvoidSpot {
  double x = 0;
  double z = 0;
  double radiusM = 65.0;
  std::string name;
};

/** 3.0.5: Fog-of-War zone coverage overlay segments (covered vs remaining uncovered roads). */
struct ZoneCoverageOverlay {
  /** Flat world segments [x0, z0, x1, z1, ...] of already-covered eligible streets in the zone. */
  std::vector<float> coveredSegs;
  /** Flat world segments [x0, z0, x1, z1, ...] of uncovered remaining streets in the zone. */
  std::vector<float> remainingSegs;
  double totalM = 0;
  double coveredM = 0;
  double pct = 0;
};

/** 3.0.5: Terrain elevation profile & e-bike battery consumption summary for a route polyline. */
struct ElevationBatteryStats {
  double climbM = 0;
  double descentM = 0;
  double maxGradePct = 0;
  double batteryWh = 0;
  double batteryPct = 0;
  double adjustedSec = 0;
};

/** 3.0.5: Result of importing a unified DriveSim planner/tracks JSON backup. */
struct BackupImportResult {
  bool ok = false;
  int plansImported = 0;
  int tracksImported = 0;
  int toursImported = 0;
  int favsImported = 0;
};

/** 3.0.6: Blacklisted specific road segment or entire named street to exclude from routing. */
struct AvoidRoad {
  /** Street name or ref (blocks all edges with this name when entireStreet == true). */
  std::string name;
  /** Specific RouteGraph edge ID (exact segment match, or anchor edge for named streets). */
  int edgeId = -1;
  /** Midpoint (x, z) and endpoints (x0, z0)-(x1, z1) for map red-line highlight and cross-session fallback. */
  double x = 0;
  double z = 0;
  double x0 = 0;
  double z0 = 0;
  double x1 = 0;
  double z1 = 0;
  /** True = block entire street sharing `name`; false = block only this road segment. */
  bool entireStreet = true;
};

/** 3.0.6: One grouped street entry along a planned route (for pre-trip route preview & road blacklisting). */
struct RouteStreetItem {
  std::string name;
  int edgeId = -1;
  double metres = 0;
  double climbM = 0;
  double x0 = 0, z0 = 0, x1 = 0, z1 = 0;
  double mx = 0, mz = 0;
  int roadClass = 11;
  bool avoided = false;
};

/** Persisted planner configuration editable directly inside the Plan-a-Drive panel. */
struct PlannerSettings {
  TransportMode transport = "car";
  ZoneFilters filters;
  BikeSafetyConfig bikeSafety;
  HomeConfig home;
  int defaultDays = 3;
  double targetKmPerDay = 15.0;
  bool splitByKm = false;
  /** "days" | "kmPerDay" | "hoursPerDay" | "totalHours" */
  std::string splitMode = "days";
  /** Target riding/driving duration per day in hours (used when splitMode == "hoursPerDay"). */
  double targetHoursPerDay = 2.5;
  /** Total target duration across the whole trip/campaign in hours (used when splitMode == "totalHours"). */
  double totalTargetHours = 2.5;
  /** Single-tour planner (Route tab): plan by duration instead of km. */
  bool tourByDuration = false;
  /** Single-tour target duration in hours (e.g. 2.5 h). */
  double tourHours = 2.5;
  /** Cruise speed in km/h for fast e-bike / S-Pedelec mode (12 .. 55 km/h, default 28 km/h). */
  double ebikeSpeedKmh = 28.0;
  /** Optional custom cruise speed override in km/h for any mode (0 = use transport default). */
  double customSpeedKmh = 0.0;
  bool roundTrip = true;
  bool syncToAccount = true;
  double rainLockHoldSec = 2.0;
  /** 3.0.4: Force vertical (portrait) layout & orientation for the Plan a Drive panel. */
  bool panelVertical = false;
  /** 3.0.4: Visual scale factor for the Plan a Drive panel (0.70 .. 1.60, default 1.0). */
  double panelScale = 1.0;
  /** 3.0.4: Optional translucent panel background so the map stays visible underneath. */
  bool panelTransparent = false;
  /** 3.0.4: Background opacity when panelTransparent is enabled (0.20 .. 0.95, default 0.72). */
  double panelBgOpacity = 0.72;
  /** Count further driving/GPS movement toward unique-street coverage (false = pause counting). */
  bool countUniqueStreets = true;
  /** 3.0.5: Ride ambience profile ("normal" | "chill" | "chillFirst" - farm tracks & car-free first). */
  std::string rideProfile = "normal";
  /** 3.0.5: Elevation preference ("any" | "flat" | "hilly"). */
  std::string hillMode = "any";
  /** 3.0.5: E-bike battery capacity in Wh for range/drain estimation (200..1500 Wh). */
  double ebikeBatteryWh = 500.0;
  /** 3.0.5: Total real-world outing time budget in hours including return home (0 = disabled). */
  double tripTimeBudgetHours = 0.0;
  /** 3.0.5: Safety margin in minutes before deadline when "Time to head home" fires. */
  double returnBufferMin = 10.0;
  /** 3.0.5: User-blacklisted circular spots to avoid during planning. */
  std::vector<AvoidSpot> avoidAreas;
  /** 3.0.6: User-blacklisted specific roads (individual segments or entire named streets). */
  std::vector<AvoidRoad> avoidRoads;
  /** 3.0.7: In Navigator / Planner mode, place map pins at the exact tapped coordinate by default (not forced onto roads). */
  bool exactMapPin = true;
  /** 3.1.2: Automatically recalculate the active/planned route immediately when switching transport mode (false = prompt first). */
  bool autoRecalcOnTransportChange = false;
};

/** Road-length breakdown inside a PlanZone (all distances in metres). */
struct ZoneRoadStats {
  double totalM = 0;
  double motorwayM = 0;
  double expressM = 0;
  double mainM = 0;
  double residentialM = 0;
  double cyclewayM = 0;
  double footpathM = 0;
  double serviceM = 0;
  double trackM = 0;
  double tramM = 0;
  double coveredM = 0;
  double remainingM = 0;
  int eligibleEdges = 0;
  int remainingEdges = 0;
};

/** One day's planned (and optionally completed) route inside a SavedPlan. */
struct DayPlan {
  int dayIndex = 0;
  std::string title;
  std::string scheduledDate;  // YYYY-MM-DD (optional)
  std::vector<int> ways;
  /** Flat world polyline [x0, z0, x1, z1, ...] */
  std::vector<double> line;
  double metres = 0;
  double fresh = 0;
  double again = 0;
  int uniqueStreets = 0;
  double estSeconds = 0;
  double riskScore = 0;
  int majorCrossings = 0;
  /** 0..1 share of metres along calm/safe roads (especially meaningful in bicycle mode). */
  double safeShare = 1.0;
  /** 3.0.5: Elevation gain/loss, steepest grade, and estimated e-bike battery usage. */
  double climbM = 0;
  double descentM = 0;
  double maxGradePct = 0;
  double batteryWh = 0;
  double batteryPct = 0;
  /** 3.1.8: count of cul-de-sac / U-turn turnarounds along this route. */
  int turnaroundCount = 0;
  bool completed = false;
  /** Optional actual GPS / driven breadcrumb polyline for this day [x0, z0, ...]. */
  std::vector<double> actualLine;
};

/** A saved single-day route, stop-to-stop plan, or multi-day zone coverage campaign. */
struct SavedPlan {
  std::string id;
  std::string title;
  std::string createdIso;
  std::string scheduledDate;  // YYYY-MM-DD (optional)
  TransportMode transport = "car";
  /** "stops" | "tour" | "multiday" */
  std::string kind = "tour";
  SpawnJson start;
  bool roundTrip = true;
  std::vector<SpawnJson> stops;
  std::optional<PlanZone> zone;
  ZoneFilters filters;
  BikeSafetyConfig bikeSafety;
  std::vector<DayPlan> days;
  double totalZoneM = 0;
  double coveredZoneM = 0;
};

/** 3.3.4: One place where many routes of a plan meet (the road edge with the most distinct routes, merged with close neighbours). */
struct OverlapHotspot {
  /** Midpoint of the busiest road edge, world coordinates. */
  double x = 0;
  double z = 0;
  int edgeId = -1;
  /** Street name of that edge (filled by the game, which knows the map; may be empty). */
  std::string street;
  /** How many different routes pass here. */
  int routes = 0;
  /** Total passes over the edge (an out-and-back counts twice). */
  int passes = 0;
  /** Length of that edge in metres. */
  double edgeMetres = 0;
  /** 0-based indices of the routes (days) passing here. */
  std::vector<int> routeIdx;
};

/** 3.3.4: How much of a plan's road km is driven once, twice, three times, … and where the routes pile up. */
struct PlanOverlapStats {
  int routeCount = 0;
  /** Sum of all routes' metres as the planner counted them (every pass). */
  double totalM = 0;
  /** Metres of road covered at least once (each edge counted once). */
  double uniqueM = 0;
  /** `totalM - uniqueM`: metres driven again. */
  double repeatM = 0;
  /** `repeatM / totalM` (0 when empty). */
  double repeatShare = 0;
  /** Highest number of passes over any edge. */
  int maxPasses = 0;
  /** Road metres by number of passes: index 0 = driven once, 1 = twice, ... last = that many or more. */
  std::vector<double> metresByPasses;
  /** Repeated metres of each route (its passes over edges already used by an earlier route, or again within itself). */
  std::vector<double> perRouteRepeatM;
  /** Busiest places, most distinct routes first (non-overlapping within ~150 m). */
  std::vector<OverlapHotspot> hotspots;
};

/**
 * 3.3.4: Overlap statistics of a plan from the `ways` of its routes on graph `g`.
 * `buckets` = number of pass-count buckets (>= 2, the last one is "that many or more"); `topHotspots` = how many places to report.
 */
PlanOverlapStats computePlanOverlapStats(const SavedPlan& plan, const RouteGraph& g, int buckets = 6, int topHotspots = 5);

/** 3.2.0: Monotonic, richly informative progress snapshot emitted during multi-day / City 50 km planning. */
struct PlanProgressInfo {
  /** "net" | "boundary" | "osm" | "routing" | "mopup" | "deadends" | "done" */
  std::string stage = "routing";
  /** Strictly monotonic progress in [0.0, 1.0]. */
  double share = 0.0;
  /** 1-based route currently being computed (0 before routing starts). */
  int currentRoute = 0;
  /** Current estimated total routes. */
  int estimatedRoutes = 0;
  /** Unique eligible zone road metres covered so far. */
  double coveredM = 0.0;
  /** Total eligible zone road metres. */
  double totalM = 0.0;
  /** Routes completed so far. */
  int completedRoutes = 0;
};

/** Input parameters for multi-day zone coverage planning. */
struct MultiDayRequest {
  std::string title;
  std::string scheduledDate;
  TransportMode transport = "car";
  PlanZone zone;
  ZoneFilters filters;
  BikeSafetyConfig bikeSafety;
  SpawnJson start;
  bool roundTrip = true;
  /** Desired number of days (1..30); ignored when splitMode is "kmPerDay" or "hoursPerDay". */
  int numDays = 3;
  bool splitByKm = false;
  double targetKmPerDay = 15.0;
  /** "days" | "kmPerDay" | "hoursPerDay" | "totalHours" (when empty, falls back to splitByKm ? "kmPerDay" : "days"). */
  std::string splitMode;
  double targetHoursPerDay = 2.5;
  double totalTargetHours = 2.5;
  double ebikeSpeedKmh = 28.0;
  double customSpeedKmh = 0.0;
  /** 3.0.5: Ride profile ("normal" | "chill" | "chillFirst"), elevation preference ("any" | "flat" | "hilly"), battery, blacklist & terrain. */
  std::string rideProfile = "normal";
  std::string hillMode = "any";
  double ebikeBatteryWh = 500.0;
  std::vector<AvoidSpot> avoidAreas;
  std::vector<AvoidRoad> avoidRoads;
  const FarGround* farGround = nullptr;
  /** 3.1.8: optional OSM bikeable footpath geometry when `g` is an OsmAugmentedGraph. */
  const OsmAugmentedGraph* extraPaths = nullptr;
  /** Strategy: "balanced" | "strict" | "explore" | "scenic" */
  std::string strategy = "strict";
  /** Optional pre-covered edge mask (from past tours / GPS tracks). */
  std::vector<uint8_t> knownEdges;
  /** Per-day solver budget in ms (defaults to 220 ms). */
  double budgetPerDayMs = 220.0;
  double seed = 1.0;
  /** 3.2.0: Optional structured monotonic progress callback with stage, route index, and km coverage details. */
  std::function<void(const PlanProgressInfo&)> detailedProgress;
};

/** Check whether world point `(x, z)` lies inside `zone` (supports circle, box, and polygon/multipolygon with holes). */
bool zoneContains(const PlanZone& zone, double x, double z);

/** Recompute bounding box, centroid, equivalent radius, and areaSqKm for a polygon PlanZone. */
void finalizePolygonZone(PlanZone& zone);

/** 3.0.5: Simplify a freehand-drawn world polygon ring [x0, z0, ...] using Douglas-Peucker. */
std::vector<double> simplifyPolygonRing(const std::vector<double>& ring, double toleranceM = 12.0);

/**
 * Offline fallback boundary for a city/town/suburb when online OSM administrative boundaries are
 * unavailable: builds a clipped Voronoi polygon bounded by neighbouring settlements.
 */
PlanZone buildOfflineCityBoundary(const PlaceJson& target, const std::vector<PlaceJson>& allPlaces);

/** Return default filters tailored to a transport mode (e.g. bicycle enables cycleways/tracks, disables motorways). */
ZoneFilters defaultFiltersForTransport(const TransportMode& transport);

/** Return default nominal cruise speed (m/s) for ETA calculations by transport mode (0 for car = use RouteGraph::secs). */
double nominalSpeedMs(const TransportMode& transport, double ebikeSpeedKmh = 28.0, double customSpeedKmh = 0.0);

/** Return effective average travel speed in km/h (always > 0) for converting duration <-> distance. */
double effectiveSpeedKmh(const TransportMode& transport, double ebikeSpeedKmh = 28.0, double customSpeedKmh = 0.0);

/** Convert a target trip duration in hours into a realistic route target distance in metres (accounting for turns/stops). */
double durationHoursToTargetMetres(double hours, const TransportMode& transport, double ebikeSpeedKmh = 28.0, double customSpeedKmh = 0.0);

/**
 * Mark all edges in `g` covered by `line` ([x0, z0, ...]) within `radiusM`.
 * When `strictOverlap` is true, requires multiple sample points (15%, 50%, 85%) along the edge to lie
 * within `radiusM` so short perpendicular dead-end stubs off a driven main road are not falsely marked driven.
 */
void markEdgesNearLine(
    const RouteGraph& g,
    const std::vector<double>& line,
    double radiusM,
    std::vector<uint8_t>& mask,
    bool strictOverlap = true);

/** Result of optional zone-scoped graph repair (disconnected stub stitching & one-way cul-de-sac turnaround). */
struct RepairedPlannerGraph {
  OsmAugmentedGraph aug;
  /** Edge index at which synthetic bridge connectors begin (`[bridgeEdgeStart .. totalEdges)`). */
  int bridgeEdgeStart = 0;
  /** Target stub edge index (in original graph) anchored by each synthetic bridge `(e - bridgeEdgeStart)`. */
  std::vector<int> bridgeTargetStubEdge;
  /** All original edge indices belonging to the bridged disconnected stub component for each synthetic bridge. */
  std::vector<std::vector<int>> bridgeComponentEdges;
  /** Per-original-edge mask: 1 if edge belonged to a disconnected stub component bridged by Pass B. */
  std::vector<uint8_t> bridgedStubEdge;
  int stitchedStubCount = 0;
  int unlockedOneWayCount = 0;
};

/**
 * Optionally repair disconnected road/parking stubs (within `filters.disconnectedStitchRadiusM`) and
 * one-way calm cul-de-sac traps (for bicycle/e-bike/foot) inside `zone`. Returns `std::nullopt` if both
 * repairs are disabled or no edges required repair.
 */
std::optional<RepairedPlannerGraph> preparePlannerGraph(
    const RouteGraph& gIn,
    const World* world,
    const NetData* net,
    const OsmAugmentedGraph* existingExtra,
    const PlanZone& zone,
    const ZoneFilters& filters,
    const TransportMode& transport);

/** Build a lightweight connected RouteGraph from tramway track polylines (for TransportMode == "tram"). */
RouteGraph buildTramRouteGraph(const std::vector<std::vector<float>>& tracks);

/**
 * Compute road-kilometre breakdown inside `zone` according to `filters` and `transport`.
 * Uses loaded `world` edges for fine-grained cycleway/sidewalk/bridge metadata when available,
 * seamlessly falling back to `RouteGraph` classes/flags for unloaded regional edges.
 */
ZoneRoadStats analyzeZoneRoads(
    const RouteGraph& g,
    const World* world,
    const std::vector<std::vector<float>>* tramTracks,
    const PlanZone& zone,
    const ZoneFilters& filters,
    const TransportMode& transport,
    const std::vector<uint8_t>* knownEdges = nullptr);

/** 3.0.5: Build covered vs remaining street segments inside `zone` for the Fog-of-War map overlay. */
ZoneCoverageOverlay buildZoneCoverageOverlay(
    const RouteGraph& g,
    const World* world,
    const PlanZone& zone,
    const ZoneFilters& filters,
    const TransportMode& transport,
    const std::vector<uint8_t>* knownEdges = nullptr);

/** 3.0.5: Compute elevation gain/loss, max grade, hill-adjusted duration, and e-bike battery usage along `line`. */
ElevationBatteryStats estimateElevationAndBattery(
    const std::vector<double>& line,
    const World* world,
    const FarGround* farGround,
    const TransportMode& transport,
    double ebikeSpeedKmh = 28.0,
    double customSpeedKmh = 0.0,
    double batteryWhCap = 500.0);

/**
 * 3.0.6: Build a per-segment terrain gradient and road-speed-bucket profile for an active route polyline
 * so RealWorldNavigator can forecast realistic ETA, detect ahead/behind pace, and learn rider speeds per segment.
 */
std::vector<RouteSegmentProfile> buildRouteSegmentProfile(
    const std::vector<double>& line,
    const RouteGraph* g,
    const World* world,
    const FarGround* farGround,
    const TransportMode& transport,
    double ebikeSpeedKmh = 25.0,
    double customSpeedKmh = 0.0);

/**
 * Construct transport-aware and cyclist-safety-aware `TourOptions` over `g`.
 * `sectorMask` (optional, size = edges): `2` = primary target sector, `1` = inside zone, `0` = connector outside zone.
 */
TourOptions buildTransportTourOptions(
    const RouteGraph& g,
    const World* world,
    const ZoneFilters& filters,
    const TransportMode& transport,
    const BikeSafetyConfig& bikeSafety,
    const std::string& strategy,
    const std::vector<uint8_t>* knownEdges = nullptr,
    const std::vector<uint8_t>* sectorMask = nullptr,
    double ebikeSpeedKmh = 28.0,
    double customSpeedKmh = 0.0,
    const std::string& rideProfile = "normal",
    const std::string& hillMode = "any",
    const std::vector<AvoidSpot>* avoidAreas = nullptr,
    const FarGround* farGround = nullptr,
    double chillStrength = 1.0,
    const std::vector<AvoidRoad>* avoidRoads = nullptr);

/** 3.0.6: Pick the nearest specific road edge and street name at world point `(wx, wz)` for blacklisting. */
std::optional<AvoidRoad> pickRoadAtPoint(
    const RouteGraph& g,
    const World* world,
    double wx,
    double wz,
    bool entireStreet = true);

/** 3.0.6: Extract grouped street list along route `ways` (with distance, climb & avoided state) for route editing. */
std::vector<RouteStreetItem> extractRouteStreets(
    const std::vector<int>& ways,
    const RouteGraph& g,
    const World* world,
    const FarGround* farGround,
    const std::vector<AvoidRoad>& avoidRoads);

/** 3.0.6: Extract grouped street list from a world polyline `[x0, z0, ...]` when `ways` are unavailable. */
std::vector<RouteStreetItem> extractLineStreets(
    const std::vector<double>& line,
    const RouteGraph& g,
    const World* world,
    const FarGround* farGround,
    const std::vector<AvoidRoad>& avoidRoads);

/** 3.1.8: Extract U-turn / cul-de-sac turnaround points (>= 155 deg reversal) from any world polyline `[x0, z0, ...]`. */
std::vector<TurnaroundPoint> extractRouteTurnarounds(const std::vector<double>& line);

/**
 * Partition all uncovered eligible streets in `req.zone` into a minimal-overlap multi-day campaign
 * starting from `req.start`, respecting `req.transport`, `req.filters`, and `req.bikeSafety`.
 */
Task<std::optional<SavedPlan>> planMultiDayZone(
    const RouteGraph& g,
    const World* world,
    const NetData* net,
    const std::vector<std::vector<float>>* tramTracks,
    MultiDayRequest req,
    std::function<void(double share)> progress = nullptr);

/**
 * 3.2.0: Fast incremental dead-end toggle on an existing SavedPlan using the active RouteGraph
 * without full multi-day regeneration:
 *  - `includeDeadEnds == false`: strips matched dead-end excursions in O(V+E), repairs junctions,
 *    and drops routes with no remaining fresh core streets while preserving ~100% of core coverage.
 *  - `includeDeadEnds == true`: splices attached dead-end trees into existing routes via Eulerian DFS
 *    and packs any overflow dead-end trees into compact clustered extra routes.
 */
Task<std::optional<SavedPlan>> togglePlanDeadEndsFast(
    const SavedPlan& basePlan,
    bool includeDeadEnds,
    const RouteGraph& g,
    const World* world,
    const NetData* net,
    const std::vector<std::vector<float>>* tramTracks,
    const PlannerSettings& settings,
    const FarGround* farGround = nullptr,
    const OsmAugmentedGraph* extraPaths = nullptr,
    std::function<void(const PlanProgressInfo&)> progress = nullptr);

/**
 * Dynamically recalculate `plan` mid-trip starting from `fromSpot` (current GPS or user-picked map point):
 * marks streets covered by `actualTrackLine` + completed days as known, replans the remainder of
 * `activeDayIndex`, and re-optimizes all remaining future days (`activeDayIndex + 1 .. N-1`).
 */
Task<std::optional<SavedPlan>> recalculatePlanFrom(
    const SavedPlan& plan,
    int activeDayIndex,
    const SpawnJson& fromSpot,
    const std::vector<double>& actualTrackLine,
    const RouteGraph& g,
    const World* world,
    const NetData* net,
    const std::vector<std::vector<float>>* tramTracks,
    std::function<void(double share)> progress = nullptr);

/** 3.0.4: Request parameters for smart "Go Home" routing from live GPS or current spot. */
struct HomeRouteRequest {
  SpawnJson from;
  SpawnJson home;
  TransportMode transport = "car";
  ZoneFilters filters;
  BikeSafetyConfig bikeSafety;
  HomeConfig homeCfg;
  double ebikeSpeedKmh = 28.0;
  double customSpeedKmh = 0.0;
  std::string rideProfile = "normal";
  std::string hillMode = "any";
  double ebikeBatteryWh = 500.0;
  std::vector<AvoidSpot> avoidAreas;
  std::vector<AvoidRoad> avoidRoads;
  const FarGround* farGround = nullptr;
  /** 3.1.8: optional OSM bikeable footpath geometry when `g` is an OsmAugmentedGraph. */
  const OsmAugmentedGraph* extraPaths = nullptr;
  /** Pre-covered edge mask (past tours / GPS history). */
  std::vector<uint8_t> knownEdges;
  /** Current session GPS breadcrumb [x0, z0, ...] so the return avoids retracing the outbound path. */
  std::vector<double> actualTrackLine;
};

/** 3.0.4: Planned "Go Home" route with uniqueness, safety, and detour metrics. */
struct HomeRouteResult {
  DayPlan route;
  double referenceMetres = 0;
  double referenceSeconds = 0;
  double detourRatio = 1.0;
  double uniqueShare = 1.0;
};

/**
 * 3.0.4: Compute a flexible, safe, and unique route home from `req.from` to `req.home`,
 * respecting transport mode, safety weights, already-covered streets, and `maxDetourFactor`.
 */
Task<std::optional<HomeRouteResult>> planRouteHome(
    const RouteGraph& g,
    const World* world,
    const NetData* net,
    const std::vector<std::vector<float>>* tramTracks,
    HomeRouteRequest req);

/** 3.0.6: Request for smart mid-trip route adaptation when pace + terrain can no longer meet time budget. */
struct PaceAdjustRequest {
  SpawnJson from;
  SpawnJson goal;
  TransportMode transport = "ebike";
  ZoneFilters filters;
  BikeSafetyConfig bikeSafety;
  std::optional<PlanZone> zone;
  /** Remaining time budget in seconds for reaching `goal` (already accounts for elapsed time). */
  double remainingBudgetSec = 3600.0;
  /** Predicted remaining ETA (seconds) of the previous route before adaptation. */
  double currentRemainingEtaSec = 0.0;
  /** Live calibrated rider pace profile (observed flat/uphill/downhill/road-class speeds). */
  RiderPaceProfile pace;
  double ebikeSpeedKmh = 25.0;
  double customSpeedKmh = 0.0;
  std::string rideProfile = "normal";
  std::string hillMode = "any";
  double ebikeBatteryWh = 500.0;
  std::vector<AvoidSpot> avoidAreas;
  std::vector<AvoidRoad> avoidRoads;
  /** True when user explicitly asked to replan with hillMode (e.g. "more hills" mid-navigation). */
  bool honorHillMode = false;
  const FarGround* farGround = nullptr;
  /** 3.1.8: optional OSM bikeable footpath geometry when `g` is an OsmAugmentedGraph. */
  const OsmAugmentedGraph* extraPaths = nullptr;
  std::vector<uint8_t> knownEdges;
  std::vector<double> actualTrackLine;
  /** Optional active multi-day plan + day index so skipped streets are shifted to future days. */
  std::optional<SavedPlan> activePlan;
  int activeDayIndex = -1;
};

/** 3.0.6: Result of smart terrain- and pace-aware route adaptation. */
struct PaceAdjustResult {
  DayPlan route;
  /** Realistic pace- & terrain-adjusted duration (s) of the adapted route. */
  double predictedSec = 0.0;
  /** Seconds saved compared to `currentRemainingEtaSec` (clamped >= 0). */
  double savedSec = 0.0;
  /** Fastest safe terrain-aware direct travel time to `goal` (s). */
  double directFastestSec = 0.0;
  /** True when time allowed a trimmed unique exploration loop; false when routed directly along fastest safe terrain path. */
  bool shortenedLoop = false;
  /** True when `predictedSec` fits within `remainingBudgetSec` (with 3% tolerance). */
  bool fitsBudget = false;
  /** Updated multi-day plan when `activePlan` had remaining future days. */
  std::optional<SavedPlan> updatedPlan;
};

/**
 * 3.0.6: Smartly adapt the remaining route to fit `req.remainingBudgetSec` using the rider's calibrated
 * segment speeds, uphill slowdowns, downhill speed gains, cyclist safety, and street uniqueness.
 */
Task<std::optional<PaceAdjustResult>> adaptRouteToTimeBudget(
    const RouteGraph& g,
    const World* world,
    const NetData* net,
    const std::vector<std::vector<float>>* tramTracks,
    PaceAdjustRequest req);

/** Convert a SavedPlan (single day when `dayIndex >= 0`, or all days when `dayIndex < 0`) to a GPX 1.1 document. */
GpxDocument savedPlanToGpx(
    const SavedPlan& plan,
    int dayIndex,
    const std::function<std::pair<double, double>(double x, double z)>& latLon);

// --- Local storage + JSON serialization (also used by net::ProgressSync) ---

inline constexpr const char* SAVED_PLANS_KEY = "fahrsim.savedPlans.v1";
inline constexpr const char* PLANNER_SETTINGS_KEY = "fahrsim.plannerSettings.v1";

Json savedPlanToJson(const SavedPlan& p);
std::optional<SavedPlan> savedPlanFromJson(const Json& j);

std::vector<SavedPlan> loadSavedPlans();
void saveSavedPlan(const SavedPlan& plan);
void deleteSavedPlan(const std::string& id);

PlannerSettings loadPlannerSettings();
void savePlannerSettings(const PlannerSettings& cfg);

/** 3.0.5: Export all plans, GPS tracks, simulated tours, favourites, home & settings into one JSON backup. */
std::string exportPlannerBackupJson();
/** 3.0.5: Import and safely merge a DriveSim JSON backup without overwriting unrelated existing items. */
BackupImportResult importPlannerBackupJson(const std::string& jsonText);

}  // namespace fs
