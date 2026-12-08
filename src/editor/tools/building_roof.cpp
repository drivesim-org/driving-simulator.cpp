// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/building_roof.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

#include "core/js.h"
#include "world/tilefmt.h"
#include "worldgen/earcut.h"

namespace fs::ed {

namespace {

using gen::RGB;
using gen::XZ;
using ST = std::array<double, 2>;

/** the thickness of the eaves where they reach out over the walls (m) */
const double EAVES = 0.12;

/** the eight numbers of a corner of the buildings' mesh: style, r, g, b, u, v, the wall's length, its height (as the map's mesher) */
std::vector<double> look(int style, const RGB& c, double u, double v, double L, double H) {
  return {static_cast<double>(style), static_cast<double>(c[0]), static_cast<double>(c[1]), static_cast<double>(c[2]), u, v, L, H};
}

/** a colour a little lighter or darker (the map's mesher's `shade`) */
RGB shaded(const RGB& c, double f) {
  return RGB{static_cast<int>(std::min(255.0, jsRound(c[0] * f))), static_cast<int>(std::min(255.0, jsRound(c[1] * f))), static_cast<int>(std::min(255.0, jsRound(c[2] * f)))};
}

/** a plane over the outline's frame: h(s, t) = a·s + b·t + c metres above the eaves */
struct Plane {
  double a = 0, b = 0, c = 0;
  double at(double s, double t) const { return a * s + b * t + c; }
};

/** the part of a polygon (s, t) where a·s + b·t + c ≤ 0 */
std::vector<ST> keepBelow(const std::vector<ST>& poly, double a, double b, double c) {
  std::vector<ST> out;
  const size_t n = poly.size();
  for (size_t i = 0; i < n; i++) {
    const ST& p = poly[i];
    const ST& q = poly[(i + 1) % n];
    const double fp = a * p[0] + b * p[1] + c, fq = a * q[0] + b * q[1] + c;
    if (fp <= 1e-12) out.push_back(p);
    if ((fp < -1e-12 && fq > 1e-12) || (fp > 1e-12 && fq < -1e-12)) {
      const double k = fp / (fp - fq);
      out.push_back({p[0] + (q[0] - p[0]) * k, p[1] + (q[1] - p[1]) * k});
    }
  }
  return out;
}

double polyArea(const std::vector<ST>& p) {
  double a = 0;
  for (size_t i = 0; i < p.size(); i++) {
    const ST& u = p[i];
    const ST& v = p[(i + 1) % p.size()];
    a += u[0] * v[1] - v[0] * u[1];
  }
  return a / 2;
}

/** the outline of four corners seen from its ridge: q0 → q1 runs along the ridge, q1 → q2 across it */
struct Frame {
  std::array<XZ, 4> q{};
  /** along the ridge, across it (m: the means of the two sides each) */
  double along = 0, across = 0;
  XZ at(double s, double t) const {
    const double a = (1 - s) * (1 - t), b = s * (1 - t), c = s * t, d = (1 - s) * t;
    return {a * q[0][0] + b * q[1][0] + c * q[2][0] + d * q[3][0], a * q[0][1] + b * q[1][1] + c * q[2][1] + d * q[3][1]};
  }
};

Frame frameOf(const std::vector<double>& ring, int axis) {
  Frame f;
  for (int j = 0; j < 4; j++) {
    const size_t k = static_cast<size_t>((j + axis) % 4);
    f.q[static_cast<size_t>(j)] = {ring[k * 2], ring[k * 2 + 1]};
  }
  const auto len = [](const XZ& a, const XZ& b) { return std::hypot(b[0] - a[0], b[1] - a[1]); };
  f.along = (len(f.q[0], f.q[1]) + len(f.q[3], f.q[2])) / 2;
  f.across = (len(f.q[1], f.q[2]) + len(f.q[0], f.q[3])) / 2;
  return f;
}

/** the way a four-cornered ring's ridge runs by default: along its longer pair of sides (as the map's mesher) */
int longerAxis(const std::vector<double>& ring) { return std::hypot(ring[2] - ring[0], ring[3] - ring[1]) >= std::hypot(ring[4] - ring[2], ring[5] - ring[3]) ? 0 : 1; }

/** the planes of a four-cornered roof (R: its height above the eaves; `flip`: a pent roof high on the ridge's side) */
std::vector<Plane> planesOf(const std::string& form, const Frame& f, double R, bool flip) {
  const double L = std::max(0.5, f.along), W = std::max(0.5, f.across);
  std::vector<Plane> p;
  if (form == "pent") {
    p.push_back(flip ? Plane{0, -R, R} : Plane{0, R, 0});
    return p;
  }
  if (form == "mansard") {
    // a steep lower part (to 0.7 of the height, about 68°) and a low hipped top over the rest
    const double hm = 0.7 * R;
    const double narrow = std::min(L, W);
    double d = hm / 2.5;
    d = std::min(d, 0.3 * narrow);
    const double m1 = hm / std::max(0.05, d);
    const double m2 = (R - hm) / std::max(0.3, narrow / 2 - d);
    // (the distance from each side in metres: t·W, (1 − t)·W, s·L, (1 − s)·L)
    const std::array<Plane, 4> dist = {Plane{0, W, 0}, Plane{0, -W, W}, Plane{L, 0, 0}, Plane{-L, 0, L}};
    for (const Plane& q : dist) p.push_back({q.a * m1, q.b * m1, q.c * m1});
    for (const Plane& q : dist) p.push_back({q.a * m2, q.b * m2, hm + (q.c - d) * m2});
    return p;
  }
  // gable, hip, half-hip: the two long planes from the eaves to the ridge in the middle
  p.push_back({0, 2 * R, 0});
  p.push_back({0, -2 * R, 2 * R});
  if (form == "hip") {
    // (the ends as steep as the sides: the ridge shortened by half the width at each end – the map's mesher's hip)
    const double k = 2 * R * L / W;
    p.push_back({k, 0, 0});
    p.push_back({-k, 0, k});
  } else if (form == "halfhip") {
    // the gable ends rise to 0.6 of the height, then a short hip to the ridge
    const double rc = 0.6 * R, e = std::max(0.3, std::min(0.3 * W, 0.25 * L));
    const double k = (R - rc) * L / e;
    p.push_back({k, 0, rc});
    p.push_back({-k, 0, rc + k});
  }
  return p;
}

/** the roof's height above the eaves over a place of the frame: the lowest of the planes */
double roofAt(const std::vector<Plane>& planes, double s, double t) {
  double h = 1e300;
  for (const Plane& p : planes) h = std::min(h, p.at(s, t));
  return h;
}

/** the roof's line along side k of the outline (w from its first corner, 0 … 1; the height above the eaves) */
std::vector<std::array<double, 2>> lineAlong(const std::vector<Plane>& planes, size_t k, int axis) {
  const size_t side = static_cast<size_t>((static_cast<int>(k) - axis + 4) % 4);
  // (the side in the frame: from w = 0 at its first corner to w = 1 at its second)
  const auto st = [side](double w) -> ST { return side == 0 ? ST{w, 0} : side == 1 ? ST{1, w} : side == 2 ? ST{1 - w, 1} : ST{0, 1 - w}; };
  std::vector<double> ws = {0, 1};
  for (size_t i = 0; i < planes.size(); i++)
    for (size_t j = i + 1; j < planes.size(); j++) {
      const ST a = st(0), b = st(1);
      const double g0 = planes[i].at(a[0], a[1]) - planes[j].at(a[0], a[1]), g1 = planes[i].at(b[0], b[1]) - planes[j].at(b[0], b[1]);
      if ((g0 > 1e-12) != (g1 > 1e-12) && std::abs(g0 - g1) > 1e-12) {
        const double w = g0 / (g0 - g1);
        if (w > 1e-6 && w < 1 - 1e-6) ws.push_back(w);
      }
    }
  std::sort(ws.begin(), ws.end());
  std::vector<std::array<double, 2>> tops;
  for (const double w : ws) {
    const ST p = st(w);
    tops.push_back({w, std::max(0.0, roofAt(planes, p[0], p[1]))});
  }
  return tops;
}

/**
 * A wall from A to B (the outline's side), its foot 1.6 m in the ground as the map's, up to the eaves; above them
 * what the roof's line along it leaves (`tops`: (w, height above the eaves) from A (w 0) to B (w 1)).
 */
void wall(gen::MeshAcc& m, const XZ& A, const XZ& B, double base, double eaves, int style, const RGB& wallCol, const std::vector<std::array<double, 2>>& tops, gen::BuildingStats& stats) {
  const double L = std::hypot(B[0] - A[0], B[1] - A[1]);
  if (L < 0.05) return;
  const double nx = -(B[1] - A[1]) / L, nz = (B[0] - A[0]) / L;
  const RGB col = shaded(wallCol, 0.94 + 0.08 * std::abs(nx));
  const double yTop = base + eaves;
  const auto at = [&](double u, double v) { return look(style, col, u, v, L, eaves); };
  const uint32_t v0 = m.vert(A[0], base - 1.6, A[1], at(0, 0));
  const uint32_t v1 = m.vert(B[0], base - 1.6, B[1], at(L, 0));
  const uint32_t v2 = m.vert(B[0], yTop, B[1], at(L, eaves));
  const uint32_t v3 = m.vert(A[0], yTop, A[1], at(0, eaves));
  m.quad(v0, v1, v2, v3, nx, 0, nz);
  stats.triangles += 2;
  for (size_t k = 0; k + 1 < tops.size(); k++) {
    const double w0 = tops[k][0], w1 = tops[k + 1][0], h0 = std::max(0.0, tops[k][1]), h1 = std::max(0.0, tops[k + 1][1]);
    if (w1 - w0 < 1e-6 || (h0 < 1e-3 && h1 < 1e-3)) continue;
    const XZ P{A[0] + (B[0] - A[0]) * w0, A[1] + (B[1] - A[1]) * w0}, Q{A[0] + (B[0] - A[0]) * w1, A[1] + (B[1] - A[1]) * w1};
    const uint32_t a = m.vert(P[0], yTop, P[1], at(L * w0, eaves)), b = m.vert(Q[0], yTop, Q[1], at(L * w1, eaves));
    const uint32_t c = m.vert(Q[0], yTop + h1, Q[1], at(L * w1, eaves + h1)), d = m.vert(P[0], yTop + h0, P[1], at(L * w0, eaves + h0));
    if (h0 < 1e-3) m.tri(a, b, c, nx, 0, nz);
    else if (h1 < 1e-3) m.tri(a, b, d, nx, 0, nz);
    else m.quad(a, b, c, d, nx, 0, nz);
    stats.triangles += h0 < 1e-3 || h1 < 1e-3 ? 1 : 2;
  }
}

/** the u, v of a roof's corner: metres along its contour and up its slope (a level one: east and south of the middle) */
struct RoofUV {
  double ex = 1, ez = 0, gx = 0, gz = 1, up = 1, cx = 0, cz = 0;
  bool level = true;
  std::array<double, 2> at(double x, double z, double h) const {
    if (level) return {x - cx, z - cz};
    return {x * ex + z * ez, h * up};
  }
};

/** a roof plane's u, v from three of its points (world x, z and the height above the eaves) */
RoofUV uvOf(const std::array<std::array<double, 3>, 3>& p, double cx, double cz) {
  RoofUV r;
  r.cx = cx;
  r.cz = cz;
  // h = α·x + β·z + γ through the three points
  const double x1 = p[1][0] - p[0][0], z1 = p[1][1] - p[0][1], h1 = p[1][2] - p[0][2];
  const double x2 = p[2][0] - p[0][0], z2 = p[2][1] - p[0][1], h2 = p[2][2] - p[0][2];
  const double det = x1 * z2 - x2 * z1;
  if (std::abs(det) < 1e-9) return r;
  const double al = (h1 * z2 - h2 * z1) / det, be = (x1 * h2 - x2 * h1) / det;
  const double g = std::hypot(al, be);
  if (g < 1e-4) return r;
  r.level = false;
  r.gx = al / g;
  r.gz = be / g;
  r.ex = -r.gz;
  r.ez = r.gx;
  r.up = std::sqrt(1 + g * g) / g;
  return r;
}

/** a roof's polygon (world x, z and the height above the eaves): its top, and with eaves out over the walls its underside */
void roofPolygon(gen::MeshAcc& m, const std::vector<std::array<double, 3>>& p, double yTop, int rs, const RGB& roofCol, double cx, double cz, bool under, gen::BuildingStats& stats) {
  if (p.size() < 3) return;
  const RoofUV uv = uvOf({p[0], p[1], p[2]}, cx, cz);
  std::vector<uint32_t> top;
  for (const auto& c : p) {
    const std::array<double, 2> u = uv.at(c[0], c[1], c[2]);
    top.push_back(m.vert(c[0], yTop + c[2], c[1], look(rs, roofCol, u[0], u[1], 0, 0)));
  }
  for (size_t k = 1; k + 1 < top.size(); k++) m.tri(top[0], top[k], top[k + 1], 0, 1, 0);
  stats.triangles += static_cast<int>(top.size() - 2);
  if (!under) return;
  // (seen from below where the eaves reach out: boards, darker)
  const RGB dark = shaded(roofCol, 0.7);
  std::vector<uint32_t> bottom;
  for (const auto& c : p) bottom.push_back(m.vert(c[0], yTop + c[2] - EAVES, c[1], look(BS_ROOF_FLAT, dark, c[0] - cx, c[1] - cz, 0, 0)));
  for (size_t k = 1; k + 1 < bottom.size(); k++) m.tri(bottom[0], bottom[k], bottom[k + 1], 0, -1, 0);
  stats.triangles += static_cast<int>(bottom.size() - 2);
}

/** the edge of eaves that reach out: a band EAVES high between two corners (world x, z, height above the eaves), facing out from the middle */
void fascia(gen::MeshAcc& m, const std::array<double, 3>& a, const std::array<double, 3>& b, double yTop, const RGB& col, double cx, double cz, gen::BuildingStats& stats) {
  const double L = std::hypot(b[0] - a[0], b[1] - a[1]);
  if (L < 1e-3) return;
  double nx = -(b[1] - a[1]) / L, nz = (b[0] - a[0]) / L;
  if (((a[0] + b[0]) / 2 - cx) * nx + ((a[1] + b[1]) / 2 - cz) * nz < 0) {
    nx = -nx;
    nz = -nz;
  }
  const RGB c = shaded(col, 0.8);
  const uint32_t v0 = m.vert(a[0], yTop + a[2] - EAVES, a[1], look(BS_ROOF_FLAT, c, 0, 0, 0, 0));
  const uint32_t v1 = m.vert(b[0], yTop + b[2] - EAVES, b[1], look(BS_ROOF_FLAT, c, L, 0, 0, 0));
  const uint32_t v2 = m.vert(b[0], yTop + b[2], b[1], look(BS_ROOF_FLAT, c, L, EAVES, 0, 0));
  const uint32_t v3 = m.vert(a[0], yTop + a[2], a[1], look(BS_ROOF_FLAT, c, 0, EAVES, 0, 0));
  m.quad(v0, v1, v2, v3, nx, 0, nz);
  stats.triangles += 2;
}

/** the outward normal of side i of a counter-clockwise ring (as the map's mesher: to the right of a → b) */
XZ outward(const std::vector<double>& ring, size_t i) {
  const size_t n = ring.size() / 2, j = (i + 1) % n;
  const double dx = ring[j * 2] - ring[i * 2], dz = ring[j * 2 + 1] - ring[i * 2 + 1], L = std::hypot(dx, dz);
  return L < 1e-9 ? XZ{0, 0} : XZ{-dz / L, dx / L};
}

void collision(gen::BldgTile& tile, const std::vector<double>& ring, gen::BuildingStats& stats) {
  tile.collCnt.push_back(static_cast<uint32_t>(ring.size() / 2));
  for (const double v : ring) tile.collPts.push_back(v);
  stats.footprints++;
}

RGB roofColour(const gen::Extrusion& o, bool pitched) {
  if (o.roofCol) return *o.roofCol;
  return gen::paletteRoof(pitched ? "tile" : o.style == BS_WALL_COMMERCIAL ? "metal" : "flat", o.seed);
}

/** a flat roof whose eaves reach out (`ov` m) over walls of any outline */
void flatOver(gen::BldgTile& tile, const std::vector<double>& ring, const gen::Extrusion& o, double ov, double cx, double cz, gen::BuildingStats& stats) {
  const size_t n = ring.size() / 2;
  gen::MeshAcc& m = tile.bldg;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    wall(m, {ring[i * 2], ring[i * 2 + 1]}, {ring[j * 2], ring[j * 2 + 1]}, o.base, o.wall, o.style, o.wallCol, {}, stats);
  }
  // the outline grown by the overhang (each corner out along both sides' normals – no further than three times it)
  std::vector<double> big;
  for (size_t i = 0; i < n; i++) {
    const XZ a = outward(ring, (i + n - 1) % n), b = outward(ring, i);
    const double d = 1 + a[0] * b[0] + a[1] * b[1];
    double mx = (a[0] + b[0]) / std::max(0.05, d), mz = (a[1] + b[1]) / std::max(0.05, d);
    const double ml = std::hypot(mx, mz);
    if (ml > 3) {
      mx *= 3 / ml;
      mz *= 3 / ml;
    }
    big.push_back(ring[i * 2] + mx * ov);
    big.push_back(ring[i * 2 + 1] + mz * ov);
  }
  const int rs = o.roofStyle.value_or(o.style == BS_WALL_COMMERCIAL ? BS_ROOF_METAL : BS_ROOF_FLAT);
  const RGB col = roofColour(o, false);
  const double yTop = o.base + o.wall;
  const std::vector<uint32_t> tris = gen::earcut(big, 2);
  std::vector<uint32_t> top, bottom;
  const RGB dark = shaded(col, 0.7);
  for (size_t i = 0; i < n; i++) {
    top.push_back(m.vert(big[i * 2], yTop, big[i * 2 + 1], look(rs, col, big[i * 2] - cx, big[i * 2 + 1] - cz, 0, 0)));
    bottom.push_back(m.vert(big[i * 2], yTop - EAVES, big[i * 2 + 1], look(BS_ROOF_FLAT, dark, big[i * 2] - cx, big[i * 2 + 1] - cz, 0, 0)));
  }
  for (size_t t = 0; t + 2 < tris.size(); t += 3) {
    m.tri(top[tris[t]], top[tris[t + 1]], top[tris[t + 2]], 0, 1, 0);
    m.tri(bottom[tris[t]], bottom[tris[t + 1]], bottom[tris[t + 2]], 0, -1, 0);
    stats.triangles += 2;
  }
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    fascia(m, {big[i * 2], big[i * 2 + 1], 0}, {big[j * 2], big[j * 2 + 1], 0}, yTop, col, cx, cz, stats);
  }
}

