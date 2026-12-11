// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/placedveh.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace fs::patch {

namespace {

bool hasOne(const std::vector<std::string>& list, const std::string& v) {
  return std::find(list.begin(), list.end(), v) != list.end();
}

}  // namespace

const std::vector<std::string>& placedVehModels() {
  static const auto* v = new std::vector<std::string>{
      "passat_b5_gp", "passat_b5", "golf4", "bora", "polo3", "t4", "kastenwagen", "compact", "trailer",
  };
  return *v;
}

const std::vector<std::string>& placedCargoSlots() {
  static const auto* v = new std::vector<std::string>{"trunk", "cabin", "hood", "roof", "bed"};
  return *v;
}

const std::vector<std::string>& placedCargoKinds() {
  static const auto* v = new std::vector<std::string>{"box", "crate", "suitcase", "pallet", "barrel", "luggage"};
  return *v;
}

PlacedVehSpec placedVehFrom(const std::string& p) {
  PlacedVehSpec s;
  size_t i = 0;
  while (i < p.size()) {
    size_t semi = p.find(';', i);
    if (semi == std::string::npos) semi = p.size();
    const std::string tok = p.substr(i, semi - i);
    i = semi + 1;
    const size_t eq = tok.find('=');
    if (eq == std::string::npos || eq == 0) continue;
    const std::string k = tok.substr(0, eq);
    const std::string v = tok.substr(eq + 1);
    if (k == "model" && hasOne(placedVehModels(), v)) {
      s.model = v;
    } else if (k == "paint") {
      char* end = nullptr;
      const long val = std::strtol(v.c_str(), &end, 16);
      if (end && end != v.c_str()) s.paint = static_cast<int>(val & 0xffffff);
    } else if (k == "doors") {
      s.doors = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 10)) & 63u;
    } else if (k == "tarp") {
      s.tarp = std::clamp(static_cast<int>(std::strtol(v.c_str(), nullptr, 10)), 0, 2);
    } else if (k == "cargo") {
      s.cargo.clear();
      size_t j = 0;
      while (j < v.size() && s.cargo.size() < 16) {
        size_t comma = v.find(',', j);
        if (comma == std::string::npos) comma = v.size();
        const std::string item = v.substr(j, comma - j);
        j = comma + 1;
        const size_t colon = item.find(':');
        if (colon == std::string::npos || colon == 0 || colon + 1 >= item.size()) continue;
        const std::string sl = item.substr(0, colon);
        const std::string kd = item.substr(colon + 1);
        if (hasOne(placedCargoSlots(), sl) && hasOne(placedCargoKinds(), kd)) s.cargo.push_back({sl, kd});
      }
    }
  }
  return s;
}

std::string placedVehText(const PlacedVehSpec& s) {
  const PlacedVehSpec d;
  std::string out;
  const auto put = [&](const char* k, const std::string& v) {
    if (!out.empty()) out.push_back(';');
    out += k;
    out.push_back('=');
    out += v;
  };
  if (s.model != d.model && hasOne(placedVehModels(), s.model)) put("model", s.model);
  if ((s.paint & 0xffffff) != d.paint) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%06x", s.paint & 0xffffff);
    put("paint", buf);
  }
  if ((s.doors & 63u) != d.doors) put("doors", std::to_string(s.doors & 63u));
  if (std::clamp(s.tarp, 0, 2) != d.tarp) put("tarp", std::to_string(std::clamp(s.tarp, 0, 2)));
  if (!s.cargo.empty()) {
    std::string c;
    const size_t n = std::min<size_t>(s.cargo.size(), 16);
    for (size_t i = 0; i < n; i++) {
      if (!hasOne(placedCargoSlots(), s.cargo[i].slot) || !hasOne(placedCargoKinds(), s.cargo[i].kind)) continue;
      if (!c.empty()) c.push_back(',');
      c += s.cargo[i].slot + ":" + s.cargo[i].kind;
    }
    if (!c.empty()) put("cargo", c);
  }
  return out;
}

std::array<double, 6> placedVehBounds(const PlacedVehSpec& s) {
  if (s.model == "kastenwagen") return {-1.02, 0.0, -2.68, 1.02, 2.50, 2.68};
  if (s.model == "t4") return {-0.94, 0.0, -2.42, 0.94, 1.96, 2.42};
  if (s.model == "trailer") return {-0.88, 0.0, -2.05, 0.88, s.tarp == 2 ? 1.05 : 1.95, 1.60};
  if (s.model == "polo3") return {-0.84, 0.0, -1.88, 0.84, 1.44, 1.88};
  if (s.model == "golf4") return {-0.88, 0.0, -2.20, 0.88, 1.49, 2.20};
  if (s.model == "bora") return {-0.88, 0.0, -2.19, 0.88, 1.46, 2.19};
  if (s.model == "compact") return {-0.90, 0.0, -2.18, 0.90, 1.46, 2.18};
  // Passat B5 / B5 GP
  return {-0.88, 0.0, -2.36, 0.88, 1.48, 2.36};
}

