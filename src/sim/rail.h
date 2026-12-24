// SPDX-License-Identifier: AGPL-3.0-only
/**
 * @file src/sim/rail.h
 * @brief Track network topology (`RailNetwork`), articulated multi-car consist
 *        kinematics (`Trail`, `Consist`, `RailVehicle`), switch/diamond and
 *        single-track interlocking, timetable pacing, and AI rail traffic (`RailTraffic`).
 *
 * Physical & Algorithmic Architecture:
 *  - **Track Graph & Curvature Speed Caps (`RailNetwork`)**: converts `RailJson`
 *    polylines into cumulative arc-length paths with local curvature speed caps
 *    (`v_cap = sqrt(1.1 * R)`, capping lateral acceleration to `1.1 m/s^2`),
 *    automatic right-hand double-track direction assignment (`way = +1/-1/0`),
 *    200 m spatial buckets, and automatic switch + level diamond crossing
 *    detection with angle-dependent clearance radii (`crossingRoom`).
 *  - **Articulated Bogie-Chord Trail Kinematics (`Trail`, `advance`, `place`)**:
 *    each rail vehicle advances its front end along connected track pieces,
 *    recording `(x, y, z, path, s, dir)` every `TRAIL_STEP = 0.5 m` into a ring
 *    buffer. Every car body's midpoint, yaw, and pitch are reconstructed from
 *    two bogie pivots at `14%` and `86%` along its body length.
 *  - **Interlocking & Anti-Deadlock (`RailTraffic`)**: exclusive reservation of
 *    track crossings (`holders_`, with upstream cascade release so trams never
 *    straddle a junction), bidirectional single-track corridor locking
 *    (`singlesAhead`), half-gap head-on braking, and 30 s nose-to-nose deadlock
 *    recovery via `changeEnds()`.
 *  - **Road/Pedestrian Coupling**: exposes 2D SAT collision checks (`touching`,
 *    `boxOverlap`), road-traffic obstacle circles (`circles`), waiting-target
 *    exports (`waitsFor`), and level-crossing hold hooks (`hold`).
 *
 * Call Graph:
 *  - Owned by `Game` (`src/game/game.h`); stepped in `Game::driveStep()` and
 *    synchronized with `Timetable` (`src/sim/timetable.h`) via `RailSchedule`.
 *  - Shared directly with player control in `TramDriver` (`src/sim/tramdrive.h`).
 *  - Rendered by `src/render/trams.cpp` and `src/render/transit.cpp`.
 *  - Verified by `tests/rail_test.cpp`, `tests/railcollide_test.cpp`,
 *    `tests/railparallel_test.cpp`, `tests/railcross_realmap_test.cpp`, and
 *    `tests/railsoak_realmap_test.cpp`.
 *
 * Origin: src/sim/rail.ts @ v1.7.7
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "world/types.h"

namespace fs {

class Stops;

/** A piece of track, ready for running on. */
struct RailPath {
  int kind = 0;
  /** x, y, z of the points along the middle of the track (top of rail) */
  std::vector<double> pts;
  /** metres from the start at each point */
  std::vector<double> cum;
  double len = 0;
  /** pieces joining at the start / at the end: index * 2 + (0: their start is here, 1: their end) */
  std::vector<int> a;
  std::vector<int> b;
  /** stops: metres from the start */
  std::vector<double> stops;
  /** their names ('' where the map has none) and the side of their platforms (1 right, -1 left of the way the piece runs, 0 not known) */
  std::vector<std::string> stopNames;
  std::vector<int> stopSides;
  /** an overhead wire along it: 1 yes, 0 no, -1 the map does not say */
  int wire = -1;
  /** the speed its curves allow at each point (m/s) */
  std::vector<float> cap;
  /**
   * Which way it is run: 1 along the way it was drawn, -1 against it, 0
   * both ways (a single track).  On a double track everybody keeps right,
   * so the other track lies to the left of the direction of travel.
   */
  int way = 0;   // 1 | -1 | 0
};