/** a pyramid roof on a convex outline: a plane from each side up to the point R above the middle */
void pyramid(gen::BldgTile& tile, const std::vector<double>& ring, const gen::Extrusion& o, double R, double ov, double cx, double cz, gen::BuildingStats& stats) {
  const size_t n = ring.size() / 2;
  gen::MeshAcc& m = tile.bldg;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    wall(m, {ring[i * 2], ring[i * 2 + 1]}, {ring[j * 2], ring[j * 2 + 1]}, o.base, o.wall, o.style, o.wallCol, {}, stats);
  }
  // (each corner out along the line from the top through it – the same place for the two planes that meet there)
  std::vector<double> sideDist(n);
  for (size_t i = 0; i < n; i++) {
    const XZ nn = outward(ring, i);
    sideDist[i] = std::max(0.3, (ring[i * 2] - cx) * nn[0] + (ring[i * 2 + 1] - cz) * nn[1]);
  }
  std::vector<std::array<double, 3>> corner(n);
  for (size_t i = 0; i < n; i++) {
    const double k = ov / std::min(sideDist[(i + n - 1) % n], sideDist[i]);
    corner[i] = {ring[i * 2] + (ring[i * 2] - cx) * k, ring[i * 2 + 1] + (ring[i * 2 + 1] - cz) * k, -R * k};
  }
  const int rs = o.roofStyle.value_or(BS_ROOF_TILES);
  const RGB col = roofColour(o, true);
  const double yTop = o.base + o.wall;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    roofPolygon(m, {corner[i], corner[j], {cx, cz, R}}, yTop, rs, col, cx, cz, ov > 0, stats);
    if (ov > 0) fascia(m, corner[i], corner[j], yTop, col, cx, cz, stats);
  }
}

}  // namespace

