// SPDX-License-Identifier: AGPL-3.0-only
// LINK: sim render engine world core platform geo
/**
 * Drift physics realism validator test.
 *
 * Verifies that `DriftRealismValidator`:
 *  - rejects kinematic yaw teleportation / direct quaternion jumps that are not
 *    backed by physical yaw angular velocity;
 *  - rejects instantaneous position or velocity teleports;
 *  - passes a sustained circular RWD drift (BMW E39 M5 400 PS, LSD, manual)
 *    driven exclusively through the real `Vehicle::step` / `Vehicle::substep`
 *    rigid-body integrator.
 */
#include <cmath>
#include <cstdio>
#include <string>

#include "sim/vehicle/carmodels.h"
#include "physics/vehicle/drift_realism.h"
#include "physics/vehicle/index.h"
#include "tests/vehicle_harness.h"

using namespace fs;
using namespace fs::harness;

namespace {

int failures = 0;

#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

void testRejectsKinematicYawTeleport() {
  std::printf("  rejects kinematic yaw teleportation\n");
  PlaneGround g;
  Vehicle v = makeCar(g, COMPACT_CAR);
  run(v, 1.0, [] { return DriverInput{.throttle = 0.5, .gear = 1}; });

  DriftRealismValidator val;
  val.reset(v);
  // Teleport heading +1.2 rad about Y without matching angular velocity.
  const double jump = 1.2;
  const double s = std::sin(jump * 0.5);
  const double c = std::cos(jump * 0.5);
  const double qx = v.quat[0], qy = v.quat[1], qz = v.quat[2], qw = v.quat[3];
  v.quat[0] = c * qx + s * qz;
  v.quat[1] = c * qy + s * qw;
  v.quat[2] = c * qz - s * qx;
  v.quat[3] = c * qw - s * qy;
  v.yaw = DriftRealismValidator::quaternionYaw(v);
  v.angVel[1] = 0.0;

  const bool ok = val.observe(v, DT);
  const DriftRealismReport rep = val.report();
  std::printf("    rejected=%d failureCode=%s\n", ok ? 0 : 1, rep.failureCode.c_str());
  CHECK(!ok && !rep.valid, "kinematic yaw jump must be rejected");
  CHECK(rep.failureCode == "yaw_rate_mismatch" || rep.failureCode == "yaw_jump",
        "expected yaw_rate_mismatch/yaw_jump (got %s)", rep.failureCode.c_str());
}

void testRejectsDirectQuaternionJump() {
  std::printf("  rejects direct 180-degree quaternion teleport\n");
  PlaneGround g;
  Vehicle v = makeCar(g, COMPACT_CAR);
  run(v, 0.5, [] { return DriverInput{.throttle = 0.4, .gear = 1}; });

  DriftRealismValidator val;
  val.reset(v);
  v.quat = {0.0, 1.0, 0.0, 0.0};
  v.yaw = DriftRealismValidator::quaternionYaw(v);
  v.angVel.fill(0.0);
  const bool ok = val.observe(v, DT);
  const DriftRealismReport rep = val.report();
  std::printf("    rejected=%d failureCode=%s\n", ok ? 0 : 1, rep.failureCode.c_str());
  CHECK(!ok && !rep.valid, "direct 180-deg quaternion teleport must be rejected");
}

void testRejectsPositionTeleport() {
  std::printf("  rejects position teleport\n");
  PlaneGround g;
  Vehicle v = makeCar(g, COMPACT_CAR);
  run(v, 0.5, [] { return DriverInput{.throttle = 0.4, .gear = 1}; });

  DriftRealismValidator val;
  val.reset(v);
  v.pos[0] += 5.0;
  const bool ok = val.observe(v, DT);
  const DriftRealismReport rep = val.report();
  std::printf("    rejected=%d failureCode=%s\n", ok ? 0 : 1, rep.failureCode.c_str());
  CHECK(!ok && !rep.valid, "position teleport must be rejected");
}

void testRejectsVelocitySpike() {
  std::printf("  rejects instantaneous velocity spike\n");
  PlaneGround g;
  Vehicle v = makeCar(g, COMPACT_CAR);
  run(v, 0.5, [] { return DriverInput{.throttle = 0.4, .gear = 1}; });

  DriftRealismValidator val;
  val.reset(v);
  v.vel[0] += 40.0;
  const bool ok = val.observe(v, DT);
  const DriftRealismReport rep = val.report();
  std::printf("    rejected=%d failureCode=%s\n", ok ? 0 : 1, rep.failureCode.c_str());
  CHECK(!ok && !rep.valid, "velocity spike must be rejected");
}

void testSustainedCircularRwdE39M5Drift() {
  std::printf("  sustained circular RWD BMW E39 M5 drift via Vehicle::step\n");
  const CarModel* m = findCarModel("e39m5");
  CHECK(m != nullptr, "findCarModel(\"e39m5\")");
  if (!m) return;
  const VehicleSpec spec = carModelSpec(*m, "manual", 400);
  CHECK(spec.rearDrive && spec.lsdLock > 0.5, "E39 M5 spec RWD + LSD");

  PlaneGround g;
  Vehicle v = makeCar(g, spec);
  DriftRealismValidator val;
  val.setLimits(DriftRealismLimits{
      .minDuration = 2.5,
      .minDriftFraction = 0.35,
      .minDriftYawRad = 5.5,
      .minSpeed = 1.5,
      .minYawRate = 0.35,
      .maxYawRate = 9.0,
      .minBodySlipDeg = 12.0,
      .minRearSlip = 0.12,
      .minUpright = 0.85,
      .maxDriftRadius = 18.0,
  });

  run(v, 0.2, [] { return DriverInput{.clutch = 1, .gear = 1}; });
  val.reset(v);

  double minUpright = 1.0;
  double maxAbsYawRate = 0.0;
  int finiteOk = 1;
  run(
      v, 6.0, [] { return DriverInput{.steer = 1.0, .throttle = 1.0, .gear = 1}; },
      [&](double, Vehicle& c) {
        if (!DriftRealismValidator::finiteVehicle(c)) finiteOk = 0;
        minUpright = std::min(minUpright, c.upright);
        maxAbsYawRate = std::max(maxAbsYawRate, std::fabs(c.angVel[1]));
        val.observe(c, DT);
      });

  const DriftRealismReport rep = val.report();
  std::printf("    valid=%d sustained=%d duration=%.2f driftFrac=%.2f driftYaw=%.2f rad (%.2f circles) maxRadius=%.2f m "
              "maxSlip=%.1f deg avgSlip=%.1f deg maxRearSlip=%.2f avgRearSlip=%.2f maxYawRate=%.2f maxMismatch=%.2f minUpright=%.2f\n",
              rep.valid ? 1 : 0, rep.sustainedDrift ? 1 : 0, rep.duration, rep.driftFraction, rep.driftYawRad, rep.circles,
              rep.maxRadius, rep.maxBodySlipDeg, rep.avgBodySlipDeg, rep.maxRearSlip, rep.avgRearSlip,
              rep.maxYawRate, rep.maxYawRateMismatch, rep.minUpright);
  if (!rep.valid) std::printf("    failure: %s (%s)\n", rep.failureCode.c_str(), rep.failureDetail.c_str());

  CHECK(finiteOk == 1, "vehicle state remains finite throughout drift");
  CHECK(rep.valid, "physics realism validator accepts Vehicle::step trajectory (%s)", rep.failureCode.c_str());
  CHECK(rep.sustainedDrift, "validator identifies sustained circular drift");
  CHECK(std::fabs(rep.driftYawRad) >= 5.5, "at least ~one full 360-degree drift circle (%.2f rad)", rep.driftYawRad);
  CHECK(rep.maxRearSlip >= 0.12, "sustained rear tyre slip (%.2f)", rep.maxRearSlip);
  CHECK(rep.maxBodySlipDeg >= 12.0, "significant body slip angle (%.1f deg)", rep.maxBodySlipDeg);
  CHECK(rep.maxRadius <= 18.0 && rep.maxRadius > 0.0, "tight circular donut radius (%.2f m)", rep.maxRadius);
  CHECK(minUpright > 0.85, "car stays upright (%.2f)", minUpright);
  CHECK(maxAbsYawRate > 0.35 && maxAbsYawRate <= 9.0, "physical yaw rate (%.2f rad/s)", maxAbsYawRate);
}

}  // namespace

int main() {
  std::printf("drift_physics_realism_test\n");
  testRejectsKinematicYawTeleport();
  testRejectsDirectQuaternionJump();
  testRejectsPositionTeleport();
  testRejectsVelocitySpike();
  testSustainedCircularRwdE39M5Drift();
  if (failures > 0) {
    std::printf("drift_physics_realism_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("drift_physics_realism_test: ok\n");
  return 0;
}