/** What a rail vehicle is made of. */
struct Consist {
  int cars = 0;
  double carLen = 0;
  /** the joint between two cars */
  double gap = 0;
  double width = 0;
  double height = 0;
  double vmax = 0;
  double accel = 0;
  double brake = 0;
  /** the kinds of track it may run on */
  std::vector<int> tracks;
  /** units coupled together, each of `cars` sections with a driver's cab at both ends (double traction: 2; 1 if not said) */
  std::optional<int> units;
  /** a trailer car behind the unit(s): one body this long, without cab or motors (none if not said) */
  std::optional<double> trailer;
  /** the space at a coupling: between two units, before the trailer */
  std::optional<double> couple;
};

/** What one body of a consist is: where it begins behind the front end, how long it is, and what it has. */
struct CarRole {
  /** the unit it belongs to (the trailer: after the last unit) */
  int unit = 0;
  double start = 0;
  double len = 0;
  /** a driver's cab at its front end (looking ahead) or its back end (looking back) */
  bool front = false;
  bool back = false;
  /** the end of the whole consist: its lamps are lit (white ahead, red behind) */
  bool lampsFront = false;
  bool lampsBack = false;
  /** a trailer car (no cab, no motors) */
  bool trailer = false;
  /** the section with the pantograph on its roof */
  bool panto = false;
  /** bellows behind it to the next section of the same unit */
  bool bellows = false;
};

/** The bodies of a consist from the front to the back. */
const std::vector<CarRole>& carLayout(const Consist& c);

/** From the front end to the back end (m). */
double consistLength(const Consist& c);

/** A consist of its kind as a single unit, two coupled units, or a unit with a trailer car ('single' | 'double' | 'trailer'). */
using TramSet = std::string;
const Consist* consistOf(int kind, const TramSet& set = "single");

/** How much heavier a consist is than its single unit, and how much of its weight is driven (for the pull of the player's tram). */
struct ConsistMass {
  double mass = 0;
  double driven = 0;
};
ConsistMass consistMass(const Consist& c);

/** the three vehicles of the game, by RAIL kind */
const std::map<int, Consist>& CONSISTS();

/** One car body: middle of its floor line at rail level, heading (0 = north, positive = left) and slope. */
struct RailCar {
  double x = 0;
  double y = 0;
  double z = 0;
  double yaw = 0;
  double pitch = 0;
};

/** A piece of track and the direction it is run in. */
struct PathDir {
  int path = 0;
  int dir = 1;   // 1 | -1
  bool operator==(const PathDir& o) const { return path == o.path && dir == o.dir; }
};

/** The way a vehicle has come: positions of its front end and where on the network they were. */
struct Trail {
  int n = 0;
  std::vector<double> x;
  std::vector<double> y;
  std::vector<double> z;
  std::vector<int32_t> path;
  std::vector<float> s;
  std::vector<int8_t> dir;
  /** index of the newest entry, and how many are valid */
  int head = 0;
  int count = 0;
  /** metres run since the newest entry */
  double since = 0;

  explicit Trail(int n = 1);
  /** k entries back from the newest */
  int at(int k) const { return (head - k + n * 4) % n; }
  void push(double x, double y, double z, int path, double s, int dir);
};

/** the line a vehicle runs (its number in RailTraffic.lines) and how far along it it is (the place in its pieces) */
struct RailLineAt {
  int index = 0;
  int k = 0;
};

