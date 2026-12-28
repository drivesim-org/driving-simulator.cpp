// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/bigmap.ts @ v1.7.7
/**
 * The full-screen map: the whole road network north up, where the car is,
 * where it has been, and – in a free drive – a way to put it anywhere: tap a
 * road, then "put the car here".
 *
 * Drag to move the map, pinch or use the wheel to zoom.  Everything works
 * with a finger, a mouse or the keyboard (arrows, + and -).
 *
 * 2.0: one map for all regions (docs/WORLD-MAP.md).  With a WorldLayer
 * (ui/worldlayer.h) the map zooms out beyond the loaded region: the countries'
 * outlines and every region there is, a tap picks one, "Open this map" hands
 * it to the game (BigMapHost::onOpenRegion).  Everything of it is marked
 * `// 2.0:`; without a layer the map is the original's.
 *
 * Not translated yet, and so behind hooks (ui/maphooks.h): the trams and buses (ui/transitmap.ts), the roadworks and
 * demonstrations, the fuels' names; ui/lessonroutes.ts is another translator's.
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/task.h"
#include "game/address.h"
#include "geo/gpx.h"
#include "geo/gpstracker.h"
#include "game/offlineareas.h"
#include "game/routeplanner.h"
#include "game/spawnplace.h"
#include "game/tour.h"
#include "game/tourlog.h"
#include "game/track.h"
#include "i18n/index.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/overlay.h"
#include "ui/addresspicker.h"
#include "ui/maphooks.h"
#include "ui/maplayers.h"
#include "ui/mapoverview.h"
#include "ui/mapstyle.h"
#include "ui/onlinesearch.h"
#include "ui/streetbook.h"
#include "ui/pathdraw.h"
#include "ui/placesearch.h"
#include "ui/worldlayer.h"
#include "spatial/far.h"
#include "world/mapexport.h"
#include "world/netindex.h"
#include "world/osmpaths.h"
#include "world/regions.h"
#include "world/types.h"
#include "world/world.h"

namespace fs {

/** A planned tour: what it comes to, and its line on the map (x, z, x, z, …). */
struct TourPreview {
  TourPlan plan;
  std::vector<float> line;
  /** the way (world/routegraph.ts) it begins behind: the road the car stood on */
  int from = 0;
  /** where it ends (a round trip: where it started) */
  SpawnJson end;
};

/** Periodic elapsed-minute timecode marker along a focused City 50 km / planned route ribbon. */
struct RouteTimecode {
  double sx = 0.0;
  double sy = 0.0;
  int minute = 0;
  bool isStart = false;
  bool isEnd = false;
};

/** Formats an elapsed minute count as a compact map pill label ("0m", "1m", ..., "59m", "1h", "1h05", ...). */
std::string formatRouteTimecode(int minute);

/**
 * Extracts zoom-adaptive, screen-space decluttered elapsed-minute timecodes ("0m", "1m", "2m", ...)
 * along a route polyline (`worldLine` in metres, `screenLine` in CSS px).
 */
std::vector<RouteTimecode> extractRouteTimecodes(const std::vector<double>& worldLine,
                                                 const std::vector<float>& screenLine,
                                                 double estSeconds, double fallbackSpeedKmh,
                                                 double W, double H, bool offsetStart = false);

/**
 * What the map asks of the game.  Members the original marks with `?` may be left
 * empty (`if (host.transit) …`); the others must be set.  Lists and objects the game
 * keeps are handed over as pointers (null: none) – they must hold until the map asks again.
 */
