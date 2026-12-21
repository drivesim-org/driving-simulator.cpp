// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Public transport in the world, around the camera: the stops of the map
 * (stops.json.gz) with their signs, shelters, benches, platforms, departure displays and the people waiting at
 * them; the board where a tram's front stops (Sh 7); the overhead line along
 * the tram tracks that have one, with its masts; and the tram signals where
 * the tracks cross a junction with lights.
 *
 * What comes near is built a little at a time (a stop or a piece of track
 * per frame) and dropped again when the camera has gone on.  The people get
 * on when a tram or a bus stands at their stop with its doors open, and
 * others get off and walk away.
 *
 * Origin: src/render/transit.ts @ v1.7.7
 */
#pragma once

#include <array>
#include <functional>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#include "engine/engine.h"
#include "render/people.h"
#include "render/stopmodels.h"
#include "sim/rail.h"
#include "sim/stopboards.h"
#include "sim/timetable.h"

namespace fs {

class World;
struct Edge;
class Stops;
struct StopPlace;
class RailTraffic;
struct RailVehicle;
struct TrafficCar;
class SignalSystem;
class TramSignal;
class SwitchSignal;

/**
 * Seam and grade diagnostics of a rail network: the largest vertical gap at junctions/switches and
 * at near-coincident unlinked track ends, plus the largest step between consecutive vertices and
 * across seam tangents.  Used by the robustness test to verify that trams never hop at ZOB.
 */
struct RailSeamStats {
  double maxLinkedSeamDelta = 0;
  double maxNearSeamDelta = 0;
  double maxSeamDelta = 0;
  double maxVertexStep = 0;
  double maxGradeJump = 0;
  int linkedSeams = 0;
  int nearSeams = 0;
  int paths = 0;
};

/**
 * Smooths vertical rail heights across junction links, near-coincident track ends (within
 * `nearTolerance` metres horizontally and `nearDeltaY` vertically) and interior vertices, while
 * preserving horizontal geometry, arc lengths, stops, links and speed caps.  Endpoints of joined
 * pieces meet at one height, share an outgoing grade, and interior heights are relaxed so the track
 * grade stays smooth and trams never hop at switches or segment seams.
 */
void smoothRailNetwork(RailNetwork& net, double nearTolerance = 1.0, double nearDeltaY = 0.75);

/** Measures the seam and grade continuity of a rail network (see `smoothRailNetwork`). */
RailSeamStats railSeamStats(const RailNetwork& net, double nearTolerance = 1.0, double nearDeltaY = 0.75);

/** Keeps a bus stop / pull-in lateral offset inside the carriageway (at most `edge.width/2 - 0.15`). */
double clampBusStopOffset(const Edge& edge, double lateralOffset);

/**
 * Whether a bus stop point / bay lies on road asphalt (`surfaceAt` zone 0) or on a cleared custom bus bay
 * (predicate true, e.g. a landmark plaza bay replacing OSM paving).  Used to keep buses and their stops
 * off GLB pedestrian sidewalks.
 */
bool busStopOnAsphalt(World& world, double x, double z, double yRef, const std::function<bool(double, double)>& clearedBay = nullptr,
                      const std::function<bool(double, double)>& insideCustomGround = nullptr);

class TransitScene {
 public:
  const std::shared_ptr<Group> group = make<Group>();
  PeopleRenderer people{320};
  /** how far around the camera the stops (and the tracks' wires and signals) are drawn */
  double radius = 320;
  double trackRadius = 420;

  TransitScene(World& world, std::function<double(double x, double z, double yRef)> ground);
  ~TransitScene();
  TransitScene(const TransitScene&) = delete;
  TransitScene& operator=(const TransitScene&) = delete;

  /** The stops of the map (null: none). */
  void setStops(const Stops* stops);
  /** 3.0.0: Optional predicate suppressing procedural stop shelters/signs/platforms inside custom 3D landmark hubs (passengers still wait & board normally). */
  std::function<bool(double x, double z)> skipStopFurniture = nullptr;
  /** Optional predicate verifying the terrain tile at `(x, z)` is loaded before building stop furniture (prevents road-only fallback hovering). */
  std::function<bool(double x, double z)> terrainReady = nullptr;
  /** Drop cached stop meshes so active stops rebuild on the next update() (used when landmark stop masks change). */
  void rebuildStops();
  /** Rebuild any built stops overlapping a newly loaded terrain tile so shelters/poles/passengers re-snap to real terrain. */
  void onTile(double cx, double cz, double size);
  /** Refresh departure-board stop context after stop metadata (town/coordinates) was attached to the timetable. */
  void refreshStops();