struct RailVehicle {
  int id = 0;
  int kind = 0;
  const Consist* consist = nullptr;
  /** where its front end is: piece of track, metres from the piece's start, direction of travel along it */
  int path = 0;
  double s = 0;
  int dir = 1;   // 1 | -1
  double speed = 0;
  /** seconds left standing (at a stop, at the end of the line) */
  double dwell = 0;
  /** metres to run before the next stop counts (so that two marks of one stop are served once) */
  double noStop = 0;
  /** pieces chosen for the way ahead, nearest first */
  std::vector<PathDir> plan;
  std::vector<RailCar> cars;
  /** where the front end has been, newest first, a point every TRAIL_STEP metres */
  Trail trail;
  /** something is on the track ahead (for a bell, for tests) */
  bool blocked = false;
  /** driven by the player (sim/tramdrive.ts): not by the logic here, and it stays when the others go */
  bool player = false;
  /** the line it runs (its number in RailTraffic.lines) and how far along it it is (the place in its pieces) */
  std::optional<RailLineAt> line;
  /** its pantographs: 0 down … 1 up against the wire (up if not said) */
  double panto = 1;
  /** the trip of the timetable it runs (the schedule's own name for it), if it runs one ('' : none) */
  std::string trip;
  /** per-trip destination headsign override from the active timetable pattern ('' : use line->to) */
  std::string dest;
  /** its passenger doors: 0 shut … 1 open (shut if not said) – they take DOOR_TIME to open or close */
  double doors = 0;
  /** 3.0.0: which side's doors open (+1 = right side default at normal stops, -1 = left island platform, 0 = both sides) */
  int doorSide = 1;
  /** 3.1.5: passenger door cycle phase (0 = Closed, 1 = Opening, 2 = Open, 3 = ClosingWarn, 4 = Closing) */
  int doorPhase = 0;
  /** 3.1.5: true when moving or primed in reverse gear without changing cabs */
  bool reversing = false;
  /** 3.1.5: accumulated wheel rotation angle (rad) for 3D bogie axles */
  double wheelSpin = 0;
  /** its trip has ended (at the last stop of its timetable): it goes as soon as the player is not close by */
  bool retire = false;
  /** the speed it keeps to so as to be at its next stop on time (m/s, by the timetable – Infinity: none), and when that is worked out again (s) */
  std::optional<double> pace;
  double paceT = 0;
  /** its way over the tracks to the next stop of its trip ("piece:mark" of that stop), the pieces in order – null: none worked out */
  std::optional<std::string> routeFor;
  std::optional<std::vector<PathDir>> route;
  /** the crossings of tracks ahead it asks for (RailNetwork.crossings – 2.1.2): it holds those it got until it is over them */
  std::vector<int> crossingsAhead;
  /**
   * 2.2.0 (issue #3 item 10): the pieces of a single track ahead (or under it) it holds, and which way it runs them –
   * one coming the other way waits before that stretch until it is out of it (two meeting nose to nose on one track
   * stood still for good, in 1.7.7 too)
   */
  std::vector<PathDir> singlesAhead;
  /**
   * (the same: how long it has stood nose to nose with another rail vehicle – put so by the timetable, or come there
   * before the rule above could part them.  After a while it gives way: it changes ends and goes back the way it came,
   * or, where that cannot be and the player is not near, it is taken out – the timetable puts its trip in again.)
   */
  double headOnT = 0;
  /** what it stands for when `blocked` (for a log, a test): 0 nothing, 1 the player, 2 a car of the traffic (or a
   * march on the street), 3 a person on foot, 4 another rail vehicle (`blockedId`) – and where that is */
  int blockedKind = 0;
  int blockedId = 0;
  double blockedX = 0, blockedZ = 0, blockedIn = 0;
  /** (2.6, for the people it waits for) the middle of its track where it found that in the way, and the way it runs there (unit) */
  double blockedTx = 0, blockedTz = 0, blockedHx = 0, blockedHz = 0;
};

/** how long the doors of a tram take to open or to close (s) */
inline constexpr double DOOR_TIME = 1.6;

/** A trip under way, as the timetable has it (RailSchedule.due). */
struct RailDue {
  std::string trip;
  int line = 0;
  int path = 0;
  double s = 0;
  int dir = 1;
  int k = 0;
  double speed = 0;
  std::optional<double> dwell;
  std::string dest;
};

/** A stop of a piece of track: the piece and the mark on it. */
struct PathMark {
  int path = 0;
  double mark = 0;
  /** the line it belongs to (its place in lines.json.gz), -1: not known */
  int line = -1;
};

/**
 * The timetable, as the traffic of the trams asks it (the game answers from
 * sim/timetable.ts): which trips are under way round a place – and where –,
 * and how long a tram still has to stand at a stop to leave on time.
 * (The members the original marks optional say with has…() whether they are there.)
 */
