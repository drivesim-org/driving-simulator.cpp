// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/walkmodes.ts @ v1.7.7
/**
 * How somebody on foot is moved – three ways to choose from in the settings
 * (Settings.walkControls):
 *
 *  - "classic": as in modern first/third-person games (default on desktop and
 *    touch).  W S (or ↑ ↓) forwards and back, A D a step to the side, ← → turn;
 *    the mouse or a finger dragged over the picture looks round – and the
 *    walker turns with the look.  On a touch screen a floating dynamic stick on
 *    the left moves (forwards, back, sideways) and the right half looks.
 *  - "tank": legacy scheme – W S forwards and back, A D turn; on a touch
 *    screen the pedals and the steering bar.
 *  - "tap": Tap-to-Walk 2.0 – a tap (or a click) on the ground and the walker
 *    goes there by themselves along pavements, steering locally around poles
 *    and obstacles, pressing pedestrian traffic-light buttons automatically
 *    and waiting for green at signalized crossings.  Keys and stick take over.
 *
 * Turning by keys or the steering bar is eased in and out (no jerk), and
 * running is a key held (Shift) or switched on and off (Caps Lock, or the
 * runner's button / upward drag sprint lock on the touch stick).
 *
 * Kept free of the scene and the DOM: what is decided here is tested in
 * tests/walkmodes_test and tests/onfoot_sota_test.
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "core/geom.h"
#include "core/js.h"

namespace fs {

/** 'classic' | 'tank' | 'tap' */
using WalkMode = std::string;
/** 'auto' | WalkMode */
using WalkSetting = std::string;
extern const std::vector<WalkSetting> WALK_SETTINGS;

/** The way of walking in use: the setting – or, set to "auto", modern "classic" on both desktop and touch. */
WalkMode walkModeOf(const WalkSetting& setting, bool touch);

/** What the input asks of the walker (see Input.walkInput): forwards (+) and back, a step to the right (+), turning (+ left), running. */
struct WalkIntent {
  double fwd = 0;
  double side = 0;
  double turn = 0;
  bool run = false;
};

/** What the walker is told to do in one step (onfoot WalkMove). */
struct WalkStep {
  double fwd = 0;
  double side = 0;
  double turn = 0;
  bool run = false;
};

/** 3.0.0 Tap-to-Walk 2.0: metadata for a signalised crossing along a FootRoad. */
struct FootSignalXing {
  double s = 0;
  int controller = -1;
  int group = 0;
  double poleX = 0;
  double poleZ = 0;
  bool hasPole = false;
};

/** A road near the walker as the way on foot sees it: its middle line, half its paved width, where its crossings are (metres along it). */
struct FootRoad {
  const Polyline3* pl = nullptr;
  /** from the middle to the kerb (m) */
  double half = 0;
  /** width of the pavement on the left / right of the line's direction (0: none) */
  double swL = 0;
  double swR = 0;
  /** marked crossings and lights (metres along the line) */
  std::vector<double> xings;
  /** optional signal controller details matching signalised entries in `xings` */
  std::vector<FootSignalXing> signalXings = {};
};

/** 3.0.0 Tap-to-Walk 2.0: circular obstacle (pole, bollard, parked car circle) to steer around locally. */
struct FootObstacle {
  double x = 0;
  double z = 0;
  double r = 0.35;
};

struct FootPoint {
  double x = 0;
  double z = 0;
  /** Tap-to-Walk 2.0: kerb waiting point before crossing a signalised road */
  bool waitSignal = false;
  int signalController = -1;
  int signalGroup = 0;
};

/** Query/request hook used by Tap-to-Walk 2.0 to press pedestrian light buttons and wait for green. */
struct WalkSignalHook {
  /** Return "green" | "red" | "dark" for (controller, group). */
  std::function<std::string(int controller, int group)> state;
  /** Return whether the pedestrian signal button was already pressed. */
  std::function<bool(int controller)> requested;
  /** Press the pedestrian traffic light push button for `controller`. */
  std::function<void(int controller)> request;
};

/**
 * The way from (fx, fz) to (tx, tz) on foot: a list of points to walk to,
 * the last one the place itself.  With a road between the two: along the
 * pavement to a crossing (or to where the place lies opposite), over the
 * road there, along the other pavement.  Along a road on the same side:
 * keeping to the pavement round its bends.  Else straight there.
 *
 * Tap-to-Walk 2.0: when `obstacles` or `blocked` are supplied, segments are
 * locally routed around poles/obstacles with capsule clearance, and kerb
 * points before signalised crossings are tagged with `waitSignal`.
 */
std::vector<FootPoint> planFootPath(double fx, double fz, double tx, double tz, const std::vector<FootRoad>& roads,
                                    const std::vector<FootObstacle>& obstacles = {},
                                    const std::function<bool(double x, double z, double r)>& blocked = nullptr);

/**
 * The walking of one person: eases the turning, and walks a way chosen by
 * a tap (including automatic signal-button pressing, green-light waiting,
 * and local reactive obstacle avoidance).
 */
class WalkControl {
 public:
  struct At {
    double x = 0;
    double z = 0;
    double yaw = 0;
  };
  /** the way being walked by itself (tap to walk): the points still to reach */
  std::vector<FootPoint> path;
  /** the way could not be walked on: the game says so once */
  bool blocked = false;
  /** Tap-to-Walk 2.0: currently waiting at a red pedestrian signal before crossing */
  bool waitingSignal = false;
  int waitingController = -1;
  /** Tap-to-Walk 2.0: set true for one step when the pedestrian light button is auto-pressed */
  bool signalJustRequested = false;

  bool walking() const { return !path.empty(); }
  /** Go to these points (planFootPath) by oneself. */
  void goTo(const std::vector<FootPoint>& path);
  void cancel() {
    path.clear();
    waitingSignal = false;
    waitingController = -1;
    signalJustRequested = false;
  }
  /**
   * One step: what the walker is to do, from what the input asks (`want`),
   * where the walker is and faces, and whether the view was turned by hand
   * (`looked`).  Keys or the stick take over from a way being walked.
   *
   * Optional `signal` hook lets Tap-to-Walk 2.0 automatically press the
   * pedestrian signal button and wait for green; optional `probeBlocked`
   * enables reactive whisker steering around dynamic poles/obstacles.
   */
  WalkStep step(double dt, const WalkIntent& want, const At& at, bool looked, const WalkSignalHook* signal = nullptr,
                const std::function<bool(double x, double z, double r)>& probeBlocked = nullptr);

 private:
  double turnNow = 0;
  /** seconds since the view was last turned by hand (the walker then turns along the way again) */
  double sinceLook = 9;
  /** how far the walker was from the next point a moment ago, and for how long it has not come nearer */
  double lastGap = JS_INF;
  double stuckT = 0;
  /** last signal controller requested during this path so we do not spam the button */
  int lastRequestedController = -1;
};

}  // namespace fs
