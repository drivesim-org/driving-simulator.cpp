// SPDX-License-Identifier: AGPL-3.0-only
/**
 * @file src/sim/vehicle/carmodels.cpp
 * @brief Parametric synthesis of `VehicleSpec` physics sheets from real-world
 *        1990s/2000s car datasheets and static catalog construction.
 */
#include "sim/vehicle/carmodels.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "sim/vehicle/fleet.h"
#include "physics/vehicle/spec.h"

namespace fs {

namespace {

/**
 * Datasheet engine anchor parameters used to synthesize a full-throttle torque curve.
 * Units: `kw` (kW), `powerRpm` / `torqueRpm` / `limiter` (rpm), `nm` (N*m).
 */
struct Engine {
  double kw = 0;
  double powerRpm = 0;
  double nm = 0;
  double torqueRpm = 0;
  double limiter = 0;
  bool diesel = false;
};

/**
 * Synthesizes a piecewise-linear `[rpm, torque (N*m)]` full-throttle curve from
 * two datasheet anchor points (peak torque and rated power).
 *
 * Derived points:
 *  - Torque at rated power: `T(powerRpm) = 1000 * kw / (powerRpm * pi / 30)` (N*m).
 *  - Torque at fuel-cut limiter: `0.93 * 1000 * kw / (limiter * pi / 30)` (N*m),
 *    then drops linearly to `0` at `limiter + 500 rpm`.
 *  - Petrol engines start at `0.50 * nm` at 0 rpm and rise smoothly to `torqueRpm`.
 *  - Turbo-diesels start lower (`0.40 * nm`, pre-boost) and hold a 400 rpm peak
 *    torque plateau `[torqueRpm, torqueRpm + 400]`.
 */
std::vector<std::array<double, 2>> curveOf(const Engine& e) {
  const double atPower = e.kw * 1000 / (e.powerRpm * M_PI / 30);
  const double atCut = 0.93 * e.kw * 1000 / (e.limiter * M_PI / 30);
  const double t = e.nm;
  if (e.diesel)
    return {{0, 0.4 * t}, {800, 0.55 * t}, {1300, 0.8 * t}, {e.torqueRpm, t}, {e.torqueRpm + 400, t}, {e.powerRpm, atPower}, {e.limiter, atCut}, {e.limiter + 500, 0}};
  return {{0, 0.5 * t}, {1000, 0.72 * t}, {2000, 0.86 * t}, {e.torqueRpm, t}, {e.powerRpm, atPower}, {e.limiter, atCut}, {e.limiter + 500, 0}};
}

/** what a model's physics are made of, beyond its measures */
struct Build {
  /** mass with the driver (kg) */
  double mass = 0;
  Engine engine;
  std::vector<double> gears;
  double finalDrive = 0;
  double reverse = 3.6;
  /** turning circle between kerbs (m) */
  double turning = 10.5;
  /** drag area Cd·A (m²) */
  double dragArea = 0.65;
  /** height of the centre of mass, its share on the front axle */
  double cgHeight = 0.54;
  double frontShare = 0.61;
  double steeringRatio = 15.5;
  double travel = 0.24;
  /** the rear wheels are driven (BMW, Mercedes, the Omega) */
  bool rearDrive = false;
  /** peak tyre grip on dry asphalt (default 1.02 for 1990s tyres) */
  double muPeak = 1.02;
  /** mechanical limited-slip differential locking ratio [0..1] */
  double lsdLock = 0.0;
  /** Pacejka shape factor C (default 1.5) */
  double pacejkaC = 1.5;
  /** optional electronic vmax limiter in km/h (0 = unrestricted) */
  double topSpeedKmh = 0.0;
};

/**
 * Derives a complete `VehicleSpec` by combining datasheet specs (`m`, `b`) with
 * physically consistent scaling laws anchored to `COMPACT_CAR`:
 *
 *  - **Principal moments of inertia** (`kg*m^2`): uniform cuboid formula scaled
 *    by `0.81` (`I = 0.81 * m * (p^2 + q^2) / 12`) to account for mass
 *    concentration inside the wheelbase.
 *  - **Wheel rotational inertia** (`kg*m^2`): scales with `R^2 * tyreWidth`
 *    relative to `COMPACT_CAR` (`R = 0.316 m`, `w = 0.205 m`).
 *  - **Suspension springs & dampers**: scaled by per-axle static load ratios
 *    `kf = m * frontShare / (1375 * 0.6)` and `kr = m * (1 - frontShare) / (1375 * 0.4)`
 *    so ride natural frequencies (~1.35 Hz front / ~1.5 Hz rear) and damping ratios
 *    (~0.33) stay consistent across vehicle weights.
 *  - **Anti-roll bars**: scaled linearly with total mass (`mass / 1375`).
 *  - **Engine friction & flywheel inertia**: scaled by `k = max(0.5, nm / 250)`,
 *    with a `1.4x` heavier flywheel multiplier for diesel engines.
 *  - **Braking torques**: scaled by `(mass / mass_ref) * (wheelRadius / R_ref)` to
 *    maintain equivalent peak linear deceleration in `m/s^2`.
 *  - **Max steering angle**: inverted from kerb-to-kerb turning circle diameter `D`:
 *    `maxWheelAngle = asin(min(0.95, wheelbase / (D/2 - 0.1)))` (rad).
 *  - **Body shell contact points**: 8-corner hull built with `fleet_detail::corners()`
 *    in model-origin coordinates (`front = -(wheelbase/2 + frontOverhang)`).
 *  - **Diesel automatic profile**: populates lower-RPM shift points and stiffer
 *    torque converter (`0.0042 N*m/(rad/s)^2`) whenever `b.engine.diesel` is true.
 */
VehicleSpec specOf(const std::string& name, const CarModel& m, const Build& b) {
  const VehicleSpec& c = COMPACT_CAR;
  VehicleSpec s = c;
  s.name = name;
  s.mass = b.mass;
  // (the compact's inertias are 0.81 of a uniform box's: the same share for every car)
  const auto box = [&b](double p, double q) { return std::round(0.81 * b.mass * (p * p + q * q) / 12); };
  s.inertia = {box(m.length, m.height), box(m.length, m.width), box(m.width, m.height)};
  s.wheelbase = m.wheelbase;
  s.track = m.track;
  s.cgHeight = b.cgHeight;
  s.cgToFront = std::round(m.wheelbase * (1 - b.frontShare) * 1000) / 1000;
  s.wheelRadius = m.wheelRadius;
  s.wheelInertia = std::round(c.wheelInertia * std::pow(m.wheelRadius / c.wheelRadius, 2) * (m.tyreWidth / 0.205) * 100) / 100;
  const double kf = b.mass * b.frontShare / (1375 * 0.6);
  const double kr = b.mass * (1 - b.frontShare) / (1375 * 0.4);
  s.springRate = {std::round(c.springRate[0] * kf), std::round(c.springRate[1] * kr)};
  s.damperBump = {std::round(c.damperBump[0] * kf), std::round(c.damperBump[1] * kr)};
  s.damperRebound = {std::round(c.damperRebound[0] * kf), std::round(c.damperRebound[1] * kr)};
  s.antiRoll = {std::round(c.antiRoll[0] * b.mass / 1375), std::round(c.antiRoll[1] * b.mass / 1375)};
  s.travel = b.travel;
  s.muPeak = b.muPeak;   // (tyres of the 1990s: a little less grip than the compact's)
  s.pacejkaC = b.pacejkaC;
  s.lsdLock = b.lsdLock;
  s.topSpeedKmh = b.topSpeedKmh;
  s.torqueCurve = curveOf(b.engine);
  s.idleRpm = b.engine.diesel ? 850 : 800;
  s.limiterRpm = b.engine.limiter;
  s.stallRpm = 400;
  // a smaller engine: less friction and a lighter flywheel inside it (or they would eat its torque)
  const double k = std::max(0.5, b.engine.nm / 250);
  s.engineFriction = {std::round(c.engineFriction[0] * k * 10) / 10, c.engineFriction[1] * k};
  s.engineInertia = std::round(c.engineInertia * std::max(0.6, k) * (b.engine.diesel ? 1.4 : 1) * 1000) / 1000;
  s.transmission = "manual";
  s.gearRatios = b.gears;
  s.reverseRatio = b.reverse;
  s.finalDrive = b.finalDrive;
  s.clutchTorque = std::round(std::max(260.0, b.engine.nm * 1.8));
  s.drivelineEfficiency = 0.92;
  s.brakeTorque = std::round(c.brakeTorque * (b.mass / c.mass) * (m.wheelRadius / c.wheelRadius) / 10) * 10;
  s.handbrakeTorque = std::round(c.handbrakeTorque * (b.mass / c.mass) * (m.wheelRadius / c.wheelRadius) / 10) * 10;
  s.abs = true;
  s.steeringRatio = b.steeringRatio;
  // the turning circle between kerbs: the outer front wheel's path, its radius about wheelbase / sin(angle)
  s.maxWheelAngle = std::round(std::asin(std::min(0.95, m.wheelbase / (b.turning / 2 - 0.1))) * 1000) / 1000;
  s.dragArea = b.dragArea;
  s.rearDrive = b.rearDrive;
  s.length = m.length;
  s.width = m.width;
  const double front = -(m.wheelbase / 2 + m.frontOverhang);
  s.bodyPoints = fleet_detail::corners(m.width / 2 - 0.03, 0.3, m.height, front, front + m.length);
  if (b.engine.diesel)
    s.auto_ = VehicleSpec::Auto{.up = {1600, 3700}, .down = {1050, 2000}, .kickdownRpm = 3300, .lockOmega = 110, .converter = 0.0042};
  return s;
}

/** a model: its measures, then its physics from them */
CarModel model(CarModel m, const std::string& specName, const Build& b) {
  m.spec = specOf(specName, m, b);
  return m;
}

// five-speed gearboxes of the time (ratios as the data sheets of the engines named give them, rounded)
const std::vector<double> VW_02K = {3.455, 2.095, 1.387, 1.026, 0.813};
const std::vector<double> VW_SMALL = {3.455, 1.944, 1.286, 0.969, 0.757};

/**
 * Populates the static late-1990s/early-2000s catalog (VW, Audi, BMW, Mercedes-Benz,
 * Opel, plus the 3.5 t Kastenwagen panel van). Invoked once on first `carModels()` call.
 */
std::vector<CarModel> build() {
  std::vector<CarModel> out;
  // ---- part F: Volkswagen and Audi (2.6.x lane cars, part 1) -------------------------------------------------
  // VW Golf IV (1J), five doors: 4149 × 1735 × 1444 mm, wheelbase 2511, tracks 1513 / 1494, 195/65 R15;
  // 1.6 l 74 kW (100 PS) at 5600, 145 N·m at 3800; 1205 kg; 188 km/h; turning circle 10.9 m; cw 0.31
  out.push_back(model({.id = "golf4", .name = "VW Golf IV", .years = "1997–2003", .tail = 0, .length = 4.149, .width = 1.735, .height = 1.444, .wheelbase = 2.511,
                       .track = 1.503, .wheelRadius = 0.317, .tyreWidth = 0.195, .frontOverhang = 0.86, .spec = {}, .powers = {75, 100, 115, 150}, .power = 100, .traffic = 3},
                      "VW Golf IV 1.6, 5-Gang",
                      {.mass = 1280, .engine = {.kw = 74, .powerRpm = 5600, .nm = 145, .torqueRpm = 3800, .limiter = 6300}, .gears = VW_02K, .finalDrive = 4.24,
                       .turning = 10.9, .dragArea = 0.66, .cgHeight = 0.54, .frontShare = 0.61, .steeringRatio = 16.6}));
  // VW Golf IV Variant (1J5, 1999): 4397 × 1735 × 1485 mm, wheelbase 2511; 1270 kg
  out.push_back(model({.id = "golf4v", .name = "VW Golf IV Variant", .years = "1999–2006", .tail = 1, .length = 4.397, .width = 1.735, .height = 1.485,
                       .wheelbase = 2.511, .track = 1.503, .wheelRadius = 0.317, .tyreWidth = 0.195, .frontOverhang = 0.86, .spec = {}, .powers = {75, 100, 115, 150},
                       .power = 100, .traffic = 1.5},
                      "VW Golf IV Variant 1.6, 5-Gang",
                      {.mass = 1345, .engine = {.kw = 74, .powerRpm = 5600, .nm = 145, .torqueRpm = 3800, .limiter = 6300}, .gears = VW_02K, .finalDrive = 4.24,
                       .turning = 10.9, .dragArea = 0.69, .cgHeight = 0.55, .frontShare = 0.59, .steeringRatio = 16.6}));
  // VW Bora (1J2): 4376 × 1735 × 1446 mm, wheelbase 2513; 1.6 l 74 kW; 1230 kg; 192 km/h; cw 0.30
  out.push_back(model({.id = "bora", .name = "VW Bora", .years = "1998–2005", .tail = 2, .length = 4.376, .width = 1.735, .height = 1.446, .wheelbase = 2.513,
                       .track = 1.503, .wheelRadius = 0.317, .tyreWidth = 0.195, .frontOverhang = 0.86, .spec = {}, .powers = {100, 115, 150, 170}, .power = 100, .traffic = 1},
                      "VW Bora 1.6, 5-Gang",
                      {.mass = 1305, .engine = {.kw = 74, .powerRpm = 5600, .nm = 145, .torqueRpm = 3800, .limiter = 6300}, .gears = VW_02K, .finalDrive = 4.24,
                       .turning = 10.9, .dragArea = 0.64, .cgHeight = 0.54, .frontShare = 0.6, .steeringRatio = 16.6}));
  // VW Polo III (6N), five doors: 3715 × 1655 × 1420 mm, wheelbase 2407, tracks 1351 / 1384, 155/70 R13 … 165/70 R13;
  // 1.4 l 44 kW (60 PS) at 5200, 116 N·m at 2800; 960 kg; 160 km/h; turning circle 9.8 m; cw 0.33
  out.push_back(model({.id = "polo3", .name = "VW Polo III", .years = "1994–2001", .tail = 0, .length = 3.715, .width = 1.655, .height = 1.42, .wheelbase = 2.407,
                       .track = 1.368, .wheelRadius = 0.281, .tyreWidth = 0.165, .frontOverhang = 0.72, .spec = {}, .powers = {50, 60, 75, 100}, .power = 60, .traffic = 2},
                      "VW Polo III 1.4, 5-Gang",
                      {.mass = 1035, .engine = {.kw = 44, .powerRpm = 5200, .nm = 116, .torqueRpm = 2800, .limiter = 6000}, .gears = VW_SMALL, .finalDrive = 4.06,
                       .turning = 9.8, .dragArea = 0.64, .cgHeight = 0.53, .frontShare = 0.62, .steeringRatio = 17.5}));
  // VW Lupo (6X): 3527 × 1639 × 1457 mm, wheelbase 2323, 155/65 R14; 1.0 l 37 kW (50 PS) at 5000, 86 N·m at 3000;
  // 885 kg; 152 km/h; turning circle 9.6 m; cw 0.32
  out.push_back(model({.id = "lupo", .name = "VW Lupo", .years = "1998–2005", .tail = 0, .length = 3.527, .width = 1.639, .height = 1.457, .wheelbase = 2.323,
                       .track = 1.42, .wheelRadius = 0.279, .tyreWidth = 0.155, .frontOverhang = 0.70, .spec = {}, .powers = {50, 60, 75, 100}, .power = 50, .traffic = 1},
                      "VW Lupo 1.0, 5-Gang",
                      {.mass = 960, .engine = {.kw = 37, .powerRpm = 5000, .nm = 86, .torqueRpm = 3000, .limiter = 6000}, .gears = VW_SMALL, .finalDrive = 4.53,
                       .turning = 9.6, .dragArea = 0.63, .cgHeight = 0.54, .frontShare = 0.62, .steeringRatio = 17.5}));
  // VW T4 (70, facelift 1996 with the long nose), short wheelbase: 4789 × 1840 × 1940 mm, wheelbase 2920, tracks 1589,
  // 205/65 R15; 2.5 l TDI 75 kW (102 PS) at 3500, 250 N·m at 1900; 1900 kg; 158 km/h; turning circle 11.7 m
  out.push_back(model({.id = "t4", .name = "VW T4", .years = "1996–2003", .tail = 1, .length = 4.789, .width = 1.84, .height = 1.94, .wheelbase = 2.92,
                       .track = 1.589, .wheelRadius = 0.324, .tyreWidth = 0.205, .frontOverhang = 0.97, .spec = {}, .powers = {68, 88, 102, 150}, .power = 102, .traffic = 1},
                      "VW T4 2.5 TDI, 5-Gang",
                      {.mass = 1975, .engine = {.kw = 75, .powerRpm = 3500, .nm = 250, .torqueRpm = 1900, .limiter = 4500, .diesel = true},
                       .gears = {4.11, 2.12, 1.36, 0.97, 0.76}, .finalDrive = 3.56, .reverse = 4.0, .turning = 11.7, .dragArea = 1.15, .cgHeight = 0.78,
                       .frontShare = 0.55, .steeringRatio = 18.5, .travel = 0.26}));
  // 3.0.0: High-roof 3.5t Kastenwagen panel van (sliding side door, dual rear doors, standable cargo bay)
  out.push_back(model({.id = "kastenwagen", .name = "Kastenwagen 3.5t", .years = "1998–2006", .tail = 1, .length = 5.35, .width = 2.02, .height = 2.48, .wheelbase = 3.30,
                       .track = 1.70, .wheelRadius = 0.355, .tyreWidth = 0.225, .frontOverhang = 0.96, .spec = {}, .powers = {102, 130, 150, 174}, .power = 130, .traffic = 1.2},
                      "Kastenwagen 2.5 TDI, 5-Gang",
                      {.mass = 2040, .engine = {.kw = 96, .powerRpm = 3600, .nm = 300, .torqueRpm = 1900, .limiter = 4600, .diesel = true},
                       .gears = {4.20, 2.24, 1.42, 1.00, 0.78}, .finalDrive = 3.72, .reverse = 4.1, .turning = 12.6, .dragArea = 1.55, .cgHeight = 0.92,
                       .frontShare = 0.53, .steeringRatio = 19.0, .travel = 0.27, .rearDrive = true}));
  // VW Sharan I (7M), original shape: 4620 × 1810 × 1732 mm, wheelbase 2835, tracks 1536 / 1546, 195/60 R15 … 205/60 R15;
  // 2.0 l 85 kW (115 PS) at 5400, 170 N·m at 2600; 1620 kg; 180 km/h; turning circle 11.9 m; cw 0.33
  out.push_back(model({.id = "sharan", .name = "VW Sharan", .years = "1995–2000", .tail = 1, .length = 4.62, .width = 1.81, .height = 1.732, .wheelbase = 2.835,
                       .track = 1.541, .wheelRadius = 0.31, .tyreWidth = 0.205, .frontOverhang = 0.92, .spec = {}, .powers = {90, 110, 115, 150, 174}, .power = 115, .traffic = 1},
                      "VW Sharan 2.0, 5-Gang",
                      {.mass = 1695, .engine = {.kw = 85, .powerRpm = 5400, .nm = 170, .torqueRpm = 2600, .limiter = 6200}, .gears = {3.78, 2.12, 1.36, 1.03, 0.84},
                       .finalDrive = 4.24, .turning = 11.9, .dragArea = 0.86, .cgHeight = 0.66, .frontShare = 0.58, .steeringRatio = 17, .travel = 0.25}));
  // Audi A3 (8L), five doors (1999): 4152 × 1735 × 1423 mm, wheelbase 2513; 1.6 l 74 kW (101 PS) at 5600, 145 N·m at 3800;
  // 1160 kg; 192 km/h; turning circle 10.7 m; cw 0.31
  out.push_back(model({.id = "a3", .name = "Audi A3", .years = "1996–2000", .tail = 0, .length = 4.152, .width = 1.735, .height = 1.423, .wheelbase = 2.513,
                       .track = 1.503, .wheelRadius = 0.316, .tyreWidth = 0.205, .frontOverhang = 0.85, .spec = {}, .powers = {101, 125, 150, 180}, .power = 101, .traffic = 1.5},
                      "Audi A3 1.6, 5-Gang",
                      {.mass = 1235, .engine = {.kw = 74, .powerRpm = 5600, .nm = 145, .torqueRpm = 3800, .limiter = 6300}, .gears = VW_02K, .finalDrive = 4.24,
                       .turning = 10.7, .dragArea = 0.65, .cgHeight = 0.53, .frontShare = 0.61, .steeringRatio = 16.1}));
  // Audi A4 (B5) saloon: 4479 × 1733 × 1415 mm, wheelbase 2617, tracks 1497 / 1486, 195/65 R15; 1.8 l 92 kW (125 PS) at
  // 5800, 173 N·m at 3950; 1285 kg; 205 km/h; turning circle 11.1 m; cw 0.29
  out.push_back(model({.id = "a4", .name = "Audi A4", .years = "1994–2000", .tail = 2, .length = 4.479, .width = 1.733, .height = 1.415, .wheelbase = 2.617,
                       .track = 1.492, .wheelRadius = 0.317, .tyreWidth = 0.195, .frontOverhang = 0.92, .spec = {}, .powers = {101, 125, 150, 193}, .power = 125, .traffic = 2},
                      "Audi A4 1.8, 5-Gang",
                      {.mass = 1360, .engine = {.kw = 92, .powerRpm = 5800, .nm = 173, .torqueRpm = 3950, .limiter = 6500},
                       .gears = {3.665, 2.105, 1.428, 1.093, 0.885}, .finalDrive = 3.7, .turning = 11.1, .dragArea = 0.6, .cgHeight = 0.53, .frontShare = 0.6,
                       .steeringRatio = 15.4}));
  // Audi A4 Avant (B5, 1996): 4488 × 1733 × 1430 mm; 1340 kg
  out.push_back(model({.id = "a4avant", .name = "Audi A4 Avant", .years = "1996–2001", .tail = 1, .length = 4.488, .width = 1.733, .height = 1.43,
                       .wheelbase = 2.617, .track = 1.492, .wheelRadius = 0.317, .tyreWidth = 0.195, .frontOverhang = 0.92, .spec = {}, .powers = {101, 125, 150, 193},
                       .power = 125, .traffic = 1.5},
                      "Audi A4 Avant 1.8, 5-Gang",
                      {.mass = 1415, .engine = {.kw = 92, .powerRpm = 5800, .nm = 173, .torqueRpm = 3950, .limiter = 6500},
                       .gears = {3.665, 2.105, 1.428, 1.093, 0.885}, .finalDrive = 3.7, .turning = 11.1, .dragArea = 0.64, .cgHeight = 0.54, .frontShare = 0.58,
                       .steeringRatio = 15.4}));
  // ---- part G: BMW, Mercedes-Benz, Opel (2.6.x lane cars, part 2) -----------------------------------------------
  // BMW 5 Series E39 saloon, original shape: 4775 × 1800 × 1435 mm, wheelbase 2830, tracks 1512 / 1526, 225/60 R15;
  // 520i 110 kW (150 PS) at 5900, 190 N·m at 3500; 1475 kg; 220 km/h, 0-100 10.2 s; turning circle 11.4 m; cw 0.27; rear drive
  out.push_back(model({.id = "e39", .name = "BMW E39", .years = "1995–2000", .tail = 2, .length = 4.775, .width = 1.8, .height = 1.435, .wheelbase = 2.83,
                       .track = 1.519, .wheelRadius = 0.326, .tyreWidth = 0.225, .frontOverhang = 0.86, .spec = {}, .powers = {136, 150, 170, 193, 286}, .power = 150, .traffic = 2},
                      "BMW 520i, 5-Gang",
                      {.mass = 1550, .engine = {.kw = 110, .powerRpm = 5900, .nm = 190, .torqueRpm = 3500, .limiter = 6500}, .gears = {4.23, 2.52, 1.66, 1.22, 1.0},
                       .finalDrive = 3.15, .reverse = 4.04, .turning = 11.4, .dragArea = 0.6, .cgHeight = 0.53, .frontShare = 0.52, .steeringRatio = 15.2, .rearDrive = true}));
  // BMW 5 Series E39 Touring (1997): 4805 × 1800 × 1440 mm; 1575 kg
  out.push_back(model({.id = "e39t", .name = "BMW E39 Touring", .years = "1997–2000", .tail = 1, .length = 4.805, .width = 1.8, .height = 1.44, .wheelbase = 2.83,
                       .track = 1.519, .wheelRadius = 0.326, .tyreWidth = 0.225, .frontOverhang = 0.86, .spec = {}, .powers = {136, 150, 170, 193}, .power = 150, .traffic = 1.5},
                      "BMW 520i touring, 5-Gang",
                      {.mass = 1650, .engine = {.kw = 110, .powerRpm = 5900, .nm = 190, .torqueRpm = 3500, .limiter = 6500}, .gears = {4.23, 2.52, 1.66, 1.22, 1.0},
                       .finalDrive = 3.23, .reverse = 4.04, .turning = 11.4, .dragArea = 0.64, .cgHeight = 0.54, .frontShare = 0.5, .steeringRatio = 15.2, .rearDrive = true}));
  // BMW 7 Series E38: 4984 × 1862 × 1435 mm, wheelbase 2930, tracks 1556 / 1571, 235/60 R16; 728i 142 kW (193 PS) at
  // 5300, 280 N·m at 3950; 1735 kg; 227 km/h, 0-100 9.6 s; turning circle 11.9 m; cw 0.30; rear drive
  out.push_back(model({.id = "e38", .name = "BMW E38", .years = "1994–2001", .tail = 2, .length = 4.984, .width = 1.862, .height = 1.435, .wheelbase = 2.93,
                       .track = 1.564, .wheelRadius = 0.344, .tyreWidth = 0.235, .frontOverhang = 0.92, .spec = {}, .powers = {193, 238, 286, 326}, .power = 193, .traffic = 0.6},
                      "BMW 728i, 5-Gang",
                      {.mass = 1810, .engine = {.kw = 142, .powerRpm = 5300, .nm = 280, .torqueRpm = 3950, .limiter = 6300}, .gears = {4.21, 2.49, 1.66, 1.24, 1.0},
                       .finalDrive = 2.93, .reverse = 3.85, .turning = 11.9, .dragArea = 0.67, .cgHeight = 0.55, .frontShare = 0.52, .steeringRatio = 15.5, .rearDrive = true}));
  // Mercedes-Benz C-Class W202 saloon: 4487 × 1720 × 1427 mm, wheelbase 2690, tracks 1505 / 1476, 195/65 R15; C 180
  // 90 kW (122 PS) at 5500, 170 N·m at 4200; 1300 kg; 200 km/h, 0-100 11.0 s; turning circle 10.8 m; cw 0.30; rear drive
  out.push_back(model({.id = "w202", .name = "Mercedes-Benz W202", .years = "1993–2000", .tail = 2, .length = 4.487, .width = 1.72, .height = 1.427, .wheelbase = 2.69,
                       .track = 1.49, .wheelRadius = 0.317, .tyreWidth = 0.195, .frontOverhang = 0.79, .spec = {}, .powers = {95, 122, 136, 150, 193}, .power = 122, .traffic = 2},
                      "Mercedes-Benz C 180, 5-Gang",
                      {.mass = 1375, .engine = {.kw = 90, .powerRpm = 5500, .nm = 170, .torqueRpm = 4200, .limiter = 6300}, .gears = {3.91, 2.17, 1.37, 1.0, 0.81},
                       .finalDrive = 3.46, .reverse = 3.6, .turning = 10.8, .dragArea = 0.61, .cgHeight = 0.54, .frontShare = 0.53, .steeringRatio = 15.5, .rearDrive = true}));
  // Mercedes-Benz E-Class W210 saloon, original shape: 4795 × 1799 × 1433 mm, wheelbase 2833, tracks 1525 / 1517,
  // 195/65 R15; E 200 100 kW (136 PS) at 5500, 190 N·m at 3700; 1390 kg; 206 km/h, 0-100 11.4 s; turning circle 11.4 m; cw 0.27
  out.push_back(model({.id = "w210", .name = "Mercedes-Benz W210", .years = "1995–1999", .tail = 2, .length = 4.795, .width = 1.799, .height = 1.433, .wheelbase = 2.833,
                       .track = 1.521, .wheelRadius = 0.317, .tyreWidth = 0.195, .frontOverhang = 0.86, .spec = {}, .powers = {95, 136, 150, 204, 224}, .power = 136, .traffic = 2},
                      "Mercedes-Benz E 200, 5-Gang",
                      {.mass = 1465, .engine = {.kw = 100, .powerRpm = 5500, .nm = 190, .torqueRpm = 3700, .limiter = 6300}, .gears = {3.91, 2.17, 1.37, 1.0, 0.81},
                       .finalDrive = 3.46, .reverse = 3.6, .turning = 11.4, .dragArea = 0.58, .cgHeight = 0.54, .frontShare = 0.53, .steeringRatio = 15.5, .rearDrive = true}));
  // Mercedes-Benz S-Class W140 (to the 1998 end of the series): 5113 × 1886 × 1486 mm, wheelbase 3040, tracks 1602 / 1574,
  // 235/60 R16; S 320 170 kW (231 PS) at 5600, 315 N·m at 3750; 1890 kg; 230 km/h, 0-100 9.4 s; turning circle 12.1 m; cw 0.31
  out.push_back(model({.id = "w140", .name = "Mercedes-Benz W140", .years = "1991–1998", .tail = 2, .length = 5.113, .width = 1.886, .height = 1.486, .wheelbase = 3.04,
                       .track = 1.588, .wheelRadius = 0.344, .tyreWidth = 0.235, .frontOverhang = 0.92, .spec = {}, .powers = {231, 279, 320, 408}, .power = 231, .traffic = 0.6},
                      "Mercedes-Benz S 320, 5-Gang",
                      {.mass = 1965, .engine = {.kw = 170, .powerRpm = 5600, .nm = 315, .torqueRpm = 3750, .limiter = 6300}, .gears = {3.95, 2.42, 1.49, 1.0, 0.83},
                       .finalDrive = 2.65, .reverse = 3.15, .turning = 12.1, .dragArea = 0.72, .cgHeight = 0.57, .frontShare = 0.53, .steeringRatio = 15, .rearDrive = true}));
  // Opel Astra G, five doors, original shape: 4110 × 1709 × 1425 mm, wheelbase 2606, tracks 1488 / 1471, 185/65 R15;
  // 1.6 16V 74 kW (101 PS) at 6000, 150 N·m at 3600; 1170 kg; 188 km/h, 0-100 11.5 s; turning circle 10.6 m; cw 0.29
  out.push_back(model({.id = "astrag", .name = "Opel Astra G", .years = "1998–2004", .tail = 0, .length = 4.11, .width = 1.709, .height = 1.425, .wheelbase = 2.606,
                       .track = 1.48, .wheelRadius = 0.311, .tyreWidth = 0.185, .frontOverhang = 0.84, .spec = {}, .powers = {75, 90, 101, 125, 136}, .power = 101, .traffic = 2.5},
                      "Opel Astra 1.6 16V, 5-Gang",
                      {.mass = 1245, .engine = {.kw = 74, .powerRpm = 6000, .nm = 150, .torqueRpm = 3600, .limiter = 6500}, .gears = {3.73, 2.14, 1.41, 1.12, 0.89},
                       .finalDrive = 3.94, .turning = 10.6, .dragArea = 0.61, .cgHeight = 0.53, .frontShare = 0.61, .steeringRatio = 16}));
  // Opel Astra G Caravan (1998): 4288 × 1709 × 1510 mm (roof rails); 1220 kg
  out.push_back(model({.id = "astragc", .name = "Opel Astra G Caravan", .years = "1998–2004", .tail = 1, .length = 4.288, .width = 1.709, .height = 1.5, .wheelbase = 2.606,
                       .track = 1.48, .wheelRadius = 0.311, .tyreWidth = 0.185, .frontOverhang = 0.84, .spec = {}, .powers = {75, 90, 101, 125, 136}, .power = 101, .traffic = 1.5},
                      "Opel Astra Caravan 1.6 16V, 5-Gang",
                      {.mass = 1295, .engine = {.kw = 74, .powerRpm = 6000, .nm = 150, .torqueRpm = 3600, .limiter = 6500}, .gears = {3.73, 2.14, 1.41, 1.12, 0.89},
                       .finalDrive = 3.94, .turning = 10.6, .dragArea = 0.64, .cgHeight = 0.54, .frontShare = 0.59, .steeringRatio = 16}));
  // Opel Zafira A, original shape: 4317 × 1742 × 1634 mm, wheelbase 2694, tracks 1470 / 1487, 195/65 R15; 1.8 16V 85 kW
  // (116 PS) at 5400, 170 N·m at 3600; 1390 kg; 180 km/h, 0-100 12.5 s; turning circle 11.0 m; cw 0.34
  out.push_back(model({.id = "zafira", .name = "Opel Zafira", .years = "1999–2005", .tail = 1, .length = 4.317, .width = 1.742, .height = 1.634, .wheelbase = 2.694,
                       .track = 1.478, .wheelRadius = 0.317, .tyreWidth = 0.195, .frontOverhang = 0.86, .spec = {}, .powers = {101, 116, 141, 147}, .power = 116, .traffic = 1.2},
                      "Opel Zafira 1.8 16V, 5-Gang",
                      {.mass = 1465, .engine = {.kw = 85, .powerRpm = 5400, .nm = 170, .torqueRpm = 3600, .limiter = 6300}, .gears = {3.58, 2.02, 1.35, 1.03, 0.81},
                       .finalDrive = 4.19, .turning = 11.0, .dragArea = 0.83, .cgHeight = 0.62, .frontShare = 0.6, .steeringRatio = 16, .travel = 0.25}));
  // Opel Vectra B saloon: 4477 × 1707 × 1425 mm, wheelbase 2637, tracks 1464 / 1450, 195/65 R15; 1.8 16V 85 kW (116 PS)
  // at 5400, 170 N·m at 3600; 1265 kg; 200 km/h, 0-100 11.0 s; turning circle 10.9 m; cw 0.28
  out.push_back(model({.id = "vectrab", .name = "Opel Vectra B", .years = "1995–2002", .tail = 2, .length = 4.477, .width = 1.707, .height = 1.425, .wheelbase = 2.637,
                       .track = 1.457, .wheelRadius = 0.317, .tyreWidth = 0.195, .frontOverhang = 0.9, .spec = {}, .powers = {75, 101, 116, 136, 170}, .power = 116, .traffic = 2},
                      "Opel Vectra 1.8 16V, 5-Gang",
                      {.mass = 1340, .engine = {.kw = 85, .powerRpm = 5400, .nm = 170, .torqueRpm = 3600, .limiter = 6300}, .gears = {3.58, 2.02, 1.35, 1.03, 0.81},
                       .finalDrive = 3.94, .turning = 10.9, .dragArea = 0.58, .cgHeight = 0.53, .frontShare = 0.61, .steeringRatio = 16}));
  // Opel Corsa B, five doors: 3729 × 1608 × 1420 mm, wheelbase 2443, tracks 1385 / 1375, 155/80 R13 … 165/70 R13;
  // 1.4 44 kW (60 PS) at 5200, 103 N·m at 2800; 860 kg; 158 km/h, 0-100 14.0 s; turning circle 9.8 m; cw 0.35
  out.push_back(model({.id = "corsab", .name = "Opel Corsa B", .years = "1993–2000", .tail = 0, .length = 3.729, .width = 1.608, .height = 1.42, .wheelbase = 2.443,
                       .track = 1.38, .wheelRadius = 0.281, .tyreWidth = 0.165, .frontOverhang = 0.72, .spec = {}, .powers = {45, 60, 90, 106}, .power = 60, .traffic = 2},
                      "Opel Corsa 1.4, 5-Gang",
                      {.mass = 935, .engine = {.kw = 44, .powerRpm = 5200, .nm = 103, .torqueRpm = 2800, .limiter = 6200}, .gears = {3.73, 2.14, 1.41, 1.12, 0.89},
                       .finalDrive = 3.94, .turning = 9.8, .dragArea = 0.66, .cgHeight = 0.53, .frontShare = 0.62, .steeringRatio = 17.5}));
  // Opel Omega B saloon: 4788 × 1786 × 1455 mm, wheelbase 2730, tracks 1517 / 1535, 205/65 R15; 2.0 16V 100 kW (136 PS)
  // at 5600, 185 N·m at 4000; 1455 kg; 212 km/h, 0-100 10.9 s; turning circle 10.9 m; cw 0.28; rear drive
  out.push_back(model({.id = "omegab", .name = "Opel Omega B", .years = "1994–2003", .tail = 2, .length = 4.788, .width = 1.786, .height = 1.455, .wheelbase = 2.73,
                       .track = 1.526, .wheelRadius = 0.324, .tyreWidth = 0.205, .frontOverhang = 0.93, .spec = {}, .powers = {116, 136, 170, 211}, .power = 136, .traffic = 1},
                      "Opel Omega 2.0 16V, 5-Gang",
                      {.mass = 1530, .engine = {.kw = 100, .powerRpm = 5600, .nm = 185, .torqueRpm = 4000, .limiter = 6300}, .gears = {3.97, 2.34, 1.46, 1.0, 0.8},
                       .finalDrive = 3.9, .turning = 10.9, .dragArea = 0.6, .cgHeight = 0.54, .frontShare = 0.52, .steeringRatio = 15.5, .rearDrive = true}));
  // Opel Omega B Caravan: 4819 × 1786 × 1545 mm (roof rails); 1530 kg
  out.push_back(model({.id = "omegabc", .name = "Opel Omega B Caravan", .years = "1994–2003", .tail = 1, .length = 4.819, .width = 1.786, .height = 1.5, .wheelbase = 2.73,
                       .track = 1.526, .wheelRadius = 0.324, .tyreWidth = 0.205, .frontOverhang = 0.93, .spec = {}, .powers = {116, 136, 170, 211}, .power = 136, .traffic = 1},
                      "Opel Omega Caravan 2.0 16V, 5-Gang",
                      {.mass = 1605, .engine = {.kw = 100, .powerRpm = 5600, .nm = 185, .torqueRpm = 4000, .limiter = 6300}, .gears = {3.97, 2.34, 1.46, 1.0, 0.8},
                       .finalDrive = 3.9, .turning = 10.9, .dragArea = 0.64, .cgHeight = 0.55, .frontShare = 0.5, .steeringRatio = 15.5, .rearDrive = true}));
  // ---- 2.7.0: VW Passat B5 (3B) and Passat B5 GP (3BG) ----
  // VW Passat B5 (3B) saloon: 4675 × 1740 × 1459 mm, wheelbase 2703, tracks 1515 / 1515, 195/65 R15;
  // 1.9 TDI (AFN) 81 kW (110 PS) at 4150, 235 N·m at 1900; 1350 kg; 196 km/h, 0-100 11.3 s; turning circle 11.4 m; cw 0.28
  out.push_back(model({.id = "passat3b", .name = "VW Passat B5 (3B)", .years = "1996–2000", .tail = 2, .length = 4.675, .width = 1.74, .height = 1.459, .wheelbase = 2.703,
                       .track = 1.515, .wheelRadius = 0.317, .tyreWidth = 0.195, .frontOverhang = 0.93, .spec = {}, .powers = {90, 101, 110, 125, 150}, .power = 110, .traffic = 2.0},
                      "VW Passat B5 1.9 TDI, 5-Gang",
                      {.mass = 1425, .engine = {.kw = 81, .powerRpm = 4150, .nm = 235, .torqueRpm = 1900, .limiter = 4700, .diesel = true},
                       .gears = {3.778, 2.176, 1.36, 0.969, 0.756}, .finalDrive = 3.7, .turning = 11.4, .dragArea = 0.59, .cgHeight = 0.54, .frontShare = 0.61, .steeringRatio = 15.8}));
  // VW Passat B5 GP (3BG) saloon (10/2000 facelift): 4703 × 1746 × 1462 mm, wheelbase 2703, tracks 1515 / 1515, 195/65 R15;
  // 1.9 TDI PD (AVF) 96 kW (130 PS) at 4000, 310 N·m at 1900; 1415 kg; 208 km/h, 0-100 9.9 s; turning circle 11.4 m; cw 0.28
  out.push_back(model({.id = "passat3bg", .name = "VW Passat B5 GP (3BG)", .years = "2000–2005", .tail = 2, .length = 4.703, .width = 1.746, .height = 1.462, .wheelbase = 2.703,
                       .track = 1.515, .wheelRadius = 0.317, .tyreWidth = 0.195, .frontOverhang = 0.94, .spec = {}, .powers = {101, 115, 130, 150, 193}, .power = 130, .traffic = 2.5},
                      "VW Passat B5 GP 1.9 TDI, 6-Gang",
                      {.mass = 1490, .engine = {.kw = 96, .powerRpm = 4000, .nm = 310, .torqueRpm = 1900, .limiter = 4700, .diesel = true},
                       .gears = {3.778, 2.176, 1.429, 1.029, 0.838, 0.684}, .finalDrive = 3.444, .turning = 11.4, .dragArea = 0.60, .cgHeight = 0.54, .frontShare = 0.61, .steeringRatio = 15.6}));
  // BMW M5 (E39, 1998-2003): 4784 × 1800 × 1432 mm, wheelbase 2830, tracks 1519 / 1526, 245/40 R18 / 275/35 R18;
  // S62 4.9 l V8 294 kW (400 PS) at 6600, 500 N·m at 3800, limiter 7000; 1795 kg; 250 km/h limited, 0-100 5.3 s; turning circle 11.4 m; rear drive, LSD
  out.push_back(model({.id = "e39m5", .name = "BMW E39 M5 (400 PS)", .years = "1998–2003", .tail = 2, .length = 4.784, .width = 1.800, .height = 1.432, .wheelbase = 2.830,
                       .track = 1.523, .wheelRadius = 0.330, .tyreWidth = 0.255, .frontOverhang = 0.86, .spec = {}, .powers = {400}, .power = 400, .traffic = 0},
                      "BMW M5 (E39), 6-Gang",
                      {.mass = 1795, .engine = {.kw = 294, .powerRpm = 6600, .nm = 500, .torqueRpm = 3800, .limiter = 7000},
                       .gears = {4.23, 2.53, 1.67, 1.23, 1.00, 0.83}, .finalDrive = 3.15, .reverse = 3.60, .turning = 11.4, .dragArea = 0.62,
                       .cgHeight = 0.52, .frontShare = 0.52, .steeringRatio = 15.2, .travel = 0.22, .rearDrive = true, .muPeak = 1.04, .lsdLock = 0.75,
                       .pacejkaC = 1.42, .topSpeedKmh = 250.0}));
  return out;
}

}  // namespace

/**
 * Returns the process-lifetime singleton vector of `CarModel` entries.
 * Intentionally heap-allocated without destruction to avoid static-deinitialization
 * ordering hazards during shutdown.
 */
const std::vector<CarModel>& carModels() {
  static const std::vector<CarModel>* all = new std::vector<CarModel>(build());
  return *all;
}

/** Linear lookup by exact ASCII model id; returns `nullptr` if unknown. */
const CarModel* findCarModel(std::string_view id) {
  for (const CarModel& m : carModels())
    if (m.id == id) return &m;
  return nullptr;
}

/** Returns the catalog index of `id` (matching traffic style offset), or `-1`. */
int carModelIndex(std::string_view id) {
  const std::vector<CarModel>& all = carModels();
  for (size_t i = 0; i < all.size(); i++)
    if (all[i].id == id) return static_cast<int>(i);
  return -1;
}

/** Returns `asked` if offered in `m.powers`, otherwise the model's default `m.power`. */
double carModelPower(const CarModel& m, double asked) {
  return std::find(m.powers.begin(), m.powers.end(), asked) != m.powers.end() ? asked : m.power;
}

/**
 * Builds a complete `VehicleSpec` for `m` at the chosen `transmission` mode
 * (`"manual"`, `"assist"`, `"automatic"`) and `power` (PS).
 *
 * Delegates torque/clutch/converter scaling to `atPower()`, then applies
 * `"assist"` (enables `autoClutch`) or `"automatic"` (switches to torque-converter
 * transmission with `drivelineEfficiency = 0.87`).
 */
VehicleSpec carModelSpec(const CarModel& m, const std::string& transmission, double power) {
  VehicleSpec s = atPower(m.spec, carModelPower(m, power));
  if (transmission == "assist") {
    s.name += ", Kupplungshilfe";
    s.autoClutch = true;
  } else if (transmission == "automatic") {
    // (the automatic of the time: the same ratios behind a torque converter, which costs a little more)
    s.name += ", Automatik";
    s.transmission = "automatic";
    s.drivelineEfficiency = 0.87;
  }
  return s;
}

}  // namespace fs