struct BigMapHost {
  World* world = nullptr;
  /** the roads of the whole map, where the road network itself is only loaded around the car (null: not read yet, or a map in one piece) */
  std::function<NetIndex*()> net;
  std::function<std::string()> lang;
  /** ? 3.1.3: switch active application language directly from Navigator Settings */
  std::function<void(const std::string& lang)> setLang = nullptr;
  /** the car: position and yaw (0 = north, positive = to the left) */
  struct Car {
    double x = 0;
    double z = 0;
    double yaw = 0;
  };
  std::function<Car()> car;
  DrivenPath* path = nullptr;
  /** the place on a road next to a point of the map where the car could stand, or null */
  std::function<std::optional<SpawnJson>(double x, double z)> spotAt;
  /** may the car be put somewhere else (a free drive)? */
  std::function<bool()> canTeleport;
  /** ? may a route or tour be planned from this map (defaults to canTeleport; true from Main Menu too)? */
  std::function<bool()> canPlan = nullptr;
  std::function<void(const SpawnJson& spot)> teleport;
  /** ? opened from the main menu, before a drive: a place tapped is offered as where the drive is to begin (`teleport`) – nothing to plan there yet */
  std::function<bool()> menu = nullptr;
  /** ? the fuel stations and car washes, the emergency vehicles of the traffic – and a fuel's price at a station (today's, or a typical one) */
  std::function<const std::vector<MapService>*()> services = nullptr;
  std::function<const std::vector<MapEmergency>*()> emergencies = nullptr;
  struct FuelPrice {
    double price = 0;
    bool live = false;
  };
  std::function<FuelPrice(const MapService& s, const std::string& fuel)> fuelPrice = nullptr;
  /** ? the name of the service the prices come from (shown under them when they are today's) */
  std::function<std::string()> priceSource = nullptr;
  /** `{ kind: 'em'; id } | { kind: 'event'; ev }` */
  struct WatchPoint {
    /** 'em' | 'event' | 'ped' (v223/b) */
    std::string kind;
    int id = 0;
    std::optional<RoadEventInfo> ev;
  };
  /** ? watch an emergency vehicle, a demonstration or a site of roadworks */
  std::function<void(const WatchPoint& what)> watchPoint = nullptr;
  /** (v223/b, issue #6 item 5) ? somebody on foot near a place of the map, to be watched (`kind` 'ped' of watchPoint) – 0: nobody there */
  std::function<int(double x, double z)> personNear = nullptr;
  /** ? the stops of trams and buses (for the search field) */
  std::function<const std::vector<StopSource>*()> stops = nullptr;
  /** ? the roadworks and demonstrations of the day (sim/roadevents.ts) – drawn with their icons, the march's way in red */
  std::function<const std::vector<RoadEventInfo>*()> events = nullptr;
  /** the address list, for adding a place by its address (null: there is none) */
  std::function<Task<AddressIndex*>()> loadAddresses;
  /** ? 3.1.9: already-loaded address index for zero-latency reverse building lookup on map taps (null until loaded) */
  std::function<const AddressIndex*()> addressesNow = nullptr;
  /** the place on the road in front of an address, or null */
  std::function<std::optional<SpawnJson>(const AddressHit& hit)> spotOf;
  /**
   * A drive to these places, in this order – or along a tour that was planned
   * (planTour).  `self`: the player drives and is shown the way; otherwise
   * the car drives by itself.  (`tour`: null, or one that holds for the call.)
   */
  std::function<void(const std::vector<SpawnJson>& stops, bool self, const TourPreview* tour)> startTrip;
  /** ? start a set route (game/routepresets.ts) from where the vehicle stands */
  std::function<void(const std::string& id)> startPreset = nullptr;
  /**
   * A tour of about `metres` through as many different streets as possible,
   * from where the car stands back to there – or on to `end`.  Null: none found.
   */
  std::function<Task<std::optional<TourPreview>>(double metres, std::optional<SpawnJson> end, std::function<void(double share)> progress)> planTour;
  /** are the roads of the whole map known (for planning ways through it)? */
  std::function<bool()> roadsKnown;
  /** ? i18n key (`routeWhy.*`) explaining why the last tour or route failed (empty: none) */
  std::function<std::string()> routeFailReason = nullptr;
  /** what a tour is to lead along (kept in the settings) */
  std::function<TourPrefs()> tourPrefs;
  std::function<void(const TourPrefs& p)> setTourPrefs;
  /**
   * ? Where trams can go: the tracks of trams and regional trams (x, z, … per
   * piece) and their stops – `version` changes when the tracks were read anew.
   * Null while they are not read.
   */
  struct Tramways {
    int version = 0;
    std::vector<std::vector<float>> tracks;
    struct Stop {
      double x = 0;
      double z = 0;
      std::string name;
    };
    std::vector<Stop> stops;
  };
  std::function<const Tramways*()> tramways = nullptr;
  /** is a drive to places or a tour under way? – and a way to end it */
  std::function<bool()> tripActive;
  std::function<void()> endTrip;
  /** latitude and longitude of a point of the map */
  std::function<std::pair<double, double>(double x, double z)> latLon;
  /** aerial photographs under the roads: has the player switched them on? (they come from a server of the land survey) */
  std::function<bool()> aerial;
  std::function<void(bool on)> setAerial;
  /** ? the trams and buses of the timetables and the stops, for the map (src/ui/transitmap.ts) – null: none */
  std::function<TransitSource*()> transit = nullptr;
  /** ? watch one of them: the camera goes with it (in a free drive) */
  std::function<void(const WatchRequest& v)> watch = nullptr;
  /** ? 2.6 (lane c): "Ride this line" – the camera on a vehicle of a line for its whole course */
  std::function<void(const LineRideRequest& r)> ride = nullptr;
  /** "Set the clock to its next departure" of a line's card (ui/transitmap.h: TransitHost::clockTo) */
  std::function<void(const LineRideRequest& r)> clockTo = nullptr;
  /** ? the roads as the route planner sees them, for laying a way drawn on the map onto them (null: not read yet) */
  std::function<const RoadSource*()> roads = nullptr;
  /** ? the aeroplane is flown: it is put somewhere in the air, `height` metres above the ground there */
  std::function<bool()> flying = nullptr;
  std::function<void(const SpawnJson& spot, double height)> teleportAir = nullptr;
  /** ? the area of the world in memory, where a car may be put down: the line round it (x1, z1, x2, z2 per side) – null: not shown */
  std::function<const std::vector<float>*()> loadedArea = nullptr;
  /** ? 3.0.7: loaded tile building footprints & heights for 2D/2.5D schematic map rendering */
  std::function<const Footprints*()> buildings = nullptr;
  /** ? 3.0.7: coarse FarGround urban density grid for built-up area shading outside loaded tiles */
  std::function<const FarGround*()> farGround = nullptr;
  /** ? may a car be put down at (x, z) now ('ok'; 'outside': not on the loaded area; 'no': not now) – and put it there (game/spawncar.ts) */
  std::function<std::string(double x, double z)> canSpawnCar = nullptr;
  std::function<void(double x, double z)> spawnCar = nullptr;
  std::function<void()> close;

  // 2.0: one map for all regions (used only when the map has a WorldLayer)
  /** ? the id of the region that is loaded – '' (WorldLayer::SITE): the site's own map; left empty: the site's own map */
  std::function<std::string()> region = nullptr;
  /** ? the player chose another region on the map ("Open this map"): save it in the settings and load it */
  std::function<void(const Region& r)> onOpenRegion = nullptr;
  /** ? "Put the car here" on a road of a region that is not loaded: the game loads that region and begins a free drive there (game/startat.h) */
  std::function<void(const Region& r, const SpawnJson& spot)> startInRegion = nullptr;
  /** ? where a region's files are (its net.bin.gz and map.json; ending in '/') – left empty: map-assets (world/regions.h), the site's own map not at all */
  std::function<std::string(const std::string& id)> regionFiles = nullptr;
  /** ? 3.0.0: offline map region exporter source (null: export button hidden) */
  std::function<RegionExportSource()> exportSource = nullptr;
  /** ? 3.1.2: activate an on-device offline MapPack id immediately (empty string = return to online map). */
  std::function<Task<bool>(const std::string& packId)> activateOfflinePack = nullptr;
  /** ? 3.1.2: currently active offline MapPack id (empty when reading online). */
  std::function<std::string()> activeOfflinePackId = nullptr;
  /** ? 3.0.0: other online players in the session, drawn with car icons and click-to-teleport */
  struct RemotePlayer {
    std::string id;
    std::string name;
    double x = 0;
    double z = 0;
    double yaw = 0;
    std::string paint;
    double speedKmh = 0;
    std::string vehicleKind;
  };
  std::function<std::vector<RemotePlayer>()> remotePlayers = nullptr;

