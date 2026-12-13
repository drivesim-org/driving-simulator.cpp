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

const std::vector<std::string>& tuningEmblemPresets() {
  static const auto* v = new std::vector<std::string>{
      "stock",       "matte_black",  "oversized",    "drivesim",     "brand_audi", "brand_bmw",
      "brand_mercedes", "brand_opel", "brand_porsche", "brand_skoda", "custom_2d",  "custom_3d",
  };
  return *v;
}

const std::vector<SteeringWheelOption>& tuningSteeringWheels() {
  static const auto* v = new std::vector<SteeringWheelOption>{
      {"stock", ""},
      {"passat3bg", "VW Passat B5.5"},
      {"passat3b", "VW Passat B5"},
      {"golf4", "VW Golf IV"},
      {"a3", "Audi A3 (8L)"},
      {"a4", "Audi A4 (B5)"},
      {"e38", "BMW 7er (E38)"},
      {"e39", "BMW 5er (E39)"},
      {"w140", "Mercedes S-Klasse (W140)"},
      {"w202", "Mercedes C-Klasse (W202)"},
      {"w210", "Mercedes E-Klasse (W210)"},
      {"astrag", "Opel Astra G"},
      {"vectrab", "Opel Vectra B"},
      {"omegab", "Opel Omega B"},
      {"corsab", "Opel Corsa B"},
      {"zafira", "Opel Zafira A"},
  };
  return *v;
}

bool isTuningSteeringWheel(const std::string& id) {
  for (const SteeringWheelOption& o : tuningSteeringWheels())
    if (id == o.id) return true;
  return false;
}

const std::vector<std::string>& tuningBumpers() {
  static const auto* v = new std::vector<std::string>{"stock"};
  return *v;
}

const std::vector<std::string>& tuningEmblemFinishes() {
  static const auto* v = new std::vector<std::string>{"chrome", "matte_black", "gloss_black", "gold", "body_color"};
  return *v;
}

const char* emblemStyleName(EmblemStyle style) {
  switch (style) {
    case EmblemStyle::Stock: return "stock";
    case EmblemStyle::MatteBlack: return "matte_black";
    case EmblemStyle::Oversized: return "oversized";
    case EmblemStyle::BrandAudi: return "brand_audi";
    case EmblemStyle::BrandBmw: return "brand_bmw";
    case EmblemStyle::BrandMercedes: return "brand_mercedes";
    case EmblemStyle::BrandOpel: return "brand_opel";
    case EmblemStyle::BrandPorsche: return "brand_porsche";
    case EmblemStyle::BrandSkoda: return "brand_skoda";
    case EmblemStyle::DriveSim: return "drivesim";
    case EmblemStyle::Custom2D: return "custom_2d";
    case EmblemStyle::Custom3D: return "custom_3d";
  }
  return "stock";
}

EmblemStyle parseEmblemStyle(const std::string& name) {
  if (name == "matte_black") return EmblemStyle::MatteBlack;
  if (name == "oversized") return EmblemStyle::Oversized;
  if (name == "brand_audi") return EmblemStyle::BrandAudi;
  if (name == "brand_bmw") return EmblemStyle::BrandBmw;
  if (name == "brand_mercedes") return EmblemStyle::BrandMercedes;
  if (name == "brand_opel") return EmblemStyle::BrandOpel;
  if (name == "brand_porsche") return EmblemStyle::BrandPorsche;
  if (name == "brand_skoda") return EmblemStyle::BrandSkoda;
  if (name == "drivesim") return EmblemStyle::DriveSim;
  if (name == "custom_2d") return EmblemStyle::Custom2D;
  if (name == "custom_3d") return EmblemStyle::Custom3D;
  return EmblemStyle::Stock;
}

bool EmblemTuning::isStock() const {
  return preset == "stock" && finish == "chrome" && std::abs(scale - 1.0f) < 0.005f &&
         std::abs(depth - 1.0f) < 0.005f && std::abs(yawDeg) < 0.25f &&
         std::abs(offsetY) < 0.0005f && applyFront && applyRear;
}

