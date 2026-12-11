// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/placedped.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace fs::patch {

namespace {

constexpr double TWO_PI = 6.28318530717958647692;

double r2(double v) { return std::round(v * 100.0) / 100.0; }

bool hasOne(const std::vector<std::string>& list, const std::string& v) {
  return std::find(list.begin(), list.end(), v) != list.end();
}

std::string fmtNum(double v) {
  const double q = r2(v);
  if (std::abs(q - std::round(q)) < 1e-6) return std::to_string(static_cast<long long>(std::llround(q)));
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.2f", q);
  std::string s(buf);
  while (s.size() > 1 && s.back() == '0') s.pop_back();
  if (!s.empty() && s.back() == '.') s.pop_back();
  return s;
}

}  // namespace

const std::vector<std::string>& placedPedModes() {
  static const auto* v = new std::vector<std::string>{"pose", "periodic", "zone", "timeline"};
  return *v;
}

const std::vector<std::string>& placedPedPoses() {
  static const auto* v = new std::vector<std::string>{
      "stand", "sit", "wave", "phone", "watch", "work", "lean", "umbrella",
      "sit_car", "stand_van", "crouch_van", "peek_win", "peek_hood", "load_cargo",
  };
  return *v;
}

const std::vector<std::string>& placedPedShapes() {
  static const auto* v = new std::vector<std::string>{"circle", "rect"};
  return *v;
}

PlacedPedSpec placedPedFrom(const std::string& p) {
  PlacedPedSpec s;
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
    const auto num = [&]() { return std::strtod(v.c_str(), nullptr); };
    if (k == "look") s.look = std::clamp(static_cast<int>(std::strtol(v.c_str(), nullptr, 10)), 0, 18);
    else if (k == "mode" && hasOne(placedPedModes(), v)) s.mode = v;
    else if (k == "pose" && hasOne(placedPedPoses(), v)) s.pose = v;
    else if (k == "iv") s.interval = std::clamp(num(), 3.0, 60.0);
    else if (k == "dur") s.duration = std::clamp(num(), 1.0, 30.0);
    else if (k == "shape" && hasOne(placedPedShapes(), v)) s.shape = v;
    else if (k == "zr") s.radius = std::clamp(num(), 1.0, 30.0);
    else if (k == "zw") s.width = std::clamp(num(), 1.0, 40.0);
    else if (k == "zd") s.depth = std::clamp(num(), 1.0, 40.0);
    else if (k == "spd") s.speed = std::clamp(num(), 0.5, 2.0);
    else if (k == "yoff") s.yOffset = std::clamp(num(), -0.5, 3.0);
    else if (k == "loop") s.loop = (v != "0" && v != "false");
    else if (k == "tl") {
      s.timeline.clear();
      size_t j = 0;
      while (j < v.size() && s.timeline.size() < 16) {
        size_t comma = v.find(',', j);
        if (comma == std::string::npos) comma = v.size();
        const std::string item = v.substr(j, comma - j);
        j = comma + 1;
        // format: pose:dur:dx:dz:dyaw (fields after pose are optional)
        std::vector<std::string> parts;
        size_t p0 = 0;
        while (p0 <= item.size()) {
          size_t col = item.find(':', p0);
          if (col == std::string::npos) { parts.push_back(item.substr(p0)); break; }
          parts.push_back(item.substr(p0, col - p0));
          p0 = col + 1;
        }
        if (parts.empty() || !hasOne(placedPedPoses(), parts[0])) continue;
        PedTimelineStep st;
        st.pose = parts[0];
        if (parts.size() > 1) st.duration = std::clamp(std::strtod(parts[1].c_str(), nullptr), 0.5, 60.0);
        if (parts.size() > 2) st.dx = std::clamp(std::strtod(parts[2].c_str(), nullptr), -30.0, 30.0);
        if (parts.size() > 3) st.dz = std::clamp(std::strtod(parts[3].c_str(), nullptr), -30.0, 30.0);
        if (parts.size() > 4) st.dyaw = std::clamp(std::strtod(parts[4].c_str(), nullptr), -6.29, 6.29);
        s.timeline.push_back(std::move(st));
      }
    }
    else if (k == "seed") s.seed = static_cast<uint32_t>(std::max<long long>(1, std::strtoll(v.c_str(), nullptr, 10)));
  }
  return s;
}

