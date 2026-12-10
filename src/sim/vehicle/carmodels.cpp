// SPDX-License-Identifier: AGPL-3.0-only
#include "sim/vehicle/carmodels.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "sim/vehicle/fleet.h"
#include "sim/vehicle/spec.h"

namespace fs {

namespace {

/** an engine as a data sheet gives it: rated power (kW) at its speed, the most torque (N·m) at its speed, the cut-off */
struct Engine {
  double kw = 0;
  double powerRpm = 0;
  double nm = 0;
  double torqueRpm = 0;
  double limiter = 0;
  bool diesel = false;
};

/**
 * A full-throttle curve through the data sheet's two points: the torque rising to its most at `torqueRpm`, falling to
 * the rated power's torque at `powerRpm`, a little less power up to the cut-off, nothing 500 rpm beyond it.  A petrol
 * engine pulls about half its torque at a standstill, a diesel less (its turbo is not yet awake).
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
};

/**
 * The physics of a car of these measures: the driving-school compact's (sim/vehicle/spec.h COMPACT_CAR) where a
 * data sheet says nothing – springs, dampers and anti-roll bars scaled to the load on each axle (the same ride
 * frequencies), inertias to mass and size, brakes to mass and wheel – and the data sheet where it does.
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
  s.muPeak = 1.02;   // (tyres of the 1990s: a little less grip than the compact's)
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
  // --- part G: lane cars, part 2 (BMW, Mercedes, Opel) ---
  return out;
}

}  // namespace

const std::vector<CarModel>& carModels() {
  static const std::vector<CarModel>* all = new std::vector<CarModel>(build());
  return *all;
}

const CarModel* findCarModel(std::string_view id) {
  for (const CarModel& m : carModels())
    if (m.id == id) return &m;
  return nullptr;
}

int carModelIndex(std::string_view id) {
  const std::vector<CarModel>& all = carModels();
  for (size_t i = 0; i < all.size(); i++)
    if (all[i].id == id) return static_cast<int>(i);
  return -1;
}

double carModelPower(const CarModel& m, double asked) {
  return std::find(m.powers.begin(), m.powers.end(), asked) != m.powers.end() ? asked : m.power;
}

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
