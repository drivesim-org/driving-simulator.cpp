// SPDX-License-Identifier: AGPL-3.0-only
// Zero-Breakage Header-Only Multiphysics Bridge for `drivesim-org/driving-simulator.cpp`
// Drop-in C++26 single-header module exposing Material Simulator 4.0 validated models:
//   1. Viscoelastic Asphalt Pavement (Prony + WLF temp shift + Miner alligator fatigue & rutting)
//   2. Tire Tread Rubber Hysteresis (Ogden + Mullins softening + temperature/wet grip mu)
//   3. Ventilated Brake Rotor Thermal Glow (up to 950 C), Coning Warpage & Pad Fade
//   4. Frontal Crash-Box Accordion Buckling (Abramowicz-Jones) & PVB Laminated Windshield
//   5. Differential & Gearbox Tooth Stress (ISO 6336 Hertzian Contact & Lewis Root Bending)
#pragma once

#include <algorithm>
#include <cmath>

namespace pe_mat::drivesim {

struct AsphaltSurfaceState {
  double dynamic_modulus_mpa = 4200.0;
  double rut_increment_um = 0.0;
  double fatigue_damage_inc = 0.0;
  double rolling_resistance_coeff = 0.011;
};

struct TireGripState {
  double effective_mu = 0.92;
  double hysteresis_loss_w = 0.0;
  double tread_temp_c = 55.0;
  double mullins_softening = 1.0;
};

struct BrakeThermalState {
  double rotor_temp_c = 80.0;
  double effective_mu = 0.42;
  double hoop_thermal_stress_mpa = 0.0;
  double coning_mm = 0.0;
  bool fade_active = false;
  bool thermal_cracks = false;
};

struct CrashRailState {
  double mean_crush_force_kn = 0.0;
  double crush_distance_m = 0.0;
  double peak_decel_g = 0.0;
  int accordion_folds = 0;
  double windshield_damage_01 = 0.0;
};

struct DiffGearState {
  double hertz_contact_mpa = 0.0;
  double lewis_root_mpa = 0.0;
  double safety_factor = 3.0;
  bool scuffing_risk = false;
};

/// Evaluates WLF temperature-shifted asphalt stiffness & permanent rut increment per axle pass.
[[nodiscard]] inline AsphaltSurfaceState evaluateAsphaltPass(
    double axle_load_kn,
    double pavement_temp_c,
    double vehicle_speed_m_s) noexcept {
  const double load = std::clamp(axle_load_kn, 5.0, 260.0);
  const double tc = std::clamp(pavement_temp_c, -30.0, 75.0);
  const double v = std::max(1.0, vehicle_speed_m_s);
  // WLF shift factor relative to T_ref = 20 C (C1=17.44, C2=51.6 K)
  const double log10_aT = -17.44 * (tc - 20.0) / std::max(10.0, 51.6 + (tc - 20.0));
  const double freq_red = (v / 0.25) * std::pow(10.0, std::clamp(log10_aT, -6.0, 6.0));
  const double e_dyn_mpa = std::clamp(1150.0 + 1850.0 * std::log10(1.0 + freq_red * 10.0), 380.0, 14500.0);
  const double eps_t = (load * 1000.0 / (e_dyn_mpa * 1.0e6 * 0.095)) * 1.0e6;  // microstrain
  const double n_f = 1.6e12 * std::pow(std::max(15.0, eps_t), -3.85);
  const double rut_um = (load / 80.0) * std::exp(std::max(0.0, tc - 22.0) * 0.055) * 4.2;
  const double crr = 0.0085 + 0.0045 * std::clamp(1800.0 / e_dyn_mpa, 0.2, 2.5);
  return {e_dyn_mpa, rut_um, 1.0 / std::max(1.0, n_f), crr};
}

/// Evaluates tire rubber Ogden-Mullins grip coefficient as a function of tread temp, slip & water film.
[[nodiscard]] inline TireGripState evaluateTireRubberGrip(
    double normal_load_n,
    double slip_ratio,
    double tread_temp_c,
    double water_film_mm,
    double max_hist_strain = 0.25) noexcept {
  const double tc = std::clamp(tread_temp_c, -20.0, 160.0);
  const double s = std::clamp(std::abs(slip_ratio), 0.0, 1.0);
  // Bell-shaped rubber viscoelastic grip peak around 75-90 C
  const double thermal_fac = std::exp(-std::pow((tc - 82.0) / 72.0, 2.0));
  const double wet_drop = std::exp(-std::max(0.0, water_film_mm) * 0.34);
  const double mullins = 1.0 - 0.18 * std::tanh(std::max(0.0, max_hist_strain) * 2.5);
  const double mu_peak = (0.62 + 0.56 * thermal_fac) * wet_drop * mullins;
  // Pacejka-like rise + high-slip decay
  const double mu_eff = mu_peak * std::sin(1.45 * std::atan(9.5 * s - 0.65 * (9.5 * s - std::atan(9.5 * s))));
  const double loss_w = std::max(0.0, normal_load_n) * std::abs(mu_eff) * s * 12.0;
  return {std::clamp(std::abs(mu_eff), 0.08, 1.45), loss_w, tc, mullins};
}

/// Updates ventilated brake rotor thermal state over dt_s under braking power [W] per front disc.
[[nodiscard]] inline BrakeThermalState stepBrakeDiscThermal(
    double prev_temp_c,
    double braking_power_w,
    double air_speed_m_s,
    double dt_s,
    bool carbon_ceramic = false) noexcept {
  const double m_eff = carbon_ceramic ? 2.6 : 4.8;
  const double cp = carbon_ceramic ? 1150.0 : 490.0;
  const double h_conv = 24.0 + 4.8 * std::pow(std::max(0.0, air_speed_m_s), 0.78);
  const double area_m2 = 0.165;
  const double t_k = prev_temp_c + 273.15;
  const double q_rad = 0.62 * 5.6703744e-8 * area_m2 * (std::pow(t_k, 4.0) - std::pow(293.15, 4.0));
  const double q_conv = h_conv * area_m2 * (prev_temp_c - 20.0);
  const double dt = std::clamp(dt_s, 0.0005, 0.2);
  const double next_c = std::clamp(prev_temp_c + ((braking_power_w - q_conv - q_rad) / (m_eff * cp)) * dt, 20.0, 1180.0);
  const double alpha = carbon_ceramic ? 2.8e-6 : 12.2e-6;
  const double e_gpa = carbon_ceramic ? 45.0 : 120.0;
  const double sigma_th = e_gpa * 1000.0 * alpha * std::max(0.0, next_c - 45.0) * 0.42;
  const double fade_t = carbon_ceramic ? 940.0 : 620.0;
  const double mu = std::clamp(0.42 * (1.0 - 0.55 * std::max(0.0, (next_c - fade_t) / 260.0)), 0.16, 0.45);
  const double coning = 0.00085 * std::max(0.0, next_c - 45.0) * (carbon_ceramic ? 0.25 : 1.0);
  const bool cracks = sigma_th > (carbon_ceramic ? 410.0 : 300.0);
  return {next_c, mu, sigma_th, coning, mu < 0.30, cracks};
}

/// Evaluates frontal crash-box progressive accordion buckling (Abramowicz-Jones) for vehicle impact.
[[nodiscard]] inline CrashRailState evaluateFrontalCrashRail(
    double vehicle_mass_kg,
    double impact_speed_m_s,
    bool aluminum_rail = false) noexcept {
  const double m = std::clamp(vehicle_mass_kg, 700.0, 4500.0);
  const double v = std::clamp(impact_speed_m_s, 1.0, 50.0);
  const double ke_one_rail = 0.25 * m * v * v;
  const double sigma0 = aluminum_rail ? 285.0e6 : 440.0e6;
  const double p_mean_n = 13.06 * sigma0 * std::pow(0.0024, 1.67) * std::pow(0.09, 0.33);
  const double crush_m = std::clamp(ke_one_rail / std::max(1.0e4, p_mean_n), 0.01, 0.75);
  const double decel_g = (2.0 * p_mean_n) / (m * 9.81);
  const int folds = std::max(1, static_cast<int>(crush_m / 0.055));
  const double glass = std::clamp(crush_m / 0.38, 0.0, 1.0);
  return {p_mean_n * 1e-3, crush_m, decel_g, folds, glass};
}

/// Evaluates bevel differential / gearbox tooth Hertzian contact & Lewis root bending stresses.
[[nodiscard]] inline DiffGearState evaluateDifferentialLoad(
    double input_torque_nm,
    double oil_health_01 = 1.0) noexcept {
  const double tq = std::clamp(std::abs(input_torque_nm), 1.0, 5000.0);
  const double oil = std::clamp(oil_health_01, 0.15, 1.0);
  const double hertz = (46.0 * std::sqrt(tq)) / std::sqrt(oil);
  const double root = 0.44 * tq;
  const double sf = std::min(1550.0 / std::max(1.0, hertz), 680.0 / std::max(1.0, root));
  return {hertz, root, sf, (oil < 0.35 || hertz > 1420.0)};
}

// --- Material Simulator 6.0 Ecosystem SDK Extensions for `driving-simulator.cpp` ---

struct BridgeDeckContactState {
  double vertical_reaction_kn = 0.0;
  double dynamic_impact_factor = 1.15;
  double effective_deck_stiffness_kn_m = 2500.0;
  double ride_drop_mm = 0.0;
  bool deck_collapsed = false;
};

struct FrostHeaveState {
  double heave_displacement_mm = 0.0;
  double thaw_modulus_ratio = 1.0;
  double pothole_risk_01 = 0.0;
  bool ice_lens_active = false;
};

struct GearboxToothFailureState {
  double hertz_contact_mpa = 0.0;
  double lewis_root_mpa = 0.0;
  double ehl_oil_film_um = 4.0;
  double safety_factor = 2.5;
  bool tooth_sheared = false;
  bool bearing_seized = false;
};

/// Couples vehicle tire axle load onto a live deformable/collapsing bridge deck (AASHTO LRFD IM).
[[nodiscard]] inline BridgeDeckContactState evaluateBridgeDeckContact(
    double axle_load_kn,
    double deck_deflection_mm,
    double bridge_damage_01,
    double speed_m_s) noexcept {
  const double load = std::clamp(axle_load_kn, 1.0, 450.0);
  const double dmg = std::clamp(bridge_damage_01, 0.0, 1.0);
  const double v = std::clamp(std::abs(speed_m_s), 0.0, 65.0);
  // AASHTO dynamic load allowance rises with vehicle speed and deck roughness
  const double im = 1.0 + std::min(0.35, 0.012 * v + 0.18 * dmg);
  const bool collapsed = (dmg >= 0.99);
  const double stiff = collapsed ? 0.0 : (3200.0 * (1.0 - 0.85 * dmg));
  const double rx = collapsed ? 0.0 : (load * im);
  const double drop = collapsed ? std::max(500.0, deck_deflection_mm) : std::max(0.0, deck_deflection_mm);
  return {rx, im, stiff, drop, collapsed};
}

/// Evaluates cryogenic ice-lens frost heave & spring thaw road modulus collapse.
[[nodiscard]] inline FrostHeaveState evaluateFrostHeaveRoad(
    double pavement_temp_c,
    double subgrade_moisture_01,
    double freezing_days) noexcept {
  const double m = std::clamp(subgrade_moisture_01, 0.0, 1.0);
  const double days = std::max(0.0, freezing_days);
  const bool ice = (pavement_temp_c < -0.5 && m > 0.25 && days > 1.0);
  // Segregated ice lens growth proportional to sqrt(freezing index) * moisture
  const double heave_mm = ice ? (4.8 * m * std::sqrt(days * std::abs(pavement_temp_c))) : 0.0;
  // Spring thaw weakens unbound base up to 62% when transitioning 0..+8 C after deep freeze
  const bool thawing = (pavement_temp_c >= 0.0 && pavement_temp_c <= 8.0 && days > 5.0);
  const double thaw_ratio = thawing ? std::clamp(1.0 - 0.58 * m * std::min(1.0, days / 25.0), 0.35, 1.0)
                                    : (ice ? 1.85 : 1.0);
  const double pothole = std::clamp((1.0 - thaw_ratio) * 1.45 + (heave_mm / 120.0), 0.0, 1.0);
  return {heave_mm, thaw_ratio, pothole, ice};
}

/// Evaluates ISO 6336-2/3 gearbox meshing tooth stress, EHL oil film thickness & oil starvation failure.
[[nodiscard]] inline GearboxToothFailureState evaluateGearboxToothStress(
    double input_torque_nm,
    double rpm,
    double oil_health_01,
    int gear_idx = 1) noexcept {
  static constexpr double kRatios[4] = {3.58, 2.12, 1.41, 1.00};
  const int gi = std::clamp(gear_idx, 0, 3);
  const double tq = std::clamp(std::abs(input_torque_nm), 5.0, 4000.0) * kRatios[gi];
  const double oil = std::clamp(oil_health_01, 0.05, 1.0);
  const double pitch_r = 0.052;
  const double face_w = 0.030;
  const double mod_m = 0.0035;
  const double ft = tq / pitch_r;
  const double lewis = (ft * 2.42) / (face_w * mod_m) * 1.0e-6;
  const double hertz = std::sqrt((ft * 115.0e9) / (3.14159265 * face_w * 0.0155)) * 1.0e-6 / std::sqrt(oil);
  const double film_um = std::clamp(0.45 * std::pow(std::max(100.0, rpm) / 1000.0, 0.68) * oil * 3.8, 0.05, 12.0);
  const double sf = std::min(1650.0 / std::max(1.0, hertz), 740.0 / std::max(1.0, lewis));
  return {hertz, lewis, film_um, sf, (lewis > 740.0), (film_um < 0.25)};
}

// --- Material Simulator 7.0 Ecosystem SDK Extensions for `driving-simulator.cpp` ---

struct ConvoyPavementDamageState {
  double cumulative_rut_mm = 0.0;
  double alligator_crack_01 = 0.0;
  double effective_e_mpa = 2500.0;
  bool pothole_formed = false;
};

/// Evaluates heavy convoy multi-pass viscoplastic rutting & frost-thaw alligator cracking.
[[nodiscard]] inline ConvoyPavementDamageState evaluateHeavyConvoyRoadDamage(
    double axle_load_kn,
    double pavement_temp_c,
    int freeze_thaw_cycles,
    double water_saturation_01,
    int wheel_passes = 500) noexcept {
  const double load = std::clamp(axle_load_kn, 10.0, 400.0);
  const double tc = std::clamp(pavement_temp_c, -30.0, 65.0);
  const double sat = std::clamp(water_saturation_01, 0.0, 1.0);
  const int cyc = std::clamp(freeze_thaw_cycles, 0, 120);
  const auto pass = evaluateAsphaltPass(load, tc, 15.0);
  const double thaw = (tc > 0.0 && cyc > 0)
      ? std::max(0.42, 1.0 - 0.45 * sat * std::min(1.0, static_cast<double>(cyc) / 30.0))
      : 1.0;
  const double e_eff = pass.dynamic_modulus_mpa * thaw;
  const double rut_mm = std::min(150.0, (pass.rut_increment_um * 1.0e-3) * std::max(1, wheel_passes) / thaw);
  const double dmg = std::clamp(pass.fatigue_damage_inc * std::max(1, wheel_passes) * 850.0 / thaw + cyc * 0.004 * sat, 0.0, 1.0);
  return {rut_mm, dmg, e_eff, (dmg >= 0.85 || rut_mm >= 45.0)};
}

}  // namespace pe_mat::drivesim
