// SPDX-License-Identifier: AGPL-3.0-only
/**
 * @file src/sim/tramdrive.h
 * @brief Player-controlled tram traction/braking physics, pantograph/door
 *        interlocks, switch routing, autonomous demo/goal driver, and BOStrab /
 *        StVO driving-instructor checks (`fs::TramDriver`).
 *
 * Physical Model:
 *  - **1D Longitudinal Rail Traction & Braking**: operates directly on a
 *    `RailVehicle` owned by `RailTraffic` (`src/sim/rail.h`). Constant-force
 *    electric acceleration (`1.2 m/s^2`) transitions to a constant-power
 *    hyperbola above `powerFrom = 12.5 m/s` (45 km/h) up to `vmax = 70 km/h`,
 *    scaled by the consist's driven-to-total mass ratio (`consistMass`).
 *  - **Resistances & Grade**: subtracts track gradient `-g * clamp(slope, -0.1, 0.1)`
 *    measured across a 10 m chord along `RailVehicle::trail` plus quadratic
 *    Davis resistance `roll + air * v^2`.
 *  - **Braking & Interlocks**: service brake (`-1.6 m/s^2`), magnetic track
 *    emergency brake (`-2.8 m/s^2`), open-door traction interlock, pantograph
 *    raise/lower dynamics (`3.0 s` / `1.5 s`) with hybrid (`RAIL_LIGHT`)
 *    off-wire engine fallback, and hard ahead-obstacle stop via `clearAhead()`.
 *
 * Call Graph:
 *  - Created in `Game::startDrive()` (`src/game/game_drive.cpp`) and
 *    `Game::teleportTram()` (`src/game/game_map.cpp`).
 *  - Stepped in `src/game/game_transit.cpp` (calling `drive()` in demo/goal
 *    mode, then `step()`), feeding `TramDriver::ahead` and controller state
 *    into the cab desk renderer (`src/render/tramdesk.h`) and HUD.
 *  - Verified by `tests/tram_test.cpp`, `tests/tramturn_test.cpp`,
 *    `tests/tramgoto_test.cpp`, `tests/railcollide_test.cpp`, and `tests/game_tram_test.cpp`.
 *
 * Origin: src/sim/tramdrive.ts @ v1.7.7
 */
#pragma once

#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "sim/rail.h"
#include "world/world.h"

namespace fs {

class SignalSystem;

/**
 * Longitudinal traction, braking, and resistance specification for a 30 m
 * low-floor city/regional tram. Units: SI (`m/s`, `m/s^2`, `1/m`).
 */
struct TramSpec {
  /** Maximum constant-force tractive acceleration below `powerFrom` (m/s^2). */
  double accel = 1.2;
  /** Knee speed where traction transitions from constant force to constant power `a = accel * powerFrom / v` (m/s; `12.5 m/s = 45 km/h`). */
  double powerFrom = 12.5;
  /** Governed top speed on dedicated right-of-way (`70 / 3.6 ≈ 19.44 m/s`). */
  double vmax = 70 / 3.6;
  /** Governed reverse / shunting speed under BOStrab (`25 / 3.6 ≈ 6.94 m/s`). */
  double vmaxReverse = 25 / 3.6;
  /** Maximum service braking deceleration at `lever = -1` (m/s^2). */
  double brake = 1.6;
  /** Magnetic track-brake + friction emergency deceleration (m/s^2). */
  double emergency = 2.8;
  /** Constant rolling-resistance deceleration (`roll`, m/s^2) and aerodynamic drag coefficient (`air`, 1/m, multiplied by `v^2`). */
  double roll = 0.02;
  double air = 0.0005;
};
/** Default low-floor tram performance constants. */
inline constexpr TramSpec TRAM{};

/** Pantograph vertical slew durations from stowed (`0`) to wire contact (`1`) and back (s). */
inline constexpr double PANTO_UP_TIME = 3;
inline constexpr double PANTO_DOWN_TIME = 1.5;

/** 3.1.5: Door closing warning chime duration and active leaf close slew time (total 1.80 s). */
inline constexpr double DOOR_WARN_TIME = 0.55;
inline constexpr double DOOR_CLOSE_TIME = 1.25;

/** 3.1.5: Passenger door cycle state machine. */
enum class TramDoorPhase {
  Closed = 0,
  Opening = 1,
  Open = 2,
  ClosingWarn = 3,
  Closing = 4,
};

/** Fault identifier emitted by `TramDriver` rules checks (`"speed"`, `"tramCurve"`, `"redLight"`, `"tramStopMissed"`, `"tramStopPlace"`, `"tramDoorsMoving"`, `"tramDoorsEarly"`, `"tramPantoLoad"`, `"tramPantoWireEnd"`, `"crash"`). */
using TramFault = std::string;

/** One BOStrab/StVO instructor or collision event produced during a `TramDriver` action or `step()`. */
struct TramEvent {
  TramFault fault;
  /** Severity level consumed by scoring/HUD (`"hint"`, `"minor"`, `"major"`, `"fail"`). */
  std::string severity;
  /** Numeric formatting parameters for localized fault descriptions (e.g. `"speed"`, `"limit"`, `"n"`). */
  std::map<std::string, double> data;
};

/**
 * Stateful player tram controller, 300 m track lookahead scanner, autonomous
 * demo/goal driver, and BOStrab/StVO fault evaluator bound to one `RailVehicle`.
 */
class TramDriver {
 public:
  TramDriver(RailTraffic& rail, RailVehicle& v, World& world, SignalSystem& signals, std::function<double()> random = nullptr);

