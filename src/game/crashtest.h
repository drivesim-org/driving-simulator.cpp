// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 7): Interactive crash-test mode (Euro NCAP / BeamNG proving ground).
 *
 * Supports 7 Euro NCAP engineering obstacles (`concreteWall`, `offsetBarrier`, `rigidPole`,
 * `oncomingCar`, `oncomingTruck`, `rampWall`, `fluidBarrels`), player vehicle launch (10..300 km/h)
 * and oncoming traffic (0..160 km/h), real 3D Blender GLB oncoming vehicles (`golf4`/`bora`,
 * `box_truck_12t`) with their own live soft-body deformation (`VehicleDamageRig`), slow motion
 * (F8), impact telemetry, and instant repair (T).
 */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "physics/vehicle/health.h"
#include "physics/vehicle/vehicle.h"

namespace fs {

class ExpVehicleRig;
class VehicleDamageRig;

struct CrashTestConfig {
  /**
   * 'concreteWall' | 'offsetBarrier' | 'rigidPole' | 'sideTBone' | 'sideTBoneRight' | 'rearEnd' | 'oncomingCar' |
   * 'oncomingTruck' | 'rampWall' | 'fluidBarrels'
   */
  std::string obstacle = "concreteWall";
  /** Player vehicle launch speed (km/h, 10..300) */
  double vehicleSpeedKmh = 70.0;
  /** Oncoming car/truck speed (km/h, 0..160) */
  double obstacleSpeedKmh = 50.0;
  /** Slow-motion time scale (1.0 | 0.25 | 0.10), toggled with F8 */
  double timeScale = 1.0;
};

const std::vector<std::string>& crashTestObstacles();

/** What a crash test with `cfg` does to the place it is started in – for telling the player before it begins. */
struct CrashTestPlan {
  /** the vehicle is launched forward (true), or stays where it is and a barrier trolley runs into it (false) */
  bool vehicleMoves = true;
  /** where the free ground is needed, seen from the vehicle: 0 = ahead, 1 = to its left, 2 = to its right, 3 = behind */
  int side = 0;
  /** how much of it (m), measured from the vehicle's middle */
  double space = 48.0;
  /** how far ahead the obstacle stands (m; 0 where the trolley comes to the vehicle) */
  double obstacleDist = 44.0;
  /** the speed of what moves (km/h): the vehicle, or the trolley */
  double speedKmh = 70.0;
};
CrashTestPlan crashTestPlan(const CrashTestConfig& cfg);

class CrashTestSession {
 public:
  const std::shared_ptr<Group> root = make<Group>();
  CrashTestConfig config;
  bool active = false;
  bool launched = false;
  bool impacted = false;

  CrashTestSession();
  ~CrashTestSession();

  /** Build the Euro NCAP proving-ground lane and obstacle ahead of `(originX, originY, originZ)` along `yaw`. */
  void setup(double originX, double originY, double originZ, double yaw, const CrashTestConfig& cfg);

  /** Launch the player vehicle at `config.vehicleSpeedKmh` toward the obstacle (and oncoming traffic). */
  void launch(Vehicle& v);

  /** Step obstacle physics and test for impact; returns `LocalImpact` for the player vehicle. */
  std::vector<LocalImpact> step(Vehicle& v, double dt, std::vector<Vector3>* outSpillPts = nullptr);

  /** Cycle slow-motion scale (1.0 -> 0.25 -> 0.10 -> 1.0). */
  double cycleSlowMo();

  /** Clear proving-ground objects and exit crash-test mode. */
  void stop();

  /** Crash-test telemetry string for the HUD. */
  std::string telemetryLine(const VehicleHealth& health) const;

  /** Diagnostics for the oncoming vehicle state (for tests and debugging). */
  const VehicleHealth& oncomingHealth() const { return oncomingHealth_; }
  bool oncomingGlbActive() const;
  const VehicleDamageRig* oncomingDamage() const { return oncomingDamage_.get(); }

 private:
  void buildProvingGroundMarkings();
  void buildObstacleVisuals();
  void buildOncomingFallback(bool isTruck);
  void syncOncomingRig(double dt);

  double ox_ = 0, oy_ = 0, oz_ = 0, yaw_ = 0;
  double fx_ = 0, fz_ = -1;  // unit forward vector
  double rx_ = 1, rz_ = 0;   // unit right vector
  double obsDist_ = 44.0;    // distance to obstacle along the proving-ground axis
  double obsLat_ = 0.0;      // lateral offset (40% ODB and launch ramp)
  double obsVel_ = 0.0;      // obstacle speed toward the player (m/s)
  double obsHalfW_ = 1.6;
  double obsHalfL_ = 0.7;
  bool obsPole_ = false;
  bool obsSideTBone_ = false;
  bool obsRamp_ = false;
  bool obsBarrels_ = false;
  bool obsOncoming_ = false;
  bool hitHandled_ = false;
  double impactStopPen_ = 0.0;
  double sideTrolleyX_ = -14.0;
  double sideTrolleyVel_ = 0.0;
  /** which face the trolley strikes: 0 = left, 1 = right, 2 = rear – and the way it rolls, in the world */
  int trolleyFace_ = 0;
  double tdx_ = 1.0, tdz_ = 0.0;
  double prevVDist_ = 0.0;
  double prevVLat_ = 0.0;
  double prevObsDist_ = 44.0;
  bool hasPrevDist_ = false;

  std::shared_ptr<Group> obstacleObj_;
  std::shared_ptr<Group> honeycombBlock_;
  std::shared_ptr<Group> oncomingVisualRoot_;
  std::shared_ptr<Group> oncomingFallback_;
  std::vector<std::shared_ptr<Group>> oncomingFallbackWheels_;

  // Destruction order matters: oncomingDamage_ must be destroyed before oncomingRig_!
  std::unique_ptr<ExpVehicleRig> oncomingRig_;
  VehicleHealth oncomingHealth_;
  std::unique_ptr<VehicleDamageRig> oncomingDamage_;

  std::string oncomingAssetId_;
  int oncomingPaint_ = 0x1e4d8c;
  std::array<double, 3> oncomingTargetLWH_{4.40, 1.76, 1.46};
  double oncomingWheelSpin_ = 0.0;
  double oncomingWheelRadius_ = 0.32;
  double oncomingYawOffset_ = 0.0;
  double oncomingYawRate_ = 0.0;
  double elapsedTime_ = 0.0;
  uint32_t setupCounter_ = 0;

  struct Barrel {
    std::shared_ptr<Group> group;
    Vector3 vel;
    Vector3 angVel;
    int fluidHex = 0x1e6040;
    bool hit = false;
  };
  std::vector<Barrel> barrels_;
};

}  // namespace fs
