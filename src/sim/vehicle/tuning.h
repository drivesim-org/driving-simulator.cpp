// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 10): Vehicle tuning & factory engine swap system.
 *
 * Supports authentic VW Passat B5 GP W8 4.0L 4MOTION swaps (275 PS / 370 N·m) and
 * W8 Bi-Turbo (460 PS), Stage 1/2/3 ECU/turbo remaps, rear spoiler & diffuser aero
 * downforce (real Cl·A in Vehicle::step), widebody fender flares (+track), low-profile
 * sport tyres (+grip), lowered/stiffened coilover suspension, big brakes, large sport /
 * quad exhausts, and custom paint.
 */
#pragma once

#include <string>
#include <vector>

#include "sim/vehicle/types.h"

namespace fs {

struct TuningSpec {
  /** 'stock' | 'w8_40' | 'stage1' | 'stage2' | 'stage3' | 'w8_biturbo' */
  std::string engine = "stock";
  /** 'none' | 'lip' | 'gt_wing' */
  std::string spoiler = "none";
  /** widebody arch flares + side skirts + wider track */
  bool widebody = false;
  /** low-profile sport tyres + 18" deep-dish alloys + higher lateral/longitudinal grip */
  bool lowProfile = false;
  /** rear aerodynamic venturi diffuser (+downforce, -drag) */
  bool diffuser = false;
  /** 'stock' | 'big_single' | 'dual_sport' | 'quad_w8' */
  std::string exhaust = "stock";
  /** coilover ride-height adjustment in millimetres (-50 lowered .. +30 raised) */
  double rideHeightMm = 0.0;
  /** drilled big-brake kit (+32% brake torque) */
  bool sportBrakes = false;
  /** custom exterior paint hex (-1 = keep factory/vehicle paint) */
  int paint = -1;

  bool isStock() const;
  std::string serialize() const;
  static TuningSpec parse(const std::string& text);
  bool operator==(const TuningSpec&) const = default;
};

const std::vector<std::string>& tuningEngines();
const std::vector<std::string>& tuningSpoilers();
const std::vector<std::string>& tuningExhausts();

/** Return a tuned copy of `base` applying all active engine, aero, suspension, tyre, brake & AWD upgrades. */
VehicleSpec applyTuning(const VehicleSpec& base, const TuningSpec& t);

/** Peak output in PS (metric hp) of `spec` (useful for Garage UI readout & tests). */
double peakPowerPs(const VehicleSpec& spec);

}  // namespace fs