  // 3.0.3: Zone analyzer, multi-day transport/bike-safe planner, live GPS+IMU navigator, GPX import
  std::function<ZoneRoadStats(const PlanZone& zone, const ZoneFilters& filters, const TransportMode& transport)> analyzeZone = nullptr;
  std::function<ZoneCoverageOverlay(const PlanZone& zone, const ZoneFilters& filters, const TransportMode& transport)> zoneCoverageOverlay = nullptr;
  std::function<Task<std::optional<SavedPlan>>(MultiDayRequest req, std::function<void(double share)> progress)> planMultiDay = nullptr;
  /** 3.2.0: Fast incremental dead-end toggle on an existing SavedPlan using the cached RouteGraph. */
  std::function<Task<std::optional<SavedPlan>>(
      const SavedPlan& basePlan, bool includeDeadEnds, const PlannerSettings& settings,
      std::function<void(const PlanProgressInfo&)> progress)> togglePlanDeadEnds = nullptr;
  /** 3.3.4: Overlap statistics (km driven once / twice / ..., busiest places) of a plan on the active planner graph. */
  std::function<std::optional<PlanOverlapStats>(const SavedPlan& plan)> planOverlapStats = nullptr;
  std::function<Task<std::optional<SavedPlan>>(const SavedPlan& plan, int activeDayIndex, const SpawnJson& fromSpot, const std::vector<double>& actualTrack, std::function<void(double share)> progress)> recalculatePlan = nullptr;
  std::function<Task<std::optional<HomeRouteResult>>(HomeRouteRequest req)> planHomeRoute = nullptr;
  std::function<Task<std::optional<PaceAdjustResult>>(PaceAdjustRequest req)> adaptRouteForPace = nullptr;
  std::function<void(double savedSec)> notePaceAdjusted = nullptr;
  std::function<void(double plannedSec)> setGpsPlannedDuration = nullptr;
  std::function<std::optional<AvoidRoad>(double wx, double wz, bool entireStreet)> pickRoadAt = nullptr;
  std::function<std::vector<RouteStreetItem>(const std::vector<int>& ways, const std::vector<double>& line)> routeStreets = nullptr;
  std::function<std::vector<double>()> gpsActiveRouteLine = nullptr;
  std::function<LiveNavState()> gpsNavState = nullptr;
  std::function<std::vector<double>()> gpsRecordedLine = nullptr;
  std::function<std::vector<double>()> gpsCountedLine = nullptr;
  std::function<std::vector<double>()> gpsUncountedLine = nullptr;
  std::function<void(bool count)> setCountUnique = nullptr;
  std::function<int(double seconds)> uncountLastSeconds = nullptr;
  std::function<void(bool hasHome, double hx, double hz, double cruiseKmh, double budgetSec, double bufferSec)> setGpsHomeBudget = nullptr;
  std::function<ElevationBatteryStats(const std::vector<double>& line, const TransportMode& transport, double ebikeKmh, double customKmh, double battWh)> estimateRouteElev = nullptr;
  std::function<bool(const std::vector<double>& routeLine, const std::string& transport, const std::string& title, const std::string& planId, int dayIndex)> startGpsNav = nullptr;
  /** 3.0.8: Start a simulated test route in Live Navigator without needing hardware GPS. */
  std::function<bool(const std::vector<double>& routeLine, const std::string& transport, const std::string& title)> startTestNav = nullptr;
  std::function<std::optional<GpsTrackRecord>(bool save)> stopGpsNav = nullptr;
  /** 3.3.6: pause / resume the live navigation by hand (no recording, guidance or timers meanwhile). */
  std::function<void(bool paused)> pauseGpsNav = nullptr;
  std::function<void()> retryGpsNav = nullptr;
  std::function<void(const std::vector<double>& routeLine, const std::string& planId, int dayIndex)> updateGpsNavRoute = nullptr;
  /** 3.1.2: Switch active GPS navigator transport mode mid-trip (updates ETA/pace/sim speed). */
  std::function<void(const std::string& transport, double cruiseKmh)> setGpsTransport = nullptr;
  std::function<std::optional<GpsTrackRecord>()> currentGpsRecord = nullptr;
  std::function<GpsTrackerConfig()> gpsConfig = nullptr;
  std::function<void(const GpsTrackerConfig&)> setGpsConfig = nullptr;
  std::function<std::pair<double, double>(double lat, double lon)> worldFromLatLon = nullptr;
  /** 3.1.8: Bikeable OSM footpaths / park & pedestrian paths for map rendering and unique-route coverage. */
  std::function<const OsmPathNetwork*()> osmBikePaths = nullptr;
  std::function<void(double minX, double minZ, double maxX, double maxZ)> requestOsmBikePaths = nullptr;
  std::function<void(const SavedPlan& plan, int dayIndex, bool self)> startSavedDay = nullptr;
  std::function<void(const GpsTrackRecord& rec, bool self)> startGpsTrackIn3d = nullptr;
  std::function<Task<std::optional<std::string>>()> pickGpxFile = nullptr;
};

/** 3.0.0: process-level remote-player provider for the big map (registered by net/online while a session runs). */
using BigMapRemoteProvider = std::function<std::vector<BigMapHost::RemotePlayer>()>;
void setBigMapRemoteProvider(BigMapRemoteProvider fn);
BigMapRemoteProvider getBigMapRemoteProvider();

class BigMap {
 public:
  /** 2.0: roads that came into the world: their names are kept for the search field (ui/streetbook.h) */
  void noteStreets(const std::vector<Edge*>& edges);

  /** (2.0: `world`: the layer of all regions – null: the map of the loaded region alone, as in 1.7.7) */
  explicit BigMap(BigMapHost host, std::shared_ptr<WorldLayer> world = nullptr);
  ~BigMap();
  BigMap(const BigMap&) = delete;
  BigMap& operator=(const BigMap&) = delete;

  /** (the original's getter `isOpen`) */
  bool isOpen() const { return static_cast<bool>(node); }
  const char* perfSceneTag() const { return nav25dActive() ? "map-2.5d" : (navMapView ? "map-nav" : "map"); }
  /** 2.6 (lane c): the layer of the trams and buses – the list of lines, a line's card (for the tests) */
  TransitLayer* transitLayer() const { return transit.get(); }

  /** `close`: a close-up of where the car is (for comparing the model with the aerial photograph). */
  void open(const dom::El& parent, bool close = false);

  /** Open the panel for planning a drive (the map must be open). */
  void plan();
  /** Rebuild the planning panel if it is open (e.g. once net.bin.gz finishes loading). */
  void refreshPlan();
  /** Refresh live GPS HUD / Rain Lock banner without rebuilding scrolling inputs (3.0.3). */
  void refreshGpsHud();
  /** Request an animation-frame repaint of the map canvas (e.g. when live NVV transit updates arrive). */
  void redraw();
  /** 3.1.8: Notify open map that bikeable OSM footpaths arrived (invalidate caches, refresh zone stats, repaint). */
  void onOsmBikePathsLoaded();

  void close();

  // 2.0: ------------------------------------------------------------------------------
  /** the layer of all regions, given later than the map was made (null: none) */
  void setWorld(std::shared_ptr<WorldLayer> world);
  /** Every region in view – what the globe in the map's bar does; again: back to the view before.  (The map must be open.) */
  void showAllRegions();
  /** Show a region on the world and select it (its card opens); the loaded one: back into it.  (The map must be open.) */
  void showRegion(const std::string& id);
  // 2.4 (lane p): the photo viewer's panorama is drawn under the page – the map steps aside meanwhile (hidden), and
  // the players' photos that came are drawn at once (net/online.h)
  void setHidden(bool hidden);
  void photosCame();
  /** the region the player has selected on the map (null: none) */
  const Region* chosenRegion() const;

  // --- v223/b (issue #6 item 8): "where is this sign?" ---
  /** The map to a road sign: centred on it, close up, a marker where it stands and its compact sign banner (`title`: what the sign is; `otherSame`: optional nearby posts with the same sign code).  (The map must be open.) */
  void showSign(double x, double z, const std::string& title,
                std::vector<std::array<double, 2>> otherSame = {});
  /** where the sign shown is marked (null: none) */
  std::optional<std::array<double, 2>> signMark;
  /** 3.3.1: Other loaded posts carrying the same sign code, shown as secondary markers while inspecting a sign. */
  std::vector<std::array<double, 2>> otherSignMarks;
  // --- end v223/b ---

  /** 3.1.6: Vivid unique high-contrast color palette (16 curated neon tones + golden-angle HSL fallback for 17+). */
  static std::string routeBatchColorHex(size_t idx);
  static void routeBatchColorRgb(size_t idx, float& r, float& g, float& b);