  /**
   * The timetables of the trams and buses (null: none): the departure
   * displays show what leaves next by them, and stand at every stop where a
   * tram or bus of them calls – so the stops are built again (one a frame).
   */
  void setTimetable(const Timetable* tt);

  /** The tracks (they are read a while after the map). */
  void setRail(const RailTraffic* rail);
  /** 3.0.0: "primitive" graphics preset – minimal stop markers instead of full shelters & departure boards. */
  void setPrimitive(bool on);
  bool primitive() const { return primitive_; }

  /**
   * Build what has come near (x, z), drop what is far, light the tram
   * signals, and move the people: on into a tram or bus standing at their
   * stop with its doors open, off out of it.
   */
  void update(double x, double z, double time, double dt, const SignalSystem& signals, const std::vector<const TrafficCar*>& buses);

  /** Where the people at the stops stand and walk now (the town's people on foot walk round them). */
  const std::vector<PersonPose>& waiting() const { return poses; }

  /**
   * Somebody gets off a tram or a bus at (x, y, z): one of the town's people
   * on foot from now on (sim/pedestrians: Crowd::adopt) – true if they were
   * taken (else they walk away from the stop as before).  Set by the game.
   */
  std::function<bool(double x, double y, double z, int look)> onAlight = nullptr;

  /**
   * Somebody of the town's people on foot (sim/pedestrians) has come to a
   * stop at (x, y, z): from here on they wait there with the others – at one
   * of its places, or on its bench – and get on what comes.  False where no
   * stop is drawn, or it is full: they stay with the town's people then.
   */
  bool join(double x, double y, double z, int look);

  /** the lines of the trams: their number, their destination and the names of their stops (set by the game) */
  struct LineInfo {
    std::string ref;
    std::string to;
    std::vector<std::string> stops;
    /** Stop context for each entry in `stops` when known from stops.json.gz (same length or empty):
     *  stop place id, town, coordinates — keeps same-name stops in different towns apart on the boards. */
    std::vector<int> stopPlaces;
    std::vector<std::string> stopTowns;
    std::vector<double> stopX;
    std::vector<double> stopZ;
  };
  std::vector<LineInfo> lines;

  /** The departure board of the stops built so far nearest to (x, z), within `radius` (null: none there – or its stop not built yet). */
  std::optional<std::array<double, 2>> boardNear(double x, double z, double radius = 80);

  /** the real departures at a stop by its name (set by the game; null where there are none) – asked only without the timetables of setTimetable */
  std::function<std::optional<std::vector<DepartureRow>>(const std::string& name)> departuresFor = nullptr;
  /** the moment the departure displays show (the game's clock, which need not be the real one) */
  std::function<ServiceTime()> now;
  /** 2.7.0: rain intensity (0 .. 1) so waiting/walking stop passengers open umbrellas in the rain */
  std::function<double()> rain;
  /** [2.2.3 issue #6 item 1] the trips the trams and buses of the game run now (game/timedtransit liveTrips): the displays show them as they really run – null: the timetable alone */
  std::function<std::vector<LiveTrip>()> liveTrips;

  /** (for the tests) the stops built now: their names and the furniture under each, by the names of the models */
  struct BuiltStop {
    int id = 0;
    std::string name;
    std::vector<std::string> models;
    /** where each model stands (x, y, z), in the order of `models` */
    std::vector<std::array<double, 3>> at;
  };
  std::vector<BuiltStop> built() const;
  int peopleAt(int placeId) const;
  /** (for the tests) the pieces of track built now, and how many of them have an overhead line */
  int tracksBuilt() const { return static_cast<int>(tracks.size()); }
  int wiresBuilt() const;
  /** (for the tests) the tram signals and the points signals built now */
  int signalsBuilt() const;

