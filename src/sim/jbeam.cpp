// SPDX-License-Identifier: AGPL-3.0-only
#include "sim/jbeam.h"

#include <algorithm>
#include <cmath>

namespace fs {

namespace {

double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

double smoothstep(double edge0, double edge1, double x) {
  if (std::abs(edge1 - edge0) < 1e-9) return x >= edge1 ? 1.0 : 0.0;
  const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

/** Deterministic high-frequency electrical short flicker waveform in [0..1]. */
double electricalFlicker(double nowSec, int corner, double dmg) {
  const double phase = nowSec * (11.5 + corner * 3.7);
  const double wave = std::sin(phase) * std::sin(phase * 2.73 + corner * 1.9) + 0.45 * std::cos(phase * 5.31);
  // Higher damage means longer dark dropouts
  const double thresh = (dmg - 0.28) * 1.4;
  return (wave > thresh) ? std::clamp(0.45 + 0.55 * (1.0 - dmg * 0.5), 0.2, 1.0) : 0.0;
}

}  // namespace

JBeamChassis::JBeamChassis() {
  initDimensions(4.68, 1.76, 1.46);
}

void JBeamChassis::initDimensions(double length, double width, double height) {
  const double len = std::clamp(length, 2.6, 12.0);
  const double wid = std::clamp(width, 1.25, 2.75);
  const double hgt = std::clamp(height, 1.05, 3.80);
  initBounds(-wid * 0.5, wid * 0.5, 0.0, hgt, -len * 0.5, len * 0.5);
}

void JBeamChassis::initBounds(double xMin, double xMax, double yMin, double yMax, double zFront, double zRear) {
  xMin_ = std::min(xMin, xMax - 1.1);
  xMax_ = std::max(xMax, xMin + 1.1);
  yMin_ = std::max(0.0, yMin);
  yMax_ = std::max(yMin_ + 1.05, yMax);
  zFront_ = std::min(zFront, zRear - 2.2);
  zRear_ = std::max(zRear, zFront + 2.2);

  const double cx = 0.5 * (xMin_ + xMax_);
  const double hw = 0.5 * (xMax_ - xMin_);
  const double y0 = yMin_;
  const double H = yMax_ - yMin_;
  const double len = zRear_ - zFront_;
  const auto zAt = [&](double u) { return zFront_ + u * len; };
  const auto yAt = [&](double v) { return y0 + v * H; };

  auto setN = [&](int id, double x, double y, double z, double mass, JBeamZone zone, double anchorK = 0.0) {
    JBeamNode& nd = nodes_[static_cast<size_t>(id)];
    nd.restPos.set(x, y, z);
    nd.pos.copy(nd.restPos);
    nd.vel.set(0, 0, 0);
    nd.force.set(0, 0, 0);
    nd.mass = mass;
    nd.invMass = 1.0 / std::max(1.0, mass);
    nd.anchorK = anchorK;
    nd.strain = 0.0;
    nd.zone = zone;
  };

  // Station 0: Front bumper & crash boxes (Pralldaempfer)
  setN(JB_F_BUMP_L, cx - hw * 0.86, yAt(0.26), zAt(0.035), 14.0, JBeamZone::FrontBumper);
  setN(JB_F_BUMP_CL, cx - hw * 0.42, yAt(0.27), zAt(0.015), 18.0, JBeamZone::FrontBumper);
  setN(JB_F_BUMP_C, cx, yAt(0.28), zAt(0.008), 16.0, JBeamZone::FrontBumper);
  setN(JB_F_BUMP_CR, cx + hw * 0.42, yAt(0.27), zAt(0.015), 18.0, JBeamZone::FrontBumper);
  setN(JB_F_BUMP_R, cx + hw * 0.86, yAt(0.26), zAt(0.035), 14.0, JBeamZone::FrontBumper);

  // Station 1: Front core support / radiator crossmember & upper nose
  setN(JB_F_CORE_L, cx - hw * 0.80, yAt(0.47), zAt(0.085), 18.0, JBeamZone::FrontStructure);
  setN(JB_F_CORE_C, cx, yAt(0.47), zAt(0.075), 22.0, JBeamZone::FrontStructure);
  setN(JB_F_CORE_R, cx + hw * 0.80, yAt(0.47), zAt(0.085), 18.0, JBeamZone::FrontStructure);

  // Station 2: Front longitudinal frame rails (Laengstraeger), engine cradle, shock towers, hood mid rib
  setN(JB_F_RAIL_L, cx - hw * 0.46, yAt(0.22), zAt(0.205), 32.0, JBeamZone::FrontStructure);
  setN(JB_F_ENG_C, cx, yAt(0.32), zAt(0.195), 135.0, JBeamZone::FrontStructure);
  setN(JB_F_RAIL_R, cx + hw * 0.46, yAt(0.22), zAt(0.205), 32.0, JBeamZone::FrontStructure);
  setN(JB_F_STRUT_L, cx - hw * 0.78, yAt(0.54), zAt(0.215), 28.0, JBeamZone::FrontStructure);
  setN(JB_HOOD_MID, cx, yAt(0.58), zAt(0.185), 12.0, JBeamZone::Hood);
  setN(JB_F_STRUT_R, cx + hw * 0.78, yAt(0.54), zAt(0.215), 28.0, JBeamZone::FrontStructure);

  // Station 3: Firewall bulkhead, A-pillar cowls, front floorpan sills
  setN(JB_FW_SILL_L, cx - hw * 0.84, yAt(0.18), zAt(0.34), 38.0, JBeamZone::Cabin, 3200.0);
  setN(JB_FW_TUNNEL, cx, yAt(0.24), zAt(0.34), 95.0, JBeamZone::Cabin, 58000.0);
  setN(JB_FW_SILL_R, cx + hw * 0.84, yAt(0.18), zAt(0.34), 38.0, JBeamZone::Cabin, 3200.0);
  setN(JB_COWL_L, cx - hw * 0.84, yAt(0.62), zAt(0.34), 26.0, JBeamZone::Cabin, 0.0);
  setN(JB_COWL_C, cx, yAt(0.64), zAt(0.33), 32.0, JBeamZone::Cabin, 16000.0);
  setN(JB_COWL_R, cx + hw * 0.84, yAt(0.62), zAt(0.34), 26.0, JBeamZone::Cabin, 0.0);

  // Station 4: B-pillar / mid-cabin floorpan sills & beltline
  setN(JB_MID_SILL_L, cx - hw * 0.86, yAt(0.17), zAt(0.54), 36.0, JBeamZone::Cabin, 3500.0);
  setN(JB_MID_FLOOR_C, cx, yAt(0.20), zAt(0.54), 110.0, JBeamZone::Cabin, 72000.0);
  setN(JB_MID_SILL_R, cx + hw * 0.86, yAt(0.17), zAt(0.54), 36.0, JBeamZone::Cabin, 3500.0);
  setN(JB_MID_BELT_L, cx - hw * 0.88, yAt(0.63), zAt(0.54), 24.0, JBeamZone::Cabin, 0.0);
  setN(JB_MID_BELT_R, cx + hw * 0.88, yAt(0.63), zAt(0.54), 24.0, JBeamZone::Cabin, 0.0);

  // Station 5: Rear longitudinal rails, rear shock towers, C-pillar base
  setN(JB_R_RAIL_L, cx - hw * 0.52, yAt(0.21), zAt(0.76), 34.0, JBeamZone::RearStructure, 3800.0);
  setN(JB_R_FLOOR_C, cx, yAt(0.24), zAt(0.76), 85.0, JBeamZone::Cabin, 58000.0);
  setN(JB_R_RAIL_R, cx + hw * 0.52, yAt(0.21), zAt(0.76), 34.0, JBeamZone::RearStructure, 3800.0);
  setN(JB_R_STRUT_L, cx - hw * 0.84, yAt(0.58), zAt(0.76), 26.0, JBeamZone::RearStructure, 0.0);
  setN(JB_R_DECK_C, cx, yAt(0.64), zAt(0.78), 28.0, JBeamZone::RearStructure, 12000.0);
  setN(JB_R_STRUT_R, cx + hw * 0.84, yAt(0.58), zAt(0.76), 26.0, JBeamZone::RearStructure, 0.0);

  // Station 6: Rear bumper, rear crash boxes & trunk deck
  setN(JB_R_BUMP_L, cx - hw * 0.84, yAt(0.28), zAt(0.955), 14.0, JBeamZone::RearBumper);
  setN(JB_R_BUMP_C, cx, yAt(0.30), zAt(0.985), 16.0, JBeamZone::RearBumper);
  setN(JB_R_BUMP_R, cx + hw * 0.84, yAt(0.28), zAt(0.955), 14.0, JBeamZone::RearBumper);
  setN(JB_TRUNK_L, cx - hw * 0.78, yAt(0.57), zAt(0.95), 16.0, JBeamZone::RearStructure);
  setN(JB_TRUNK_C, cx, yAt(0.61), zAt(0.94), 12.0, JBeamZone::RearStructure);
  setN(JB_TRUNK_R, cx + hw * 0.78, yAt(0.57), zAt(0.95), 16.0, JBeamZone::RearStructure);

  // Roof structure: A/B/C pillars, cant rails & cross-bows
  setN(JB_ROOF_A_L, cx - hw * 0.66, yAt(0.95), zAt(0.44), 18.0, JBeamZone::Roof);
  setN(JB_ROOF_A_C, cx, yAt(0.97), zAt(0.43), 16.0, JBeamZone::Roof);
  setN(JB_ROOF_A_R, cx + hw * 0.66, yAt(0.95), zAt(0.44), 18.0, JBeamZone::Roof);
  setN(JB_ROOF_B_L, cx - hw * 0.66, yAt(0.99), zAt(0.58), 18.0, JBeamZone::Roof);
  setN(JB_ROOF_B_R, cx + hw * 0.66, yAt(0.99), zAt(0.58), 18.0, JBeamZone::Roof);
  setN(JB_ROOF_C_L, cx - hw * 0.66, yAt(0.93), zAt(0.72), 18.0, JBeamZone::Roof);
  setN(JB_ROOF_C_R, cx + hw * 0.66, yAt(0.93), zAt(0.72), 18.0, JBeamZone::Roof);

  // Build ~152 structural beams connecting every load path in 3D
  beams_.clear();
  beams_.reserve(164);

  // 1. Front bumper bar & crash boxes (Pralldaempfer)
  addBeam(JB_F_BUMP_L, JB_F_BUMP_CL, 15000, 0.035, 0.06, 0.32, Vector3(0, 0, 1), 0.15, 0.50);
  addBeam(JB_F_BUMP_CL, JB_F_BUMP_C, 16000, 0.035, 0.06, 0.32, Vector3(0, 0, 1), 0.15, 0.50);
  addBeam(JB_F_BUMP_C, JB_F_BUMP_CR, 16000, 0.035, 0.06, 0.32, Vector3(0, 0, 1), 0.15, 0.50);
  addBeam(JB_F_BUMP_CR, JB_F_BUMP_R, 15000, 0.035, 0.06, 0.32, Vector3(0, 0, 1), 0.15, 0.50);
  // Bending continuity along bumper bar (pulls outer fenders inward on pole V-wrap!)
  addBeam(JB_F_BUMP_L, JB_F_BUMP_C, 8500, 0.04, 0.08, 0.45, Vector3(0, 0, 1), 0.10, 0.48);
  addBeam(JB_F_BUMP_C, JB_F_BUMP_R, 8500, 0.04, 0.08, 0.45, Vector3(0, 0, 1), 0.10, 0.48);
  addBeam(JB_F_BUMP_CL, JB_F_BUMP_CR, 11000, 0.04, 0.08, 0.40, Vector3(0, 0, 1), 0.10, 0.52);

  // Crash box tubes (Pralldaempfer) bottom out at 52% length -> transfer heavy load into rails & shock towers!
  addBeam(JB_F_BUMP_CL, JB_F_RAIL_L, 21000, 0.036, 0.060, 0.52, Vector3(-0.60, 0.80, 0), 0.45, 0.58);
  addBeam(JB_F_BUMP_CR, JB_F_RAIL_R, 21000, 0.036, 0.060, 0.52, Vector3(0.60, 0.80, 0), 0.45, 0.58);
  addBeam(JB_F_BUMP_C, JB_F_ENG_C, 16000, 0.032, 0.052, 0.42, Vector3(0, 0.65, 0), 0.25, 0.55);
  addBeam(JB_F_BUMP_L, JB_F_RAIL_L, 15000, 0.040, 0.070, 0.56, Vector3(-0.75, 0.50, 0), 0.35, 0.55);
  addBeam(JB_F_BUMP_R, JB_F_RAIL_R, 15000, 0.040, 0.070, 0.56, Vector3(0.75, 0.50, 0), 0.35, 0.55);

  // Vertical & diagonal ties from bumper to front core support / radiator crossmember
  addBeam(JB_F_BUMP_L, JB_F_CORE_L, 16000, 0.040, 0.065, 0.56);
  addBeam(JB_F_BUMP_C, JB_F_CORE_C, 16000, 0.040, 0.065, 0.56);
  addBeam(JB_F_BUMP_R, JB_F_CORE_R, 16000, 0.040, 0.065, 0.56);
  addBeam(JB_F_BUMP_CL, JB_F_CORE_L, 13000, 0.045, 0.075, 0.56);
  addBeam(JB_F_BUMP_CR, JB_F_CORE_R, 13000, 0.045, 0.075, 0.56);

  // 2. Front core support / radiator crossmember
  addBeam(JB_F_CORE_L, JB_F_CORE_C, 16000, 0.035, 0.06, 0.40, Vector3(0, 0.3, 0.9), 0.15, 0.52);
  addBeam(JB_F_CORE_C, JB_F_CORE_R, 16000, 0.035, 0.06, 0.40, Vector3(0, 0.3, 0.9), 0.15, 0.52);
  // Core support to rails, engine cradle & shock towers
  addBeam(JB_F_CORE_L, JB_F_RAIL_L, 17000, 0.045, 0.075, 0.56);
  addBeam(JB_F_CORE_R, JB_F_RAIL_R, 17000, 0.045, 0.075, 0.56);
  addBeam(JB_F_CORE_C, JB_F_ENG_C, 15000, 0.038, 0.065, 0.42);
  addBeam(JB_F_CORE_L, JB_F_STRUT_L, 19000, 0.045, 0.075, 0.58, Vector3(-0.45, 0.85, 0), 0.45, 0.58);
  addBeam(JB_F_CORE_R, JB_F_STRUT_R, 19000, 0.045, 0.075, 0.58, Vector3(0.45, 0.85, 0), 0.45, 0.58);

  // 3. Front longitudinal frame rails (Laengstraeger), shock towers & engine/subframe cradle
  addBeam(JB_F_RAIL_L, JB_FW_SILL_L, 26000, 0.045, 0.075, 0.45, Vector3(-0.62, 0.78, 0), 0.55, 0.65);
  addBeam(JB_F_RAIL_R, JB_FW_SILL_R, 26000, 0.045, 0.075, 0.45, Vector3(0.62, 0.78, 0), 0.55, 0.65);
  addBeam(JB_F_RAIL_L, JB_FW_TUNNEL, 22000, 0.050, 0.085, 0.48, Vector3(-0.4, 0.8, 0), 0.35, 0.65);
  addBeam(JB_F_RAIL_R, JB_FW_TUNNEL, 22000, 0.050, 0.085, 0.48, Vector3(0.4, 0.8, 0), 0.35, 0.65);
  addBeam(JB_F_ENG_C, JB_FW_TUNNEL, 30000, 0.060, 0.11, 0.55);
  // Subframe crossmember & engine mounts
  addBeam(JB_F_RAIL_L, JB_F_ENG_C, 22000, 0.050, 0.09, 0.52);
  addBeam(JB_F_ENG_C, JB_F_RAIL_R, 22000, 0.050, 0.09, 0.52);
  addBeam(JB_F_RAIL_L, JB_F_RAIL_R, 14000, 0.055, 0.10, 0.52);
  // Shock towers (McPherson strut domes) & upper fender aprons
  addBeam(JB_F_RAIL_L, JB_F_STRUT_L, 25000, 0.045, 0.08, 0.56, Vector3(0.8, 0.2, 0), 0.30, 0.62);
  addBeam(JB_F_RAIL_R, JB_F_STRUT_R, 25000, 0.045, 0.08, 0.56, Vector3(-0.8, 0.2, 0), 0.30, 0.62);
  addBeam(JB_F_ENG_C, JB_F_STRUT_L, 14000, 0.05, 0.09, 0.52);
  addBeam(JB_F_ENG_C, JB_F_STRUT_R, 14000, 0.05, 0.09, 0.52);
  // Fender apron pushes back A-pillar cowl cleanly on 40% offset bottom-out!
  addBeam(JB_F_STRUT_L, JB_COWL_L, 24000, 0.050, 0.085, 0.68, Vector3(-0.35, 0.92, 0), 0.45, 0.62);
  addBeam(JB_F_STRUT_R, JB_COWL_R, 24000, 0.050, 0.085, 0.68, Vector3(0.35, 0.92, 0), 0.45, 0.62);
  addBeam(JB_F_STRUT_L, JB_FW_SILL_L, 18000, 0.05, 0.09, 0.54);
  addBeam(JB_F_STRUT_R, JB_FW_SILL_R, 18000, 0.05, 0.09, 0.54);
  addBeam(JB_F_RAIL_L, JB_COWL_L, 18000, 0.05, 0.09, 0.60);
  addBeam(JB_F_RAIL_R, JB_COWL_R, 18000, 0.05, 0.09, 0.60);
  addBeam(JB_F_ENG_C, JB_COWL_C, 16000, 0.055, 0.10, 0.55);

  // 4. Hood structural ribs: nearly inextensible sheet-metal folding -> dramatic geometric upward V-tent!
  addBeam(JB_F_CORE_C, JB_HOOD_MID, 15000, 0.075, 0.028, 0.84, Vector3(0, 1.0, 0), 1.65, 0.55);
  addBeam(JB_HOOD_MID, JB_COWL_C, 15000, 0.075, 0.028, 0.84, Vector3(0, 1.0, 0), 1.65, 0.55);
  addBeam(JB_F_CORE_L, JB_HOOD_MID, 9500, 0.055, 0.035, 0.78, Vector3(0, 1.0, 0), 1.15, 0.52);
  addBeam(JB_F_CORE_R, JB_HOOD_MID, 9500, 0.055, 0.035, 0.78, Vector3(0, 1.0, 0), 1.15, 0.52);
  addBeam(JB_F_STRUT_L, JB_HOOD_MID, 5000, 0.035, 0.055, 0.48, Vector3(0, 1.0, 0), 0.45, 0.52);
  addBeam(JB_F_STRUT_R, JB_HOOD_MID, 5000, 0.035, 0.055, 0.48, Vector3(0, 1.0, 0), 0.45, 0.52);
  addBeam(JB_HOOD_MID, JB_COWL_L, 8500, 0.055, 0.035, 0.78, Vector3(0, 1.0, 0), 1.05, 0.52);
  addBeam(JB_HOOD_MID, JB_COWL_R, 8500, 0.055, 0.035, 0.78, Vector3(0, 1.0, 0), 1.05, 0.52);

  // 5. Firewall bulkhead & safety-cell floorpan sills
  addBeam(JB_FW_SILL_L, JB_FW_TUNNEL, 32000, 0.085, 0.15, 0.66);
  addBeam(JB_FW_TUNNEL, JB_FW_SILL_R, 32000, 0.085, 0.15, 0.66);
  addBeam(JB_FW_SILL_L, JB_COWL_L, 26000, 0.065, 0.12, 0.60);
  addBeam(JB_FW_TUNNEL, JB_COWL_C, 34000, 0.09, 0.16, 0.68);
  addBeam(JB_FW_SILL_R, JB_COWL_R, 26000, 0.065, 0.12, 0.60);
  addBeam(JB_COWL_L, JB_COWL_C, 22000, 0.065, 0.12, 0.62);
  addBeam(JB_COWL_C, JB_COWL_R, 22000, 0.065, 0.12, 0.62);
  addBeam(JB_FW_TUNNEL, JB_COWL_L, 20000, 0.075, 0.14, 0.62);
  addBeam(JB_FW_TUNNEL, JB_COWL_R, 20000, 0.075, 0.14, 0.62);

  // Floorpan rocker sills & central tunnel
  addBeam(JB_FW_SILL_L, JB_MID_SILL_L, 32000, 0.075, 0.14, 0.62);
  addBeam(JB_FW_TUNNEL, JB_MID_FLOOR_C, 42000, 0.11, 0.20, 0.72);
  addBeam(JB_FW_SILL_R, JB_MID_SILL_R, 32000, 0.075, 0.14, 0.62);
  addBeam(JB_MID_SILL_L, JB_MID_FLOOR_C, 24000, 0.065, 0.12, 0.56);
  addBeam(JB_MID_FLOOR_C, JB_MID_SILL_R, 24000, 0.065, 0.12, 0.56);
  addBeam(JB_FW_TUNNEL, JB_MID_SILL_L, 20000, 0.075, 0.14, 0.60);
  addBeam(JB_FW_TUNNEL, JB_MID_SILL_R, 20000, 0.075, 0.14, 0.60);

  // Rear floorpan & longitudinal sills
  addBeam(JB_MID_SILL_L, JB_R_RAIL_L, 30000, 0.075, 0.14, 0.62);
  addBeam(JB_MID_FLOOR_C, JB_R_FLOOR_C, 40000, 0.11, 0.20, 0.72);
  addBeam(JB_MID_SILL_R, JB_R_RAIL_R, 30000, 0.075, 0.14, 0.62);
  addBeam(JB_R_RAIL_L, JB_R_FLOOR_C, 28000, 0.08, 0.15, 0.65);
  addBeam(JB_R_FLOOR_C, JB_R_RAIL_R, 28000, 0.08, 0.15, 0.65);
  addBeam(JB_MID_FLOOR_C, JB_R_RAIL_L, 22000, 0.085, 0.16, 0.66);
  addBeam(JB_MID_FLOOR_C, JB_R_RAIL_R, 22000, 0.085, 0.16, 0.66);

  // 6. Door intrusion beams, B-pillars & beltline
  addBeam(JB_MID_SILL_L, JB_MID_BELT_L, 20000, 0.050, 0.095, 0.50);
  addBeam(JB_MID_SILL_R, JB_MID_BELT_R, 20000, 0.050, 0.095, 0.50);
  addBeam(JB_COWL_L, JB_MID_BELT_L, 18000, 0.048, 0.090, 0.50);
  addBeam(JB_COWL_R, JB_MID_BELT_R, 18000, 0.048, 0.090, 0.50);
  addBeam(JB_MID_BELT_L, JB_R_STRUT_L, 18000, 0.048, 0.090, 0.50);
  addBeam(JB_MID_BELT_R, JB_R_STRUT_R, 18000, 0.048, 0.090, 0.50);
  addBeam(JB_FW_SILL_L, JB_MID_BELT_L, 15000, 0.055, 0.10, 0.52);
  addBeam(JB_COWL_L, JB_MID_SILL_L, 15000, 0.055, 0.10, 0.52);
  addBeam(JB_FW_SILL_R, JB_MID_BELT_R, 15000, 0.055, 0.10, 0.52);
  addBeam(JB_COWL_R, JB_MID_SILL_R, 15000, 0.055, 0.10, 0.52);
  addBeam(JB_MID_BELT_L, JB_R_RAIL_L, 14000, 0.055, 0.10, 0.52);
  addBeam(JB_MID_BELT_R, JB_R_RAIL_R, 14000, 0.055, 0.10, 0.52);
  addBeam(JB_MID_FLOOR_C, JB_MID_BELT_L, 11000, 0.048, 0.088, 0.46);
  addBeam(JB_MID_FLOOR_C, JB_MID_BELT_R, 11000, 0.048, 0.088, 0.46);

  // 7. Rear shock towers & C-pillar base
  addBeam(JB_R_RAIL_L, JB_R_STRUT_L, 24000, 0.05, 0.09, 0.52);
  addBeam(JB_R_FLOOR_C, JB_R_DECK_C, 26000, 0.07, 0.13, 0.62);
  addBeam(JB_R_RAIL_R, JB_R_STRUT_R, 24000, 0.05, 0.09, 0.52);
  addBeam(JB_R_STRUT_L, JB_R_DECK_C, 20000, 0.06, 0.11, 0.56);
  addBeam(JB_R_DECK_C, JB_R_STRUT_R, 20000, 0.06, 0.11, 0.56);
  addBeam(JB_R_FLOOR_C, JB_R_STRUT_L, 18000, 0.06, 0.11, 0.56);
  addBeam(JB_R_FLOOR_C, JB_R_STRUT_R, 18000, 0.06, 0.11, 0.56);

  // 8. Rear longitudinal rails, rear crash boxes & trunk ribs
  addBeam(JB_R_RAIL_L, JB_R_BUMP_L, 18000, 0.035, 0.06, 0.36, Vector3(-0.5, 0.85, 0), 0.40, 0.55);
  addBeam(JB_R_FLOOR_C, JB_R_BUMP_C, 16000, 0.035, 0.06, 0.34, Vector3(0, 0.8, 0), 0.30, 0.55);
  addBeam(JB_R_RAIL_R, JB_R_BUMP_R, 18000, 0.035, 0.06, 0.36, Vector3(0.5, 0.85, 0), 0.40, 0.55);
  addBeam(JB_R_RAIL_L, JB_R_BUMP_C, 12000, 0.04, 0.07, 0.38);
  addBeam(JB_R_RAIL_R, JB_R_BUMP_C, 12000, 0.04, 0.07, 0.38);
  // Rear bumper beam
  addBeam(JB_R_BUMP_L, JB_R_BUMP_C, 15000, 0.035, 0.06, 0.36);
  addBeam(JB_R_BUMP_C, JB_R_BUMP_R, 15000, 0.035, 0.06, 0.36);
  // Trunk deck & rear quarters
  addBeam(JB_R_BUMP_L, JB_TRUNK_L, 13000, 0.04, 0.07, 0.42);
  addBeam(JB_R_BUMP_C, JB_TRUNK_C, 13000, 0.055, 0.035, 0.78, Vector3(0, 1, 0), 0.90, 0.52);
  addBeam(JB_R_BUMP_R, JB_TRUNK_R, 13000, 0.04, 0.07, 0.42);
  addBeam(JB_TRUNK_L, JB_TRUNK_C, 11000, 0.035, 0.06, 0.42);
  addBeam(JB_TRUNK_C, JB_TRUNK_R, 11000, 0.035, 0.06, 0.42);
  addBeam(JB_R_STRUT_L, JB_TRUNK_L, 14000, 0.04, 0.07, 0.44, Vector3(-0.3, 0.9, 0), 0.35, 0.55);
  addBeam(JB_R_DECK_C, JB_TRUNK_C, 13000, 0.055, 0.035, 0.78, Vector3(0, 1.0, 0), 1.15, 0.52);
  addBeam(JB_R_STRUT_R, JB_TRUNK_R, 14000, 0.04, 0.07, 0.44, Vector3(0.3, 0.9, 0), 0.35, 0.55);
  addBeam(JB_R_STRUT_L, JB_R_BUMP_L, 12000, 0.04, 0.07, 0.42);
  addBeam(JB_R_STRUT_R, JB_R_BUMP_R, 12000, 0.04, 0.07, 0.42);
  addBeam(JB_R_STRUT_L, JB_TRUNK_C, 8000, 0.04, 0.07, 0.42);
  addBeam(JB_R_STRUT_R, JB_TRUNK_C, 8000, 0.04, 0.07, 0.42);

  // 9. Roof A/B/C pillars, cant rails & cross-bows
  addBeam(JB_COWL_L, JB_ROOF_A_L, 18000, 0.040, 0.065, 0.42, Vector3(0.55, -0.35, 0.55), 0.45, 0.58);
  addBeam(JB_COWL_R, JB_ROOF_A_R, 18000, 0.040, 0.065, 0.42, Vector3(-0.55, -0.35, 0.55), 0.45, 0.58);
  // Windshield header diagonals
  addBeam(JB_COWL_L, JB_ROOF_A_C, 11000, 0.045, 0.075, 0.45);
  addBeam(JB_COWL_R, JB_ROOF_A_C, 11000, 0.045, 0.075, 0.45);
  addBeam(JB_COWL_C, JB_ROOF_A_C, 12000, 0.040, 0.068, 0.44);
  // B-pillars upper
  addBeam(JB_MID_BELT_L, JB_ROOF_B_L, 18000, 0.040, 0.065, 0.42, Vector3(0.75, -0.35, 0), 0.45, 0.60);
  addBeam(JB_MID_BELT_R, JB_ROOF_B_R, 18000, 0.040, 0.065, 0.42, Vector3(-0.75, -0.35, 0), 0.45, 0.60);
  addBeam(JB_MID_BELT_L, JB_ROOF_A_L, 11000, 0.045, 0.075, 0.45);
  addBeam(JB_MID_BELT_R, JB_ROOF_A_R, 11000, 0.045, 0.075, 0.45);
  // C-pillars upper
  addBeam(JB_R_STRUT_L, JB_ROOF_C_L, 18000, 0.040, 0.065, 0.42, Vector3(0.55, -0.35, -0.45), 0.45, 0.58);
  addBeam(JB_R_STRUT_R, JB_ROOF_C_R, 18000, 0.040, 0.065, 0.42, Vector3(-0.55, -0.35, -0.45), 0.45, 0.58);
  addBeam(JB_R_STRUT_L, JB_ROOF_B_L, 11000, 0.045, 0.075, 0.45);
  addBeam(JB_R_STRUT_R, JB_ROOF_B_R, 11000, 0.045, 0.075, 0.45);
  addBeam(JB_R_DECK_C, JB_ROOF_C_L, 11000, 0.045, 0.075, 0.45);
  addBeam(JB_R_DECK_C, JB_ROOF_C_R, 11000, 0.045, 0.075, 0.45);
  // Roof cant rails & cross-bows
  addBeam(JB_ROOF_A_L, JB_ROOF_A_C, 17000, 0.045, 0.08, 0.50);
  addBeam(JB_ROOF_A_C, JB_ROOF_A_R, 17000, 0.045, 0.08, 0.50);
  addBeam(JB_ROOF_A_L, JB_ROOF_B_L, 19000, 0.045, 0.08, 0.50);
  addBeam(JB_ROOF_A_R, JB_ROOF_B_R, 19000, 0.045, 0.08, 0.50);
  addBeam(JB_ROOF_B_L, JB_ROOF_B_R, 17000, 0.045, 0.08, 0.50);
  addBeam(JB_ROOF_B_L, JB_ROOF_C_L, 19000, 0.045, 0.08, 0.50);
  addBeam(JB_ROOF_B_R, JB_ROOF_C_R, 19000, 0.045, 0.08, 0.50);
  addBeam(JB_ROOF_C_L, JB_ROOF_C_R, 17000, 0.045, 0.08, 0.50);
  // Roof panel X-braces
  addBeam(JB_ROOF_A_L, JB_ROOF_B_R, 11000, 0.05, 0.09, 0.52);
  addBeam(JB_ROOF_A_R, JB_ROOF_B_L, 11000, 0.05, 0.09, 0.52);
  addBeam(JB_ROOF_B_L, JB_ROOF_C_R, 11000, 0.05, 0.09, 0.52);
  addBeam(JB_ROOF_B_R, JB_ROOF_C_L, 11000, 0.05, 0.09, 0.52);

  waves_.clear();
  cascade_ = JBeamCascade{};
  poleEnv_ = PoleEnvelope{};
  subAcc_ = 0.0;
  settleTimer_ = 0.0;
  sleeping_ = true;
  dirty_ = false;
}

void JBeamChassis::addBeam(int a, int b, double stiffness, double yieldStrain, double buckleStrain, double minRestRatio,
                           const Vector3& buckleDir, double buckleScale, double fractureStrain) {
  if (a < 0 || a >= JB_NODE_COUNT || b < 0 || b >= JB_NODE_COUNT || a == b) return;
  const JBeamNode& na = nodes_[static_cast<size_t>(a)];
  const JBeamNode& nb = nodes_[static_cast<size_t>(b)];
  const double d = na.restPos.distanceTo(nb.restPos);
  if (d < 1e-4) return;

  const double mEff = (na.mass * nb.mass) / std::max(1.0, na.mass + nb.mass);
  const double cCrit = 2.0 * std::sqrt(stiffness * mEff);

  JBeamBeam bm;
  bm.a = a;
  bm.b = b;
  bm.restLen = d;
  bm.curRestLen = d;
  bm.stiffness = stiffness;
  bm.damping = cCrit * 0.44;
  bm.yieldForce = stiffness * d * yieldStrain;
  bm.buckleForce = stiffness * d * buckleStrain;
  bm.minRestRatio = minRestRatio;
  bm.maxRestRatio = 1.28;
  bm.fractureStrain = fractureStrain;
  bm.buckleDir = buckleDir;
  if (bm.buckleDir.lengthSq() > 1e-6) bm.buckleDir.normalize();
  bm.buckleScale = buckleScale;
  beams_.push_back(bm);
}

void JBeamChassis::reset() {
  for (JBeamNode& nd : nodes_) {
    nd.pos.copy(nd.restPos);
    nd.vel.set(0, 0, 0);
    nd.force.set(0, 0, 0);
    nd.strain = 0.0;
  }
  for (JBeamBeam& bm : beams_) {
    bm.curRestLen = bm.restLen;
    bm.plasticStrain = 0.0;
    bm.buckled = false;
    bm.broken = false;
  }
  waves_.clear();
  cascade_ = JBeamCascade{};
  poleEnv_ = PoleEnvelope{};
  subAcc_ = 0.0;
  settleTimer_ = 0.0;
  sleeping_ = true;
  dirty_ = false;
}

ImpactGeometry JBeamChassis::resolveGeometry(const LocalImpact& imp) const {
  if (imp.geometry != ImpactGeometry::Auto) return imp.geometry;
  if (imp.roof) return ImpactGeometry::RolloverRoof;
  if (imp.pole) return ImpactGeometry::RigidPole;
  const double hl = 0.5 * length();
  const double hw = 0.5 * width();
  const double zMid = 0.5 * (zFront_ + zRear_);
  if (std::abs(imp.nx) > 0.65 && std::abs(imp.lz - zMid) < hl * 0.65) return ImpactGeometry::SideTBone;
  if (imp.lz > zMid + hl * 0.35) return ImpactGeometry::RearEnd;
  if (imp.lz < zMid - hl * 0.35 && std::abs(imp.lx) > hw * 0.32) return ImpactGeometry::OffsetBarrier;
  return ImpactGeometry::FlatWall;
}

void JBeamChassis::injectImpact(const LocalImpact& imp) {
  if (imp.speed < 1.8) return;
  if (waves_.size() >= 8) waves_.erase(waves_.begin());

  const ImpactGeometry geom = resolveGeometry(imp);
  const double normV = std::clamp((imp.speed - 1.8) / 22.0, 0.0, 1.45);
  const double lenScale = std::clamp(length() / 4.68, 0.72, 1.55);

  ActiveImpactWave w;
  w.geometry = geom;
  w.impact = imp;
  w.duration = (imp.durationSec > 0.05) ? std::clamp(imp.durationSec, 0.08, 0.30)
                                        : std::clamp(0.13 + 0.042 * normV, 0.12, 0.20);
  w.elapsed = 0.0;
  w.prevProg = 0.0;
  w.sideSign = (imp.lx <= 0.0) ? -1.0 : 1.0;

  Vector3 dir(imp.nx, imp.ny, imp.nz);
  if (dir.lengthSq() < 1e-6) {
    const double zMid = 0.5 * (zFront_ + zRear_);
    dir.set(0, 0, imp.lz < zMid ? 1.0 : -1.0);
  }
  dir.normalize();

  switch (geom) {
    case ImpactGeometry::FlatWall:
      w.inwardDir.set(0, 0, 1);
      w.maxDepth = std::clamp((0.12 + 0.52 * std::pow(normV, 1.04)) * lenScale, 0.08, 0.76 * lenScale);
      w.contactHalfW = width() * 0.75;
      break;
    case ImpactGeometry::OffsetBarrier:
      w.inwardDir.set(0, 0, 1);
      w.maxDepth = std::clamp((0.14 + 0.66 * std::pow(normV, 1.04)) * lenScale, 0.10, 0.88 * lenScale);
      w.contactHalfW = (imp.contactWidth > 0.15) ? imp.contactWidth : (width() * 0.42);
      break;
    case ImpactGeometry::RigidPole:
      w.inwardDir.set(0, 0, 1);
      w.maxDepth = std::clamp((0.16 + 0.76 * std::pow(normV, 1.04)) * lenScale, 0.12, 0.96 * lenScale);
      w.contactHalfW = (imp.contactWidth > 0.05) ? std::clamp(imp.contactWidth, 0.10, 0.24) : 0.145;
      break;
    case ImpactGeometry::SideTBone:
      w.inwardDir.set(imp.lx <= 0.0 ? 1.0 : -1.0, 0.0, 0.0);
      w.maxDepth = std::clamp(0.10 + 0.42 * normV, 0.07, 0.54);
      w.contactHalfW = (imp.contactWidth > 0.2) ? imp.contactWidth : 0.85;
      break;
    case ImpactGeometry::RearEnd:
      w.inwardDir.set(0, 0, -1);
      w.maxDepth = std::clamp((0.11 + 0.50 * std::pow(normV, 1.04)) * lenScale, 0.07, 0.70 * lenScale);
      w.contactHalfW = width() * 0.70;
      break;
    case ImpactGeometry::RolloverRoof:
      w.inwardDir.set(0, -1, 0);
      w.maxDepth = std::clamp(0.08 + 0.34 * normV, 0.06, 0.42);
      w.contactHalfW = width() * 0.70;
      break;
    case ImpactGeometry::VehicleHit:
    case ImpactGeometry::Auto:
    default:
      w.inwardDir = dir;
      w.maxDepth = std::clamp((0.12 + 0.56 * std::pow(normV, 1.04)) * lenScale, 0.08, 0.78 * lenScale);
      w.contactHalfW = (imp.contactWidth > 0.2) ? imp.contactWidth : (width() * 0.55);
      break;
  }

  waves_.push_back(w);
  sleeping_ = false;
  settleTimer_ = 0.0;
  // Note: intentionally zero displacement at t=0 (zero 1-frame snap!); wave advances smoothly in step().
}

void JBeamChassis::applyWaveConstraint(ActiveImpactWave& w, double subDt) {
  const double u = std::clamp(w.elapsed / std::max(0.02, w.duration), 0.0, 1.0);
  // Kinematic deceleration progression: v(t) = v0 * (1 - u) -> s(t) = S_max * (2u - u^2)
  const double prog = 2.0 * u - u * u;
  const double dProg = std::max(0.0, prog - w.prevProg);
  w.prevProg = prog;
  const double vSurface = (dProg * w.maxDepth) / std::max(1e-5, subDt);

  const double cx = 0.5 * (xMin_ + xMax_);
  const double hw = 0.5 * (xMax_ - xMin_);
  const double len = length();

  if (w.geometry == ImpactGeometry::FlatWall) {
    // Full-width flat rigid barrier advancing from zFront_ along +Z
    const double zWall = zFront_ + prog * w.maxDepth;
    for (int i = 0; i < JB_NODE_COUNT; i++) {
      JBeamNode& nd = nodes_[static_cast<size_t>(i)];
      // Cabin floorpan core remains behind firewall; never invert past firewall
      if (i == JB_FW_TUNNEL || i == JB_MID_FLOOR_C || i == JB_R_FLOOR_C) continue;
      if (nd.pos.z < zWall) {
        const double pen = zWall - nd.pos.z;
        nd.pos.z += pen * 0.62;
        if (nd.vel.z < vSurface) nd.vel.z += (vSurface - nd.vel.z) * 0.60;
        nd.force.z += pen * 62000.0;
        // Subtle natural upward crumple kick on upper nose / core support -> initiates hood V-tent cleanly
        if (i == JB_F_CORE_C || i == JB_F_CORE_L || i == JB_F_CORE_R) {
          nd.force.y += pen * 9500.0;
        }
        nd.strain = std::max(nd.strain, clamp01(pen * 2.4 + prog * 0.45));
      }
    }
  } else if (w.geometry == ImpactGeometry::OffsetBarrier) {
    // 40% small-overlap / ODB barrier on struck side (w.sideSign = -1 left, +1 right)
    // Covers 42% of vehicle width from the struck outer edge inward!
    // Left hit (-1): active for x <= cx - 0.14*hw, ramping smoothly to 0 by x = cx + 0.12*hw
    // Right hit (+1): active for x >= cx + 0.14*hw, ramping smoothly to 0 by x = cx - 0.12*hw
    for (int i = 0; i < JB_NODE_COUNT; i++) {
      JBeamNode& nd = nodes_[static_cast<size_t>(i)];
      if (i == JB_FW_TUNNEL || i == JB_MID_FLOOR_C || i == JB_R_FLOOR_C) continue;
      // Signed coordinate positive toward the struck side
      const double xStruck = (nd.restPos.x - cx) * w.sideSign;
      // 1.0 across outer 40% struck zone (xStruck >= 0.14*hw), fading smoothly across center to 0 at -0.14*hw
      const double overlap = smoothstep(-0.14 * hw, 0.16 * hw, xStruck);
      if (overlap <= 1e-4) continue;
      const double localZWall = zFront_ + prog * w.maxDepth * (0.28 + 0.72 * overlap);
      if (nd.pos.z < localZWall) {
        const double pen = localZWall - nd.pos.z;
        nd.pos.z += pen * (0.64 * overlap);
        if (nd.vel.z < vSurface * overlap) {
          nd.vel.z += (vSurface * overlap - nd.vel.z) * 0.58;
        }
        nd.force.z += pen * 64000.0 * overlap;
        // Asymmetric nose twist: struck rail & shock tower deflect slightly inward/upward and drive A-pillar back
        nd.force.x += -w.sideSign * pen * 16500.0 * overlap;
        if (i == JB_F_STRUT_L || i == JB_F_STRUT_R || i == JB_F_CORE_L || i == JB_F_CORE_R) {
          nd.force.y += pen * 12000.0 * overlap;
        }
        nd.strain = std::max(nd.strain, clamp01((pen * 2.5 + prog * 0.55) * overlap));
      }
    }
  } else if (w.geometry == ImpactGeometry::RigidPole) {
    // Narrow 254 mm rigid cylindrical pole at x = impact.lx penetrating along +Z!
    const double xPole = std::clamp(w.impact.lx, xMin_ + 0.15, xMax_ - 0.15);
    const double rPole = std::clamp(w.contactHalfW, 0.11, 0.24);
    // Pole cylinder front edge penetrates to zFront_ + prog * maxDepth
    const double zPoleBack = zFront_ + prog * w.maxDepth;
    const double zPoleCenter = zPoleBack - rPole;

    // Update live pole envelope for smooth high-res vertex wrapping (zero pole clipping!)
    poleEnv_.active = true;
    poleEnv_.x = xPole;
    poleEnv_.z = std::max(poleEnv_.z, zPoleCenter);
    poleEnv_.radius = rPole;
    poleEnv_.depth = std::max(poleEnv_.depth, prog * w.maxDepth);

    for (int i = 0; i < JB_NODE_COUNT; i++) {
      JBeamNode& nd = nodes_[static_cast<size_t>(i)];
      if (i == JB_FW_TUNNEL || i == JB_MID_FLOOR_C || i == JB_R_FLOOR_C) continue;
      // Only front half of car interacts directly with frontal pole
      if (nd.restPos.z > zFront_ + len * 0.42) continue;

      const double dx = nd.pos.x - xPole;
      const double absDx = std::abs(dx);
      // Core pole wedge contact: strongest at |dx| <= rPole, smoothly tapering up to 2.2 * rPole
      const double contactR = rPole * 2.1;
      if (absDx < contactR) {
        // Circular/V pole profile: deepest right at x = xPole
        const double t = absDx / contactR;
        const double profile = std::cos(t * 1.57079632679);
        const double localZ = zFront_ + prog * w.maxDepth * (0.20 + 0.80 * profile);
        if (nd.pos.z < localZ) {
          const double pen = localZ - nd.pos.z;
          nd.pos.z += pen * 0.68;
          if (nd.vel.z < vSurface * profile) nd.vel.z += (vSurface * profile - nd.vel.z) * 0.62;
          nd.force.z += pen * 68000.0;
          // Push nodes near the cylinder flanks slightly outward around the pole shaft while center plunges straight back
          if (absDx > 0.04 && absDx < rPole * 1.35) {
            nd.force.x += (dx > 0 ? 1.0 : -1.0) * pen * 9000.0;
          }
          nd.strain = std::max(nd.strain, clamp01(pen * 2.8 + prog * 0.65 * profile));
        }
      } else {
        // Outer front corners & fenders feel strong inward wrap-around pull toward the pole!
        if (nd.restPos.z < zFront_ + len * 0.25) {
          const double frontWeight = clamp01(1.0 - (nd.restPos.z - zFront_) / (len * 0.25));
          const double inwardPull = prog * w.maxDepth * 0.26 * frontWeight;
          const double targetX = nd.restPos.x - (dx > 0 ? 1.0 : -1.0) * inwardPull;
          nd.force.x += (targetX - nd.pos.x) * 18000.0;
          // Slight rearward follow-through from bumper wrap
          const double wrapZ = zFront_ + prog * w.maxDepth * 0.24 * frontWeight;
          if (nd.pos.z < wrapZ) {
            nd.force.z += (wrapZ - nd.pos.z) * 14000.0;
          }
        }
      }
    }
  } else if (w.geometry == ImpactGeometry::SideTBone) {
    // Broadside barrier moving inward from xMin_ (sideSign = -1) or xMax_ (sideSign = +1)
    const double zHit = w.impact.lz;
    const double halfZ = std::max(0.75, w.contactHalfW);
    const double xWall = (w.sideSign < 0.0) ? (xMin_ + prog * w.maxDepth) : (xMax_ - prog * w.maxDepth);
    for (int i = 0; i < JB_NODE_COUNT; i++) {
      JBeamNode& nd = nodes_[static_cast<size_t>(i)];
      if (i == JB_FW_TUNNEL || i == JB_MID_FLOOR_C || i == JB_R_FLOOR_C) continue;
      const double zEnv = smoothstep(halfZ * 1.45, halfZ * 0.45, std::abs(nd.restPos.z - zHit));
      if (zEnv <= 1e-4) continue;
      const double pen = (w.sideSign < 0.0) ? (xWall - nd.pos.x) : (nd.pos.x - xWall);
      if (pen > 0.0) {
        const double push = pen * 0.72 * zEnv;
        nd.pos.x += (w.sideSign < 0.0 ? 1.0 : -1.0) * push;
        nd.force.x += (w.sideSign < 0.0 ? 1.0 : -1.0) * pen * 76000.0 * zEnv;
        nd.strain = std::max(nd.strain, clamp01((pen * 2.8 + prog * 0.55) * zEnv));
      }
    }
  } else if (w.geometry == ImpactGeometry::RearEnd) {
    // Rear impact plane moving forward (-Z) from zRear_
    const double zWall = zRear_ - prog * w.maxDepth;
    for (int i = 0; i < JB_NODE_COUNT; i++) {
      JBeamNode& nd = nodes_[static_cast<size_t>(i)];
      if (i == JB_FW_TUNNEL || i == JB_MID_FLOOR_C || i == JB_R_FLOOR_C) continue;
      if (nd.pos.z > zWall) {
        const double pen = nd.pos.z - zWall;
        nd.pos.z -= pen * 0.62;
        if (nd.vel.z > -vSurface) nd.vel.z += (-vSurface - nd.vel.z) * 0.58;
        nd.force.z -= pen * 58000.0;
        if (i == JB_TRUNK_C || i == JB_TRUNK_L || i == JB_TRUNK_R) {
          nd.force.y += pen * 8500.0;
        }
        nd.strain = std::max(nd.strain, clamp01(pen * 2.4 + prog * 0.45));
      }
    }
  } else if (w.geometry == ImpactGeometry::RolloverRoof) {
    // Asymmetric roof pillar crush (tilted ground plane crushing struck roof side deeper!)
    for (int i = JB_ROOF_A_L; i <= JB_ROOF_C_R; i++) {
      JBeamNode& nd = nodes_[static_cast<size_t>(i)];
      const double sideBias = smoothstep(-0.75 * hw, 0.65 * hw, (nd.restPos.x - cx) * w.sideSign);
      // Struck roof cant rail drops 100% of maxDepth; opposite rail drops ~28% (authentic rollover skew!)
      const double localY = yMax_ - prog * w.maxDepth * (0.28 + 0.72 * sideBias);
      if (nd.pos.y > localY) {
        const double pen = nd.pos.y - localY;
        nd.pos.y -= pen * 0.74;
        nd.force.y -= pen * 68000.0;
        // Lateral roof-rack shift away from struck side during rollover scrub
        nd.force.x += -w.sideSign * pen * 22000.0 * (0.4 + 0.6 * sideBias);
        nd.strain = std::max(nd.strain, clamp01((pen * 3.2 + prog * 0.60) * (0.4 + 0.6 * sideBias)));
      }
    }
  } else {
    // VehicleHit / general localized collision
    const Vector3 hitPt(w.impact.lx, w.impact.ly, w.impact.lz);
    const double rad = std::max(0.75, w.contactHalfW * 1.15);
    for (int i = 0; i < JB_NODE_COUNT; i++) {
      JBeamNode& nd = nodes_[static_cast<size_t>(i)];
      if (i == JB_FW_TUNNEL || i == JB_MID_FLOOR_C || i == JB_R_FLOOR_C) continue;
      const double d = nd.restPos.distanceTo(hitPt);
      if (d >= rad) continue;
      const double falloff = smoothstep(rad, 0.0, d);
      const double targetDisp = prog * w.maxDepth * falloff;
      const double curProj = (nd.pos.x - nd.restPos.x) * w.inwardDir.x +
                             (nd.pos.y - nd.restPos.y) * w.inwardDir.y +
                             (nd.pos.z - nd.restPos.z) * w.inwardDir.z;
      if (curProj < targetDisp) {
        const double pen = targetDisp - curProj;
        nd.pos.addScaledVector(w.inwardDir, pen * 0.58);
        nd.force.addScaledVector(w.inwardDir, pen * 56000.0);
        nd.strain = std::max(nd.strain, clamp01((pen * 2.4 + prog * 0.45) * falloff));
      }
    }
  }
}

bool JBeamChassis::step(double dt, double nowSec) {
  const double h = std::clamp(dt, 0.0, 0.1);
  if (h <= 0.0) return false;
  if (sleeping_ && waves_.empty()) {
    // Still refresh lamp flicker when damaged even if geometry is settled
    bool anyFlicker = false;
    for (int c = 0; c < 4; c++) {
      if (cascade_.lampState[static_cast<size_t>(c)] == LampDamageState::Flickering) {
        cascade_.lampIntensity[static_cast<size_t>(c)] =
            electricalFlicker(nowSec, c, cascade_.lampDamage[static_cast<size_t>(c)]);
        anyFlicker = true;
      }
    }
    (void)anyFlicker;
    return false;
  }

  subAcc_ += h;
  // Cap maximum substeps per call so slow frames never spiral
  int subSteps = 0;
  constexpr int MAX_SUBSTEPS = 32;
  double maxFrameMove = 0.0;

  // Check if a SideTBone wave is active so we relax side-sill grounding on the struck side
  bool sideWaveL = false, sideWaveR = false;
  for (const ActiveImpactWave& w : waves_) {
    if (w.geometry == ImpactGeometry::SideTBone) {
      if (w.sideSign < 0.0) sideWaveL = true;
      else sideWaveR = true;
    }
  }

  while (subAcc_ >= SUB_DT && subSteps < MAX_SUBSTEPS) {
    subAcc_ -= SUB_DT;
    subSteps++;

    // 1. Clear node forces and apply safety-cell core frame grounding springs
    for (int i = 0; i < JB_NODE_COUNT; i++) {
      JBeamNode& nd = nodes_[static_cast<size_t>(i)];
      nd.force.set(0, 0, 0);
      double ak = nd.anchorK;
      if (ak > 0.0) {
        if ((sideWaveL && (i == JB_MID_SILL_L || i == JB_MID_BELT_L || i == JB_FW_SILL_L)) ||
            (sideWaveR && (i == JB_MID_SILL_R || i == JB_MID_BELT_R || i == JB_FW_SILL_R))) {
          ak *= 0.08;
        }
        nd.force.x += (nd.restPos.x - nd.pos.x) * ak - nd.vel.x * (0.14 * std::sqrt(ak * nd.mass));
        nd.force.y += (nd.restPos.y - nd.pos.y) * ak - nd.vel.y * (0.14 * std::sqrt(ak * nd.mass));
        nd.force.z += (nd.restPos.z - nd.pos.z) * ak - nd.vel.z * (0.14 * std::sqrt(ak * nd.mass));
      }
    }

    // 2. Advance active progressive impact waves (120..200 ms contact intrusion)
    for (ActiveImpactWave& w : waves_) {
      w.elapsed += SUB_DT;
      if (w.elapsed <= w.duration) {
        applyWaveConstraint(w, SUB_DT);
      } else {
        w.active = false;
      }
    }
    waves_.erase(std::remove_if(waves_.begin(), waves_.end(), [](const ActiveImpactWave& w) { return !w.active; }),
                 waves_.end());

    // 3. Evaluate all ~152 elastoplastic buckling structural beams
    for (JBeamBeam& bm : beams_) {
      if (bm.broken) continue;
      JBeamNode& na = nodes_[static_cast<size_t>(bm.a)];
      JBeamNode& nb = nodes_[static_cast<size_t>(bm.b)];

      const double dx = nb.pos.x - na.pos.x;
      const double dy = nb.pos.y - na.pos.y;
      const double dz = nb.pos.z - na.pos.z;
      const double distSq = dx * dx + dy * dy + dz * dz;
      const double dist = std::sqrt(std::max(1e-8, distSq));
      const double invD = 1.0 / dist;
      const double ux = dx * invD;
      const double uy = dy * invD;
      const double uz = dz * invD;

      const double stretch = dist - bm.curRestLen;
      const double totalStrain = (dist - bm.restLen) / std::max(1e-4, bm.restLen);

      // Tensile fracture limit (allows overstretched mounts/ribs to tear cleanly)
      if (totalStrain > bm.fractureStrain) {
        bm.broken = true;
        na.strain = std::max(na.strain, 1.0);
        nb.strain = std::max(nb.strain, 1.0);
        continue;
      }

      // Relative velocity along beam axis for viscous damping
      const double rvx = nb.vel.x - na.vel.x;
      const double rvy = nb.vel.y - na.vel.y;
      const double rvz = nb.vel.z - na.vel.z;
      const double vRel = rvx * ux + rvy * uy + rvz * uz;

      double fSpring = bm.stiffness * stretch;

      // Euler compression buckling: post-buckling axial softening + transverse kink force!
      if (stretch < 0.0 && (-fSpring > bm.buckleForce || bm.buckled)) {
        if (-fSpring > bm.buckleForce) bm.buckled = true;
        if (bm.buckled && stretch < 0.0) {
          fSpring *= 0.52;
          if (bm.buckleScale > 1e-4) {
            // Project preferred buckle direction orthogonal to beam axis
            const double dotU = bm.buckleDir.x * ux + bm.buckleDir.y * uy + bm.buckleDir.z * uz;
            double bx = bm.buckleDir.x - ux * dotU;
            double by = bm.buckleDir.y - uy * dotU;
            double bz = bm.buckleDir.z - uz * dotU;
            const double bLen = std::sqrt(bx * bx + by * by + bz * bz);
            if (bLen > 1e-4) {
              const double invB = 1.0 / bLen;
              bx *= invB;
              by *= invB;
              bz *= invB;
              const double compMag = std::min(std::abs(fSpring) * bm.buckleScale, bm.stiffness * bm.restLen * 0.16);
              // Push the lighter/buckling node strongly along +buckleDir (e.g. JB_HOOD_MID upward!)
              const bool pushB = (bm.b == JB_HOOD_MID || bm.b == JB_TRUNK_C ||
                                  (bm.a != JB_HOOD_MID && bm.a != JB_TRUNK_C && nb.mass <= na.mass));
              if (pushB) {
                nb.force.x += bx * compMag;
                nb.force.y += by * compMag;
                nb.force.z += bz * compMag;
                na.force.x -= bx * compMag * 0.35;
                na.force.y -= by * compMag * 0.35;
                na.force.z -= bz * compMag * 0.35;
              } else {
                na.force.x += bx * compMag;
                na.force.y += by * compMag;
                na.force.z += bz * compMag;
                nb.force.x -= bx * compMag * 0.35;
                nb.force.y -= by * compMag * 0.35;
                nb.force.z -= bz * compMag * 0.35;
              }
            }
          }
        }
      }

      // Elastoplastic return mapping + progressive bottom-out compaction stiffening!
      // Once a crash box or rail reaches its compaction limit (restLen * minRestRatio), it locks up
      // solid and drives load directly into the shock tower, wheel suspension & A-pillar!
      const double minLen = bm.restLen * bm.minRestRatio;
      const bool bottomedOut = (stretch < 0.0 && dist < minLen);
      if (bottomedOut) {
        bm.curRestLen = minLen;
        bm.plasticStrain = std::max(bm.plasticStrain, 1.0 - bm.minRestRatio);
        na.strain = std::max(na.strain, clamp01(bm.plasticStrain * 2.2));
        nb.strain = std::max(nb.strain, clamp01(bm.plasticStrain * 2.2));
        fSpring = bm.stiffness * 2.2 * (dist - minLen);
      } else if (std::abs(fSpring) > bm.yieldForce) {
        const double sign = fSpring > 0.0 ? 1.0 : -1.0;
        const double excess = (std::abs(fSpring) - bm.yieldForce) / std::max(1.0, bm.stiffness);
        const double nextRest = bm.curRestLen + sign * excess * 0.72;
        bm.curRestLen = std::clamp(nextRest, minLen, bm.restLen * bm.maxRestRatio);
        bm.plasticStrain = std::max(bm.plasticStrain, std::abs(bm.curRestLen - bm.restLen) / bm.restLen);
        na.strain = std::max(na.strain, clamp01(bm.plasticStrain * 2.2));
        nb.strain = std::max(nb.strain, clamp01(bm.plasticStrain * 2.2));
        // Clamp restoring force to yield envelope after plastic flow
        fSpring = sign * (bm.yieldForce + 0.18 * (std::abs(fSpring) - bm.yieldForce));
      }

      const double fTotal = std::clamp(fSpring + bm.damping * vRel, -85000.0, 85000.0);
      const double fx = fTotal * ux;
      const double fy = fTotal * uy;
      const double fz = fTotal * uz;
      na.force.x += fx;
      na.force.y += fy;
      na.force.z += fz;
      nb.force.x -= fx;
      nb.force.y -= fy;
      nb.force.z -= fz;
    }

    // 4. Semi-implicit Euler integration with structural energy dissipation & safety bounds
    const double velDrag = waves_.empty() ? std::exp(-12.0 * SUB_DT) : std::exp(-5.5 * SUB_DT);
    const double hw = 0.5 * (xMax_ - xMin_);
    const double maxDisp = std::max(0.88, length() * 0.24);
    double maxStepVel = 0.0;

    for (int i = 0; i < JB_NODE_COUNT; i++) {
      JBeamNode& nd = nodes_[static_cast<size_t>(i)];
      // Clamp acceleration to prevent any extreme numerical spikes
      const double ax = std::clamp(nd.force.x * nd.invMass, -420.0, 420.0);
      const double ay = std::clamp(nd.force.y * nd.invMass, -420.0, 420.0);
      const double az = std::clamp(nd.force.z * nd.invMass, -420.0, 420.0);

      nd.vel.x = (nd.vel.x + ax * SUB_DT) * velDrag;
      nd.vel.y = (nd.vel.y + ay * SUB_DT) * velDrag;
      nd.vel.z = (nd.vel.z + az * SUB_DT) * velDrag;

      const double vMag = nd.vel.length();
      if (vMag > 28.0) nd.vel.multiplyScalar(28.0 / vMag);

      const double dx = nd.vel.x * SUB_DT;
      const double dy = nd.vel.y * SUB_DT;
      const double dz = nd.vel.z * SUB_DT;
      nd.pos.x += dx;
      nd.pos.y += dy;
      nd.pos.z += dz;

      // Safety envelope: never drop below road, never invert across vehicle centerline, never explode
      const double rx = nd.pos.x - nd.restPos.x;
      const double ry = nd.pos.y - nd.restPos.y;
      const double rz = nd.pos.z - nd.restPos.z;
      const double rMag = std::sqrt(rx * rx + ry * ry + rz * rz);
      if (rMag > maxDisp) {
        const double s = maxDisp / rMag;
        nd.pos.set(nd.restPos.x + rx * s, nd.restPos.y + ry * s, nd.restPos.z + rz * s);
      }
      nd.pos.x = std::clamp(nd.pos.x, xMin_ - hw * 0.25, xMax_ + hw * 0.25);
      nd.pos.y = std::clamp(nd.pos.y, yMin_ + 0.08, yMax_ + 0.55);
      nd.pos.z = std::clamp(nd.pos.z, zFront_ - 0.18, zRear_ + 0.18);

      maxStepVel = std::max(maxStepVel, vMag);
      maxFrameMove = std::max(maxFrameMove, std::sqrt(dx * dx + dy * dy + dz * dz));
    }

    if (waves_.empty()) {
      if (maxStepVel < 0.025) {
        settleTimer_ += SUB_DT;
        if (settleTimer_ > 0.08) {
          for (JBeamNode& nd : nodes_) nd.vel.set(0, 0, 0);
          sleeping_ = true;
          break;
        }
      } else {
        settleTimer_ = 0.0;
      }
    }
  }

  updateCascade(nowSec);
  if (maxFrameMove > 1e-5 || !waves_.empty()) {
    dirty_ = true;
    return true;
  }
  return false;
}

void JBeamChassis::updateCascade(double nowSec) {
  JBeamCascade c;

  // 1. Structural totals & hood tent height
  for (int i = 0; i < JB_NODE_COUNT; i++) {
    const double d = nodes_[static_cast<size_t>(i)].pos.distanceTo(nodes_[static_cast<size_t>(i)].restPos);
    c.maxNodeDisp = std::max(c.maxNodeDisp, d);
    c.totalNodeDisp += d;
  }
  c.maxCrushCm = c.maxNodeDisp * 100.0;
  c.hoodTentLift = std::max(0.0, nodes_[JB_HOOD_MID].pos.y - nodes_[JB_HOOD_MID].restPos.y);

  for (const JBeamBeam& bm : beams_) {
    if (bm.buckled) c.buckledBeams++;
    if (bm.broken) c.brokenBeams++;
  }

  // 2. Per-wheel camber, toe, vertical offset & damage directly from shock-tower + rail plastic displacements!
  // Corners: 0=FL, 1=FR, 2=RL, 3=RR
  struct CornerNodes {
    int rail;
    int strut;
    int bumper;
    double sideSign;  // -1 left, +1 right
    double zSign;     // -1 front, +1 rear
  };
  const CornerNodes corners[4] = {
      {JB_F_RAIL_L, JB_F_STRUT_L, JB_F_BUMP_L, -1.0, -1.0},
      {JB_F_RAIL_R, JB_F_STRUT_R, JB_F_BUMP_R, +1.0, -1.0},
      {JB_R_RAIL_L, JB_R_STRUT_L, JB_R_BUMP_L, -1.0, +1.0},
      {JB_R_RAIL_R, JB_R_STRUT_R, JB_R_BUMP_R, +1.0, +1.0},
  };
  for (int i = 0; i < 4; i++) {
    const CornerNodes& cn = corners[i];
    const Vector3 dRail = nodeDisplacement(cn.rail);
    const Vector3 dStrut = nodeDisplacement(cn.strut);
    const Vector3 dBump = nodeDisplacement(cn.bumper);

    const double inwardZ = (cn.zSign < 0.0) ? std::max(0.0, dRail.z * 0.55 + dStrut.z * 0.45)
                                            : std::max(0.0, -(dRail.z * 0.55 + dStrut.z * 0.45));
    const double inwardX = -(dStrut.x * 0.65 + dRail.x * 0.35) * cn.sideSign;
    const double strutDrop = (dStrut.y - dRail.y);
    const double bumpCrush = dBump.length();

    const double dmg = clamp01((inwardZ * 2.15 + std::abs(inwardX) * 1.85 + bumpCrush * 0.45));
    c.wheelDamage[static_cast<size_t>(i)] = dmg;

    // Camber: top of wheel tilts inward/splayed (negative camber or dramatic splay on severe rail/strut pushback)
    const double rawCamber = cn.sideSign * (inwardZ * 1.45 + std::max(0.0, inwardX) * 1.35 + std::abs(strutDrop) * 0.85 + bumpCrush * 0.35);
    c.wheelCamberRad[static_cast<size_t>(i)] = std::clamp(rawCamber, -0.58, 0.58);

    // Toe: front rail pushed back bends tie-rod & control arm causing asymmetric toe-in/toe-out
    const double rawToe = cn.sideSign * (inwardZ * 0.92 + inwardX * 0.65 + bumpCrush * 0.18);
    c.wheelToeRad[static_cast<size_t>(i)] = std::clamp(rawToe, -0.42, 0.42);

    // Hub vertical displacement in wheel arch
    c.wheelOffsetY[static_cast<size_t>(i)] = std::clamp(-dRail.y * 0.35 + inwardZ * 0.14, -0.10, 0.14);
  }

  // 3. Individual corner light bulb kill & flicker mapped directly to corner JBeam nodes!
  // 0=FL headlight/turn, 1=FR headlight/turn, 2=RL taillight/turn, 3=RR taillight/turn
  const int lampPrimary[4] = {JB_F_CORE_L, JB_F_CORE_R, JB_TRUNK_L, JB_TRUNK_R};
  const int lampSecondary[4] = {JB_F_BUMP_L, JB_F_BUMP_R, JB_R_BUMP_L, JB_R_BUMP_R};
  for (int i = 0; i < 4; i++) {
    const Vector3 v1 = nodeDisplacement(lampPrimary[i]);
    const Vector3 v2 = nodeDisplacement(lampSecondary[i]);
    const double sideSign = (i % 2 == 0) ? -1.0 : 1.0;
    const double zInSign = (i < 2) ? 1.0 : -1.0;
    // Measure direct inward crush into this corner's lamp housing (ignores benign tensile tug from opposite corner!)
    const double c1 = std::max(0.0, v1.z * zInSign) + std::max(0.0, -v1.x * sideSign) * 0.45 + std::abs(v1.y) * 0.25;
    const double c2 = std::max(0.0, v2.z * zInSign) + std::max(0.0, -v2.x * sideSign) * 0.45 + std::abs(v2.y) * 0.25;
    const double localCrush = std::max(c1, c2);
    const double lDmg = clamp01(c1 * 1.95 + c2 * 1.55);
    c.lampDamage[static_cast<size_t>(i)] = lDmg;
    if (lDmg >= 0.46 && localCrush >= 0.14) {
      c.lampState[static_cast<size_t>(i)] = LampDamageState::Killed;
      c.lampIntensity[static_cast<size_t>(i)] = 0.0;
    } else if (lDmg >= 0.22 && localCrush >= 0.06) {
      c.lampState[static_cast<size_t>(i)] = LampDamageState::Flickering;
      c.lampIntensity[static_cast<size_t>(i)] = electricalFlicker(nowSec, i, lDmg);
    } else {
      c.lampState[static_cast<size_t>(i)] = LampDamageState::Intact;
      c.lampIntensity[static_cast<size_t>(i)] = 1.0;
    }
  }

  // 4. Radiator & oil pan rupture driven directly by front core support & engine cradle crush!
  const double coreCrush = std::max(0.0, nodeDisplacement(JB_F_CORE_C).z);
  const double bumpCCrush = std::max(0.0, nodeDisplacement(JB_F_BUMP_C).z);
  const double engCrush = std::max(0.0, nodeDisplacement(JB_F_ENG_C).z);
  const double railMax = std::max(std::max(0.0, nodeDisplacement(JB_F_RAIL_L).z),
                                  std::max(0.0, nodeDisplacement(JB_F_RAIL_R).z));
  c.radiatorDamage = clamp01(coreCrush * 2.25 + bumpCCrush * 1.15 + railMax * 0.65);
  c.oilPanDamage = clamp01(engCrush * 2.45 + coreCrush * 0.90 + railMax * 0.70);
  c.radiatorRuptured = (c.radiatorDamage >= 0.36);
  c.oilPanRuptured = (c.oilPanDamage >= 0.44);

  cascade_ = c;
}

Vector3 JBeamChassis::nodeDisplacement(int id) const {
  if (id < 0 || id >= JB_NODE_COUNT) return Vector3(0, 0, 0);
  const JBeamNode& nd = nodes_[static_cast<size_t>(id)];
  return Vector3(nd.pos.x - nd.restPos.x, nd.pos.y - nd.restPos.y, nd.pos.z - nd.restPos.z);
}

double JBeamChassis::nodeCrushAlong(int id, const Vector3& inwardDir) const {
  const Vector3 d = nodeDisplacement(id);
  return d.x * inwardDir.x + d.y * inwardDir.y + d.z * inwardDir.z;
}

void JBeamChassis::syncToHealth(VehicleHealth& health) const {
  // Feed JBeam wheel camber/toe/damage into VehicleHealth for live steering pull, wobble & wear
  for (int i = 0; i < 4; i++) {
    const size_t idx = static_cast<size_t>(i);
    health.wheelCamberRad[idx] = cascade_.wheelCamberRad[idx];
    health.wheelToeRad[idx] = cascade_.wheelToeRad[idx];
    health.wheelDamage[idx] = std::max(health.wheelDamage[idx], cascade_.wheelDamage[idx]);
    health.suspBend[idx] = std::max(health.suspBend[idx], cascade_.wheelDamage[idx]);
    health.lampKilled[idx] = (cascade_.lampState[idx] == LampDamageState::Killed);
  }
  // Feed radiator / cooling fan / oil pan rupture directly into thermal & fluid wear system
  if (cascade_.radiatorDamage > 0.12) {
    health.radiatorHealth = std::min(health.radiatorHealth, clamp01(1.0 - cascade_.radiatorDamage * 0.92));
    health.fanHealth = std::min(health.fanHealth, clamp01(1.0 - cascade_.radiatorDamage * 1.05));
    if (cascade_.radiatorRuptured) health.fluidLeakCoolant = true;
  }
  if (cascade_.oilPanDamage > 0.18) {
    health.oilPanHealth = std::min(health.oilPanHealth, clamp01(1.0 - cascade_.oilPanDamage * 0.85));
    if (cascade_.oilPanRuptured) health.fluidLeakOil = true;
  }
  health.maxCrushCm = std::max(health.maxCrushCm, cascade_.maxCrushCm);
}

}  // namespace fs
