// SPDX-License-Identifier: AGPL-3.0-only
#include "sim/vehicle/tuning.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace fs {

namespace {

bool hasOne(const std::vector<std::string>& list, const std::string& v) {
  return std::find(list.begin(), list.end(), v) != list.end();
}

}  // namespace

const std::vector<std::string>& tuningEngines() {
  static const auto* v = new std::vector<std::string>{"stock", "w8_40", "stage1", "stage2", "stage3", "w8_biturbo"};
  return *v;
}

const std::vector<std::string>& tuningSpoilers() {
  static const auto* v = new std::vector<std::string>{"none", "lip", "gt_wing"};
  return *v;
}

const std::vector<std::string>& tuningExhausts() {
  static const auto* v = new std::vector<std::string>{"stock", "big_single", "dual_sport", "quad_w8"};
  return *v;
}

bool TuningSpec::isStock() const {
  return engine == "stock" && spoiler == "none" && !widebody && !lowProfile && !diffuser && exhaust == "stock" &&
         std::abs(rideHeightMm) < 0.5 && !sportBrakes && paint < 0;
}

std::string TuningSpec::serialize() const {
  if (isStock()) return "";
  std::string out;
  const auto put = [&](const char* k, const std::string& v) {
    if (!out.empty()) out.push_back(';');
    out += k;
    out.push_back('=');
    out += v;
  };
  if (engine != "stock" && hasOne(tuningEngines(), engine)) put("eng", engine);
  if (spoiler != "none" && hasOne(tuningSpoilers(), spoiler)) put("sp", spoiler);
  if (widebody) put("wb", "1");
  if (lowProfile) put("lp", "1");
  if (diffuser) put("dif", "1");
  if (exhaust != "stock" && hasOne(tuningExhausts(), exhaust)) put("exh", exhaust);
  if (std::abs(rideHeightMm) >= 0.5) put("rh", std::to_string(static_cast<int>(std::lround(std::clamp(rideHeightMm, -50.0, 30.0)))));
  if (sportBrakes) put("brk", "1");
  if (paint >= 0) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%06x", paint & 0xffffff);
    put("col", buf);
  }
  return out;
}

TuningSpec TuningSpec::parse(const std::string& text) {
  TuningSpec t;
  size_t i = 0;
  while (i < text.size()) {
    size_t semi = text.find(';', i);
    if (semi == std::string::npos) semi = text.size();
    const std::string tok = text.substr(i, semi - i);
    i = semi + 1;
    const size_t eq = tok.find('=');
    if (eq == std::string::npos || eq == 0) continue;
    const std::string k = tok.substr(0, eq);
    const std::string v = tok.substr(eq + 1);
    if (k == "eng" && hasOne(tuningEngines(), v)) t.engine = v;
    else if (k == "sp" && hasOne(tuningSpoilers(), v)) t.spoiler = v;
    else if (k == "wb") t.widebody = (v == "1" || v == "true");
    else if (k == "lp") t.lowProfile = (v == "1" || v == "true");
    else if (k == "dif") t.diffuser = (v == "1" || v == "true");
    else if (k == "exh" && hasOne(tuningExhausts(), v)) t.exhaust = v;
    else if (k == "rh") t.rideHeightMm = std::clamp(std::strtod(v.c_str(), nullptr), -50.0, 30.0);
    else if (k == "brk") t.sportBrakes = (v == "1" || v == "true");
    else if (k == "col") {
      char* end = nullptr;
      const long hex = std::strtol(v.c_str(), &end, 16);
      if (end && end != v.c_str()) t.paint = static_cast<int>(hex & 0xffffff);
    }
  }
  return t;
}