std::vector<std::array<double, 2>> roofLine(const std::vector<double>& ring, const std::string& form, double ridge, int dir, size_t wall) {
  if (form == "flat" || form == "pyramid" || !roofFits(ring, form) || ridge <= 0 || wall >= 4) return {{0, 0}, {1, 0}};
  const int axis = dir >= 0 ? dir % 2 : longerAxis(ring);
  const Frame f = frameOf(ring, axis);
  const double R = std::min(ridge, roofLimit(ring, form, axis));
  return lineAlong(planesOf(form, f, R, form == "pent" && dir >= 2), wall, axis);
}

const std::vector<std::string>& roofForms() {
  static const auto* forms = new std::vector<std::string>{"flat", "gable", "hip", "halfhip", "pent", "mansard", "pyramid"};
  return *forms;
}

bool knownRoof(const std::string& form) {
  const std::vector<std::string>& f = roofForms();
  return std::find(f.begin(), f.end(), form) != f.end();
}

bool mapRoof(const std::string& form) { return form == "flat" || form == "gable" || form == "hip"; }

bool convexRing(const std::vector<double>& ring) {
  const size_t n = ring.size() / 2;
  if (n < 3) return false;
  int sign = 0;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n, k = (i + 2) % n;
    const double cr = (ring[j * 2] - ring[i * 2]) * (ring[k * 2 + 1] - ring[j * 2 + 1]) - (ring[j * 2 + 1] - ring[i * 2 + 1]) * (ring[k * 2] - ring[j * 2]);
    if (std::abs(cr) < 1e-9) continue;
    const int s = cr > 0 ? 1 : -1;
    if (sign != 0 && s != sign) return false;
    sign = s;
  }
  return sign != 0;
}