 private:
  /** one of the people at a stop */
  struct Waiter {
    double x = 0;
    double y = 0;
    double z = 0;
    double yaw = 0;
    int look = 0;
    bool sit = false;
    double walk = 0;
    /** waiting, walking to a door (and in), getting off and walking away */
    enum State { Wait, Board, Leave } state = Wait;
    double tx = 0;
    double tz = 0;
    double speed = 0;
    /** on the way to a seat: sits down there */
    bool seat = false;
  };
  struct Spot {
    double x = 0;
    double z = 0;
    double yaw = 0;
    double y = std::numeric_limits<double>::quiet_NaN();
  };
  struct PlaceView {
    const StopPlace* place = nullptr;
    std::shared_ptr<Group> root;
    /** what has to be let go of properly (the signs hold a place in a shared texture) */
    std::vector<ObjectPtr> signs;
    std::vector<std::unique_ptr<DepartureBoard>> boards;
    /** the furniture as it was put (for the tests: the merged stop has no pieces any more) */
    std::vector<std::pair<std::string, std::array<double, 3>>> placed;
    std::vector<Waiter> people;
    /** where people wait (beside the poles, on the platforms), facing the road or the track */
    std::vector<Spot> spots;
    std::vector<Spot> seats;
    /** the vehicles whose doors were served last (so that a standing tram is boarded once) */
    std::set<double> served;
    double nextArrival = 0;
  };
  struct TrackView {
    std::shared_ptr<Group> root;
    bool wired = false;
    bool wireMessenger = false;
    std::vector<float> wirePts;
    struct MastSpot {
      double x, y, z, yaw;
    };
    std::vector<MastSpot> masts;
    struct Signal {
      std::shared_ptr<TramSignal> head;
      int sc;
      int group;
    };
    std::vector<Signal> signals;
    /** the switches at the piece's ends: the way on each of their branches turns (+1 left, −1 right, 0 straight) */
    struct Way {
      int path;
      int dir;
      int turn;
    };
    struct Switch {
      std::shared_ptr<SwitchSignal> head;
      int path;
      int dir;
      std::vector<Way> ways;
    };
    std::vector<Switch> switches;
  };
  struct Door {
    double id;
    double x;
    double z;
  };

  PlaceView buildPlace(const StopPlace& place, double time);
  void addTramStops(PlaceView& view, Group& statics, bool served = false);
  void addTramBoard(PlaceView& view, int path, double mark, int dir, int side);
  void updateBoards(double x, double z, double time);
  std::vector<DepartureRow> departures(const StopPlace& place, double time, const ServiceTime& at, const std::vector<LiveTrip>& live = {});
  double groundOr(double x, double z, double yRef, double orY) const;
  double faceRoad(double x, double z) const;
  void dropPlace(PlaceView& v);
  TrackView buildTrack(int i);
  void dropTrack(TrackView& t);
  void rebuildMergedTracks(double x, double z);
  void arrive(PlaceView& v, int i, double time, bool already);
  std::vector<Door> openDoors(const PlaceView& v, const std::vector<const TrafficCar*>& buses) const;
  std::vector<std::array<double, 2>> tramDoors(const RailVehicle& rv, int sideMode = 1) const;
  void movePeople(double time, double dt, const std::vector<const TrafficCar*>& buses);

  World& world;
  std::function<double(double, double, double)> ground;
  const Stops* stops = nullptr;
  /** (in the order they were built – a Map of the original) */
  std::vector<std::pair<int, PlaceView>> places;
  std::vector<std::pair<int, TrackView>> tracks;
  const RailTraffic* rail = nullptr;
  std::vector<std::array<double, 4>> boxes;
  const Timetable* timetable = nullptr;
  std::vector<PersonPose> poses;
  double boardsAt = 0;
  double boardMinute = -1;
  bool primitive_ = false;
  std::vector<StopPlace*> near;
  std::unordered_set<int> placeIds_;
  std::unordered_set<int> trackIds_;
  double lastScanX_ = 1e18;
  double lastScanZ_ = 1e18;
  bool scanDirty_ = true;
  bool tracksDirty_ = false;
  int tracksDirtyFrames_ = 0;
  std::shared_ptr<LineSegments> mergedWire_;
  std::shared_ptr<InstancedMesh> mergedMasts_;
};

}  // namespace fs