  RailVehicle& v;
  RailTraffic& rail;
  /** the controller: −1 full brake … 0 coasting … 1 full power */
  double lever = 0;
  bool emergency = false;
  /** the way asked for at the next switch: 1 left, −1 right, 0 straight on (as the indicator) */
  int wish = 0;
  bool doorsOpen = false;
  /** 3.1.5: passenger door cycle phase & closing warning countdown (s) */
  TramDoorPhase doorPhase = TramDoorPhase::Closed;
  double doorWarnTimer = 0.0;
  /** 3.1.5: reverse / shunting direction without changing cabs (BOStrab 25 km/h cap) */
  bool reverseGear = false;
  /** 3.1.5: live HUD & audio feedback flags for door interlock and speed lock */
  bool doorInterlockWarn = false;
  bool doorSpeedBlocked = false;
  bool doorCloseBeepPending = false;
  bool doorOpenChimePending = false;
  bool doorInterlockBeepPending = false;
  /** at a stop with the doors open: passengers still to get off and on, and the seconds until the next one is through */
  int boarding = 0;
  int alighting = 0;
  /** what lies ahead (for the HUD and the instructor) */
  struct Ahead {
    /** the next stop's mark (how far, on which piece, where on it) and the speed the curves allow from here (m, m/s) */
    double stop = std::numeric_limits<double>::infinity();
    int stopPath = -1;
    double stopMark = 0;
    double curve = std::numeric_limits<double>::infinity();
    /** the next switch, and which way the tram will take there (1 left, −1 right, 0 straight) */
    double switchIn = std::numeric_limits<double>::infinity();
    int switchTurn = 0;
    /** a junction with lights the track crosses: how far, what the light for the tram shows */
    double signalIn = std::numeric_limits<double>::infinity();
    int signal = -1;
    /** where the overhead wire ends ahead (m; Infinity: not within sight, or there is none here) */
    double wireEndIn = std::numeric_limits<double>::infinity();
    /** the place it is sent to ("drive here" – TramDriver::goal): how far ahead along its way (m; Infinity: not within sight) */
    double goal = std::numeric_limits<double>::infinity();
    /** another rail vehicle (or somebody on foot) on the track ahead: how far its front can go before it touches it (m; 2.1.2) */
    double vehicle = std::numeric_limits<double>::infinity();
  } ahead;
  /** the speed limit here (km/h): the road's where the track runs in the street, else 70 */
  double limit = 70;
  /** stops served (stood at the mark with the doors open, everybody through) */
  int served = 0;
  /** metres driven */
  double odometer = 0;
  /** the pantograph: 0 down … 1 up against the wire, and which way the player has set it (up when a tram is taken over; the game begins a drive with it down) */
  double panto = 1;
  bool pantoUp = true;

