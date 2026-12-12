// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/facadedetail.ts @ v1.7.7 (+17)
/**
 * @file facadedetail.cpp
 * @brief Implementation of measured wall matching and explicit 3D architectural facade emission.
 *
 * Generates low-poly RGB-vertex geometry for `BldgTile::fdet` with calibrated outward standoffs
 * (`D_PLINTH = 0.025 m`, `D_PANE = 0.03 m`, `D_FRAME = 0.06 m`) exceeding the tile binary's `2 cm`
 * coordinate quantization so openings never collapse back onto the base building plane.
 */
#include "worldgen/facadedetail.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "core/js.h"

namespace fs::gen {

/** Parses strict 7-char `#rrggbb` hex strings into 8-bit RGB; rejects shorthand or non-hex inputs. */
std::optional<RGB> rgbOf(const std::string& s) {
  if (s.size() != 7 || s[0] != '#') return std::nullopt;
  int n = 0;
  for (size_t i = 1; i < 7; i++) {
    const char c = s[i];
    int d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
    else return std::nullopt;
    n = n * 16 + d;
  }
  return RGB{(n >> 16) & 255, (n >> 8) & 255, n & 255};
}

/**
 * Matches a LoD2 wall polygon against measured `walls` by comparing extremal ground endpoints
 * along `(ux, uz)` within `MATCH_TOLERANCE` (in either orientation) and matching optional `base`
 * elevation within `0.3 m` to separate stacked stories sharing a footprint edge.
 */
WallMatch matchWall(const double* poly, size_t off, size_t n, double ux, double uz, const std::vector<ObservedWall>& walls) {
  double lo = std::numeric_limits<double>::infinity();
  double hi = -std::numeric_limits<double>::infinity();
  XZ p{0, 0};
  XZ q{0, 0};
  // (the polygon's foot: walls stacked one above the other share their ground corners, and only the base tells them apart)
  double foot = std::numeric_limits<double>::infinity();
  for (size_t i = 0; i < n; i++) foot = std::min(foot, poly[off + i * 3 + 1]);
  for (size_t i = 0; i < n; i++) {
    const double x = poly[off + i * 3];
    const double z = poly[off + i * 3 + 2];
    const double u = x * ux + z * uz;
    if (u < lo) {
      lo = u;
      p = {x, z};
    }
    if (u > hi) {
      hi = u;
      q = {x, z};
    }
  }
  const auto d = [](const XZ& s, const XZ& t) { return std::hypot(s[0] - t[0], s[1] - t[1]); };
  for (const ObservedWall& w : walls) {
    if (w.base && std::isfinite(*w.base) && std::abs(foot - *w.base) > 0.3) continue;
    if (d(p, w.a) <= MATCH_TOLERANCE && d(q, w.b) <= MATCH_TOLERANCE) return {&w, p, q};
    if (d(q, w.a) <= MATCH_TOLERANCE && d(p, w.b) <= MATCH_TOLERANCE) return {&w, q, p};
  }
  return {};
}

namespace {

// Fixed architectural palette RGB values for explicit facade-detail geometry.
const RGB GLASS{38, 50, 62};
const RGB FRAME{226, 226, 220};
const RGB SILL{188, 184, 176};
const RGB DOOR{92, 70, 54};
const RGB SHOP_GLASS{62, 82, 96};
const RGB SHOP_FRAME{70, 72, 76};
const RGB SLAB{172, 170, 164};
const RGB RAILING{72, 74, 78};

/** Outward standoffs (m) from the parent wall plane, kept above the tile format's 2 cm quantization step. */
const double D_PANE = 0.03;
const double D_FRAME = 0.06;
const double D_PLINTH = 0.025;
const double FRAME_W = 0.07;

using P3 = std::array<double, 3>;

}  // namespace

/**
 * Emits clipped plinth, window, door, shopfront, and balcony meshes for `w` into `m`.
 *
 * Clamps all openings to `[0, L] x [0, top - base]`, expands panes `FRAME_W * 0.5` behind outer
 * frames to avoid grazing-angle hairline cracks, sinks plinths `-0.5 m` below `base` to anchor
 * sloped terrain, and caps balcony projection depth at `3.0 m`.
 */
int emitWallDetail(MeshAcc& m, const ObservedWall& w, XZ A, XZ B, double nx, double nz, double base, double top, RGB wallCol) {
  const double L = std::hypot(B[0] - A[0], B[1] - A[1]);
  if (L < 0.3) return 0;
  const double tx = (B[0] - A[0]) / L;
  const double tz = (B[1] - A[1]) / L;
  const double H = top - base;
  const size_t before = m.idx.size();
  const auto at = [&](double u, double v, double d) -> P3 { return {A[0] + tx * u + nx * d, base + v, A[1] + tz * u + nz * d}; };
  const auto v4 = [&](const RGB& c, const P3& p0, const P3& p1, const P3& p2, const P3& p3) -> std::array<uint32_t, 4> {
    const std::vector<double> col{static_cast<double>(c[0]), static_cast<double>(c[1]), static_cast<double>(c[2])};
    std::array<uint32_t, 4> out{};
    const P3* ps[4] = {&p0, &p1, &p2, &p3};
    for (int i = 0; i < 4; i++) out[static_cast<size_t>(i)] = m.vert((*ps[i])[0], (*ps[i])[1], (*ps[i])[2], col);
    return out;
  };
  /** a rectangle on the wall, `d` in front of it, facing out */
  const auto face = [&](double u0, double v0, double u1, double v1, double d, const RGB& c) {
    if (u1 - u0 < 0.01 || v1 - v0 < 0.01) return;
    const auto q = v4(c, at(u0, v0, d), at(u1, v0, d), at(u1, v1, d), at(u0, v1, d));
    m.quad(q[0], q[1], q[2], q[3], nx, 0, nz);
  };
  /** a level rectangle at height v from d0 to d1 in front of the wall (up: facing up, else down) */
  const auto level = [&](double u0, double u1, double v, double d0, double d1, bool up, const RGB& c) {
    const auto q = v4(c, at(u0, v, d0), at(u1, v, d0), at(u1, v, d1), at(u0, v, d1));
    m.quad(q[0], q[1], q[2], q[3], 0, up ? 1 : -1, 0);
  };
  /** an upright rectangle across the wall at u, from d0 to d1 (facing towards +u if `plus`) */
  const auto end = [&](double u, double v0, double v1, double d0, double d1, bool plus, const RGB& c) {
    const auto q = v4(c, at(u, v0, d0), at(u, v0, d1), at(u, v1, d1), at(u, v1, d0));
    m.quad(q[0], q[1], q[2], q[3], plus ? tx : -tx, 0, plus ? tz : -tz);
  };
  const auto finite4 = [](const std::array<double, 4>& r) { return std::isfinite(r[0]) && std::isfinite(r[1]) && std::isfinite(r[2]) && std::isfinite(r[3]); };
  /** a rectangle [u0, v0, u1, v1] kept on the wall (false: nothing of it left, or not numbers) */
  const auto rect = [&](const std::array<double, 4>& r, std::array<double, 4>& out) {
    if (!finite4(r)) return false;
    const double u0 = std::max(0.0, std::min(r[0], r[2]));
    const double u1 = std::min(L, std::max(r[0], r[2]));
    const double v0 = std::max(0.0, std::min(r[1], r[3]));
    const double v1 = std::min(H, std::max(r[1], r[3]));
    if (!(u1 - u0 >= 0.1 && v1 - v0 >= 0.1)) return false;
    out = {u0, v0, u1, v1};
    return true;
  };
  /** the four bars of a frame around an opening, `d` in front (`bottom`: the lower one too) */
  const auto frame = [&](double u0, double v0, double u1, double v1, double d, const RGB& c, bool bottom) {
    face(u0 - FRAME_W, v0 - (bottom ? FRAME_W : 0), u0, v1 + FRAME_W, d, c);
    face(u1, v0 - (bottom ? FRAME_W : 0), u1 + FRAME_W, v1 + FRAME_W, d, c);
    face(u0, v1, u1, v1 + FRAME_W, d, c);
    if (bottom) face(u0, v0 - FRAME_W, u1, v0, d, c);
  };

  // the plinth: a band of its colour along the whole foot (from below the ground up)
  if (w.plinth && std::isfinite(w.plinth->h) && w.plinth->h > 0.05) {
    const RGB c = rgbOf(w.plinth->colour).value_or(RGB{static_cast<int>(jsRound(wallCol[0] * 0.72)), static_cast<int>(jsRound(wallCol[1] * 0.72)), static_cast<int>(jsRound(wallCol[2] * 0.72))});
    face(0, -0.5, L, std::min(w.plinth->h, H), D_PLINTH, c);
  }
  std::array<double, 4> q{};
  for (const auto& r : w.windows) {
    if (!rect(r, q)) continue;
    const double u0 = q[0], v0 = q[1], u1 = q[2], v1 = q[3];
    // (the pane reaches under the frame: no gap to see the wall through)
    face(u0 - FRAME_W * 0.5, v0 - FRAME_W * 0.5, u1 + FRAME_W * 0.5, v1 + FRAME_W * 0.5, D_PANE, GLASS);
    frame(u0, v0, u1, v1, D_FRAME, FRAME, true);
    // the sill: a ledge under the window
    const double sv = v0 - FRAME_W;
    face(u0 - 0.06, sv - 0.05, u1 + 0.06, sv, 0.13, SILL);
    level(u0 - 0.06, u1 + 0.06, sv, 0, 0.13, true, SILL);
  }
  for (const auto& r : w.doors) {
    if (!rect(r, q)) continue;
    const double u0 = q[0], v0 = q[1], u1 = q[2], v1 = q[3];
    face(u0 - FRAME_W * 0.5, v0, u1 + FRAME_W * 0.5, v1 + FRAME_W * 0.5, D_PANE, DOOR);
    frame(u0, v0, u1, v1, D_FRAME, FRAME, false);
  }
  for (const auto& r : w.shopfront) {
    if (!rect(r, q)) continue;
    const double u0 = q[0], v0 = q[1], u1 = q[2], v1 = q[3];
    face(u0 - FRAME_W * 0.5, v0 - FRAME_W * 0.5, u1 + FRAME_W * 0.5, v1 + FRAME_W * 0.5, D_PANE, SHOP_GLASS);
    frame(u0, v0, u1, v1, D_FRAME, SHOP_FRAME, true);
  }
  for (const auto& r : w.balconies) {
    if (!finite4(r)) continue;
    const double u0 = std::max(0.0, std::min(r[0], r[1]));
    const double u1 = std::min(L, std::max(r[0], r[1]));
    const double v = r[2];
    const double depth = std::min(3.0, r[3]);
    if (u1 - u0 < 0.3 || depth < 0.2 || v < 0.5 || v > H) continue;
    // the slab: a box out of the wall
    const double s0 = v - 0.18;
    level(u0, u1, v, 0, depth, true, SLAB);
    level(u0, u1, s0, 0, depth, false, SLAB);
    face(u0, s0, u1, v, depth, SLAB);
    end(u0, s0, v, 0, depth, false, SLAB);
    end(u1, s0, v, 0, depth, true, SLAB);
    // the railing: panels along its edges (the material draws both sides)
    face(u0, v, u1, v + 1.0, depth - 0.03, RAILING);
    end(u0 + 0.02, v, v + 1.0, 0, depth - 0.03, false, RAILING);
    end(u1 - 0.02, v, v + 1.0, 0, depth - 0.03, true, RAILING);
  }
  return static_cast<int>((m.idx.size() - before) / 3);
}

}  // namespace fs::gen
