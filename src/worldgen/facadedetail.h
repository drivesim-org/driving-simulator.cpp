// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/facadedetail.ts @ v1.7.7 (+17: the map pipeline of the original's working tree)
/**
 * The real details of single walls, where they were measured (or, in the game's editor, drawn):
 * windows, doors, balconies, shop fronts and the plinth, wall by wall.
 *
 * A wall that has them gets them as simple geometry of its own – a dark glass pane with a light
 * frame and a sill for a window, a door leaf in a frame, a slab with a railing for a balcony, a
 * large pane for a shop window, a coloured band for the plinth – in a mesh with r, g, b per corner
 * (the tile's `fdet`).  Its corners in the building mesh are listed in `bldgObs` (first corner,
 * how many): the game draws no window grid of its own there (src/render/facadedetail).
 *
 * Positions on a wall are in wall metres: u along a→b, v up from its base.
 *
 * Translated: matchWall, emitWallDetail, the colours and distances.  Not translated: the readers
 * of the pipeline's files (loadObservedFacades, loadObservedBarriers – the game gets its facts
 * from patches), BARRIER_LOOK (hedges and fences: mapgen/greenery) and detailSections (the tile
 * writer).
 */
#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "worldgen/meshacc.h"

namespace fs::gen {

using RGB = std::array<int, 3>;
using XZ = std::array<double, 2>;

/** "#b4583e" → [180, 88, 62]; anything else: nothing (mapgen/observed.ts rgbOf) */
std::optional<RGB> rgbOf(const std::string& s);

struct ObservedPlinth {
  double h = 0;
  /** "#rrggbb" ('' none measured: the wall's colour, darker) */
  std::string colour;
};

/** One measured wall. */
struct ObservedWall {
  XZ a{0, 0};
  XZ b{0, 0};
  /** (the original's `base?`: NaN – not given) */
  std::optional<double> base;
  /** [u0, v0, u1, v1] each */
  std::vector<std::array<double, 4>> windows;
  std::vector<std::array<double, 4>> doors;
  /** [u0, u1, v, depth] each */
  std::vector<std::array<double, 4>> balconies;
  std::optional<ObservedPlinth> plinth;
  std::vector<std::array<double, 4>> shopfront;
};

/** how far the ends of a wall of the model may lie from the measured ends (metres) */
constexpr double MATCH_TOLERANCE = 0.5;

struct WallMatch {
  const ObservedWall* wall = nullptr;
  XZ A{0, 0};
  XZ B{0, 0};
};

/**
 * The measured wall that is this wall of the model: both ends on the ground
 * (the corners furthest apart along it, seen from above) within
 * MATCH_TOLERANCE of the measured ends, either way round.  A and B: the
 * model's ends, A the one at the measured `a`.  (`wall` null: none)
 */
WallMatch matchWall(const double* poly, size_t off, size_t n, double ux, double uz, const std::vector<ObservedWall>& walls);

/**
 * The details of a measured wall into `m` (r, g, b per corner).  A → B: the
 * wall's foot (the model's ends), (nx, nz) the way it faces (level, of
 * length 1), `base` its foot, `top` its highest point (nothing is put above it),
 * `wallCol` its colour (the plinth's when none was measured).  Returns the
 * number of triangles.
 */
int emitWallDetail(MeshAcc& m, const ObservedWall& w, XZ A, XZ B, double nx, double nz, double base, double top, RGB wallCol);

}  // namespace fs::gen
