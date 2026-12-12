// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/facadedetail.ts @ v1.7.7 (+17: the map pipeline of the original's working tree)
/**
 * @file facadedetail.h
 * @brief Explicit 3D facade-detail geometry for measured or editor-authored building walls.
 *
 * Replaces the procedural window-grid shader on specific walls with explicit RGB-vertex geometry
 * in `BldgTile::fdet` (windows with recessed dark panes, 4-bar frames, and protruding sills;
 * 3-bar framed doors; dark-framed shopfronts; full-width base plinths; and projecting balcony
 * slabs with 3-sided railings). Matched walls are simultaneously recorded in `BldgTile::bldgObs`
 * by `worldgen/buildings.cpp` so `src/render/facadedetail` disables procedural windows on those
 * triangles.
 *
 * ### Local Wall Frame
 * Openings are specified in wall meters: `u` increases horizontally from endpoint `a` toward `b`,
 * and `v` rises vertically from the wall foot (`base`). Outward standoffs (`0.025..0.06 m`)
 * exceed the tile format's `2 cm` position quantization step so panes and frames never Z-fight
 * against the parent wall surface.
 */
#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "worldgen/meshacc.h"

namespace fs::gen {

/** 8-bit integer RGB triple `[r, g, b]` in `0..255`. */
using RGB = std::array<int, 3>;
/** 2D horizontal world coordinate `[x, z]` in meters. */
using XZ = std::array<double, 2>;

/** Parses a 7-character `#rrggbb` CSS hex string into an `RGB` triple; returns `std::nullopt` on invalid syntax. */
std::optional<RGB> rgbOf(const std::string& s);

/** Measured or editor-authored base plinth strip along the foot of a wall. */
struct ObservedPlinth {
  /** Height of the plinth band above the wall base (m). */
  double h = 0;
  /** Optional `#rrggbb` color override; when empty/invalid, defaults to `0.72 * wallCol`. */
  std::string colour;
};

/** Measured opening layout for a single wall segment spanning ground endpoints `a -> b`. */
struct ObservedWall {
  XZ a{0, 0};
  XZ b{0, 0};
  /** Optional base elevation (m) used to disambiguate vertically stacked walls sharing footprint corners. */
  std::optional<double> base;
  /** Window openings as `[u0, v0, u1, v1]` wall-meter rectangles. */
  std::vector<std::array<double, 4>> windows;
  /** Door openings as `[u0, v0, u1, v1]` wall-meter rectangles. */
  std::vector<std::array<double, 4>> doors;
  /** Projecting balconies as `[u0, u1, v, depth]` (horizontal span, deck height, projection depth `<= 3.0 m`). */
  std::vector<std::array<double, 4>> balconies;
  std::optional<ObservedPlinth> plinth;
  /** Commercial shopfront windows as `[u0, v0, u1, v1]` wall-meter rectangles. */
  std::vector<std::array<double, 4>> shopfront;
};

/** Maximum horizontal distance (m) permitted between a LoD2 wall's endpoints and an `ObservedWall`'s `(a, b)`. */
constexpr double MATCH_TOLERANCE = 0.5;

/** Result of `matchWall()`: matched `ObservedWall` (or null) paired with the model wall's oriented endpoints `A -> B`. */
struct WallMatch {
  const ObservedWall* wall = nullptr;
  XZ A{0, 0};
  XZ B{0, 0};
};

/**
 * Matches a LoD2 wall polygon (`n` stride-3 vertices starting at `poly + off`, horizontal axis
 * `(ux, uz)`) against `walls`.
 *
 * Extracts the wall's minimum Y `foot` and extremal XZ endpoints along `(ux, uz)`, checks any
 * specified `ObservedWall::base` within `0.3 m`, and matches endpoints `(p, q)` against `(w.a, w.b)`
 * in either order within `MATCH_TOLERANCE`, returning `A` aligned with `w.a` and `B` with `w.b`.
 */
WallMatch matchWall(const double* poly, size_t off, size_t n, double ux, double uz, const std::vector<ObservedWall>& walls);

/**
 * Emits explicit 3D facade geometry (plinth, windows + frames + sills, doors, shopfronts, and
 * balcony slabs + railings) for `w` into RGB-attribute `MeshAcc m`.
 *
 * `A -> B` defines the model wall baseline, `(nx, nz)` is the unit horizontal outward normal,
 * `[base, top]` bounds valid vertical extents, and `wallCol` provides the fallback darkened plinth
 * tint. Returns the number of triangles added.
 */
int emitWallDetail(MeshAcc& m, const ObservedWall& w, XZ A, XZ B, double nx, double nz, double base, double top, RGB wallCol);

}  // namespace fs::gen