bool roofFits(const std::vector<double>& ring, const std::string& form) {
  if (form == "flat") return ring.size() >= 6;
  if (form == "pyramid") return convexRing(ring);
  return knownRoof(form) && ring.size() == 8;
}

double roofLimit(const std::vector<double>& ring, const std::string& form, int axis) {
  if (form == "flat" || ring.size() < 6) return 0;
  if (form == "pyramid") {
    const size_t n = ring.size() / 2;
    double cx = 0, cz = 0;
    for (size_t i = 0; i < n; i++) {
      cx += ring[i * 2] / static_cast<double>(n);
      cz += ring[i * 2 + 1] / static_cast<double>(n);
    }
    double in = 1e300;
    for (size_t i = 0; i < n; i++) {
      const XZ nn = outward(ring, i);
      in = std::min(in, (ring[i * 2] - cx) * nn[0] + (ring[i * 2 + 1] - cz) * nn[1]);
    }
    return std::max(0.5, 1.2 * in);
  }
  if (ring.size() != 8) return 0;
  const Frame f = frameOf(ring, (axis < 0 ? longerAxis(ring) : axis) % 2);
  if (form == "pent") return std::max(0.5, 0.6 * f.across);
  if (form == "mansard") return std::max(0.5, 0.6 * std::min(f.along, f.across));
  // (the map's mesher's: 0.39 of the width)
  return std::max(0.5, 0.5 * f.across * 0.78);
}

