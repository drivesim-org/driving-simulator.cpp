// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Implementation of tunnel/cutting geometry generation (`tunnelOf`, `belowGround`, `wallOffset`)
 * and terrain-mesh opening query (`terrainOpen`, `worldgen/tunnel.h`).
 */
#include "worldgen/tunnel.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "core/geom.h"
#include "core/js.h"

namespace fs::gen {

namespace {

const std::vector<double> WALL = {150, 148, 142};
const std::vector<double> TUBE = {120, 120, 118};
const std::vector<double> PORTAL = {176, 172, 164};
/** how often along the road the walls are measured (m) */
constexpr double STEP = 4;

/** one look across the road at a station: where its middle is, the left normal, the road's height */
struct Across {
  double s = 0, x = 0, y = 0, z = 0, lx = 0, lz = 0;
  /** the ground at the road's middle and at its walls (left, right) */
  double gm = 0, gl = 0, gr = 0;
  bool tunnel = false;
  /** a tube here, under ground thick enough to stay closed */
  bool covered = false;
};

double heightOr(const std::function<double(double, double)>& ground, double x, double z, double fallback) {
  const double g = ground ? ground(x, z) : JS_NAN;
  return std::isnan(g) ? fallback : g;
}

std::vector<Across> stations(const Edge& e, const std::function<double(double, double)>& ground) {
  std::vector<Across> out;
  const double w = wallOffset(e);
  const int n = std::max(1, static_cast<int>(std::ceil(e.len / STEP)));
  PolySample ps;
  for (int i = 0; i <= n; i++) {
    Across a;
    a.s = e.len * i / n;
    samplePolyline(e.pl, a.s, ps);
    a.x = ps.x;
    a.y = ps.y;
    a.z = ps.z;
    a.lx = ps.tz;
    a.lz = -ps.tx;
    a.gm = heightOr(ground, a.x, a.z, a.y);
    a.gl = heightOr(ground, a.x + a.lx * w, a.z + a.lz * w, a.gm);
    a.gr = heightOr(ground, a.x - a.lx * w, a.z - a.lz * w, a.gm);
    a.tunnel = (e.flags & EF_TUNNEL) != 0;
    a.covered = a.tunnel && std::min({a.gm, a.gl, a.gr}) - a.y >= TUNNEL_CLEAR + TUNNEL_COVER;
    out.push_back(a);
  }
  return out;
}

void put(TileSet& ts, const std::vector<double>& quad, const std::vector<double>& colour, double nx, double ny, double nz) {
  addQuad(ts, Layer::struct_, quad, colour, nx, ny, nz);
}

/** a wall segment for the collisions (x1, z1, x2, z2, its foot) */
void collide(TileSet& ts, double x1, double z1, double x2, double z2, double y) {
  std::vector<double>& seg = ts.at((x1 + x2) / 2, (z1 + z2) / 2).collSeg;
  seg.insert(seg.end(), {x1, z1, x2, z2, y});
}

}  // namespace

double wallOffset(const Edge& e) { return e.width / 2 + std::max(e.swL, e.swR) + 1.0; }

bool belowGround(const Edge& e, const std::function<double(double x, double z)>& ground) {
  if (!ground || e.pl.pts.size() < 6) return false;
  if (e.flags & EF_BRIDGE) return false;
  // (a cutting: the ground over the road's middle a metre above it somewhere – a road along a slope, whose uphill
  // side lies higher, is none)
  if (e.flags & EF_TUNNEL) return true;
  for (const Across& a : stations(e, ground))
    if (a.gm > a.y + CUTTING_LEAST) return true;
  return false;
}

/**
 * Generate retaining walls, tunnel ceiling slabs, collision wall segments (`collSeg`),
 * unlit ceiling lamps (`glow` every `TUNNEL_LAMP_EVERY = 12 m`), and concrete portal headwalls
 * at `covered` overburden transitions (`min(gm, gl, gr) - y >= TUNNEL_CLEAR + TUNNEL_COVER`).
 */
void tunnelOf(const Edge& e, TileSet& ts, const std::function<double(double x, double z)>& ground, TunnelStats& stats) {
  if (e.pl.pts.size() < 6 || (e.flags & EF_BRIDGE)) return;
  const std::vector<Across> st = stations(e, ground);
  const double w = wallOffset(e);
  const bool tunnel = (e.flags & EF_TUNNEL) != 0;
  for (size_t i = 0; i + 1 < st.size(); i++) {
    const Across& a = st[i];
    const Across& b = st[i + 1];
    // (outside a tunnel: walls only where the road's middle lies below the ground)
    if (!tunnel && !(a.gm > a.y + CUTTING_DEPTH) && !(b.gm > b.y + CUTTING_DEPTH)) continue;
    for (const int side : {1, -1}) {
      const double ga = side > 0 ? a.gl : a.gr, gb = side > 0 ? b.gl : b.gr;
      // how high the wall stands: up to the ground beside it, at least the tube's height in a tunnel
      double ta = ga > a.y + CUTTING_DEPTH ? ga + 0.3 : -1e9, tb = gb > b.y + CUTTING_DEPTH ? gb + 0.3 : -1e9;
      if (tunnel) {
        ta = std::max(ta, a.y + TUNNEL_CLEAR);
        tb = std::max(tb, b.y + TUNNEL_CLEAR);
      }
      if (ta < -1e8 && tb < -1e8) continue;
      if (ta < -1e8) ta = a.y + 0.3;
      if (tb < -1e8) tb = b.y + 0.3;
      const double ax = a.x + a.lx * w * side, az = a.z + a.lz * w * side;
      const double bx = b.x + b.lx * w * side, bz = b.z + b.lz * w * side;
      // (facing the road: the normal points back to its middle)
      const double nx = -a.lx * side, nz = -a.lz * side;
      put(ts, {ax, a.y - 0.4, az, bx, b.y - 0.4, bz, bx, tb, bz, ax, ta, az}, tunnel ? TUBE : WALL, nx, 0, nz);
      put(ts, {ax, a.y - 0.4, az, ax, ta, az, bx, tb, bz, bx, b.y - 0.4, bz}, tunnel ? TUBE : WALL, -nx, 0, -nz);
      // (a wall a car could hit: in a tube, or where the ground beside stands a metre over the road)
      if (tunnel || std::max(ga - a.y, gb - b.y) > 1.0) collide(ts, ax, az, bx, bz, std::min(a.y, b.y) - 0.4);
      stats.walls++;
    }
    if (tunnel) {
      // the ceiling, seen from below (and its top, from above where the ground is open over it)
      const double ya = a.y + TUNNEL_CLEAR, yb = b.y + TUNNEL_CLEAR;
      const std::vector<double> roof = {a.x + a.lx * w, ya, a.z + a.lz * w, b.x + b.lx * w, yb, b.z + b.lz * w, b.x - b.lx * w, yb, b.z - b.lz * w, a.x - a.lx * w, ya, a.z - a.lz * w};
      put(ts, roof, TUBE, 0, -1, 0);
      put(ts, roof, WALL, 0, 1, 0);
      // (2.5.0, lane z: its lamps – a strip of light 1.5 m long every 12 m on both sides under the ceiling, always on:
      //  the TileData's `glow`, drawn unlit)
      for (double s = std::ceil(a.s / TUNNEL_LAMP_EVERY) * TUNNEL_LAMP_EVERY; s < b.s; s += TUNNEL_LAMP_EVERY) {
        if (s < 2 || s > e.len - 2) continue;
        PolySample ps;
        samplePolyline(e.pl, s, ps);
        const double lx = ps.tz, lz = -ps.tx, y = ps.y + TUNNEL_CLEAR - 0.06;
        for (const int side : {1, -1}) {
          const double o = (w - 0.9) * side;
          const double cx = ps.x + lx * o, cz = ps.z + lz * o;
          MeshAcc& g = ts.at(cx, cz).glow;
          const std::vector<double> light = {255, 238, 200};
          const uint32_t p0 = g.vert(cx - ps.tx * 0.75 + lx * 0.14, y, cz - ps.tz * 0.75 + lz * 0.14, light);
          const uint32_t p1 = g.vert(cx + ps.tx * 0.75 + lx * 0.14, y, cz + ps.tz * 0.75 + lz * 0.14, light);
          const uint32_t p2 = g.vert(cx + ps.tx * 0.75 - lx * 0.14, y, cz + ps.tz * 0.75 - lz * 0.14, light);
          const uint32_t p3 = g.vert(cx - ps.tx * 0.75 - lx * 0.14, y, cz - ps.tz * 0.75 - lz * 0.14, light);
          g.quad(p0, p1, p2, p3, 0, -1, 0);
          stats.lamps++;
        }
      }
    }
  }
  if (tunnel) {
    stats.tunnels++;
    // a portal where the ground closes over the tube (and at the tube's ends where it is closed there already)
    for (size_t i = 0; i < st.size(); i++) {
      const Across& a = st[i];
      if (!a.covered) continue;
      const bool before = i == 0 || !st[i - 1].covered, after = i + 1 == st.size() || !st[i + 1].covered;
      if (!before && !after) continue;
      const double top = std::max({a.gm, a.gl, a.gr}) + 0.5;
      const double y0 = a.y + TUNNEL_CLEAR - 0.2;
      const double pw = w + 0.8;
      const std::vector<double> face = {a.x + a.lx * pw, y0, a.z + a.lz * pw, a.x - a.lx * pw, y0, a.z - a.lz * pw, a.x - a.lx * pw, top, a.z - a.lz * pw, a.x + a.lx * pw, top, a.z + a.lz * pw};
      PolySample ps;
      samplePolyline(e.pl, a.s, ps);
      const double out = before ? -1 : 1;
      put(ts, face, PORTAL, ps.tx * out, 0, ps.tz * out);
      put(ts, face, PORTAL, -ps.tx * out, 0, -ps.tz * out);
      stats.portals++;
    }
  }
}

/**
 * Test whether a terrain triangle centroid `(x, y, z)` lies inside the surface cutout required
 * by `e`: returns true for open cuttings (`gm > roadY + 0.35 m`) and shallow tunnel entries
 * where terrain overburden across centre and walls is `< TUNNEL_CLEAR + TUNNEL_COVER (6.4 m)`.
 */
bool terrainOpen(const Edge& e, double x, double y, double z, const std::function<double(double x, double z)>& ground) {
  if (e.flags & EF_BRIDGE) return false;
  const double w = wallOffset(e) + 1.0;
  if (x < e.minX - w || x > e.maxX + w || z < e.minZ - w || z > e.maxZ + w) return false;
  PolyProjection p;
  projectOnPolyline(e.pl, x, z, p);
  if (std::abs(p.off) > w || p.s <= 0.01 || p.s >= e.len - 0.01) return false;
  PolySample ps;
  samplePolyline(e.pl, p.s, ps);
  if (y < ps.y + CUTTING_DEPTH * 0.5) return false;
  const double off = wallOffset(e);
  const double gm = heightOr(ground, ps.x, ps.z, y);
  if (e.flags & EF_TUNNEL) {
    // (the ground over a tube stays where it is thick enough: least over the road's middle and its walls)
    const double gl = heightOr(ground, ps.x + ps.tz * off, ps.z - ps.tx * off, gm), gr = heightOr(ground, ps.x - ps.tz * off, ps.z + ps.tx * off, gm);
    return std::min({gm, gl, gr}) - ps.y < TUNNEL_CLEAR + TUNNEL_COVER;
  }
  // (a cutting: where the road's middle lies below the ground)
  return gm > ps.y + CUTTING_DEPTH;
}

}  // namespace fs::gen
