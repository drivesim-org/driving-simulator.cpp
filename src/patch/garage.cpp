// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/garage.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "patch/object3d.h"

namespace fs::patch {

namespace {

const double HALF_PI = 1.5707963267948966;

std::string num(double v) {
  // (two decimals, no trailing zeros)
  const double r = std::round(v * 100) / 100;
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.2f", r);
  std::string s = buf;
  while (!s.empty() && s.back() == '0') s.pop_back();
  if (!s.empty() && s.back() == '.') s.pop_back();
  return s.empty() || s == "-0" ? "0" : s;
}

bool colour(const std::string& v) {
  if (v.size() != 7 || v[0] != '#') return false;
  for (size_t i = 1; i < 7; i++)
    if (!std::isxdigit(static_cast<unsigned char>(v[i]))) return false;
  return true;
}

bool oneOf(const std::vector<std::string>& list, const std::string& v) { return std::find(list.begin(), list.end(), v) != list.end(); }

/** how much higher than the eaves the roof's highest point is */
double roofRise(const GarageSpec& g) {
  if (g.roof == "mono") return std::min(1.2, garageDepth(g) * 0.08);
  if (g.roof == "gable") return std::min(2.5, garageWidth(g) * 0.5 * 0.45);
  return 0;
}

}  // namespace

const std::vector<std::string>& garageDoorKinds() {
  static const std::vector<std::string> kinds = {"up", "sectional", "roller", "leaves"};
  return kinds;
}

const std::vector<std::string>& garageRoofKinds() {
  static const std::vector<std::string> kinds = {"flat", "mono", "gable"};
  return kinds;
}

GarageSpec garageFrom(const std::string& p) {
  GarageSpec g;
  size_t at = 0;
  while (at < p.size()) {
    size_t end = p.find(';', at);
    if (end == std::string::npos) end = p.size();
    const std::string part = p.substr(at, end - at);
    at = end + 1;
    const size_t eq = part.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = part.substr(0, eq), val = part.substr(eq + 1);
    const double v = std::strtod(val.c_str(), nullptr);
    if (key == "n") g.n = static_cast<int>(std::lround(v));
    else if (key == "w") g.w = v;
    else if (key == "d") g.d = v;
    else if (key == "h") g.h = v;
    else if (key == "dw") g.dw = v;
    else if (key == "dh") g.dh = v;
    else if (key == "roof" && oneOf(garageRoofKinds(), val)) g.roof = val;
    else if (key == "door" && oneOf(garageDoorKinds(), val)) g.door = val;
    else if (key == "wc" && colour(val)) g.wc = val;
    else if (key == "dc" && colour(val)) g.dc = val;
    else if (key == "rc" && colour(val)) g.rc = val;
    else if (key == "wt") g.wt = val;
    else if (key == "dt") g.dt = val;
    else if (key == "lamp") g.lamp = v != 0;
    else if (key == "body") g.body = v != 0;
  }
  // (what stands: a bay a car fits into, a door that fits into its bay's wall)
  g.n = std::clamp(g.n, 1, 12);
  g.w = std::clamp(g.w == g.w ? g.w : 3.0, 2.2, 8.0);
  g.d = std::clamp(g.d == g.d ? g.d : 6.0, 3.0, 20.0);
  g.h = std::clamp(g.h == g.h ? g.h : 2.5, 2.0, 6.0);
  g.dw = std::clamp(g.dw == g.dw ? g.dw : 2.5, 1.6, g.w - 0.2);
  g.dh = std::clamp(g.dh == g.dh ? g.dh : 2.1, 1.7, g.h - 0.15);
  if (!g.body) g.n = 1;
  return g;
}

std::string garageText(const GarageSpec& g) {
  const GarageSpec usual;
  std::string out;
  const auto put = [&](const char* key, const std::string& v) {
    if (!out.empty()) out += ';';
    out += key;
    out += '=';
    out += v;
  };
  if (g.n != usual.n) put("n", std::to_string(g.n));
  if (std::abs(g.w - usual.w) > 0.004) put("w", num(g.w));
  if (std::abs(g.d - usual.d) > 0.004) put("d", num(g.d));
  if (std::abs(g.h - usual.h) > 0.004) put("h", num(g.h));
  if (g.roof != usual.roof) put("roof", g.roof);
  if (g.door != usual.door) put("door", g.door);
  if (std::abs(g.dw - usual.dw) > 0.004) put("dw", num(g.dw));
  if (std::abs(g.dh - usual.dh) > 0.004) put("dh", num(g.dh));
  if (g.wc != usual.wc) put("wc", g.wc);
  if (g.dc != usual.dc) put("dc", g.dc);
  if (g.rc != usual.rc) put("rc", g.rc);
  if (!g.wt.empty()) put("wt", g.wt);
  if (!g.dt.empty()) put("dt", g.dt);
  if (!g.lamp) put("lamp", "0");
  if (!g.body) put("body", "0");
  return out;
}

double garageWidth(const GarageSpec& g) {
  if (!g.body) return g.dw + 0.24;
  return g.n * g.w + (g.n + 1) * GARAGE_WALL;
}

double garageDepth(const GarageSpec& g) { return g.body ? g.d + 2 * GARAGE_WALL : 0.3; }

double garageTop(const GarageSpec& g) { return g.body ? g.h + 0.18 + roofRise(g) : g.dh + 0.12; }

double garageDoorX(const GarageSpec& g, int bay) {
  if (!g.body) return 0;
  const int b = std::clamp(bay, 0, g.n - 1);
  return -garageWidth(g) / 2 + GARAGE_WALL + g.w / 2 + b * (g.w + GARAGE_WALL);
}

double garageFrontZ(const GarageSpec& g) { return -garageDepth(g) / 2; }

std::array<double, 6> garageBounds(const GarageSpec& g) {
  const double hw = garageWidth(g) / 2, hd = garageDepth(g) / 2;
  return {-hw, 0, -hd, hw, garageTop(g), hd};
}

std::array<double, 6> garageInside(const GarageSpec& g, int bay) {
  const double hd = g.d / 2;
  if (bay < 0 || !g.body) {
    const double hw = garageWidth(g) / 2 - GARAGE_WALL;
    return {-hw, GARAGE_FLOOR, -hd, hw, g.h, hd};
  }
  const double cx = garageDoorX(g, bay);
  return {cx - g.w / 2, GARAGE_FLOOR, -hd, cx + g.w / 2, g.h, hd};
}

ObjectOpens garageOpens(const GarageSpec& g, bool open) {
  ObjectOpens op;
  op.open = open;
  op.at = {0, g.dh, garageFrontZ(g)};
  if (g.door == "leaves") {
    op.k = "swing";
    op.ax = {0, 1, 0};
    op.by = 1.6;
    op.t = 1.6;
  } else if (g.door == "roller") {
    op.k = "roll";
    op.ax = {0, 1, 0};
    op.by = g.dh;
    op.t = 3.2;
  } else if (g.door == "sectional") {
    op.k = "slide";
    op.ax = {0, 1, 0};
    op.by = g.dh;
    op.t = 2.8;
  } else {
    op.k = "up";
    op.ax = {1, 0, 0};
    op.by = HALF_PI;
    op.t = 2.2;
  }
  return op;
}

std::vector<GarageWall> garageWalls(const GarageSpec& g) {
  std::vector<GarageWall> out;
  const double top = garageTop(g);
  const double zf = garageFrontZ(g) + (g.body ? GARAGE_WALL / 2 : 0);
  if (g.body) {
    const double hw = garageWidth(g) / 2 - GARAGE_WALL / 2, hd = garageDepth(g) / 2 - GARAGE_WALL / 2;
    // the back, the two sides
    out.push_back({-hw, hd, hw, hd, 0, top});
    out.push_back({-hw, -hd, -hw, hd, 0, top});
    out.push_back({hw, -hd, hw, hd, 0, top});
    // the walls between the bays
    for (int b = 1; b < g.n; b++) {
      const double x = garageDoorX(g, b) - g.w / 2 - GARAGE_WALL / 2;
      out.push_back({x, -hd, x, hd, 0, top});
    }
    // the front: beside the doors, and above them
    double from = -garageWidth(g) / 2;
    for (int b = 0; b < g.n; b++) {
      const double cx = garageDoorX(g, b);
      if (cx - g.dw / 2 - from > 0.02) out.push_back({from, zf, cx - g.dw / 2, zf, 0, top});
      out.push_back({cx - g.dw / 2, zf, cx + g.dw / 2, zf, g.dh, top});
      from = cx + g.dw / 2;
    }
    if (garageWidth(g) / 2 - from > 0.02) out.push_back({from, zf, garageWidth(g) / 2, zf, 0, top});
  }
  return out;
}

double garageDoorEdge(const GarageSpec& g, double v) {
  v = std::clamp(v, 0.0, 1.0);
  // (the one panel swings: its lower edge rises as it tips; the others go straight up)
  if (g.door == "up") return g.dh * (1 - std::cos(v * HALF_PI));
  return g.dh * v;
}

std::vector<GarageWall> garageDoorWalls(const GarageSpec& g, int bay, double v) {
  std::vector<GarageWall> out;
  v = std::clamp(v, 0.0, 1.0);
  if (v >= 0.995) return out;
  const double cx = garageDoorX(g, bay), zf = garageFrontZ(g) + (g.body ? GARAGE_WALL / 2 : 0);
  if (g.door == "leaves") {
    // two leaves, hinged at the opening's sides, swinging out (towards −z)
    const double a = v * 1.6, half = g.dw / 2;
    out.push_back({cx - half, zf, cx - half + half * std::cos(a), zf - half * std::sin(a), 0, g.dh});
    out.push_back({cx + half, zf, cx + half - half * std::cos(a), zf - half * std::sin(a), 0, g.dh});
    return out;
  }
  const double edge = garageDoorEdge(g, v);
  if (edge < g.dh - 0.02) out.push_back({cx - g.dw / 2, zf, cx + g.dw / 2, zf, edge, g.dh});
  return out;
}

void garageWallInto(const TileObject& o, const GarageWall& w, std::vector<double>& tallWalls) {
  const Vec3 a = objectPoint(o, {w.x1, 0, w.z1}), b = objectPoint(o, {w.x2, 0, w.z2});
  const double sy = objectScale(o)[1];
  const double base = objectY(o);
  tallWalls.insert(tallWalls.end(), {a[0], a[2], b[0], b[2], base + w.y0 * sy, base + w.y1 * sy});
}

}  // namespace fs::patch