void raiseBuilding(gen::BldgTileSet& ts, const std::vector<double>& ring, const gen::Extrusion& o, const std::string& form0, double overhang, gen::BuildingStats& stats) {
  const size_t n = ring.size() / 2;
  if (n < 3) return;
  const std::string form = roofFits(ring, form0) && (form0 == "flat" || o.ridge > 0) ? form0 : "flat";
  const double ov = std::clamp(overhang, 0.0, 1.5);
  // the map's own roofs without eaves out over the walls: the map's mesher itself
  if (mapRoof(form) && ov < 0.01) {
    gen::Extrusion e = o;
    e.roof = form == "gable" ? gen::RoofShape::gable : form == "hip" ? gen::RoofShape::hip : gen::RoofShape::flat;
    if (form == "flat") e.ridge = 0;
    gen::extrude(ts, ring, e, stats);
    return;
  }
  double cx = 0, cz = 0;
  for (size_t i = 0; i < n; i++) {
    cx += ring[i * 2] / static_cast<double>(n);
    cz += ring[i * 2 + 1] / static_cast<double>(n);
  }
  gen::BldgTile& tile = ts.at(cx, cz);
  if (form == "flat") {
    flatOver(tile, ring, o, ov, cx, cz, stats);
    collision(tile, ring, stats);
    return;
  }
  const int dir = o.ridgeAxis ? *o.ridgeAxis : -1;
  if (form == "pyramid") {
    pyramid(tile, ring, o, std::min(o.ridge, roofLimit(ring, form, 0)), ov, cx, cz, stats);
    collision(tile, ring, stats);
    return;
  }
  // --- the four-cornered roofs: the lowest of their planes over the outline's frame ---
  const int axis = dir >= 0 ? dir % 2 : longerAxis(ring);
  const bool flip = form == "pent" && dir >= 2;
  const Frame f = frameOf(ring, axis);
  const double R = std::min(o.ridge, roofLimit(ring, form, axis));
  const std::vector<Plane> planes = planesOf(form, f, R, flip);
  gen::MeshAcc& m = tile.bldg;
  // the walls, up to the roof's line along them
  for (size_t k = 0; k < 4; k++) {
    const size_t j = (k + 1) % 4;
    wall(m, {ring[k * 2], ring[k * 2 + 1]}, {ring[j * 2], ring[j * 2 + 1]}, o.base, o.wall, o.style, o.wallCol, lineAlong(planes, k, axis), stats);
  }
  // the roof: each plane where it is the lowest, over the frame grown by the overhang
  const double os = ov / std::max(0.5, f.along), ot = ov / std::max(0.5, f.across);
  const std::vector<ST> frame = {{-os, -ot}, {1 + os, -ot}, {1 + os, 1 + ot}, {-os, 1 + ot}};
  const int rs = o.roofStyle.value_or(BS_ROOF_TILES);
  const RGB col = roofColour(o, true);
  const double yTop = o.base + o.wall;
  // (a side of a polygon on the rim of the grown frame: both its ends on the same one of the frame's four sides)
  const auto rimS = [&](double s) { return std::abs(s + os) < 1e-9 || std::abs(s - 1 - os) < 1e-9; };
  const auto rimT = [&](double t) { return std::abs(t + ot) < 1e-9 || std::abs(t - 1 - ot) < 1e-9; };
  const auto onRim = [&](const ST& p, const ST& q) { return (rimS(p[0]) && std::abs(p[0] - q[0]) < 1e-9) || (rimT(p[1]) && std::abs(p[1] - q[1]) < 1e-9); };
  for (size_t i = 0; i < planes.size(); i++) {
    std::vector<ST> poly = frame;
    for (size_t j = 0; j < planes.size() && poly.size() >= 3; j++) {
      if (j == i) continue;
      // (where two planes are the same, the earlier one has the place)
      const double tie = j < i ? 1e-9 : 0;
      poly = keepBelow(poly, planes[i].a - planes[j].a, planes[i].b - planes[j].b, planes[i].c - planes[j].c + tie);
    }
    if (poly.size() < 3 || std::abs(polyArea(poly)) < 1e-7) continue;
    std::vector<std::array<double, 3>> world;
    for (const ST& p : poly) {
      const XZ w = f.at(p[0], p[1]);
      world.push_back({w[0], w[1], planes[i].at(p[0], p[1])});
    }
    roofPolygon(m, world, yTop, rs, col, cx, cz, ov > 0, stats);
    if (ov > 0)
      for (size_t k = 0; k < poly.size(); k++) {
        const size_t l = (k + 1) % poly.size();
        if (onRim(poly[k], poly[l])) fascia(m, world[k], world[l], yTop, col, cx, cz, stats);
      }
  }
  collision(tile, ring, stats);
}

}  // namespace fs::ed
