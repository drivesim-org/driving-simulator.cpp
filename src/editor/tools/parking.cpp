// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/parking.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "patch/arearules.h"
#include "world/grid.h"
#include "world/tilefmt.h"

namespace fs::ed {

namespace {

/** how far above the ground the paint lies */
constexpr double LIFT = 0.04;
constexpr double LINE = 0.12;

struct Painter {
  BayPaint& out;
  double x0, z0, x1, z1;
  const std::function<double(double x, double z)>& ground;

  double y(double x, double z) const {
    const double h = ground ? ground(x, z) : 0;
    return (h == h ? h : 0) + LIFT;
  }
  void quad(const double (&p)[8], int mat) {
    const double mx = (p[0] + p[2] + p[4] + p[6]) / 4, mz = (p[1] + p[3] + p[5] + p[7]) / 4;
    if (mx < x0 || mx >= x1 || mz < z0 || mz >= z1) return;
    const uint32_t base = static_cast<uint32_t>(out.pos.size() / 3);
    for (int k = 0; k < 4; k++) {
      out.pos.insert(out.pos.end(), {p[k * 2], y(p[k * 2], p[k * 2 + 1]), p[k * 2 + 1]});
      out.a8.push_back(mat);
    }
    // (both windings: the paint is seen from above whichever way the corners were given)
    const double cross = (p[2] - p[0]) * (p[5] - p[1]) - (p[3] - p[1]) * (p[4] - p[0]);
    if (cross < 0) out.idx.insert(out.idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    else out.idx.insert(out.idx.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
  }
  /** a painted line from a to b, `w` wide, in pieces of at most 1.5 m (it follows the ground) */
  void line(double ax, double az, double bx, double bz, double w, int mat) {
    const double l = std::hypot(bx - ax, bz - az);
    if (l < 0.01) return;
    const double nx = -(bz - az) / l * w / 2, nz = (bx - ax) / l * w / 2;
    const int k = std::max(1, static_cast<int>(std::ceil(l / 1.5)));
    for (int i = 0; i < k; i++) {
      const double t0 = static_cast<double>(i) / k, t1 = static_cast<double>(i + 1) / k;
      const double px = ax + (bx - ax) * t0, pz = az + (bz - az) * t0, qx = ax + (bx - ax) * t1, qz = az + (bz - az) * t1;
      const double q[8] = {px + nx, pz + nz, qx + nx, qz + nz, qx - nx, qz - nz, px - nx, pz - nz};
      quad(q, mat);
    }
  }
};

/** a bay's own frame: its middle, the way the car faces (f) and its right (r) */
struct Frame {
  double cx, cz, fx, fz, rx, rz;
  /** a place `right` metres to the right and `ahead` metres ahead of the middle */
  void at(double right, double ahead, double& x, double& z) const {
    x = cx + rx * right + fx * ahead;
    z = cz + rz * right + fz * ahead;
  }
};

void strokeIn(Painter& pt, const Frame& f, double r0, double a0, double r1, double a1, double w, int mat) {
  double ax, az, bx, bz;
  f.at(r0, a0, ax, az);
  f.at(r1, a1, bx, bz);
  pt.line(ax, az, bx, bz, w, mat);
}

/** the wheelchair of a bay for the disabled (Sinnbild of § 39 StVO), about 1.4 m tall, read from the bay's open side */
void wheelchair(Painter& pt, const Frame& f, double scale) {
  const int W = GM_PAINT_WHITE;
  const double s = scale;
  // the wheel
  constexpr double PI_ = 3.141592653589793;
  const double wr = 0.38 * s, wc = -0.25 * s;
  for (int k = 0; k < 14; k++) {
    const double a = k * 2 * PI_ / 14, b = (k + 1) * 2 * PI_ / 14;
    strokeIn(pt, f, 0.05 * s + std::cos(a) * wr, wc + std::sin(a) * wr, 0.05 * s + std::cos(b) * wr, wc + std::sin(b) * wr, 0.09 * s, W);
  }
  // back, seat, leg, head
  strokeIn(pt, f, -0.15 * s, -0.1 * s, -0.15 * s, 0.55 * s, 0.12 * s, W);
  strokeIn(pt, f, -0.15 * s, -0.05 * s, 0.35 * s, -0.05 * s, 0.12 * s, W);
  strokeIn(pt, f, 0.35 * s, -0.05 * s, 0.5 * s, -0.5 * s, 0.12 * s, W);
  strokeIn(pt, f, -0.18 * s, 0.75 * s, -0.12 * s, 0.75 * s, 0.2 * s, W);
  strokeIn(pt, f, -0.15 * s, 0.3 * s, 0.25 * s, 0.3 * s, 0.1 * s, W);
}

/** the word BUS, the letters stretched along the bay as the road's words are */
void busWord(Painter& pt, const Frame& f) {
  const int W = GM_PAINT_WHITE;
  const double lw = 0.5, lh = 2.2, gap = 0.3, st = 0.14;
  // each letter's strokes on a grid 1 wide and 1 high (x to the right, y ahead)
  const std::vector<std::array<double, 4>> B = {{0, 0, 0, 1}, {0, 1, 0.8, 1}, {0.8, 1, 1, 0.85}, {1, 0.85, 1, 0.6}, {1, 0.6, 0.8, 0.5}, {0, 0.5, 0.8, 0.5}, {0.8, 0.5, 1, 0.4}, {1, 0.4, 1, 0.15}, {1, 0.15, 0.8, 0}, {0.8, 0, 0, 0}};
  const std::vector<std::array<double, 4>> U = {{0, 1, 0, 0.1}, {0, 0.1, 0.15, 0}, {0.15, 0, 0.85, 0}, {0.85, 0, 1, 0.1}, {1, 0.1, 1, 1}};
  const std::vector<std::array<double, 4>> S = {{1, 0.95, 0.85, 1}, {0.85, 1, 0.15, 1}, {0.15, 1, 0, 0.9}, {0, 0.9, 0, 0.6}, {0, 0.6, 0.15, 0.5}, {0.15, 0.5, 0.85, 0.5}, {0.85, 0.5, 1, 0.4}, {1, 0.4, 1, 0.1}, {1, 0.1, 0.85, 0}, {0.85, 0, 0.15, 0}, {0.15, 0, 0, 0.05}};
  const double total = 3 * lw + 2 * gap;
  double left = -total / 2;
  for (const auto* letter : {&B, &U, &S}) {
    for (const auto& s : *letter) strokeIn(pt, f, left + s[0] * lw, -lh / 2 + s[1] * lh, left + s[2] * lw, -lh / 2 + s[3] * lh, st, W);
    left += lw + gap;
  }
}

}  // namespace

BayPaint bayPaint(const patch::PatchSet& set, double cx, double cz, double size, const std::function<double(double x, double z)>& ground) {
  BayPaint out;
  const double half = size / 2;
  Painter pt{out, cx - half, cz - half, cx + half, cz + half, ground};
  for (const patch::AreaRule& a : patch::areaRulesOf(set)) {
    if (!patch::isParking(a.rule)) continue;
    if (a.x1 < cx - half - 15 || a.x0 > cx + half + 15 || a.z1 < cz - half - 15 || a.z0 > cz + half + 15) continue;
    const Json& pk = a.rule.at("parking");
    const bool lines = !(pk.at("lines").isBool() && !pk.at("lines").boolean);
    for (const patch::ParkBay& b : patch::parkingBays(a.ring, pk)) {
      Frame f{b.x, b.z, -std::sin(b.yaw), -std::cos(b.yaw), 0, 0};
      f.rx = -f.fz;
      f.rz = f.fx;
      const double hw = b.w / 2, hl = b.len / 2;
      if (lines) {
        if (b.open == 0) {
          // (a bay along the row: its two ends, and the side away from the aisle)
          strokeIn(pt, f, -hw, hl, hw, hl, LINE, GM_PAINT_WHITE);
          strokeIn(pt, f, -hw, -hl, hw, -hl, LINE, GM_PAINT_WHITE);
          strokeIn(pt, f, hw, -hl, hw, hl, LINE, GM_PAINT_WHITE);
        } else {
          // (its two sides and its end; the side it is driven into by is open)
          strokeIn(pt, f, -hw, -hl, -hw, hl, LINE, GM_PAINT_WHITE);
          strokeIn(pt, f, hw, -hl, hw, hl, LINE, GM_PAINT_WHITE);
          strokeIn(pt, f, -hw, hl, hw, hl, LINE, GM_PAINT_WHITE);
        }
      }
      if (b.kind == patch::BAY_DISABLED) {
        // (read by whoever drives in: "up" is the way the car faces)
        Frame g = f;
        if (b.open == 0) {
          // (a bay along the row is read from the aisle: up is to its right)
          g.fx = f.rx;
          g.fz = f.rz;
          g.rx = -f.fx;
          g.rz = -f.fz;
        }
        wheelchair(pt, g, std::min(b.w, b.len) > 3 ? 1.4 : 1.1);
      } else if (b.kind == patch::BAY_BUS) {
        busWord(pt, f);
      }
    }
  }
  return out;
}

void paintParking(TileManager& tiles, const patch::PatchSet& set, LoadedTile& tile) {
  bool had = false;
  for (const auto& o : tile.overlays) had = had || o.first == "pmark";
  bool any = false;
  for (const patch::Loaded& l : set.patches)
    for (const patch::Op& o : l.doc->ops) any = any || (o.op == "area" && patch::isParking(o.rule));
  if (!any && !had) return;
  const BayPaint p = any ? bayPaint(set, tile.header.cx, tile.header.cz, tile.header.size, [&tiles](double x, double z) { return tiles.heightAt(x, z); }) : BayPaint();
  if (p.empty() && !had) return;
  tiles.overlay(tile.key, "pmark", p.pos, p.idx, p.a8);
}

Json parkingRule(const std::string& kind, int angle, bool one) {
  Json v = Json::makeObject();
  v.set("kind", Json(kind));
  v.set("angle", Json(angle));
  if (one) v.set("one", Json(true));
  return v;
}

std::vector<double> bayOutline(const World* world, double x, double z, const std::string& kind, double viewYaw) {
  const int k = patch::bayKind(kind);
  const double len = k == patch::BAY_BUS ? 12 : k == patch::BAY_DISABLED ? 7.5 : 5.75;
  const double depth = k == patch::BAY_CAR ? 2.2 : 3.5;
  // along the nearest road, beyond its kerb on the side of the place
  double ux = -std::sin(viewYaw), uz = -std::cos(viewYaw), cx = x, cz = z;
  if (world) {
    const Edge* best = nullptr;
    PolyProjection bp;
    world->edgesInBox(x - 12, z - 12, x + 12, z + 12, [&](const Edge& e) {
      if (e.flags & (EF_BRIDGE | EF_TUNNEL)) return;
      PolyProjection p;
      projectOnPolyline(e.pl, x, z, p);
      if (std::abs(p.off) > e.width / 2 + 8 || (best && std::abs(p.off) - best->width / 2 >= std::abs(bp.off) - e.width / 2)) return;
      best = &e;
      bp = p;
    });
    if (best) {
      PolySample s;
      samplePolyline(best->pl, bp.s, s);
      ux = s.tx;
      uz = s.tz;
      const double side = bp.off >= 0 ? 1 : -1;
      const double off = std::max(std::abs(bp.off), best->width / 2 + 0.1 + depth / 2) * side;
      // (left of the road's way is (tz, -tx))
      cx = s.x + s.tz * off;
      cz = s.z - s.tx * off;
    }
  }
  const double l = std::hypot(ux, uz);
  ux = l > 0 ? ux / l : 1;
  uz = l > 0 ? uz / l : 0;
  const double vx = -uz, vz = ux;
  const double hl = len / 2, hd = depth / 2;
  std::vector<double> out;
  for (const auto& c : {std::array<double, 2>{-hl, -hd}, std::array<double, 2>{hl, -hd}, std::array<double, 2>{hl, hd}, std::array<double, 2>{-hl, hd}})
    out.insert(out.end(), {std::round((cx + ux * c[0] + vx * c[1]) * 100) / 100, std::round((cz + uz * c[0] + vz * c[1]) * 100) / 100});
  return out;
}

std::array<int, 3> bayCounts(const std::vector<double>& ring, const Json& parking) {
  std::array<int, 3> n{0, 0, 0};
  for (const patch::ParkBay& b : patch::parkingBays(ring, parking)) n[static_cast<size_t>(std::clamp(b.kind, 0, 2))]++;
  return n;
}

}  // namespace fs::ed