void EmblemTuning::clamp() {
  if (!hasOne(tuningEmblemPresets(), preset)) preset = "stock";
  if (!hasOne(tuningEmblemFinishes(), finish)) finish = "chrome";
  if (!std::isfinite(scale)) scale = 1.0f;
  scale = std::clamp(scale, 0.5f, 2.5f);
  if (!std::isfinite(depth)) depth = 1.0f;
  depth = std::clamp(depth, 0.5f, 2.5f);
  if (!std::isfinite(yawDeg)) yawDeg = 0.0f;
  yawDeg = std::clamp(yawDeg, -180.0f, 180.0f);
  if (!std::isfinite(offsetY)) offsetY = 0.0f;
  offsetY = std::clamp(offsetY, -0.12f, 0.12f);
}

void EmblemTuning::selectPreset(const std::string& nextPreset) {
  const std::string prev = preset;
  preset = hasOne(tuningEmblemPresets(), nextPreset) ? nextPreset : "stock";
  if (preset == "oversized") {
    if (std::abs(scale - 1.0f) < 0.05f || prev != "oversized") scale = 1.45f;
  } else if (prev == "oversized" && std::abs(scale - 1.45f) < 0.02f) {
    scale = 1.0f;
  }
  if (preset == "matte_black") {
    finish = "matte_black";
  } else if (prev == "matte_black" && finish == "matte_black") {
    finish = "chrome";
  }
  clamp();
}

bool TuningSpec::isStock() const {
  return engine == "stock" && spoiler == "none" && !widebody && !lowProfile && !diffuser && exhaust == "stock" &&
         std::abs(rideHeightMm) < 0.5 && !sportBrakes && paint < 0 && emblem.isStock() && steeringWheel == "stock" &&
         bumperFront == "stock" && bumperRear == "stock";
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
  if (!emblem.isStock()) {
    EmblemTuning e = emblem;
    e.clamp();
    if (e.preset != "stock") put("ep", e.preset);
    if (e.finish != "chrome") put("ef", e.finish);
    if (std::abs(e.scale - 1.0f) >= 0.005f) {
      char buf[16];
      std::snprintf(buf, sizeof buf, "%.2f", static_cast<double>(e.scale));
      put("es", buf);
    }
    if (std::abs(e.depth - 1.0f) >= 0.005f) {
      char buf[16];
      std::snprintf(buf, sizeof buf, "%.2f", static_cast<double>(e.depth));
      put("ed", buf);
    }
    if (std::abs(e.yawDeg) >= 0.25f) {
      put("ey", std::to_string(static_cast<int>(std::lround(e.yawDeg))));
    }
    if (std::abs(e.offsetY) >= 0.0005f) {
      char buf[16];
      std::snprintf(buf, sizeof buf, "%.3f", static_cast<double>(e.offsetY));
      put("eo", buf);
    }
    if (!e.applyFront) put("efr", "0");
    if (!e.applyRear) put("err", "0");
  }
  if (steeringWheel != "stock" && isTuningSteeringWheel(steeringWheel)) put("sw", steeringWheel);
  if (bumperFront != "stock" && hasOne(tuningBumpers(), bumperFront)) put("bf", bumperFront);
  if (bumperRear != "stock" && hasOne(tuningBumpers(), bumperRear)) put("br", bumperRear);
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
    else if (k == "ep" && hasOne(tuningEmblemPresets(), v)) t.emblem.preset = v;
    else if (k == "ef" && hasOne(tuningEmblemFinishes(), v)) t.emblem.finish = v;
    else if (k == "es") t.emblem.scale = static_cast<float>(std::clamp(std::strtod(v.c_str(), nullptr), 0.5, 2.5));
    else if (k == "ed") t.emblem.depth = static_cast<float>(std::clamp(std::strtod(v.c_str(), nullptr), 0.5, 2.5));
    else if (k == "ey") t.emblem.yawDeg = static_cast<float>(std::clamp(std::strtod(v.c_str(), nullptr), -180.0, 180.0));
    else if (k == "eo") t.emblem.offsetY = static_cast<float>(std::clamp(std::strtod(v.c_str(), nullptr), -0.12, 0.12));
    else if (k == "efr") t.emblem.applyFront = !(v == "0" || v == "false");
    else if (k == "err") t.emblem.applyRear = !(v == "0" || v == "false");
    else if (k == "sw" && isTuningSteeringWheel(v)) t.steeringWheel = v;
    else if (k == "bf" && hasOne(tuningBumpers(), v)) t.bumperFront = v;
    else if (k == "br" && hasOne(tuningBumpers(), v)) t.bumperRear = v;
  }
  t.emblem.clamp();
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