VehicleSpec applyTuning(const VehicleSpec& base, const TuningSpec& t) {
  if (t.isStock()) return base;
  VehicleSpec s = base;

  // 1. Engine swap / ECU & Turbo tuning
  if (t.engine == "w8_40") {
    // Authentic VW Passat B5 GP 4.0L W8 4MOTION (BDN/BDP): 275 PS @ 6000 rpm, 370 N·m @ 2750 rpm, AWD
    s.torqueCurve = {
        {800, 195},  {1500, 295}, {2200, 348}, {2750, 370}, {3500, 365},
        {4500, 355}, {5500, 338}, {6000, 322}, {6600, 285}, {6900, 240},
    };
    s.idleRpm = 740;
    s.limiterRpm = 6850;
    s.clutchTorque = std::max(s.clutchTorque, 520.0);
    s.awd = true;
    s.mass += 125.0;  // W8 block + Torsen 4MOTION drivetrain
    s.name += " W8 4.0";
  } else if (t.engine == "w8_biturbo") {
    // Built 4.0L W8 Bi-Turbo (~460 PS / 610 N·m) + 4MOTION AWD
    s.torqueCurve = {
        {800, 220},  {1800, 390}, {2600, 565}, {3400, 610}, {4500, 600},
        {5600, 565}, {6400, 510}, {7000, 440}, {7300, 370},
    };
    s.idleRpm = 800;
    s.limiterRpm = 7250;
    s.clutchTorque = std::max(s.clutchTorque, 780.0);
    s.awd = true;
    s.mass += 155.0;
    s.name += " W8 Bi-Turbo";
  } else if (t.engine == "stage1" || t.engine == "stage2" || t.engine == "stage3") {
    const double mul = (t.engine == "stage1") ? 1.22 : (t.engine == "stage2" ? 1.42 : 1.72);
    for (auto& pt : s.torqueCurve) pt[1] *= mul;
    if (t.engine == "stage2") s.limiterRpm += 300;
    if (t.engine == "stage3") {
      s.limiterRpm += 650;
      s.awd = true;  // traction upgrade for high-power Stage 3 builds
    }
    s.clutchTorque *= std::max(1.15, mul * 1.05);
  }

  // 2. Aerodynamics (Rear spoiler + rear venturi diffuser -> genuine speed-squared downforce!)
  if (t.spoiler == "lip") {
    s.downforceArea += 0.22;
    s.dragArea += 0.015;
  } else if (t.spoiler == "gt_wing") {
    s.downforceArea += 0.68;
    s.dragArea += 0.065;
  }
  if (t.diffuser) {
    s.downforceArea += 0.26;
    s.dragArea = std::max(0.45, s.dragArea - 0.035);
  }

  // 3. Widebody fender flares (wider track & stance -> much better roll stability)
  if (t.widebody) {
    s.track += 0.14;
    if (s.width) *s.width += 0.14;
    s.antiRoll[0] *= 1.15;
    s.antiRoll[1] *= 1.15;
    s.dragArea += 0.03;
  }

  // 4. Low-profile sport tyres & 18" alloys (higher peak grip & crisper turn-in)
  if (t.lowProfile) {
    s.muPeak *= 1.16;
    s.slipAnglePeak *= 0.88;
    s.relaxLat *= 0.80;
    s.relaxLong *= 0.85;
  }

  // 5. Coilover suspension (lowered CG + stiffer springs & dampers, preserving safe bump-stop clearance)
  const double dropM = -std::clamp(t.rideHeightMm, -50.0, 30.0) * 0.001;
  if (std::abs(dropM) > 1e-4) {
    s.cgHeight = std::max(0.32, s.cgHeight - dropM * 0.9);
    const double stiff = dropM > 0 ? (1.0 + dropM * 9.0) : (1.0 - (-dropM) * 4.0);
    s.springRate[0] *= stiff;
    s.springRate[1] *= stiff;
    s.damperBump[0] *= std::sqrt(stiff);
    s.damperBump[1] *= std::sqrt(stiff);
    s.damperRebound[0] *= std::sqrt(stiff);
    s.damperRebound[1] *= std::sqrt(stiff);
    if (dropM > 0.0) {
      // Shortened coilover strut stroke prevents arch rub while maintaining progressive bump damping
      s.travel = std::max(0.14, s.travel - dropM * 0.45);
    }
  }

  // 6. Big sport brakes (drilled oversized rotors + 6-piston calipers)
  if (t.sportBrakes) {
    s.brakeTorque *= 1.32;
    s.handbrakeTorque *= 1.20;
    s.brakeBiasFront = std::clamp(s.brakeBiasFront + 0.02, 0.55, 0.72);
  }

  // 7. Free-flow sport / W8 quad exhaust high-RPM breathing bonus
  if (t.exhaust == "big_single" || t.exhaust == "dual_sport" || t.exhaust == "quad_w8") {
    const double exhGain = (t.exhaust == "quad_w8") ? 1.032 : (t.exhaust == "dual_sport" ? 1.025 : 1.018);
    for (auto& pt : s.torqueCurve) {
      if (pt[0] >= 3000.0) pt[1] *= exhGain;
    }
    if (t.exhaust == "big_single") s.mass = std::max(650.0, s.mass - 8.0);
  }

  return s;
}

}  // namespace fs
