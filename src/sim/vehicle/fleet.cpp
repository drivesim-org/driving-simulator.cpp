// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/sim/vehicle/fleet.ts @ v1.7.7
/**
 * @file src/sim/vehicle/fleet.cpp
 * @brief Two-wheeler power/mass scaling helpers (`variants`) and visual cornering
 *        lean model (`bikeLean`).
 */
#include "sim/vehicle/fleet.h"

#include <algorithm>
#include <cmath>

#include "core/jsmath.h"

namespace fs {

/**
 * Derives a smaller motorcycle/moped `VehicleSpec` from the 650 cm^3 `MOTORCYCLE`
 * baseline (300 kg with rider).
 *
 * Scaling invariants:
 *  - Torque curve and internal engine friction `[f0, f1]` scale linearly with `k`
 *    so mechanical losses remain proportional to engine output.
 *  - Flywheel inertia scales with `max(0.06, k)`: through high overall gearing
 *    (e.g. moped `finalDrive = 24`), reflected flywheel inertia grows with `ratio^2`,
 *    so an unscaled flywheel would dominate vehicle translational inertia.
 *  - Clutch capacity scales with `max(0.3, k)` to preserve positive engagement.
 *  - Total mass decreases linearly from 300 kg down to 180 kg (`-120*(1 - min(1, size))`).
 *
 * @param name        Human-readable variant label.
 * @param k           Torque/power scale relative to `MOTORCYCLE` (e.g., 0.12 moped, 0.30 125cc).
 * @param finalDrive  Differential/chain reduction ratio setting top speed at `limiterRpm`.
 * @param size        Chassis weight scale in `[0, 1]` (defaults to `k`).
 */
static VehicleSpec smaller(const std::string& name, double k, double finalDrive, double size) {
  // (a smaller engine: less torque – and less friction and inertia inside it, or that would eat its torque)
  const double f0 = MOTORCYCLE.engineFriction[0];
  const double f1 = MOTORCYCLE.engineFriction[1];
  VehicleSpec s = MOTORCYCLE;
  s.name = name;
  s.torqueCurve = fleet_detail::mapCurve(MOTORCYCLE.torqueCurve, [k](double, double t) { return jsRound(t * k * 10) / 10; });
  s.engineFriction = {f0 * k, f1 * k};
  // (through the moped's long gearing a heavy flywheel would weigh as much as three mopeds: a small engine has a small one)
  s.engineInertia = MOTORCYCLE.engineInertia * std::max(0.06, k);
  s.clutchTorque = MOTORCYCLE.clutchTorque * std::max(0.3, k);
  s.mass = MOTORCYCLE.mass - (1 - std::min(1.0, size)) * 120;
  s.finalDrive = finalDrive;
  return s;
}

/** Convenience overload using `size = k` for proportional weight reduction. */
Variants variants(const std::string& name, double k, double finalDrive) { return variants(name, k, finalDrive, k); }

/**
 * Constructs both manual and automatic (`Variants::auto_`) specifications for a
 * scaled motorcycle.
 *
 * Because hydrodynamic converter capacity scales quadratically with angular speed
 * (`T_cap = K * omega_e^2`), scaling `converter` by `k^2` (for `k < 1`) lets small
 * engines reach higher stall RPM during launch while keeping idle drag below idle torque.
 */
Variants variants(const std::string& name, double k, double finalDrive, double size) {
  VehicleSpec manual = smaller(name, k, finalDrive, size);
  const VehicleSpec::Auto& base = *MOTORCYCLE_AUTOMATIC.auto_;
  const double coupling = k < 1 ? k * k : 1;
  VehicleSpec automatic = manual;
  automatic.name = name + ", Automatik";
  automatic.transmission = "automatic";
  automatic.auto_ = base;
  automatic.auto_->converter = base.converter * coupling;
  return {std::move(manual), std::move(automatic)};
}

/**
 * Steady-state motorcycle banking angle `phi = atan(clamp(-v * omega_y, -8, +8) / 9.81)`.
 *
 * @param speed    Signed forward velocity (m/s).
 * @param yawRate  World vertical angular velocity `Vehicle::angVel[1]` (rad/s, `+` = left turn).
 * @return Roll angle in radians (`+` = lean right, `-` = lean left), clamped to `+-0.684 rad` (`+-39.2 deg`).
 */
double bikeLean(double speed, double yawRate) {
  const double a = -speed * yawRate;
  if (!std::isfinite(a)) return 0;
  return jsAtan(std::max(-8.0, std::min(8.0, a)) / 9.81);
}

}  // namespace fs
