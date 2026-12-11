// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/area.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "core/js.h"

namespace fs::ed {

namespace {

double round2(double v) { return std::round(v * 100) / 100; }

/** where the segment a→b crosses the segment c→d: how far along a→b (0 … 1), or -1 */
double crossing(double ax, double az, double bx, double bz, double cx, double cz, double dx, double dz) {
  const double rx = bx - ax, rz = bz - az, sx = dx - cx, sz = dz - cz;
  const double den = rx * sz - rz * sx;
  if (std::abs(den) < 1e-12) return -1;
  const double t = ((cx - ax) * sz - (cz - az) * sx) / den;
  const double u = ((cx - ax) * rz - (cz - az) * rx) / den;
  // (half open: a place that is a point of the road's line or a corner of the outline belongs to one segment only)
  return t >= 0 && t < 1 && u >= 0 && u < 1 ? t : -1;
}

}  // namespace

Thing areaThing(const patch::AreaRule& a) {
  Thing t;
  t.kind = "area";
  t.ref.k = "area";
  t.ref.p = a.p;
  patch::ringMiddle(a.ring, t.x, t.z);
  t.y = 0;
  t.record = Json::makeObject();
  t.record.set("rule", a.rule);
  Json p = Json::makeArray();
  for (double v : a.ring) p.push(Json(v));
  t.record.set("p", std::move(p));
  t.label = areaNumbers(a.rule);
  return t;
}

std::string areaNumbers(const Json& rule) {
  std::string out;
  const auto add = [&out](const std::string& s) { out += (out.empty() ? "" : " · ") + s; };
  if (rule.at("zone").isNumber() && rule.at("zone").number > 0) add(jsNumberText(rule.at("zone").number));
  if (rule.at("limit").isNumber() && rule.at("limit").number > 0) add(jsNumberText(rule.at("limit").number) + " km/h");
  if (rule.at("traffic").isNumber()) add("×" + jsNumberText(rule.at("traffic").number));
  return out;
}

bool outlineOk(const std::vector<double>& ring) {
  if (ring.size() < 6 || ring.size() % 2 != 0) return false;
  const size_t n = ring.size() / 2;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    if (std::hypot(ring[i * 2] - ring[j * 2], ring[i * 2 + 1] - ring[j * 2 + 1]) < 0.5) return false;
  }
  return patch::ringArea(ring) >= 4;
}

bool patchOutlineOk(const std::vector<double>& ring) {
  if (ring.size() < 6 || ring.size() % 2 != 0) return false;
  const size_t n = ring.size() / 2;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    if (std::hypot(ring[i * 2] - ring[j * 2], ring[i * 2 + 1] - ring[j * 2 + 1]) < 0.1) return false;
  }
  return patch::ringArea(ring) >= 0.01;
}

std::vector<int> roadsIn(const World& world, const std::vector<double>& ring) {
  std::vector<int> out;
  if (ring.size() < 6) return out;
  for (const Edge* e : world.edges) {
    if (!e || e->pl.len <= 0) continue;
    PolySample mid;
    samplePolyline(e->pl, e->pl.len / 2, mid);
    if (pointInRing(mid.x, mid.z, ring)) out.push_back(e->id);
  }
  return out;
}

std::vector<ZoneSign> zoneSigns(const World& world, const std::vector<double>& ring, const Json& rule) {
  std::vector<ZoneSign> out;
  const double zone = rule.at("zone").isNumber() ? rule.at("zone").number : 0;
  if (!(zone > 0) || ring.size() < 6) return out;
  const std::string n = jsNumberText(zone);
  const std::string begin = zone == 30 ? "274.1" : zone == 7 ? "325.1" : "274-" + n;
  const std::string end = zone == 30 ? "274.2" : zone == 7 ? "325.2" : "278-" + n;
  const size_t corners = ring.size() / 2;
  for (const Edge* e : world.edges) {
    if (!e || e->pl.pts.size() < 6) continue;
    const std::vector<double>& p = e->pl.pts;
    for (size_t i = 3; i + 2 < p.size(); i += 3) {
      const double ax = p[i - 3], az = p[i - 1], bx = p[i], bz = p[i + 2];
      const double len = std::hypot(bx - ax, bz - az);
      if (len < 1e-6) continue;
      for (size_t c = 0; c < corners; c++) {
        const size_t d = (c + 1) % corners;
        const double t = crossing(ax, az, bx, bz, ring[c * 2], ring[c * 2 + 1], ring[d * 2], ring[d * 2 + 1]);
        if (t < 0) continue;
        const double tx = (bx - ax) / len, tz = (bz - az) / len;
        const double x = ax + (bx - ax) * t, z = az + (bz - az) * t;
        // which way along the road leads in: the side of the edge a little further on
        const bool forwardIn = pointInRing(x + tx * 0.5, z + tz * 0.5, ring);
        // (left of the road's direction, seen from above with x east and z south)
        const double nx = tz, nz = -tx;
        const double side = e->width / 2 + 1.0;
        for (const int dir : {1, -1}) {
          if ((dir > 0 ? e->lanesF : e->lanesB) == 0) continue;
          const bool in = (dir > 0) == forwardIn;
          // on the right of those it is for, three metres before the edge as they come
          ZoneSign s;
          s.x = round2(x - dir * tx * 3 - dir * nx * side);
          s.z = round2(z - dir * tz * 3 - dir * nz * side);
          s.yaw = std::round(std::atan2(dir * tx, dir * tz) * 10000) / 10000;
          s.plates = {in ? begin : end};
          out.push_back(std::move(s));
        }
      }
    }
  }
  return out;
}

}  // namespace fs::ed
