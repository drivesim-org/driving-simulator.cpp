// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.7.0: Semi-Autopilot (driver assist mode, separate from full AutoDriver).
 *
 * The vehicle obeys the player's steering, throttle, and braking commands overall, while continuously:
 *  - keeping gently to the road and lane center (yielding cleanly to active turn signals or deliberate
 *    driver steering, while guarding against drifting off the road edge);
 *  - measuring upcoming road curvature, junction turns, and forward traffic gaps along the current lane
 *    and its continuation (works both with a navigation route and in free drive);
 *  - scaling braking assistance proportionally to the actual deceleration needed to make an upcoming bend
 *    or avoid a hazard, tapering throttle when entering a bend too fast, and braking autonomously whenever
 *    current speed is clearly excessive for the turn or obstacle ahead.
 *
 * Full autopilot (AutoDriver) remains completely separate and unchanged.
 */
#pragma once

#include <array>
#include <string>
#include <vector>

#include "core/geom.h"
#include "sim/rules.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "world/lanes.h"

namespace fs {

/** Live telemetry produced by SemiAutopilot each step (for HUD feedback & tests). */
struct SemiAutoState {
  /** currently monitoring a valid road/lane at forward speed */
  bool active = false;
  /** steering correction applied by road/lane keeping (-1..+1, + right) */
  double steerAssist = 0;
  /** final autonomous or boosted braking applied (0..1) */
  double brakeAssist = 0;
  /** proportional brake scaling coefficient computed from required deceleration (>= 1.0 when boosting) */
  double brakeCoeff = 1.0;
  /** upcoming safe curve / hazard speed (m/s; large/inf when straight & clear) */
  double safeSpeed = 1e9;
  /** required deceleration to reach safeSpeed in time (m/s^2) */
  double reqDecel = 0;
  /** lateral offset from lane center (m; + right of center) */
  double latOffset = 0;
  /** dominant assist reason: '' | 'lane' | 'edge' | 'turn' | 'curve' | 'obstacle' | 'signal' | 'limit' | 'overspeed' */
  std::string reason;
  /** 2.7.2: planned world-space trajectory ahead (x, z) sampled every ~2.5 m for 3D guide & schematic radar */
  std::vector<std::array<double, 2>> planPath;
  /** 2.7.2: alternative straight continuation (x, z) when diverging onto a signaled turn or off-ramp */
  std::vector<std::array<double, 2>> altPath;
  /** 2.7.2: branch intention (-1 left turn/exit, 0 straight/lane, +1 right turn/exit) */
  int targetBranch = 0;
  /** 2.7.2: distance to the upcoming branch/fork along the lane (m; large if none) */
  double distToBranch = 1e9;
  /** 2.7.2: current lane width & adjacent same-direction lane flags (for zoomed schematic radar) */
  double laneWidth = 3.2;
  bool hasAdjLeft = false;
  bool hasAdjRight = false;
  /** 2.7.2: distance to detected lead vehicle in lane (m; large if clear) */
  double leadGap = 1e9;
  /** 2.7.3: applied throttle assist/modulation (0..1) and effective target speed (m/s) */
  double throttleAssist = 0;
  double targetSpeed = 1e9;
  /** 2.7.3: true when riding smoothly toward carriageway center on an empty two-way road (`laneRule == "center"`) */
  bool centerBiased = false;
};

struct SemiAutoOptions {
  /** from Vehicle.getModelPosition() to front bumper (m) */
  double front = 2.1;
  /** heavy vehicle (truck / bus / tractor): lower lateral acceleration & braking envelope */
  bool heavy = false;
  /** current road grip multiplier (0.35..1.0 from weather / snow) */
  double grip = 1.0;
  /** active turn signal (-1 left, 0 off, +1 right): yields lane centering during lane change / turn */
  int indicator = 0;
  /** 2.7.3: assistance strength ('minimal' | 'balanced' | 'strong' | 'nearFull') */
  std::string level = "balanced";
  /** 2.7.3: speed-limit adherence ('limit' | 'city50' | 'free') */
  std::string speedRule = "limit";
  /** 2.7.3: lane keeping discipline ('lane' | 'center') */
  std::string laneRule = "lane";
  /** 2.7.3: throttle & RPM modulation ('smooth' | 'rare' | 'off') */
  std::string throttleMode = "smooth";
};

class SemiAutopilot {
 public:
  SemiAutopilot(RuleMonitor& rules, Traffic* traffic = nullptr);

  void reset();

  /**
   * Apply semi-autopilot assist onto `drive` controls while respecting user inputs.
   * Safe to call every frame; returns the live telemetry state.
   */
  const SemiAutoState& step(double dt, const Vehicle& v, const double* mpos, const std::vector<Connector*>& route,
                            DriverInput& drive, const SemiAutoOptions& opts);

  const SemiAutoState& state() const { return state_; }

 private:
  RuleMonitor& rules_;
  Traffic* traffic_ = nullptr;
  SemiAutoState state_;
  PolyProjection proj_;
  PolySample smp_ = newPolySample();
  std::array<float, 2 * 96> sampleDir_{};
  double smoothSteer_ = 0;
  double smoothBrake_ = 0;
  double smoothThrottle_ = 0;
  double smoothCenterBias_ = 0;
  bool rareNudgeActive_ = false;
  SelfDriving me_;

  /**
   * Choose the onward connector from a lane:
   *  - if `indicator != 0` (+1 right, -1 left) and a turn or diverging exit on that side exists, picks that first turn/exit;
   *  - else if `exitBias != 0` (+1 right, -1 left) and a diverging exit on that side exists, follows the driver's exit choice;
   *  - else follows active route if present, or straightest continuation.
   */
  static Connector* pickOnward(const Lane& lane, const std::vector<Connector*>& route, int indicator = 0, int exitBias = 0, bool* matchedBranch = nullptr);
  /** Signed lateral divergence of connector `c` leaving `lane` (+ right, - left). */
  static double connectorLateral(const Lane& lane, const Connector& c);
  /** Find adjacent same-direction drivable lane on `side` (+1 right, -1 left), or nullptr if outer road edge. */
  Lane* adjacentLane(const Lane& lane, int side) const;
};

}  // namespace fs