std::array<double, 3> placedVehCargoAnchor(const std::string& model, const std::string& slot, int stackIdx) {
  const double sx = ((stackIdx % 3) - 1) * 0.36;
  const double sz = ((stackIdx / 3) % 2 == 0 ? 0.0 : -0.40);
  if (model == "trailer") {
    // Open / covered trailer cargo bed floor at y = 0.62
    return {sx, 0.62, -0.35 + (stackIdx % 4) * 0.45 - 0.55};
  }
  if (model == "kastenwagen") {
    if (slot == "hood") return {sx * 0.7, 1.38, -2.18};
    if (slot == "roof") return {sx, 2.50, -0.10 + sz};
    if (slot == "cabin") return {0.42, 1.05, -1.05};
    // 'bed' or 'trunk': spacious walkable high-roof cargo bay (floor y = 0.62)
    return {sx, 0.62, 0.45 + (stackIdx % 4) * 0.48 - 0.50};
  }
  if (model == "t4") {
    if (slot == "hood") return {sx * 0.7, 1.18, -1.96};
    if (slot == "roof") return {sx, 1.96, 0.0 + sz};
    if (slot == "cabin") return {0.36, 0.88, -0.82};
    return {sx, 0.56, 0.75 + (stackIdx % 3) * 0.42 - 0.35};
  }
  // Standard passenger cars (Passat, Golf IV Variant, Bora, Polo, Compact)
  const double roofH = model == "polo3" ? 1.44 : 1.48;
  const double hoodH = model == "polo3" ? 0.86 : 0.92;
  const double hoodZ = model == "polo3" ? -1.32 : -1.58;
  const double trunkZ = model == "polo3" ? 1.42 : 1.72;
  if (slot == "hood") return {sx * 0.65, hoodH, hoodZ};
  if (slot == "roof") return {sx * 0.8, roofH, 0.08 + sz};
  if (slot == "cabin") return {0.32 - (stackIdx % 2) * 0.64, 0.62, 0.68};  // rear bench / passenger seat
  // 'trunk' or 'bed': recessed trunk floor
  return {sx * 0.75, 0.56, trunkZ + sz * 0.35};
}

std::array<double, 4> placedVehPersonAnchor(const std::string& model, const std::string& spot) {
  constexpr double PI_V = 3.14159265358979323846;
  if (model == "kastenwagen") {
    if (spot == "seat_fl") return {-0.48, 0.42, -1.02, 0.0};
    if (spot == "seat_fr") return {0.48, 0.42, -1.02, 0.0};
    if (spot == "van_bay") return {0.0, 0.62, 0.85, PI_V};     // standing or crouched inside Kastenwagen cargo bay
    if (spot == "peek_win") return {-1.38, 0.0, -1.02, -PI_V * 0.5};
    if (spot == "peek_hood") return {0.0, 0.0, -3.02, PI_V};
    return {0.0, 0.62, 1.35, PI_V};
  }
  if (model == "t4") {
    if (spot == "seat_fl") return {-0.44, 0.36, -0.82, 0.0};
    if (spot == "seat_fr") return {0.44, 0.36, -0.82, 0.0};
    if (spot == "van_bay") return {0.0, 0.56, 0.65, PI_V};
    if (spot == "peek_win") return {-1.30, 0.0, -0.82, -PI_V * 0.5};
    if (spot == "peek_hood") return {0.0, 0.0, -2.76, PI_V};
    return {0.0, 0.56, 1.15, PI_V};
  }
  if (model == "trailer") {
    if (spot == "van_bay") return {0.0, 0.62, -0.15, 0.0};
    return {0.0, 0.0, 1.98, 0.0};
  }
  // Cars
  if (spot == "seat_fl") return {-0.38, 0.14, 0.12, 0.0};
  if (spot == "seat_fr") return {0.38, 0.14, 0.12, 0.0};
  if (spot == "seat_rl") return {-0.36, 0.16, 0.92, 0.0};
  if (spot == "van_bay") return {0.36, 0.16, 0.92, 0.0};
  if (spot == "peek_win") return {-1.24, 0.0, 0.08, -PI_V * 0.5};  // standing beside driver window, looking inward
  if (spot == "peek_hood") return {0.0, 0.0, -2.68, PI_V};         // standing in front of open hood, looking into engine bay
  return {0.0, 0.0, 2.68, 0.0};                                    // behind open trunk
}

}  // namespace fs::patch