  double speed() const { return v.speed; }
  /** Signed longitudinal speed (negative while reversing). */
  double signedSpeed() const { return reverseGear ? -v.speed : v.speed; }
  /** True while any passenger door is open, opening, warning, or still closing (hard traction interlock). */
  bool doorsBlocking() const { return doorsOpen || doorPhase != TramDoorPhase::Closed || v.doors > 0.001; }
  /** Engage or disengage reverse shunting gear (only while standing). */
  bool setReverseGear(bool rev);
  bool toggleReverseGear() { return setReverseGear(!reverseGear); }
  /** a regional tram, with an engine for the lines without a wire */
  bool hybrid() const { return v.kind == RAIL_LIGHT; }
  /** whether there is a wire over the tram here */
  bool wired() const { return rail.wired(v.path); }
  /** whether the motors get power: from the wire with the pantograph up – or, on a regional tram where there is no wire, from its engine */
  bool powered() const { return wired() ? panto >= 0.999 : hybrid(); }
  /** Raise or lower the pantograph (its key); lowering it while the motors draw current is a fault (it draws an arc). */
  void togglePanto(std::vector<TramEvent>& events);
  /** passengers still getting off or on */
  int passengers() const { return boarding + alighting; }
  /** Is the tram standing at a stop's mark (within the allowance)? */
  bool standingAtStop() const { return atStop_.has_value(); }
  /** Standing at a stop that has not been served yet: time to open the doors. */
  bool atUnservedStop() const;
  /**
   * Open or close the doors: `requestedSide == 99` auto-selects the platform side from `stopDoorSide()`,
   * `-1` = left, `+1` = right, `0` = both sides. Refused while moving; pressing again during closing re-opens.
   */
  void toggleDoors(std::vector<TramEvent>& events, int requestedSide = 99);
  /**
   * "Drive here" (2.1.2, the port's – 1.7.7's tram drives only its demonstration): the place on a track it is sent to,
   * and the way there over the tracks (the pieces in order, both ends included).  drive() takes the switches along
   * it, calls at the stops on the way, and stops with its front at the place – then `arrived` is set and the goal
   * cleared.  Without drive() (the player at the controller) the switches are still set along the way.
   */
  struct Goal {
    int path = 0;
    double s = 0;
    int dir = 1;
    std::vector<PathDir> route;
  };
  std::optional<Goal> goal;
  bool arrived = false;
  /**
   * Send the tram to a place on a track (path, metres): the way there in the direction it runs – or, standing with
   * the doors shut and nothing that way, from the other end (it changes ends).  False, and nothing changed, if no way
   * leads there.
   */
  bool setGoal(int path, double s);
  /** May the tram change ends now ("Turn around" – 2.1.2, the port's)?  Standing (or nearly), its doors fully shut. */
  bool canChangeEnds() const { return v.speed < CHANGE_ENDS_SPEED && !doorsBlocking(); }
  /**
   * Change ends (2.1.2, the port's – 1.7.7 cannot turn a tram round): the driver goes to the cab at the other end, and
   * the tram runs the other way along the same track from there (RailTraffic::changeEnds) – the controller at 0, no
   * way asked for at the next switch, the stops, switches and lights looked at anew in the new direction.  False, and
   * nothing changed, while it may not (canChangeEnds) or when the track behind it is taken.
   */
  bool changeEnds();
  /** below this speed the tram counts as standing for changing ends (m/s) */
  static constexpr double CHANGE_ENDS_SPEED = 0.5;
  /**
   * Driving by itself (a demonstration drive): the controller as a tram
   * driver works it – up to the speed the line allows here, the curves ahead
   * and what braking to the next stop or to a red light leaves – and at each
   * stop the doors: open once it stands at the mark, closed once everybody
   * is through.  Call it before step().
   */
  void drive(std::vector<TramEvent>& events);
  /**
   * Advances tram traction, braking, grade/drag resistance, pantograph and door
   * kinematics, switch locking (`8 m` before point), ahead-obstacle stopping,
   * passenger boarding/alighting timers, and 300 m forward lookahead (`look()`).
   * Appends any triggered BOStrab/StVO/collision faults into `events`.
   */
  void step(double dt, std::vector<TramEvent>& events);

 private:
  World& world_;
  SignalSystem& signals_;
  SurfaceHit hit_ = newSurfaceHit();
  double nextPassenger_ = 0;
  /** the stop (its piece and mark) the tram stands at, if it does */
  std::optional<PathMark> atStop_;
  bool servedHere_ = false;
  /** a stop the front has come within reach of: was it served? – and the stop last stood at with open doors */
  struct Pending {
    int path = 0;
    double mark = 0;
    double s = 0;
  };
  std::optional<Pending> pending_;
  std::optional<PathMark> lastAt_;
  /** whether the piece the front is on has a wire (to notice where it ends) */
  bool wasWired_ = true;
  double overLimit_ = 0;
  double interlockBeepCd_ = 0;
  int lastSignalNode_ = -1;
  std::function<double()> random_;

  /** The stop whose mark the front stands at (within the allowance), or null. */
  std::optional<PathMark> findStop() const;
  /** Which of the ways on from the end of the piece being run to take: the one asked for, else straight on. */
  std::optional<PathDir> choose(int path, int dir) const;
  /** What lies ahead: stops, curves, switches, lights – and the rules about them. */
  void look(double dt, std::vector<TramEvent>& events);
};

/** A place to start a tram (tramStart). */
struct TramStart {
  int path = 0;
  double s = 0;
  int dir = 1;
  double x = 0;
  double z = 0;
};

/** A place on a track (nearestTrack): the piece, metres along it, the way to face, where it is and how far from the place asked. */
struct TrackSpot {
  int path = 0;
  double s = 0;
  int dir = 1;
  double x = 0;
  double z = 0;
  double dist = 0;
};

/**
 * The point of a track of the kinds given nearest to (x, z), within `reach` metres (2.1.2: a tram teleported or sent
 * to a place tapped).  It faces the way `yaw` looks (0 = north) where the track is run both ways – where it is run one
 * way only (a double track), that way.  Null when no track is so near.
 */
std::optional<TrackSpot> nearestTrack(const RailTraffic& rail, double x, double z, double reach, const std::vector<int>& kinds, double yaw = 0);

/**
 * Put a rail vehicle on the track at `at` – or, where another stands, at the nearest free place along the same piece
 * (in steps of 5 m, at most `search` metres away): nothing of it closer than a metre to another.  Null if there is
 * no such place.  (2.1.2: the player's tram teleported.)
 */
RailVehicle* placeFree(RailTraffic& rail, const TrackSpot& at, const TramSet& set = "single", double search = 150);

/**
 * A place to start a tram: the stop mark nearest to (x, z) on a tram track,
 * with the direction the track is run in there (on a double track the
 * right-hand one).  Null when the map has no tram track.
 */
std::optional<TramStart> tramStart(const RailTraffic& rail, double x, double z, const std::vector<int>& kinds, const std::string& name = "");

}  // namespace fs
