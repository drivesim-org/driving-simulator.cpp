// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/snap.h"

#include <algorithm>
#include <cmath>

#include "platform/json.h"

namespace fs::ed {

namespace {

const double PI = 3.14159265358979323846;

}  // namespace

std::string SnapSettings::toText() const {
  Json j = Json::makeObject();
  j.set("grid", Json(grid));
  j.set("lines", Json(lines));
  j.set("edges", Json(edges));
  j.set("nodes", Json(nodes));
  j.set("corners", Json(corners));
  j.set("angle", Json(angle));
  return j.stringify();
}

SnapSettings SnapSettings::fromText(const std::string& text) {
  SnapSettings s;
  Json j;
  if (!Json::parse(text, j) || !j.isObject()) return s;
  const double grid = j.at("grid").asNum();
  if (grid == 0.1 || grid == 0.5 || grid == 1) s.grid = grid;
  const double angle = j.at("angle").asNum();
  if (angle == 90 || angle == 15 || angle == 5) s.angle = angle;
  const auto flag = [&](const char* name) { return j.at(name).isBool() && j.at(name).boolean; };
  s.lines = flag("lines");
  s.edges = flag("edges");
  s.nodes = flag("nodes");
  s.corners = flag("corners");
  return s;
}

Snapped snapPlace(const World* world, const SnapSettings& s, double x, double z, double reach, const std::vector<double>& corners, const std::vector<double>& before) {
  Snapped out;
  out.x = x;
  out.z = z;
  if (!s.any() || !(x == x) || !(z == z)) return out;
  const double r = reach > 0 ? reach : 1;
  // a junction
  if (s.nodes && world) {
    double best = r;
    world->nodesInBox(x - r, z - r, x + r, z + r, [&](Node& n) {
      const double d = std::hypot(n.x - x, n.z - z);
      if (d <= best && !n.stub) {
        best = d;
        out.x = n.x;
        out.z = n.z;
        out.to = "node";
      }
    });
    if (*out.to) return out;
  }
  // a corner of an outline
  if (s.corners) {
    double best = r;
    for (size_t i = 0; i + 1 < corners.size(); i += 2) {
      const double d = std::hypot(corners[i] - x, corners[i + 1] - z);
      // (the place itself is no corner to cling to: a corner being pulled is among them)
      if (d <= best && d > 1e-6) {
        best = d;
        out.x = corners[i];
        out.z = corners[i + 1];
        out.to = "corner";
      }
    }
    if (*out.to) return out;
  }
  // a road: its middle line, or the edge of its carriageway
  if ((s.lines || s.edges) && world) {
    double bestLine = r, bestEdge = r;
    double lx = 0, lz = 0, ex = 0, ez = 0;
    bool line = false, edge = false;
    world->segmentsInBox(x - r - 12, z - r - 12, x + r + 12, z + r + 12, [&](Edge& e, int seg) {
      const std::vector<double>& p = e.pl.pts;
      const size_t i = static_cast<size_t>(seg) * 3;
      if (i + 5 >= p.size()) return;
      const double ax = p[i], az = p[i + 2], dx = p[i + 3] - ax, dz = p[i + 5] - az;
      const double l = std::hypot(dx, dz);
      if (!(l > 0)) return;
      const double t = std::max(0.0, std::min(1.0, ((x - ax) * dx + (z - az) * dz) / (l * l)));
      const double qx = ax + dx * t, qz = az + dz * t;
      const double d = std::hypot(x - qx, z - qz);
      if (s.lines && d <= bestLine) {
        bestLine = d;
        lx = qx;
        lz = qz;
        line = true;
      }
      if (s.edges && e.width > 0) {
        const double off = std::abs(d - e.width / 2);
        if (off <= bestEdge && d > 1e-6) {
          bestEdge = off;
          // (out from the middle line through the place, as far as the carriageway is wide)
          ex = qx + (x - qx) / d * e.width / 2;
          ez = qz + (z - qz) / d * e.width / 2;
          edge = true;
        }
      }
    });
    if (line) {
      out.x = lx;
      out.z = lz;
      out.to = "line";
      return out;
    }
    if (edge) {
      out.x = ex;
      out.z = ez;
      out.to = "edge";
      return out;
    }
  }
  // a step of the angle from the piece before
  if (s.angle > 0 && before.size() >= 2) {
    const size_t n = before.size();
    const double px = before[n - 2], pz = before[n - 1];
    const double d = std::hypot(x - px, z - pz);
    if (d > 1e-6) {
      // (the direction to count from: the piece before, or north)
      double base = n >= 4 ? std::atan2(pz - before[n - 3], px - before[n - 4]) : -PI / 2;
      if (n >= 4 && std::hypot(px - before[n - 4], pz - before[n - 3]) < 1e-6) base = -PI / 2;
      const double step = s.angle * PI / 180;
      const double a = base + std::round((std::atan2(z - pz, x - px) - base) / step) * step;
      out.x = px + std::cos(a) * d;
      out.z = pz + std::sin(a) * d;
      out.to = "angle";
      return out;
    }
  }
  if (s.grid > 0) {
    out.x = std::round(x / s.grid) * s.grid;
    out.z = std::round(z / s.grid) * s.grid;
    out.to = "grid";
  }
  return out;
}

}  // namespace fs::ed