class RailSchedule {
 public:
  virtual ~RailSchedule() = default;
  /** the trips under way within `r1` of (x, z) – those further than `r0` only, unless `all` –: where each is, and how fast it runs */
  virtual std::vector<RailDue> due(double x, double z, double r0, double r1, bool all) = 0;
  /**
   * how much longer the vehicle should stand at the stop at `mark` of piece
   * `path` to leave on time (s; 0 or less: it may go – negative: it is that
   * late already, and stands no longer than it must)
   */
  virtual double wait(const RailVehicle& v, int path, double mark) = 0;
  /** is there a timetable with trips at all? (no: trams are put on the tracks as before, along their line) */
  virtual bool hasService() const { return true; }
  /** does its trip call at the stop at `mark` of piece `path`?  (Those it passes it does not stop at.) */
  virtual bool hasCalls() const { return false; }
  virtual bool calls(const RailVehicle&, int, double) { return true; }
  /** the speed to run at to arrive at the stop at `mark` of `path`, `dist` metres ahead, in time to leave from it on time (m/s; Infinity: as fast as it may) */
  virtual bool hasPace() const { return false; }
  virtual double pace(const RailVehicle&, int, double, double) { return std::numeric_limits<double>::infinity(); }
  /** has its trip ended (at the stop it stands at now)? */
  virtual bool hasEnds() const { return false; }
  virtual bool ends(const RailVehicle&) { return false; }
  /** where the next stop of its trip is (piece, mark) – null: none, or not known */
  virtual bool hasToward() const { return false; }
  virtual std::optional<PathMark> toward(const RailVehicle&) { return std::nullopt; }
};

/** the least a tram of the timetable stands at a stop (s): the doors open and close */
inline constexpr double TIMED_DWELL = 8;

/** A line of the trams (lines.json.gz): the pieces it runs, which way, and its stops. */
struct RailLine {
  std::string ref;
  std::string from;
  std::string to;
  std::string colour;
  int kind = 0;
  std::vector<PathDir> seq;
};

/** Something a rail vehicle must not run into: a circle on the ground. */
struct RailObstacle {
  double x = 0;
  double z = 0;
  double r = 0;
};

/** What the rail traffic needs to know about the player's car. */
struct RailPlayer {
  double x = 0;
  double y = 0;
  double z = 0;
  double yaw = 0;
  double length = 0;
  double width = 0;
};

/** A point of a piece of track (RailNetwork.sample). */
struct RailSample {
  double x = 0;
  double y = 0;
  double z = 0;
  double tx = 0;
  double tz = 0;
  double cap = 0;
};

/**
 * Immutable track topology, curvature speed profiles, spatial lookup grid, and
 * switch/diamond crossing table derived from map `RailJson` polylines.
 */
class RailNetwork {
 public:
  explicit RailNetwork(const std::vector<RailJson>& rails);

  std::vector<RailPath> paths;

  /** Places on tracks in the 200 m cell around a point: pairs of (piece, metres). */
  const std::vector<double>& near(double x, double z) const;

  /** Position (and direction of the track) at `s` metres along a piece. */
  void sample(int path, double s, RailSample& out) const;

  /** Platform door side relative to a vehicle running `path` in `dir` at `mark` (+1 right, -1 left, 0 both). */
  int stopDoorSide(int path, double mark, int dir, double tol = 4.5) const;

  /**
   * 3.1.5: Cross-checks every rail stop mark against real `Stops` platform geometry and poles
   * so single-side platforms never open doors on the wrong or both sides.
   */
  void attachStopPlatforms(const Stops& stops);

  /**
   * The ways on from the end of a piece that is being left in direction
   * `dir`: pieces of a kind the vehicle may use that continue without a
   * sharp bend, the straightest first.
   */
  struct Way {
    int path = 0;
    int dir = 1;
    double straight = 0;
  };
  std::vector<Way> waysOn(int path, int dir, const std::vector<int>& tracks) const;

  /**
   * Where tracks cross or meet (2.1.2 – the original had no such places): two pieces over each other on the level (a
   * diamond), and the nodes where three or more pieces join (switches, crossings split at a node).  One vehicle at a time
   * goes over each: `r` is how far before its point (x, z) a vehicle on one of its pieces must stand to leave room for
   * one on another; `at` the pieces through it and where on them (metres).
   */
  struct Crossing {
    double x = 0;
    double z = 0;
    double r = 0;
    std::vector<std::pair<int, double>> at;
  };
  std::vector<Crossing> crossings;
  /** for each piece: the crossings on it (their numbers in `crossings`) */
  std::vector<std::vector<int>> crossingsOn;

 private:
  void findCrossings();
  /** points to start from, bucketed by 200 m cells: pairs of (piece, metres) */
  std::unordered_map<int64_t, std::vector<double>> cells_;
  static int64_t cell(double x, double z);
};

