// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/sim/tramdrive.ts @ v1.7.7
/**
 * @file src/sim/tramdrive.cpp
 * @brief Implementation of player tram longitudinal traction/braking physics,
 *        pantograph/door/switch operations, autonomous "drive here" controller,
 *        300 m lookahead scanner, and track placement utilities.
 */
#include "sim/tramdrive.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "core/random.h"
#include "sim/signals.h"

namespace fs {

namespace {

constexpr double INF = std::numeric_limits<double>::infinity();
/** the front may stand this far before or past a stop's mark */
constexpr double STOP_BEFORE = 7;
constexpr double STOP_PAST = 4;

RailSample tmp;

}  // namespace

TramDriver::TramDriver(RailTraffic& railIn, RailVehicle& vIn, World& world, SignalSystem& signals, std::function<double()> random)
    : v(vIn), rail(railIn), world_(world), signals_(signals), random_(random ? std::move(random) : std::function<double()>(rnd)) {
  v.player = true;
}

/**
 * Commands pantograph up/down toggle. Dropping the pantograph while drawing
 * significant traction current (`lever > 0.05` and `v > 0.5 m/s`) under a live
 * overhead wire emits a `"tramPantoLoad"` arcing fault.
 */
void TramDriver::togglePanto(std::vector<TramEvent>& events) {
  if (pantoUp && powered() && wired() && lever > 0.05 && v.speed > 0.5) events.push_back(TramEvent{"tramPantoLoad", "minor", {}});
  pantoUp = !pantoUp;
}

bool TramDriver::atUnservedStop() const {
  if (v.speed > 0.1 || doorsBlocking()) return false;
  const std::optional<PathMark> here = findStop();
  return here && !(lastAt_ && lastAt_->path == here->path && lastAt_->mark == here->mark);
}

bool TramDriver::setReverseGear(bool rev) {
  if (rev == reverseGear) return true;
  if (v.speed >= 0.15) return false;
  reverseGear = rev;
  v.reversing = rev;
  lever = 0;
  return true;
}

/**
 * Opens or closes passenger doors while stationary (`v.speed <= 0.1 m/s`).
 * Opening at a stop mark (`[-STOP_PAST, +STOP_BEFORE]`) selects platform door
 * side via `RailNetwork::stopDoorSide()` unless a manual side (`-1`, `+1`, `0`)
 * is requested. Pressing during closing warning/closing safely re-opens doors.
 */
void TramDriver::toggleDoors(std::vector<TramEvent>& events, int requestedSide) {
  doorSpeedBlocked = false;
  if (v.speed > 0.1) {
    doorSpeedBlocked = true;
    doorInterlockBeepPending = true;
    return;
  }
  if (!doorsOpen) {
    const bool reopening = (doorPhase == TramDoorPhase::ClosingWarn || doorPhase == TramDoorPhase::Closing || v.doors > 0.01);
    doorsOpen = true;
    doorPhase = v.doors >= 0.999 ? TramDoorPhase::Open : TramDoorPhase::Opening;
    doorWarnTimer = 0.0;
    doorOpenChimePending = true;
    v.doorPhase = static_cast<int>(doorPhase);
    const std::optional<PathMark> here = findStop();
    if (requestedSide == -1 || requestedSide == 0 || requestedSide == 1) {
      v.doorSide = requestedSide;
    } else if (!reopening) {
      v.doorSide = here ? rail.net.stopDoorSide(here->path, here->mark, v.dir) : 1;
    }
    if (!reopening) {
      if (here) {
        atStop_ = here;
        lastAt_ = here;
        if (!servedHere_) {
          // how many get off and on: a few, sometimes nobody
          alighting = static_cast<int>(std::floor(random_() * 6));
          boarding = static_cast<int>(std::floor(random_() * 7));
          nextPassenger_ = 1.5;
        }
      } else events.push_back(TramEvent{"tramStopPlace", "minor", {}});
    }
    return;
  }
  // Manual opposite-side press while doors are already open releases the second side too.
  if ((requestedSide == -1 && v.doorSide == 1) || (requestedSide == 1 && v.doorSide == -1)) {
    v.doorSide = 0;
    doorOpenChimePending = true;
    return;
  }
  if (passengers() > 0) events.push_back(TramEvent{"tramDoorsEarly", "minor", {{"n", static_cast<double>(passengers())}}});
  doorsOpen = false;
  boarding = alighting = 0;
  if (v.doors > 0.001) {
    doorPhase = TramDoorPhase::ClosingWarn;
    doorWarnTimer = DOOR_WARN_TIME;
    doorCloseBeepPending = true;
  } else {
    v.doors = 0.0;
    doorPhase = TramDoorPhase::Closed;
  }
  v.doorPhase = static_cast<int>(doorPhase);
}

/**
 * Reverses driving cab to the opposite end of the consist (`RailTraffic::changeEnds`).
 * Requires standing (`< 0.5 m/s`), doors fully shut, and clear track behind;
 * zeroes controller/switch request/active goal and refreshes lookahead in the new direction.
 */
bool TramDriver::changeEnds() {
  if (!canChangeEnds() || !rail.changeEnds(v)) return false;
  lever = 0;
  emergency = false;
  wish = 0;
  reverseGear = false;
  v.reversing = false;
  doorInterlockWarn = false;
  doorSpeedBlocked = false;
  // (what was ahead lies behind now: the stop stood at, the one coming, the light passed – all looked at anew)
  atStop_.reset();
  servedHere_ = false;
  pending_.reset();
  lastAt_.reset();
  lastSignalNode_ = -1;
  overLimit_ = 0;
  // (the way to a place it was sent to went the other way)
  goal.reset();
  wasWired_ = wired();
  boarding = alighting = 0;
  std::vector<TramEvent> none;
  look(0, none);
  return true;
}

/**
 * Plans a track route to `(path, s)` via `RailTraffic::wayTo()`, automatically
 * changing ends if standing with closed doors and the target is only reachable
 * in the opposite direction (rolling back `changeEnds()` if neither way reaches it).
 */
bool TramDriver::setGoal(int path, double s) {
  if (path < 0 || path >= static_cast<int>(rail.net.paths.size())) return false;
  const auto wayThere = [this, path, s]() -> std::optional<std::vector<PathDir>> {
    // (on the piece it is on: only ahead of it – wayTo would take the place behind it for one ahead)
    if (path == v.path) {
      if ((s - v.s) * v.dir > 2) return std::vector<PathDir>{PathDir{v.path, v.dir}};
      return std::nullopt;
    }
    return rail.wayTo(v.path, v.dir, path, v.consist->tracks);
  };
  std::optional<std::vector<PathDir>> route = wayThere();
  // (nothing that way: from the other end, if it may change ends – and back again if that does not lead there either)
  if (!route && canChangeEnds() && changeEnds()) {
    route = wayThere();
    if (!route) changeEnds();
  }
  if (!route || route->empty()) return false;
  goal = Goal{path, s, route->back().dir, std::move(*route)};
  arrived = false;
  v.plan.clear();
  std::vector<TramEvent> none;
  look(0, none);
  return true;
}

std::optional<PathMark> TramDriver::findStop() const {
  const RailPath& p = rail.net.paths[static_cast<size_t>(v.path)];
  for (double mark : p.stops) {
    // ahead of the front (+) or behind it (−), along the direction of travel
    const double d = (mark - v.s) * v.dir;
    if (d <= STOP_BEFORE && d >= -STOP_PAST) return PathMark{v.path, mark};
  }
  return std::nullopt;
}

/**
 * Autonomous demonstration / "drive here" speed & door controller (call before `step()`).
 *
 * Computes the minimum safe target velocity across:
 *  - road/line speed limit (`limit / 3.6 - 0.6 m/s`) and curve profile (`A.curve - 0.3`),
 *  - kinematic stopping curves `sqrt(2 * b * max(0, d - margin))` at `b = 0.55 * TRAM.brake`
 *    for the next unserved stop, red/amber junction signals, active `goal` point,
 *    and ahead vehicles/pedestrians (`5 m` standoff).
 * Applies proportional controller `lever = clamp((target - v) * 0.8, -1, +1)` and
 * automatically manages doors at stops and hybrid pantograph lowering `40 m` before wire end.
 */
void TramDriver::drive(std::vector<TramEvent>& events) {
  const Ahead& A = ahead;
  emergency = false;
  // the pantograph: up under the wire, down before it ends (the regional tram goes on with its engine)
  if (wired() && A.wireEndIn > 40 && !pantoUp) pantoUp = true;
  if (pantoUp && (A.wireEndIn < 40 || !wired()) && hybrid()) {
    if (lever > 0) lever = 0;
    pantoUp = false;
  }
  if (reverseGear && v.speed < 0.15) setReverseGear(false);
  if (doorsOpen) {
    lever = -0.5;
    if (passengers() == 0) toggleDoors(events);
    return;
  }
  if (doorsBlocking()) {
    lever = -0.5;
    return;
  }
  if (atUnservedStop()) {
    lever = -0.5;
    toggleDoors(events);
    return;
  }
  const double b = TRAM.brake * 0.55;
  double target = std::min(limit / 3.6 - 0.6, A.curve - 0.3);
  // the next stop (not the one just served): come to stand with the front at its mark
  const bool servedOne = lastAt_ && A.stopPath == lastAt_->path && A.stopMark == lastAt_->mark;
  if (A.stop < INF && !servedOne) target = std::min(target, std::sqrt(2 * b * std::max(0.0, A.stop - 0.8)));
  // a red light – or amber, if there is room to stop before it – where the track crosses a junction
  const bool canStop = v.speed * v.speed <= 2 * b * 0.6 * std::max(A.signalIn - 2, 0.1);
  if (A.signalIn < 150 && (A.signal == SIG_RED || A.signal == SIG_RED_AMBER || (A.signal == SIG_AMBER && canStop))) {
    target = std::min(target, std::sqrt(2 * b * std::max(0.0, A.signalIn - 2.5)));
  }
  // the place it is sent to ("drive here" – 2.1.2): its front stops there, and the drive is done
  if (goal && A.goal < INF) {
    if (A.goal < 1.5 && v.speed < 0.3) {
      goal.reset();
      arrived = true;
      lever = -0.5;
      return;
    }
    target = std::min(target, std::sqrt(2 * b * std::max(0.0, A.goal - 0.3)));
  }
  // another tram, or somebody, on the track ahead: stop a few metres short of it (2.1.2)
  if (A.vehicle < INF) target = std::min(target, std::sqrt(2 * b * std::max(0.0, A.vehicle - 5)));
  // (no power yet – the pantograph still rising –: wait standing)
  if (!powered() && v.speed < 0.3) target = 0;
  const double err = target - v.speed;
  lever = std::max(-1.0, std::min(1.0, err * 0.8));
  if (target < 0.15 && v.speed < 0.3) lever = -0.5;
}

/**
 * Selects the outgoing track piece at the end of `(path, dir)`:
 *  - When `wish == 0`: follows active `goal->route`, then assigned line (`lineNext`),
 *    else straightest continuation (`ways[0]`).
 *  - When `wish != 0` (`+1` left, `-1` right): picks the branch maximizing
 *    `turn * wish`, where `turn = atan2(-(hx*dz - hz*dx), hx*dx + hz*dz)` over up
 *    to 3 outgoing vertices (`+` = left turn).
 */
std::optional<PathDir> TramDriver::choose(int path, int dir) const {
  const RailNetwork& net = rail.net;
  const std::vector<RailNetwork::Way> ways = net.waysOn(path, dir, v.consist->tracks);
  if (ways.empty()) return std::nullopt;
  // without a wish: the way to the place it is sent to (2.1.2), else that of its line (if it runs one), else straight on
  if (wish == 0 && goal) {
    const std::vector<PathDir>& r = goal->route;
    for (size_t i = 0; i + 1 < r.size(); i++)
      if (r[i].path == path && r[i].dir == dir)
        for (const RailNetwork::Way& w : ways)
          if (w.path == r[i + 1].path && w.dir == r[i + 1].dir) return PathDir{w.path, w.dir};
  }
  if (wish == 0) {
    const std::optional<PathDir> want = rail.lineNext(v, path, dir);
    if (want)
      for (const RailNetwork::Way& w : ways)
        if (w.path == want->path && w.dir == want->dir) return PathDir{w.path, w.dir};
    return PathDir{ways[0].path, ways[0].dir};
  }
  if (ways.size() == 1) return PathDir{ways[0].path, ways[0].dir};
  // the direction of travel at the end, and of each way on: the angle (+ to the left)
  const RailPath& p = net.paths[static_cast<size_t>(path)];
  const size_t n = p.cum.size();
  const size_t e = dir > 0 ? n - 1 : 0;
  const size_t f = dir > 0 ? n - 2 : 1;
  const double hx = p.pts[e * 3] - p.pts[f * 3];
  const double hz = p.pts[e * 3 + 2] - p.pts[f * 3 + 2];
  const RailNetwork::Way* best = &ways[0];
  double bestTurn = 0;
  for (const RailNetwork::Way& w : ways) {
    const RailPath& q = net.paths[static_cast<size_t>(w.path)];
    const int m = static_cast<int>(q.cum.size());
    const int i0 = w.dir > 0 ? 0 : m - 1;
    const int i1 = w.dir > 0 ? std::min(m - 1, 3) : std::max(0, m - 4);
    const double dx = q.pts[static_cast<size_t>(i1) * 3] - q.pts[static_cast<size_t>(i0) * 3];
    const double dz = q.pts[static_cast<size_t>(i1) * 3 + 2] - q.pts[static_cast<size_t>(i0) * 3 + 2];
    const double turn = std::atan2(-(hx * dz - hz * dx), hx * dx + hz * dz);
    if (turn * wish > bestTurn * wish) {
      best = &w;
      bestTurn = turn;
    }
  }
  return PathDir{best->path, best->dir};
}

/**
 * Executes one tram simulation step of duration `dt` (s):
 *  1. Updates switch choice into `v.plan` while more than `8 m` before the switch point.
 *  2. Slews doors (`DOOR_TIME = 1.6 s`) and pantograph (`3.0 s` up / `1.5 s` down),
 *     emitting `"tramPantoWireEnd"` if leaving an electrified section with `panto > 0.5`.
 *  3. Integrates 1D longitudinal velocity:
 *     - Traction: `(lever * driven / mass) * min(accel, accel * powerFrom / max(v, 1))`
 *       when `powered()`, blocked above `TRAM.vmax` or while `doorsOpen`.
 *     - Braking: `-TRAM.emergency` (`2.8 m/s^2`) or `lever * TRAM.brake` (`1.6 m/s^2`).
 *     - Grade resistance: `-9.81 * clamp((yFront - yBack10m) / 10, -0.1, 0.1)`.
 *     - Rolling + air drag: `-(TRAM.roll + TRAM.air * v^2)`; clamps non-negative speed.
 *  4. Checks `rail.clearAhead()` so the player tram stops cleanly `0.05 m` short of
 *     ahead rail vehicles or pedestrians (emitting `"crash"` if speed exceeded `1 m/s`),
 *     advances along the track (`rail.advance`), updates car poses (`rail.place`),
 *     ticks passenger exchange (`1.1..1.9 s` per person), and refreshes `look()`.
 */
void TramDriver::step(double dt, std::vector<TramEvent>& events) {
  const RailNetwork& net = rail.net;
  // --- the way on at the next switch: asked for until a few metres before it, then set
  const RailPath& p = net.paths[static_cast<size_t>(v.path)];
  const double room = v.dir > 0 ? p.len - v.s : v.s;
  if (room > 8 || v.plan.empty()) {
    const std::optional<PathDir> next = choose(v.path, v.dir);
    v.plan.clear();
    if (next) v.plan.push_back(*next);
  }
  // --- 3.1.5: passenger door cycle (Closed -> Opening -> Open -> ClosingWarn -> Closing -> Closed)
  if (doorsOpen && (doorPhase == TramDoorPhase::Closed || doorPhase == TramDoorPhase::ClosingWarn || doorPhase == TramDoorPhase::Closing)) {
    doorPhase = v.doors >= 0.999 ? TramDoorPhase::Open : TramDoorPhase::Opening;
    doorWarnTimer = 0.0;
  } else if (!doorsOpen && (doorPhase == TramDoorPhase::Opening || doorPhase == TramDoorPhase::Open)) {
    if (v.doors > 0.001) {
      doorPhase = TramDoorPhase::ClosingWarn;
      doorWarnTimer = DOOR_WARN_TIME;
    } else {
      v.doors = 0.0;
      doorPhase = TramDoorPhase::Closed;
    }
  }
  if (doorPhase == TramDoorPhase::Opening) {
    v.doors = std::min(1.0, v.doors + dt / DOOR_TIME);
    if (v.doors >= 1.0) doorPhase = TramDoorPhase::Open;
  } else if (doorPhase == TramDoorPhase::ClosingWarn) {
    if (v.doors <= 0.001) {
      v.doors = 0.0;
      doorPhase = TramDoorPhase::Closed;
    } else {
      doorWarnTimer -= dt;
      if (doorWarnTimer <= 0.0) {
        doorWarnTimer = 0.0;
        doorPhase = TramDoorPhase::Closing;
      }
    }
  } else if (doorPhase == TramDoorPhase::Closing) {
    v.doors = std::max(0.0, v.doors - dt / DOOR_CLOSE_TIME);
    if (v.doors <= 0.0) {
      v.doors = 0.0;
      doorPhase = TramDoorPhase::Closed;
    }
  }
  v.doorPhase = static_cast<int>(doorPhase);
  // --- the pantograph: rising or coming down; where the wire ends it must be down
  const double want = pantoUp ? 1 : 0;
  if (panto != want) panto = want > panto ? std::min(1.0, panto + dt / PANTO_UP_TIME) : std::max(0.0, panto - dt / PANTO_DOWN_TIME);
  v.panto = panto;
  const bool isWired = wired();
  if (!isWired && wasWired_ && panto > 0.5) {
    // (it would catch on the end of the wire: lowered at once, and the instructor says so)
    events.push_back(TramEvent{"tramPantoWireEnd", "major", {}});
    pantoUp = false;
  }
  wasWired_ = isWired;
  // --- forces (a second unit pulls as much as it weighs; a trailer car is only weight)
  const double sp = v.speed;
  const ConsistMass cm = consistMass(*v.consist);
  if (interlockBeepCd_ > 0.0) interlockBeepCd_ = std::max(0.0, interlockBeepCd_ - dt);
  const bool doorLocked = doorsBlocking();
  doorInterlockWarn = doorLocked && lever > 0.05;
  if (doorInterlockWarn && interlockBeepCd_ <= 0.0) {
    doorInterlockBeepPending = true;
    interlockBeepCd_ = 0.9;
  }
  const double vmax = reverseGear ? TRAM.vmaxReverse : TRAM.vmax;
  double a = 0;
  if (emergency) a = -TRAM.emergency;
  else if (doorLocked) a = -TRAM.brake;
  else if (lever > 0.01 && powered()) a = ((lever * cm.driven) / cm.mass) * std::min(TRAM.accel, (TRAM.accel * TRAM.powerFrom) / std::max(sp, 1.0));
  else if (lever < -0.01) a = lever * TRAM.brake;
  if (sp >= vmax && a > 0) a = 0;
  // gradient: from the height of the track under the front and 10 m behind it
  net.sample(v.path, v.s, tmp);
  const double yFront = tmp.y;
  const int back = v.trail.at(std::min(v.trail.count - 1, 20));
  const double slope = (yFront - v.trail.y[static_cast<size_t>(back)]) / 10;
  const double effSlope = reverseGear ? -slope : slope;
  a -= 9.81 * std::max(-0.1, std::min(0.1, effSlope));
  a -= TRAM.roll + TRAM.air * sp * sp;
  double speed = sp + a * dt;
  // Haltestellenbremse: while any door is open or closing, hold stationary even on steep grades.
  if (doorLocked && sp <= 0.05) speed = 0;
  if (speed < 0) speed = 0;
  if (sp == 0 && a <= 0) speed = 0;
  // moving with the doors open (they were opened while rolling, or it rolls away): a fault
  if (doorsOpen && speed > 0.3) events.push_back(TramEvent{"tramDoorsMoving", "fail", {}});
  // another rail vehicle (or somebody on foot) on the track ahead/behind is solid: stop short of it
  double move = speed * dt;
  if (move > 0) {
    const double gap = reverseGear ? rail.clearBehind(v, move + 0.5) : rail.clearAhead(v, move + 0.5);
    if (move > gap - 0.05) {
      move = std::max(0.0, gap - 0.05);
      if (sp > 1) events.push_back(TramEvent{"crash", "fail", {{"speed", jsRound(sp * 3.6)}}});
      speed = 0;
    }
  }
  v.speed = speed;
  v.reversing = reverseGear;
  odometer += move;
  v.wheelSpin += (reverseGear ? -1.0 : 1.0) * move / 0.33;
  const bool moved = reverseGear ? rail.retreat(v, move) : rail.advance(v, move);
  if (!moved) v.speed = 0;
  rail.place(v);

  // --- passengers at an open door
  if (doorsOpen && atStop_ && passengers() > 0) {
    nextPassenger_ -= dt;
    if (nextPassenger_ <= 0) {
      if (alighting > 0) alighting--;
      else boarding--;
      nextPassenger_ = 1.1 + random_() * 0.8;
      if (passengers() == 0 && !servedHere_) {
        servedHere_ = true;
        served++;
      }
    }
  }
  if (v.speed > 0.5 && atStop_) {
    // off again: the stop is done with
    atStop_.reset();
    servedHere_ = false;
  }

  look(dt, events);
}

/**
 * Scans up to `300 m` ahead along planned/chosen track pieces in `3 m` steps to
 * populate `ahead` (`stop`, `curve`, `switchIn`, `signalIn`/`signal`, `wireEndIn`,
 * `goal`, `vehicle`) and evaluates live BOStrab/StVO compliance:
 *  - Street speed limit (`World::surfaceAt` edge max, capped at `70 km/h`) with
 *    `+5 km/h` tolerance, `2 s` grace, and `8 s` cooldown (`"speed"`).
 *  - Local curve speed cap overrun `v > cap + 2.5 m/s` (`"tramCurve"`).
 *  - Passing a signalized road junction within `1.5 m` on red/red-amber (`"redLight"`).
 *  - Passing an unserved stop by more than `STOP_PAST + 4 = 8 m` (`"tramStopMissed"`).
 */
void TramDriver::look(double dt, std::vector<TramEvent>& events) {
  const RailNetwork& net = rail.net;
  Ahead& A = ahead;
  A.stop = INF;
  A.curve = INF;
  A.switchIn = INF;
  A.signalIn = INF;
  A.signal = -1;
  A.wireEndIn = INF;
  A.goal = INF;
  A.vehicle = reverseGear ? rail.clearBehind(v, 150) : rail.clearAhead(v, 150);
  const bool wiredHere = rail.wired(v.path);
  int cp = v.path;
  double cs = v.s;
  int cd = v.dir;
  double dist = 0;
  size_t planned = 0;
  int firstNode = -1;
  for (int guard = 0; guard < 200 && dist < 300; guard++) {
    const RailPath& p = net.paths[static_cast<size_t>(cp)];
    if (wiredHere && A.wireEndIn == INF && !rail.wired(cp)) A.wireEndIn = dist;
    net.sample(cp, cs, tmp);
    A.curve = std::min(A.curve, std::sqrt(tmp.cap * tmp.cap + 2 * TRAM.brake * 0.7 * dist));
    // a junction with lights the track runs through (within 80 m)
    if (dist < 80 && A.signalIn == INF && world_.surfaceAt(tmp.x, tmp.z, tmp.y + 1, hit_) && hit_.node && hit_.node->ctrl == CTRL_SIGNALS && hit_.node->sc >= 0) {
      const Node& node = *hit_.node;
      // the approach the tram comes in on: the arm pointing back the way it comes
      const double hx = tmp.tx * cd;
      const double hz = tmp.tz * cd;
      int best = -1;
      double bestDot = 0.3;
      for (size_t i = 0; i < node.arms.size(); i++) {
        const Arm& arm = *node.arms[i];
        const double dot = -(arm.dx * hx + arm.dz * hz);
        if (dot > bestDot && arm.sg >= 0) {
          bestDot = dot;
          best = static_cast<int>(i);
        }
      }
      if (best >= 0) {
        A.signalIn = dist;
        A.signal = signals_.get(node.sc, node.arms[static_cast<size_t>(best)]->sg);
        firstNode = node.id;
      }
    }
    const double room = cd > 0 ? p.len - cs : cs;
    // the place it is sent to (also a little behind the front: overrun)
    if (goal && cp == goal->path && A.goal == INF) {
      const double d = (goal->s - cs) * cd;
      if (d > (dist == 0 ? -6 : -0.01) && d <= room + 0.01) A.goal = dist + d;
    }
    for (double st : p.stops) {
      const double d = (st - cs) * cd;
      if (d > -STOP_PAST && d <= room + 0.01 && dist + d < A.stop) {
        A.stop = std::max(-STOP_PAST, dist + d);
        A.stopPath = cp;
        A.stopMark = st;
      }
    }
    const double step = 3;
    if (room > step) {
      cs += cd * step;
      dist += step;
      continue;
    }
    dist += room;
    const std::vector<RailNetwork::Way> ways = net.waysOn(cp, cd, v.consist->tracks);
    const std::optional<PathDir> next = planned < v.plan.size() ? std::optional<PathDir>(v.plan[planned]) : choose(cp, cd);
    if (ways.size() > 1 && A.switchIn == INF) {
      A.switchIn = dist;
      A.switchTurn = next && next->path != ways[0].path ? (wish != 0 ? wish : 0) : 0;
    }
    if (!next) break;
    planned++;
    cp = next->path;
    cd = next->dir;
    cs = cd > 0 ? 0 : net.paths[static_cast<size_t>(cp)].len;
  }

  // --- the speed limit here: the road's where the track runs in the street, else 70 km/h
  net.sample(v.path, v.s, tmp);
  double lim = 70;
  if (world_.surfaceAt(tmp.x, tmp.z, tmp.y + 1, hit_) && hit_.edge && hit_.zone == 0) {
    const Edge& e = *hit_.edge;
    const double m = std::max(e.maxF, e.maxB);
    if (m > 0) lim = std::min(70.0, m);
  }
  limit = lim;
  const double kmh = v.speed * 3.6;
  if (kmh > lim + 5) {
    overLimit_ += dt;
    if (overLimit_ > 2) {
      overLimit_ = -8;
      events.push_back(TramEvent{"speed", kmh > lim + 20 ? "major" : "minor", {{"limit", lim}, {"speed", jsRound(kmh)}}});
    }
  } else if (overLimit_ > 0) overLimit_ = 0;
  else overLimit_ = std::min(0.0, overLimit_ + dt);
  // too fast for the curve under the front: the tram could derail
  if (v.speed > tmp.cap + 2.5) events.push_back(TramEvent{"tramCurve", "major", {{"speed", jsRound(kmh)}, {"limit", jsRound(tmp.cap * 3.6)}}});

  // --- into a junction on red (the light was red for a moment already)
  if (A.signalIn < 1.5 && firstNode != lastSignalNode_) {
    lastSignalNode_ = firstNode;
    if ((A.signal == SIG_RED || A.signal == SIG_RED_AMBER) && v.speed > 0.5) events.push_back(TramEvent{"redLight", "fail", {}});
  }
  if (A.signalIn > 40) lastSignalNode_ = -1;

  // --- a stop passed without stopping at it (skipped while reversing / shunting)
  if (!reverseGear) {
    const std::optional<PathMark> here = findStop();
    const bool known = here && lastAt_ && here->path == lastAt_->path && here->mark == lastAt_->mark;
    if (here && !pending_ && !known) pending_ = Pending{here->path, here->mark, v.s};
    if (pending_) {
      const Pending pd = *pending_;
      const bool servedNow = atStop_ && atStop_->path == pd.path && atStop_->mark == pd.mark;
      if (servedNow) pending_.reset();
      else if (v.path != pd.path || (v.s - pd.mark) * v.dir > STOP_PAST + 4) {
        events.push_back(TramEvent{"tramStopMissed", "major", {}});
        pending_.reset();
      }
    }
  }
}

/**
 * Projects `(x, z)` onto the closest track segment of matching `kinds` within
 * `reach` (m). Uses fixed running direction `p.way` on double tracks, or aligns
 * with heading `yaw` (`0` = North `-Z`) on bidirectional single tracks.
 */
std::optional<TrackSpot> nearestTrack(const RailTraffic& rail, double x, double z, double reach, const std::vector<int>& kinds, double yaw) {
  const RailNetwork& net = rail.net;
  std::optional<TrackSpot> best;
  double bd = reach;
  for (size_t i = 0; i < net.paths.size(); i++) {
    const RailPath& p = net.paths[i];
    if (std::find(kinds.begin(), kinds.end(), p.kind) == kinds.end()) continue;
    const size_t n = p.cum.size();
    for (size_t k = 0; k + 1 < n; k++) {
      const double ax = p.pts[k * 3], az = p.pts[k * 3 + 2];
      const double dx = p.pts[(k + 1) * 3] - ax, dz = p.pts[(k + 1) * 3 + 2] - az;
      const double l2 = dx * dx + dz * dz;
      const double u = l2 > 0 ? std::clamp(((x - ax) * dx + (z - az) * dz) / l2, 0.0, 1.0) : 0;
      const double px = ax + dx * u, pz = az + dz * u;
      const double d = std::hypot(px - x, pz - z);
      if (d >= bd) continue;
      bd = d;
      // facing the way asked where the track is run both ways (forwards along the piece: its points' order)
      const double fx = -std::sin(yaw), fz = -std::cos(yaw);
      const int dir = p.way != 0 ? p.way : dx * fx + dz * fz >= 0 ? 1 : -1;
      best = TrackSpot{static_cast<int>(i), p.cum[k] + (p.cum[k + 1] - p.cum[k]) * u, dir, px, pz, d};
    }
  }
  return best;
}

/**
 * Spawns a consist of configuration `set` at `at`, searching outward along the
 * same track piece in alternating `+-5 m` offsets up to `search` (m) until a
 * spot with at least `1.0 m` clearance (`!rail.overlaps(*v, 1.0)`) is found.
 */
RailVehicle* placeFree(RailTraffic& rail, const TrackSpot& at, const TramSet& set, double search) {
  const RailPath& p = rail.net.paths[static_cast<size_t>(at.path)];
  for (double off = 0; off <= search; off += 5) {
    for (const int side : {1, -1}) {
      if (off == 0 && side < 0) continue;
      const double s = at.s + side * off;
      if (s < 0 || s > p.len) continue;
      RailVehicle* v = rail.spawnAt(at.path, s, at.dir, 0, set);
      if (!v) continue;
      if (!rail.overlaps(*v, 1.0)) return v;
      rail.remove(v);
    }
  }
  return nullptr;
}

/**
 * Finds the best starting stop mark near `(x, z)` on matching track `kinds`,
 * prioritizing stops matching `name` (penalizing mismatched names by `+5000 m`)
 * and resolving travel direction from `way`, assigned lines, or right-side platform.
 */
std::optional<TramStart> tramStart(const RailTraffic& rail, double x, double z, const std::vector<int>& kinds, const std::string& name) {
  const RailNetwork& net = rail.net;
  std::optional<TramStart> best;
  double bd = INF;
  RailSample smp;
  for (size_t i = 0; i < net.paths.size(); i++) {
    const RailPath& p = net.paths[i];
    if (std::find(kinds.begin(), kinds.end(), p.kind) == kinds.end()) continue;
    for (size_t k = 0; k < p.stops.size(); k++) {
      const double s = p.stops[k];
      net.sample(static_cast<int>(i), s, smp);
      // (a stop of the name asked for comes first: a platform of it may lie further away than another stop)
      const double d = std::hypot(smp.x - x, smp.z - z) + (!name.empty() && p.stopNames[k] != name ? 5000 : 0);
      if (d >= bd) continue;
      bd = d;
      // the way the trams run there: as a line runs, else with the platform on the right (they keep to the right)
      const int side = k < p.stopSides.size() ? p.stopSides[k] : 0;
      const int dir = p.way != 0 ? p.way : rail.hasLine(static_cast<int>(i), 1) ? 1 : rail.hasLine(static_cast<int>(i), -1) ? -1 : side < 0 ? -1 : 1;
      best = TramStart{static_cast<int>(i), s, dir, smp.x, smp.z};
    }
  }
  return best;
}

}  // namespace fs