 private:
  struct Pointer {
    double x = 0;
    double y = 0;
  };
  /** one line of roads to stroke: the points of its pieces, one after the other (what the original keeps as a Path2D) */
  struct RoadPath {
    std::vector<double> xy;
    /** where each piece begins in `xy` (index of its first number) */
    std::vector<size_t> starts;
    void moveTo(double x, double z) {
      starts.push_back(xy.size());
      xy.push_back(x);
      xy.push_back(z);
    }
    void lineTo(double x, double z) {
      xy.push_back(x);
      xy.push_back(z);
    }
    /** `g.stroke(path)` */
    void stroke(const Ctx2D& g) const;
  };

  BigMapHost host;
  dom::El node;
  Canvas canvas;
  dom::El spotBar;
  /** which of the layers are shown (maplayers.ts) */
  LayerFlags layers = loadLayers();
  double cx = 0;
  double cz = 0;
  double scale = 0.25;
  bool showPath = true;
  std::optional<SpawnJson> spot;
  /** 3.1.9: Highlighted building footprint when the user tapped directly on a house on the map. */
  std::optional<Footprints::BuildingHit> selectedBuilding;
  /** 3.1.9: Generation token preventing stale async reverse-geocoding responses from overwriting a newer tap. */
  uint64_t spotLookupGen = 0;
  /** the places of a demonstration drive being planned (kept while the map is closed) */
  std::vector<SpawnJson> stops;
  dom::El planBox;
  /** the tour that was planned for the places as they are now, and the length asked for (km) */
  std::optional<TourPreview> tour;
  double tourKm = 10;
  std::string tourNote;
  /** the line of a tour driven before, shown on the map */
  std::optional<std::vector<float>> pastTour;
  /** the tram tracks as one path (world coordinates), and for which version of them it was made */
  std::optional<RoadPath> tramPath;
  int tramVersion = -1;
  /** a tour is being worked out (the button waits) */
  bool planning = false;
  dom::El scaleBar;
  dom::El scaleText;
  dom::El credit;
  int frame = 0;
  /** 3.0.8: Bounded layout-wait retries when BigMap::draw runs before the canvas gets non-zero CSS dimensions. */
  int drawLayoutRetries = 0;
  /** (in the order the fingers came down, as the original's Map keeps them) */
  std::vector<std::pair<int, Pointer>> pointers;
  double moved = 0;
  double pinch = 0;
  double pinchAngle = 0;
  double pinchMidY = 0;
  bool shiftDragOrient = false;
  std::unique_ptr<AerialCache> photos;
  /** the trams and buses and the stops (transitmap.ts – null until it is translated), drawing a way (pathdraw.ts), the grip of the panel for planning */
  std::unique_ptr<TransitLayer> transit;
  std::unique_ptr<PathDrawer> drawer;
  std::function<void()> ungrip;
  /** the height the aeroplane is put at (m above the ground) */
  double airHeight = 600;
  /** the listeners on the window (resize, keydown, focus), to take them away again */
  int onResize = 0;
  int onKey = 0;
  int onFocus = 0;
  /** (what waits for something – a tour being planned, the player's position – looks here whether the map is still there) */
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);

  /** the fields of the two address pickers (the map's search, the panel for planning): their callbacks empty them */
  dom::El searchInput;
  dom::El planInput;

  std::string t(const std::string& key, const TrParams& params = {}) const;
  bool canPlanNow() const;
  Pointer* pointer(int id);
  Task<AddressSearchOf<PlaceHit>> loadSearch();
  Task<AddressSearchOf<AddressHit>> loadPlanSearch();
  void fillPlan();
  void planChanged();
  Task<void> planIt(dom::El km, dom::El planBtn, dom::El statusBox);
  Task<void> locateMe(dom::El me);
  /** Move and zoom the map so that a line (x, z, x, z, …) is in view. */
  void showAll(const std::vector<float>& line);
  void key(dom::Event& e);
  /** Zoom by a factor; the point of the screen under (px, py) keeps its place (default: the middle). */
  void zoom(double factor, std::optional<double> px = std::nullopt, std::optional<double> py = std::nullopt);
  /** A tap at a point of the screen: the nearest place on a road. */
  void choose(double px, double py);
  /** The lines of public transport as the search may find them. */
  std::vector<LineSource> lineSources();
  /** The map to a place (a search hit, the player's position): centred, zoomed to `scale` at least, its place panel open. */
  void goTo(double x, double z, double scale, const std::string& name);
  /** A short line in the place panel (a position that could not be found). */
  void note(const std::string& text);
  /** The place panel for a point of the map: the road there, and what can be done (go there, plan a drive, start from it). */
  void showSpot(double x, double z, const std::string& name = "");
  Task<void> resolveSpotAddressAsync(uint64_t gen, double tapX, double tapZ,
                                     std::optional<Footprints::BuildingHit> bldg,
                                     dom::El titleEl, dom::El subEl, dom::El copyBtn);
  /** The roadworks (an orange sign) and demonstrations (a red one, the march's way in red dashes) in view. */
  void drawEvents(const Ctx2D& g, double W, double H, double s);
  /** The roadworks or demonstration whose sign is under a point of the map (null: none). */
  std::optional<RoadEventInfo> eventAt(double px, double py, double W, double H);
  /** 3.0.0: remote online players for the map (host callback or live Online provider) and their spot card. */
  std::vector<BigMapHost::RemotePlayer> remoteList() const;
  void showRemote(const BigMapHost::RemotePlayer& p);
  std::string selectedRemote;
  void draw();
  void drawBuildings(const Ctx2D& g, double W, double H, double s, double minX, double minZ, double maxX, double maxZ, bool aerial, bool pass25d);
  void drawScale(double W, double s, bool aerial);

  // 2.0: the aerial layer for all of Germany and beyond (ui/bigmap_aerial.cpp, reality/aerial.h) --
  /** whose pictures are on the screen (the map's corner) – set by drawAerialLayer */
  std::string aerialCredit;
  /** draw the aerial photographs for the picture of W × H CSS pixels (in screen pixels; under the roads) */
  void drawAerialLayer(const Ctx2D& g, double W, double H, double dpr, bool fastInteractive = false);
  /** the switch of the aerial photographs, in the panel of layers (off until ticked: ticking it is the player's word that they may be fetched) */
  dom::El aerialSwitch();

  // 2.0: one map for all regions ----------------------------------------------------------
  std::shared_ptr<WorldLayer> worldLayer;
  /** the region the player has tapped (its card is open) – by its id, which is '' for the site's own map */
  std::optional<std::string> chosen;
  /** the view the globe button left (it goes back there) */
  struct View {
    double cx = 0;
    double cz = 0;
    double scale = 0;
  };
  std::optional<View> worldBack;
  /** the card of a region (beside the place panel, in the column of the map's controls), the globe in the bar */
  dom::El regionBar;
  dom::El worldBtn;
  /** was the last picture the world's (below WorldLayer::WORLD_SCALE)? – the card follows it */
  bool worldFar = false;
  /** the map waits for the layer to be loaded (once) */
  bool worldAwaited = false;

  /** is there a layer with regions to show? */
  bool worldOn() const;
  /** the farthest out the map goes: the original's MIN_SCALE, WorldLayer::MIN_SCALE with the world */
  double minScale() const;
  /** the id of the loaded region (host.region) */
  std::string currentRegion() const;
  /** the map's view, for the layer */
  MapView view() const;
  /** [minX, minZ, maxX, maxZ] the middle of the map may lie in: the loaded map, or everything the world shows */
  std::array<double, 4> reach() const;
  Task<void> awaitWorld();
  /** a tap at (x, y) of the picture, for the world: true when it was the world's (a region chosen, back into the loaded one) */
  bool worldTap(double x, double y);
  void chooseRegion(const Region& r);
  /** back into the loaded region: the view the globe left, else where the car is */
  void backToMap();
  /** the card: the chosen region with "Open this map", far out also the way back */
  void fillRegion();
  /** the regions as the search field finds them */
  std::vector<RegionSource> regionSources() const;

  // 2.0: the map's look (ui/mapstyle.h) -------------------------------------------------------
  /** the style and the online search, as the player chose them (kept on this device) */
  MapPrefs prefs = loadMapPrefs();
  /** the button of the bar that switches between the dark and the light map */
  dom::El styleBtn;
  /** 3.1.3: duplicate Day/Night toggle inside Map Layers + map rotation compass & 2.5D tilt toolbar buttons */
  dom::El layersThemeBtn;
  dom::El compassBtn;
  dom::El tiltToolbarBtn;
  const MapStyle& style() const { return mapStyleOf(prefs.style); }
  /** the light map or the dark one (kept) */
  void setStyle(const std::string& name);

  // 2.0: the schema of the whole map (ui/mapoverview.h): every road of the network, every place's name ------
  std::unique_ptr<MapOverview> own;
  /** the overview of the loaded map (made anew when its road network is another) */
  MapOverview& ownOverview();

  // 2.0: the search finds everything ---------------------------------------------------------------------
  /** the streets of the pieces loaded so far (ui/streetbook.h) */
  StreetBook streets;
  /** how many roads of the world were looked at for their names (they are looked at again when there are more) */
  uint64_t streetsSeen = 0;
  /** what is offered before anything is typed: the towns of the map, the biggest and nearest first */
  std::vector<PlaceHit> browsePlaces();
  /** the online place search's hits (ui/onlinesearch.h) as the map leads to them */
  Task<std::vector<PlaceHit>> searchOnline(std::string q);
  /** (what the search gets once the map is gone) */
  static Task<std::vector<PlaceHit>> noPlaces();

  // 2.0: the regions that are not loaded, drawn as their schema once one zooms into them ------------------
  struct Foreign {
    std::string id;
    std::unique_ptr<MapOverview> ov;
    bool loading = true;
    bool failed = false;
    /** when it was last in view (for keeping only the last few) */
    double used = 0;
  };
  std::vector<std::shared_ptr<Foreign>> foreign;
  /** the region whose road the place panel is for (empty: the loaded map's) */
  std::optional<std::string> foreignSpot;
  Foreign* foreignOf(const std::string& id);
  /** the regions in view large enough to be drawn: fetched where they are not yet; drawn where they are */
  void drawForeign(const Ctx2D& g, const MapView& v, double dpr, const MapStyle& st, std::vector<LabelBox>& taken);
  Task<void> loadForeign(std::shared_ptr<Foreign> f, std::string base);
  /** a tap on a road of a region that is not loaded: its place panel (true: there was one) */
  bool foreignTap(double x, double y);
  void showForeignSpot(const Region& r, const OverviewSpot& at);

  // 3.0.0 / 3.1.2: Google Maps / CoMaps-grade Offline Map Areas manager & .tar exporter ---------------
  bool exportMode = false;
  bool exportCollapsed = false;
  bool exporting = false;
  /** "download" | "saved" */
  std::string exportTab = "download";
  /** 0 = none (map pan), 1..4 = TL/TR/BL/BR corner resize, 5 = move entire box */
  int exportDrag = 0;
  RegionExportBounds exportBox;
  OfflineAreaOptions offlineOpt;
  bool offlineNameEdited = false;
  bool showSavedOfflineOnMap = true;
  bool showSavedOfflineLayerAlways = false;
  std::optional<plat::StorageRoom> offlineQuota;
  std::string offlineStatusText;
  std::string offlineBusyAreaId;
  dom::El exportBtn;
  dom::El exportCard;
  dom::El exportCollapseBtn;
  dom::El exportTabsEl;
  dom::El exportMiniBarEl;
  dom::El exportTabDlBtn;
  dom::El exportTabSavedBtn;
  dom::El exportBodyEl;
  dom::El exportStatsEl;
  dom::El exportBreakdownEl;
  dom::El exportWarnEl;
  dom::El exportProgWrapEl;
  dom::El exportProgFillEl;
  dom::El exportSaveBtn;
  dom::El exportDownloadBtn;
  dom::El exportCancelBtn;
  dom::El exportStatusEl;
  std::shared_ptr<bool> exportCancel;
  void setExportMode(bool on);
  void setExportCollapsed(bool collapsed);
  void setExportPresetKm(double km);
  void fitExportToView();
  void renderExportCard();
  void updateExportCard();
  void drawExportBox(const Ctx2D& g, double W, double H, double s);
  void drawSavedOfflineAreas(const Ctx2D& g, double W, double H, double s);
  int hitExportHandle(double px, double py) const;
  Task<void> refreshOfflineStorageQuota();
  Task<void> runOfflineExport();
  Task<void> runOfflineSaveArea(std::string replaceAreaId = "");
  Task<void> runOfflineExportSavedTar(SavedOfflineArea area);
  Task<void> runOfflineDeleteArea(std::string areaId);
  Task<void> runOfflineActivatePack(std::string packId);

  // 3.0.3: Fullscreen planner tabs, zone selection, multi-day campaigns, live GPS+IMU & Rain Lock -----
  bool planExpanded = false;
  /** "route" | "zone" | "saved" | "gps" | "settings" */
  std::string planTab = "route";
  PlannerSettings plannerCfg = loadPlannerSettings();
  PlanZone zoneSpec;
  bool zoneInit = false;
  bool zoneSelectMode = false;
  /** 0 = none, 1..4 = box corners, 5 = center/move, 6 = circle radius rim */
  int zoneDrag = 0;
  std::string zoneTitleInput;
  std::string zoneDateInput;
  std::string saveTitleInput;
  std::string saveDateInput;
  std::string planStatusMsg;
  std::optional<SpawnJson> zoneStartSpot;
  /** "" | "zoneStart" | "recalcPoint" */
  std::string mapPickPurpose;
  std::string recalcTargetPlanId;
  int recalcTargetDayIdx = 0;
  std::optional<SavedPlan> previewPlan;
  int previewDayIndex = -1;  // -1 = show all days
  std::optional<std::vector<float>> previewGpsLine;
  std::optional<std::vector<float>> previewGpsUncountedLine;
  std::optional<GpsTrackRecord> previewGpsRecord;
  dom::El trackPreviewBar;
  bool multiDayPlanning = false;
  int multiDayProgressPct = 0;
  /** 3.2.0: Strictly monotonic multi-day planning progress snapshot & live in-place DOM handles. */
  PlanProgressInfo multiDayProgressInfo;
  double multiDayStartMs = 0.0;
  int multiDayJobId = 0;
  dom::El batchProgFillEl;
  dom::El batchProgPctEl;
  dom::El batchProgStageEl;
  dom::El batchProgDetailEl;
  dom::El zoneProgFillEl;
  dom::El zoneProgPctEl;
  dom::El zoneProgStageEl;
  dom::El zoneProgDetailEl;
  /** 3.2.0: Persistent last generated City 50 km / multi-day batch + paired Dead-Ends ON/OFF cache + idempotency feedback. */
  std::optional<SavedPlan> lastGeneratedBatch;
  std::string activeBatchBaseSig;
  std::optional<SavedPlan> cachedBatchDeadOn;
  std::optional<SavedPlan> cachedBatchDeadOff;
  bool batchAlreadyPulseActive = false;
  std::string batchAlreadyNotice;
  int batchPulseToken = 0;
  dom::El city50TopBtn;
  dom::El batchFloatBar;
  dom::El batchReopenPill;
  dom::El batchVisPill;
  std::string lastBatchReopenUiKey;
  /** 3.3.1: Temporarily hide City 50 km / multi-day route polylines without discarding the generated batch. */
  bool batchLinesHidden = false;
  bool batchLinesAutoHiddenForSign = false;
  /** 3.3.1: Whether extra action buttons are expanded inside the compact Sign-on-Map banner. */
  bool signActionsExpanded = false;
  dom::El zoneBar;
  dom::El gpsHudBox;
  dom::El rainLockOverlay;
  dom::El rainHudBox;
  dom::El rainFillEl;
  bool rainLocked = false;
  bool rainWasPlanOpen = false;
  bool rainHolding = false;
  double rainHoldStartMs = 0;
  double rainHoldDownX = 0;
  double rainHoldDownY = 0;
  int rainHoldPointerId = -1;
  int rainHoldRaf = 0;
  double lastRainEscMs = 0;

  // 3.0.4: Administrative city boundaries, forced vertical mode + scale, GPS permission button
  std::string citySearchInput;
  bool citySearching = false;
  std::string cityBoundaryStatus;
  std::vector<AdminBoundaryHit> cityCandidates;
  std::string gpsPermState = "unknown";
  bool gpsPermQueried = false;
  bool gpsPermRequesting = false;
  bool homeRouting = false;
  bool paceAdjusting = false;
  // 3.0.5: Fog-of-War coverage overlay & freehand lasso polygon drawing
  bool showCoverageOverlay = false;
  bool zoneDrawMode = false;
  bool lassoDrawing = false;
  std::vector<double> lassoPoints;
  std::optional<ZoneCoverageOverlay> coverageCache;
  // 3.0.6: Performance caches, road-level blacklist, Live Navigator map view, and pre-trip route preview/editor
  std::optional<ZoneRoadStats> cachedZoneStats;
  std::string cachedZoneStatsKey;
  double lastZoneBarAnalyzeMs = 0;
  std::vector<PlaceJson> cachedSortedPlaces;
  bool sortedPlacesBuilt = false;
  bool avoidRoadEntireStreet = true;
  bool navMapView = false;
  bool navReplanDrawerOpen = false;
  // 3.1.2: Live transport switch prompt & route recalculation state
  bool transportPromptOpen = false;
  std::string transportPromptFrom;
  std::string transportPromptTo;
  bool routePreviewOpen = false;
  bool routePreviewStreetsOpen = false;
  /** 3.0.6/3.0.8: Google-Maps-grade navigator camera & HUD state. */
  std::string navCamMode = "25d";
  /** 3.0.8: Independent 2.5D tilt vs 2D flat (never dropped silently on pan) and North-Up vs Heading-Up. */
  bool navPitch25d = true;
  bool navNorthUp = false;
  bool navFreePan = false;
  bool navAutoZoom = true;
  bool navHeadingInit = false;
  bool testRouteStarting = false;
  double navSmoothHeadingDeg = 0.0;
  dom::El navTopBar;
  dom::El navDockBar;
  dom::El navReplanBox;
  dom::El navFabBox;
  dom::El navSpeedoBox;
  dom::El navHorizonEl;
  dom::El navToastEl;
  dom::El routePreviewBar;
  /** 3.1.6 / 3.1.8: Compact floating multi-route legend bar + touch overlap disambiguation sheet. */
  dom::El batchRoutesBar;
  bool batchRoutesBarOpen = false;
  bool batchSoloMode = false;
  bool batchListExpanded = false;
  /** 3.3.4: overlap statistics card of the batch bar (open flag + cache keyed by plan signature). */
  bool batchStatsOpen = false;
  std::string overlapStatsKey;
  std::optional<PlanOverlapStats> overlapStatsCache;
  dom::El buildOverlapStatsCard(const SavedPlan& plan);
  dom::El routePickPopup;
  std::vector<int> routePickCandidates;
  struct RouteBadgeAnchor {
    int dayIndex = 0;
    double x = 0.0, y = 0.0;
  };
  struct RouteHit {
    int dayIndex = -1;
    double distPx = 1e9;
  };
  std::vector<RouteBadgeAnchor> lastRouteBadges;
  dom::El openNavTopBtn;
  double navToastUntilMs = 0.0;
  int navToastRaf = 0;
  /** 3.0.8: Draggable, non-overlapping speedometer position (normalized viewport ratio, persisted in localStorage). */
  bool speedoCustomPos = false;
  double speedoPosX = 0.025;
  double speedoPosY = 0.18;
  bool speedoDragging = false;
  int speedoDragPointerId = -1;
  double speedoDragStartX = 0.0;
  double speedoDragStartY = 0.0;
  double speedoBoxStartLeft = 0.0;
  double speedoBoxStartTop = 0.0;
  double speedoDragMoved = 0.0;
  double speedoLastTapMs = 0.0;
  /** 3.0.9: Live hardware IMU preview in GPS Nav tab (even before tapping Start Live Navigation) + in-place HUD cells. */
  int imuPreviewHandle = 0;
  bool imuPreviewHas = false;
  plat::ImuSample imuPreviewSample{};
  int imuPreviewCount = 0;
  double lastImuUiMs = -1e9;
  dom::El gpsHudLastContainer;
  std::string gpsHudStructKey;
  dom::El gpsBannerArrowEl;
  dom::El gpsBannerTitleEl;
  dom::El gpsBannerSubEl;
  dom::El gpsBannerAgeEl;
  std::array<dom::El, 3> gpsMetricValEls;
  std::array<dom::El, 6> gpsImuValEls;
  void syncImuPreview();
  void stopImuPreview();
  void updateGpsImuCellsInPlace(const LiveNavState& st);

  /** 3.0.9/3.1.1: Google-Maps-grade smooth pan/pinch/tilt/follow snapshot cache, coalesced aerial tile redraws, and cached favourites. */
  Canvas mapSnap;
  bool mapSnapValid = false;
  double snapCx = 0.0, snapCz = 0.0, snapScale = 0.0;
  double snapRot = 0.0, snapAnchorY = 0.5, snapPitchY = 1.0, snapTimeMs = 0.0;
  double snapW = 0.0, snapH = 0.0, snapDpr = 1.0;
  bool snapAerial = false;
  std::string snapStyle;
  double mapGestureUntilMs = 0.0;
  bool mapGestureActive = false;
  bool mapSettlePending = false;
  bool mapAerialRedrawPending = false;
  std::string lastScaleBarW;
  std::string lastNavFabKey;
  std::string lastNavSpeedoKey;
  /** 3.1.1: In-place Live Navigator HUD DOM handles & structural keys (eliminates 4x/sec DOM rebuild + full-page CSS layout!). */
  std::string lastNavTopStructKey;
  std::string lastNavDockKey;
  std::string lastNavSpeedoStructKey;
  dom::El navTopArrowEl;
  dom::El navTopHeadEl;
  dom::El navTopSubEl;
  dom::El navTopThenEl;
  dom::El navTopFixAgeEl;
  dom::El navTopProgFillEl;
  dom::El navTopPaceTextEl;
  dom::El navTopHomeTextEl;
  dom::El navSpeedoDialEl;
  dom::El navSpeedoValEl;
  dom::El navSpeedoLimEl;
  dom::El navSpeedoRoadEl;
  std::string lastNavTopHeadStr;
  std::string lastNavTopSubStr;
  std::string lastNavTopArrowStr;
  std::string lastNavTopThenStr;
  std::string lastNavTopFixAgeStr;
  std::string lastNavTopProgW;
  std::string lastNavTopPaceStr;
  std::string lastNavTopHomeStr;
  /** 3.1.1: Last rendered GPS state for dirty-checking refreshGpsHud() redraws. */
  bool lastGpsDrawInit = false;
  bool lastGpsDrawActive = false;
  bool lastGpsDrawHasFix = false;
  double lastGpsDrawX = 0.0, lastGpsDrawZ = 0.0;
  double lastGpsDrawHeading = 0.0, lastGpsDrawAcc = 0.0;
  int lastGpsDrawPts = -1;
  size_t lastGpsDrawRouteSz = 0;
  /** 3.1.1 / 3.1.3: Silky-smooth 2D <-> 2.5D interpolated camera tilt (0.0 = flat 2D, up to 1.0 steep 2.5D) + user map rotation. */
  double navTilt = 0.0;
  double navTiltMax = 0.72;
  double navTiltStart = 0.0;
  double navTiltTarget = 0.0;
  double navTiltStartMs = 0.0;
  double navTiltLastMs = 0.0;
  double navTiltElapsedMs = 0.0;
  double navTiltDurationMs = 340.0;
  int navTiltRaf = 0;
  double mapUserRotRad = 0.0;
  struct CachedFav {
    double x = 0.0, z = 0.0;
  };
  std::vector<CachedFav> cachedFavs;
  bool cachedFavsValid = false;
  /** 3.1.6: OpenGL ES 3.0 GPU map compositor state (satellite GPU tile quads + GPU-transformed base + GPU polylines). */
  GpuMapFrame gpuFrame;
  bool gpuHookOwned = false;
  bool gpuBaseValid = false;
  bool gpuAerialRefreshOnly = false;
  double gpuBaseCx = 0.0, gpuBaseCz = 0.0, gpuBaseScale = 0.0;
  double gpuBaseRot = 0.0, gpuBaseAnchorY = 0.5, gpuBasePitchY = 1.0;
  double gpuBaseW = 0.0, gpuBaseH = 0.0;
  bool gpuBaseAerial = false;
  std::string gpuBaseStyle;
  uint64_t gpuBaseVersion = 0;
  std::string lastNavHorizonOpacity;
  bool lastNavHorizonShown = false;
  bool useGpuMap() const;
  void collectAerialLayerGpuQuads(double W, double H, double dpr, bool fastInteractive, std::vector<GpuMapQuad>& outQuads);
  void buildGpuForegroundOverlays(double W, double H, double s, double rotRad, bool aerial, bool fastInteractive = false);
  /** 3.3.3: Precomputed world-space chunk AABB / overlap-offset / turnaround cache + camera-keyed
   *  simplified screen polyline cache so 20-40+ overlapping City 50 km routes stay 60 FPS on mobile GPU & CPU. */
  struct BatchChunkBox {
    size_t startPt = 0;
    size_t endPt = 0;
    float minX = 0.0f, maxX = 0.0f, minZ = 0.0f, maxZ = 0.0f;
  };
  struct BatchDayCache {
    size_t nPts = 0;
    float minX = 0.0f, maxX = 0.0f, minZ = 0.0f, maxZ = 0.0f;
    double badgeWx = 0.0, badgeWz = 0.0;
    bool hasBadge = false;
    std::vector<BatchChunkBox> chunks;
    std::vector<float> shiftPx;
    std::vector<uint8_t> congestedSkip;
    std::vector<double> cumWorldM;
    std::vector<TurnaroundPoint> turnarounds;
  };
  struct BatchScreenCacheKey {
    uint64_t planSig = 0;
    double W = 0.0, H = 0.0;
    double cx = 0.0, cz = 0.0, scale = 0.0;
    double rot = 0.0, anchorY = 0.5, pitchY = 1.0, pitchZoom = 1.0;
    int previewDayIndex = -1;
    bool solo = false;
    bool fast = false;
    bool operator==(const BatchScreenCacheKey& o) const {
      return planSig == o.planSig && previewDayIndex == o.previewDayIndex && solo == o.solo && fast == o.fast &&
             std::abs(W - o.W) < 0.25 && std::abs(H - o.H) < 0.25 &&
             std::abs(cx - o.cx) < 1e-4 && std::abs(cz - o.cz) < 1e-4 &&
             std::abs(scale - o.scale) < 1e-7 && std::abs(rot - o.rot) < 1e-5 &&
             std::abs(anchorY - o.anchorY) < 1e-5 && std::abs(pitchY - o.pitchY) < 1e-5 &&
             std::abs(pitchZoom - o.pitchZoom) < 1e-5;
    }
  };
  mutable uint64_t batchCachePlanSig = 0;
  mutable std::vector<BatchDayCache> batchDayCache;
  mutable BatchScreenCacheKey batchScreenKey;
  mutable std::vector<std::vector<float>> batchScreenLinesCache;
  mutable bool batchScreenCacheValid = false;
  void ensureBatchCache() const;
  const std::vector<std::vector<float>>& getBatchScreenLines(double W, double H, bool fastInteractive = false) const;
  std::vector<RouteTimecode> extractCachedRouteTimecodes(size_t dayIndex, double estSeconds, double fallbackSpeedKmh,
                                                         double W, double H, bool offsetStart) const;
  void computeRouteBadgeAnchors(double W, double H);
  /** 3.1.8 / 3.3.3: Project previewPlan routes to screen coords with cached metro-map offsets, AABB culling & LOD. */
  std::vector<std::vector<float>> buildBatchScreenLines(double W, double H) const;
  int hitPreviewRouteAt(double px, double py, double W, double H) const;
  std::vector<RouteHit> hitPreviewRoutesAt(double px, double py, double W, double H) const;
  void openRoutePickPopup(const std::vector<RouteHit>& hits);
  void closeRoutePickPopup();
  void selectPreviewDay(int dayIndex, bool fitView = true);
  void stepPreviewDay(int delta);
  void openBatchRoutesBar();
  void closeBatchRoutesBar(bool clearPreview = false);
  void renderBatchRoutesBar();
  std::string buildBatchBaseSignature(bool forceCity50 = false) const;
  void storeBatchInCache(const SavedPlan& plan, const std::string& baseSig, bool includeDeadEnds);
  void triggerBatchAlreadyAnimation(const SavedPlan& plan);
  void reopenLastBatchRoutes(bool animateAlready = false);
  void updateBatchReopenUi();
  std::string formatPlanStageText(const PlanProgressInfo& info) const;
  std::string formatPlanDetailText(const PlanProgressInfo& info) const;
  void updatePlanningProgress(int jobId, const PlanProgressInfo& info);
  Task<void> runFastDeadEndToggle(bool wantDeadEnds);
  void markMapGesture(double holdMs = 150.0);
  void invalidateMapSnap() {
    mapSnapValid = false;
    gpuBaseValid = false;
  }
  void onAerialTileLoaded();
  void drawMapForegroundOverlays(const Ctx2D& g, double W, double H, double s, double rotRad, bool aerial);

  bool nav25dActive() const;
  bool navTiltAnimating() const { return std::abs(navTilt - navTiltTarget) > 1e-3; }
  void animateNavTiltTo(double target, bool immediate = false);
  void stepNavTilt();
  double activePitchScaleY() const;
  double activePitchZoom() const;
  double activeEffScale() const;
  bool isNavigatorOrPlanContext() const;
  Task<void> navigateToSpot(SpawnJson target);
  Task<void> startTestRouteNav();
  double activeMapRotationRad() const;
  double activeAnchorYRatio() const;
  std::pair<double, double> worldToScreen(double wx, double wz, double W, double H) const;
  std::pair<double, double> screenToWorld(double px, double py, double W, double H) const;
  void syncNavCamMode();
  void setMapRotationRad(double rad);
  void adjustTiltAngle(double delta);
  void updateCompassButton();
  void toggleNav25d();
  void toggleNavNorthUp();
  void cycleNavCamMode();
  void recenterNavigator();
  void openTrackPreview(const GpsTrackRecord& rec);
  void openSavedPlanPreview(const SavedPlan& plan);
  void closeTrackPreview(bool reopenSaved = false);
  void openCity50kmPlanner();
  Task<void> runCity50kmAutoPlan();
  void showNavToast(const std::string& text, double durationMs = 2600.0);
  void tickNavToast();
  void loadSpeedoPos();
  void saveSpeedoPos() const;
  void applySpeedoPosition();
  void bindSpeedoDrag();
  void renderNavSideControls(const LiveNavState& st);

  void ensureZoneInit();
  ZoneRoadStats getCachedZoneStats(bool force = false);
  void invalidateZoneStatsCache();
  void setIncludeDeadEnds(bool on);
  void setBatchLinesHidden(bool hidden, bool notify = true);
  void dismissSignMark(bool hideSpotBar = true);
  int findAvoidRoadIndexNear(double wx, double wz, const std::string& streetName = "", int edgeId = -1) const;
  void removeAvoidRoadAt(size_t idx, bool replanIfActive = false);
  void toggleBlockRoadAt(double wx, double wz, const std::string& fallbackName, bool replanIfActive);
  void addAvoidRoad(const AvoidRoad& ar, bool replanIfActive = false);
  void appendScaleCorner(const dom::El& go);
  void updateNavAccessButton();
  void openRoutePreview();
  void closeRoutePreview(bool reopenPlan = true);
  void renderRoutePreviewSheet();
  void reverseActivePreviewRoute();
  void setNavMapView(bool on);
  void renderNavMapOverlay();
  Task<void> runLiveReplan(bool honorHillMode, bool announce = true);
  bool hasActiveOrPlannedRoute() const;
  std::string transportLabel(const std::string& mode) const;
  void onTransportSelected(const std::string& nextMode);
  dom::El buildTransportPromptBanner();
  Task<void> applyTransportChangeAndRecalc(std::string nextMode);
  void setZoneDrawMode(bool on);
  void finishLassoZone();
  void refreshCoverageCache();
  void syncGpsHomeAndBudget();
  void applyChill25Preset();
  void exportBackupNow();
  void importBackupNow();
  void applyPlanViewPrefs();
  void setPlanVertical(bool on);
  void setPlanScale(double nextScale);
  void setPlanTransparent(bool on);
  void setPlanBgOpacity(double opacity);
  void setCountUnique(bool on);
  void fitZoneOnMap();
  Task<void> fetchCityBoundary(std::string query, std::optional<PlaceJson> fallbackPlace);
  void applyAdminBoundaryHit(const AdminBoundaryHit& hit);
  void refreshGpsPermission();
  void requestGpsPermission();
  void fillPlanTabs(const dom::El& box);
  void fillPlanZone(const dom::El& body, const dom::El& go);
  void fillPlanSaved(const dom::El& body, const dom::El& go);
  void fillPlanGps(const dom::El& body, const dom::El& go);
  void fillPlanSettings(const dom::El& body, const dom::El& go);
  void renderGpsHudInto(const dom::El& container, bool forRainLock);
  void setZoneSelectMode(bool on);
  void updateZoneBar();
  void drawZoneOverlay(const Ctx2D& g, double W, double H, double s);
  void drawMultiDayAndGps(const Ctx2D& g, double W, double H, double s);
  int hitZoneHandle(double px, double py) const;
  Task<void> runZoneMultiDayPlan(dom::El statusBox, dom::El runBtn, bool openMapBatchBar = false, bool continuingJob = false);
  Task<void> runRecalculatePlan(SavedPlan plan, int dayIndex, SpawnJson fromSpot);
  Task<void> runRouteHome();
  Task<void> runPaceAdapt();
  void setHomeFromCurrentPosition();
  void setRainLocked(bool on);
  void startRainHold(int pointerId, double px, double py);
  void cancelRainHold();
  void tickRainHold();
  void saveCurrentRouteAsPlan();
  void exportCurrentRouteGpx();
  void startGpsForLine(const std::vector<double>& line, const std::string& transport, const std::string& title, const std::string& planId, int dayIndex, double plannedDurationSec = 0.0);
};

}  // namespace fs