/** A place on a line (RailTraffic.lineSpot). */
struct LineSpot {
  int path = 0;
  double s = 0;
  int dir = 1;
  int k = 0;
};

/**
 * Stateful manager of all active AI and player rail vehicles on a `RailNetwork`.
 *
 * Handles timetable-driven or stochastic ring spawning around the player,
 * Dijkstra line routing (`wayTo`), crossing and single-track reservation,
 * kinematic stopping-distance braking (`v = sqrt(2 * b * (d - margin))`),
 * articulated bogie-chord car placement, cab reversal (`changeEnds`), and 2D
 * OBB collision queries against the player's road vehicle (`touching`).
 */
class RailTraffic {
 public:
  explicit RailTraffic(const std::vector<RailJson>& rails, std::function<double()> random = nullptr);

  RailNetwork net;
  /** (held by unique_ptr: the vehicles have identity – the player's tram, the one hidden, the one ridden) */
  std::vector<std::unique_ptr<RailVehicle>> vehicles;
  /** how many vehicles may be about at once */
  int target = 4;
  /** the share of the trams of the traffic that come as two coupled units */
  double doubleShare = 0.2;
  /** new vehicles appear this far from the player (out of the way, but soon in sight), and go when further than `far` */
  double ringMin = 260;
  double ringMax = 620;
  double far = 900;
  /** how far ahead of a vehicle a level crossing is that is not secured yet – it brakes before it (src/sim/levelcrossing.ts; Infinity: none) */
  std::function<double(RailVehicle& v)> hold = nullptr;

  void clear();

  /**
   * The world's clock jumped (another moment, or back to the real time):
   * the trams of the traffic go, and come again at once where the timetable
   * has them now (the player's own stays).
   */
  void resync();

  /** the timetable the trams of the traffic keep to (null: they come at random, every line as often) */
  RailSchedule* schedule = nullptr;
  /**
   * The vehicle being watched (game/spectate.h – its id, 0: none): it stays when the others go at `resync`, as the
   * player's own does (2.2 – issue #3 item 8: when the clock jumped – the game set aside a while, the map open –,
   * the tram watched went, and the camera waited where the timetable had its trip until one was made there anew)
   */
  int keepId = 0;

  /**
   * Where along line `line` a tram is that has left the stop `a` (piece,
   * mark) for the stop `b` and done the share `frac` of the way: the piece,
   * the metres on it, the direction, and its place in the line's pieces.
   * Null if the line does not lead from a to b.
   */
  std::optional<LineSpot> lineSpot(int line, const PathMark& a, const PathMark& b, double frac) const;

  /** the lines of the trams (empty: they run where the tracks lead them) */
  std::vector<RailLine> lines;

  void setLines(std::vector<RailLine> lines);

  /** Whether a line runs along the piece `path` in the direction `dir`. */
  bool hasLine(int path, int dir) const;

  /**
   * A line for a vehicle that runs a piece of it: one of the lines of its
   * kind through where it stands, by chance – or `prefer` (a line's number)
   * where that one runs here.  Null if none does.
   */
  std::optional<RailLineAt> assignLine(RailVehicle& v, const std::string& prefer = "");

  /** (2.3.0) Where the cars (`kind` 2) or the people (3) are that trams stand before, waiting for them to clear the track (the traffic's and the crowd's railWaits). */
  void waitsFor(std::vector<std::array<double, 2>>& out, int kind = 2) const;
  /**
   * (2.6) The same with where the track is: x, z of what it waits for, x, z of the middle of the track beside it and the
   * way the track runs there (unit) – somebody waiting at a kerb on the track steps off it across the track's way.
   */
  void waitsFor(std::vector<std::array<double, 6>>& out, int kind) const;

  /**
   * The way over the tracks from the piece `path` (run in direction `dir`)
   * to the piece `to` – the shortest, at most `reach` metres, without sharp
   * bends – as the pieces in order, both ends included.  Null if there is none.
   * With `line` (the pieces of a tram's line, in its direction): along them – other track only over a gap in that
   * list (a few hundred metres at most, each metre counted 50 times), never a short cut past a part of the line.
   */
  std::optional<std::vector<PathDir>> wayTo(int path, int dir, int to, const std::vector<int>& tracks, double reach = 9000,
                                           const std::vector<PathDir>* line = nullptr) const;