std::string placedPedText(const PlacedPedSpec& s) {
  const PlacedPedSpec d;
  std::string out;
  const auto put = [&](const char* k, const std::string& v) {
    if (!out.empty()) out.push_back(';');
    out += k;
    out.push_back('=');
    out += v;
  };
  if (s.look != d.look) put("look", std::to_string(std::clamp(s.look, 0, 18)));
  if (s.mode != d.mode && hasOne(placedPedModes(), s.mode)) put("mode", s.mode);
  if (s.pose != d.pose && hasOne(placedPedPoses(), s.pose)) put("pose", s.pose);
  if (std::abs(s.interval - d.interval) > 0.01) put("iv", fmtNum(std::clamp(s.interval, 3.0, 60.0)));
  if (std::abs(s.duration - d.duration) > 0.01) put("dur", fmtNum(std::clamp(s.duration, 1.0, 30.0)));
  if (s.shape != d.shape && hasOne(placedPedShapes(), s.shape)) put("shape", s.shape);
  if (std::abs(s.radius - d.radius) > 0.01) put("zr", fmtNum(std::clamp(s.radius, 1.0, 30.0)));
  if (std::abs(s.width - d.width) > 0.01) put("zw", fmtNum(std::clamp(s.width, 1.0, 40.0)));
  if (std::abs(s.depth - d.depth) > 0.01) put("zd", fmtNum(std::clamp(s.depth, 1.0, 40.0)));
  if (std::abs(s.speed - d.speed) > 0.01) put("spd", fmtNum(std::clamp(s.speed, 0.5, 2.0)));
  if (std::abs(s.yOffset - d.yOffset) > 0.005) put("yoff", fmtNum(std::clamp(s.yOffset, -0.5, 3.0)));
  if (!s.loop) put("loop", "0");
  if (!s.timeline.empty()) {
    std::string tl;
    const size_t n = std::min<size_t>(s.timeline.size(), 16);
    for (size_t i = 0; i < n; i++) {
      const PedTimelineStep& st = s.timeline[i];
      if (!hasOne(placedPedPoses(), st.pose)) continue;
      if (!tl.empty()) tl.push_back(',');
      tl += st.pose + ":" + fmtNum(std::clamp(st.duration, 0.5, 60.0)) + ":" + fmtNum(std::clamp(st.dx, -30.0, 30.0)) + ":" + fmtNum(std::clamp(st.dz, -30.0, 30.0)) + ":" + fmtNum(std::clamp(st.dyaw, -6.29, 6.29));
    }
    if (!tl.empty()) put("tl", tl);
  }
  if (s.seed != d.seed) put("seed", std::to_string(s.seed ? s.seed : 1u));
  return out;
}

std::array<double, 6> placedPedBounds(const PlacedPedSpec& s) {
  const double top = (s.pose == "sit" || s.pose == "sit_car") ? 1.32 : (s.pose == "crouch_van" || s.pose == "peek_win" ? 1.48 : 1.76);
  const double y0 = std::clamp(s.yOffset, -0.5, 3.0);
  return {-0.32, y0, -0.25, 0.32, y0 + top, 0.25};
}

std::vector<double> placedPedZoneOutline(double x, double z, double yaw, const PlacedPedSpec& s) {
  std::vector<double> out;
  if (s.shape == "rect") {
    const double hw = std::clamp(s.width, 1.0, 40.0) * 0.5;
    const double hd = std::clamp(s.depth, 1.0, 40.0) * 0.5;
    const double c = std::cos(yaw), sn = std::sin(yaw);
    const double cx[4] = {-hw, hw, hw, -hw};
    const double cz[4] = {-hd, -hd, hd, hd};
    out.reserve(8);
    for (int i = 0; i < 4; i++) {
      out.push_back(x + cx[i] * c - cz[i] * sn);
      out.push_back(z + cx[i] * sn + cz[i] * c);
    }
    return out;
  }
  const double r = std::clamp(s.radius, 1.0, 30.0);
  constexpr int N = 24;
  out.reserve(N * 2);
  for (int i = 0; i < N; i++) {
    const double a = (static_cast<double>(i) / N) * TWO_PI;
    out.push_back(x + std::cos(a) * r);
    out.push_back(z + std::sin(a) * r);
  }
  return out;
}

}  // namespace fs::patch
