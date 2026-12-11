// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 7): Interactive Crash-Test Mode (BeamNG / Euro NCAP style proving ground).
 *
 * Lets the player pick any vehicle, pick an obstacle (`concreteWall`, `offsetBarrier`,
 * `rigidPole`, `oncomingCar`, `oncomingTruck`, `rampWall`, `fluidBarrels`), set vehicle
 * launch speed (10..250 km/h) and obstacle speed (0..160 km/h), toggle slow-motion (F8),
 * inspect live crash telemetry (peak G, max crush cm, broken parts), and press T to
 * instantly repair and re-run!
 */
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "sim/vehicle/health.h"
#include "sim/vehicle/vehicle.h"

namespace fs {

struct CrashTestConfig {
  /** 'concreteWall' | 'offsetBarrier' | 'rigidPole' | 'oncomingCar' | 'oncomingTruck' | 'rampWall' | 'fluidBarrels' */
  std::string obstacle = "concreteWall";
  /** launch speed of the player vehicle (km/h, 10..250) */
  double vehicleSpeedKmh = 70.0;
  /** speed of moving obstacle when obstacle is oncomingCar / oncomingTruck (km/h, 0..160) */
  double obstacleSpeedKmh = 50.0;
  /** slow-motion timescale (1.0 | 0.25 | 0.10), cycled via F8 */
  double timeScale = 1.0;
};

const std::vector<std::string>& crashTestObstacles();

class CrashTestSession {
 public:
  const std::shared_ptr<Group> root = make<Group>();
  CrashTestConfig config;
  bool active = false;
  bool launched = false;
  bool impacted = false;

  CrashTestSession();
  ~CrashTestSession();

  /** Build the crash-test lane & obstacle 55 m ahead of `(originX, originY, originZ)` along `yaw`. */
  void setup(double originX, double originY, double originZ, double yaw, const CrashTestConfig& cfg);

  /** Launch the player's vehicle at `config.vehicleSpeedKmh` toward the obstacle (and start moving obstacle). */
  void launch(Vehicle& v);

  /** Step obstacle physics & check vehicle-vs-obstacle collision, returning any LocalImpacts to feed into VehicleHealth & VehicleDamageRig! */
  std::vector<LocalImpact> step(Vehicle& v, double dt, std::vector<Vector3>* outSpillPts = nullptr);

  /** Cycle slow-motion timescale (1.0 -> 0.25 -> 0.10 -> 1.0). */
  double cycleSlowMo();

  /** Clean up scene objects and exit crash-test mode. */
  void stop();

  /** Formatted live telemetry summary line for HUD. */
  std::string telemetryLine(const VehicleHealth& health) const;

 private:
  void buildObstacleVisuals();

  double ox_ = 0, oy_ = 0, oz_ = 0, yaw_ = 0;
  double fx_ = 0, fz_ = -1;  // forward unit vector
  double rx_ = 1, rz_ = 0;   // right unit vector
  double obsDist_ = 46.0;    // obstacle distance along forward ray
  double obsLat_ = 0.0;      // lateral offset (non-zero for 40% offsetBarrier)
  double obsVel_ = 0.0;      // obstacle velocity along -forward (m/s)
  double obsHalfW_ = 1.6;
  double obsHalfL_ = 0.7;
  bool obsPole_ = false;
  bool obsRamp_ = false;
  bool obsBarrels_ = false;
  bool hitHandled_ = false;
  std::shared_ptr<Group> obstacleObj_;
  struct Barrel {
    std::shared_ptr<Mesh> mesh;
    Vector3 vel;
    bool hit = false;
  };
  std::vector<Barrel> barrels_;
};

}  // namespace fs