  /** The piece after (path, dir) on the way a tram of the timetable has worked out to its next stop – null where it has none, or (path, dir) is not on it. */
  std::optional<PathDir> routeNext(const RailVehicle& v, int path, int dir) const;

  /** The piece that comes after (path, dir) on the vehicle's line – null where it has no line, or the line ends. */
  std::optional<PathDir> lineNext(const RailVehicle& v, int path, int dir) const;

  /**
   * Put a vehicle on the track at a place (its front end), running in
   * direction `dir` of that piece.  Null if its length does not fit behind it.
   */
  RailVehicle* spawnAt(int path, double s, int dir, double speed = 0, const TramSet& set = "single");

  /** The cars of all vehicles as circles (three along each car), for whoever must keep clear of them. */
  void circles(const RailVehicle* skip, std::vector<RailObstacle>& out) const;

  /**
   * The rail vehicles for one another (2.1.2): points along the middle of the track under each – from its front end to
   * its rear end, a metre apart –, each as wide as half the vehicle plus `pad`.  On the track, not on the cars' chords:
   * a tram on the neighbouring track of a double track (3 m and more apart, also in a tight curve) is not in the way;
   * where two tracks join, the points of the one come close to the other as the tracks do.
   */
  void trackPoints(const RailVehicle* skip, std::vector<RailObstacle>& out, double pad = 0, std::vector<int>* owners = nullptr) const;

  /**
   * A stretch of single track (pieces run both ways: `way` 0) on the way of a vehicle (2.2.0, issue #3 item 10): how far
   * ahead it begins (0: the vehicle is on it), its pieces in order with the way the vehicle runs them, and whether it
   * ends at a buffer (then the vehicle comes back along it).  No pieces: none within reach.
   */
  struct SingleStretch {
    double entry = 0;
    std::vector<PathDir> pieces;
    bool deadEnd = false;
  };
  SingleStretch singleAhead(const RailVehicle& v, double reach) const;
  /** Is a stretch of single track taken for `v` – another vehicle on it, or holding it, that runs it the other way (or any, where it ends at a buffer)? */
  bool singleTaken(const RailVehicle& v, const SingleStretch& st) const;

  /**
   * One step.  `others`: what must not be run into besides the player – the
   * cars of the road traffic as circles.
   */
  void update(double dt, const RailPlayer& player, const std::vector<RailObstacle>& others = {});

  /**
   * Whether there is an overhead wire along a piece: where the map says so,
   * and on the tracks of the trams also where it does not say (they all have
   * one); railway lines only where the map says.
   */
  bool wired(int path) const;

  /**
   * The next stop a vehicle will call at: where (piece of track, mark) and how
   * far ahead of its front – the one it stands at does not count.  Null if
   * there is none within `reach` metres of its way.
   */
  struct NextStop {
    int path = 0;
    double mark = 0;
    double dist = 0;
  };
  std::optional<NextStop> nextStop(const RailVehicle& v, double reach = 4000, const std::function<bool(int path, double mark)>& accept = nullptr) const;

  /**
   * Move the front end of a vehicle `move` metres on along its way (the
   * pieces in its plan), leaving the trail its cars follow.  False if the
   * way ended before (it then stands at the end).
   */
  bool advance(RailVehicle& v, double move);

  /**
   * 3.1.5: Move a rail vehicle backward by `move` metres along its recorded trail
   * and connected rear track pieces (reversing without changing cabs). Returns false
   * if the track behind terminates at a buffer stop.
   */
  bool retreat(RailVehicle& v, double move);

  /** Put the cars on the trail behind the front end. */
  void place(RailVehicle& v) const;

  /**
   * Does the player's car (a rectangle on the ground) touch a rail vehicle?
   * Returns how to push it clear (unit vector away from the vehicle, depth)
   * and how fast that vehicle moves, or null.
   */
  struct Touch {
    double nx = 0;
    double nz = 0;
    double depth = 0;
    double vx = 0;
    double vz = 0;
  };
  std::optional<Touch> touching(const RailPlayer& player) const;

  /**
   * How far the front of a vehicle can go on along its way before it touches another rail vehicle – or one of the
   * `people` (m; `reach` or more: nothing within reach).  For the player's tram (sim/tramdrive), which is not held
   * back by the logic here (2.1.2).
   */
  double clearAhead(const RailVehicle& v, double reach) const;

  /**
   * 3.1.5: How far the rear end of a vehicle can back up along the track behind it
   * before touching another rail vehicle or pedestrian (m; Infinity if clear).
   */
  double clearBehind(const RailVehicle& v, double reach) const;

  /**
   * The vehicle changes ends where it stands (2.1.2 – the player's tram, "Turn around": the port's, 1.7.7 cannot turn a
   * tram round): its back end becomes its front, it runs the other way along the same track – the cars stay where they
   * are –, nothing is planned ahead any more, and its line is the line back from here (else one that runs here).  False,
   * and nothing changed, when its new front would touch another rail vehicle (or somebody on foot) at once.
   */
  bool changeEnds(RailVehicle& v);

  /**
   * Does `v` stand in the way of another rail vehicle – on the same track (or where tracks join) within `margin`
   * metres of it ahead or behind?  A vehicle on a parallel track is not (trackPoints).  (2.1.2)
   */
  bool overlaps(const RailVehicle& v, double margin = 0) const;

  /** the people on foot near the tracks (the game sets them each step, as circles): the vehicles stop for them (2.1.2) */
  std::vector<RailObstacle> people;

  /** the vehicle of this id (null: none) */
  RailVehicle* byId(int id) const;
  /** take a vehicle out (and give it back to the caller; null when it was not there) */
  std::unique_ptr<RailVehicle> remove(const RailVehicle* v);

 private:
  int nextId_ = 1;
  double spawnT_ = 0;
  std::function<double()> random_;
  std::vector<RailObstacle> obstacles_;
  /** nothing on the tracks yet (a new drive, a jump): the trips are put where they are, also close to the player */
  bool fresh_ = true;
  /** for each piece and direction ("path:dir"): the lines that run it, and where on them */
  std::unordered_map<std::string, std::vector<std::pair<int, int>>> onLine_;

  /** who goes over each crossing of tracks (its number → the vehicle's id; 2.1.2) */
  std::unordered_map<int, int> holders_;
  /** (2.2.0: whose the points of trackPoints in a step's obstacles are – their vehicles' ids –, and where they begin) */
  std::vector<int> pointOwners_;
  size_t firstPoint_ = 0;
  /** (where the cars of the traffic and the people begin among the obstacles of the vehicle stepped: RailVehicle::blockedKind) */
  size_t firstOther_ = 2, firstPerson_ = 2;
  /** (the crossings found ahead in a look along the way) */
  std::vector<std::pair<int, double>> xs_;
  /** is any car of `w` on the crossing? */
  bool occupies(const RailVehicle& w, const RailNetwork::Crossing& x) const;
  /** may not `v` go over crossing `xi` now – another holds it, or stands on it? */
  bool crossingTaken(int xi, const RailVehicle& v) const;
  /** the crossings ahead of the player's tram: they are its (the others wait) while free */
  void claimAhead(RailVehicle& v);
  /** the crossings on piece `path` between `s0` and the next `span` metres in direction `dir`, each once, with their distance (`dist0` + metres) */
  void crossingsBetween(int path, double s0, int dir, double span, double dist0, std::vector<std::pair<int, double>>& out) const;

  void steer(RailVehicle& v, RailSchedule& sch);
  void followLine(RailVehicle& v);
  RailVehicle* spawnNear(const RailPlayer& player);
  void step(RailVehicle& v, double dt, const std::vector<RailObstacle>& obstacles);
  void reverse(RailVehicle& v);
};

/**
 * Two rectangles on the ground (centre, heading, half length, half width):
 * if they overlap, the shortest way to push the first one clear of the
 * second – a unit vector and a depth.  (Separating-axis test.)
 */
bool boxOverlap(double ax, double az, double ayaw, double ahl, double ahw, double bx, double bz, double byaw, double bhl, double bhw, double& nx, double& nz, double& depth);

/**
 * 3.1.5: Smoothly samples world `(x, y, z)` at `distBehindFront` metres behind the
 * front end of `v` along its recorded track trail (interpolating cleanly from `0` to
 * full consist length for articulated 3D tram bogie & bellows kinematics).
 */
bool railTrailSample(const RailVehicle& v, double distBehindFront, double& x, double& y, double& z, const RailNetwork* net = nullptr);

}  // namespace fs
