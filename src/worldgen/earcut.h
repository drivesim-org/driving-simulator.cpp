// SPDX-License-Identifier: AGPL-3.0-only
// Origin: earcut 3.2.4 (https://github.com/mapbox/earcut, ISC licence – NOTICE.md), src/earcut.js
/**
 * Polygons cut into triangles, as the map's build cuts them: the build uses the npm package
 * earcut 3.2.4, the game's engine three.js's older copy (engine/curves.h, 3.0.2) – the two choose
 * other triangles for the same outline now and then, and a road made anew in the game is to be
 * the road of the map to the corner.
 *
 * Polygons without holes only (what the road mesher cuts: junction areas): the original's hole
 * bridging is not translated.
 */
#pragma once

#include <cstdint>
#include <vector>

namespace fs::gen {

/** The triangles (three indices each) of the polygon x0, y0, x1, y1, … (`dim` numbers per corner, the first two used). */
std::vector<uint32_t> earcut(const std::vector<double>& data, int dim = 2);

}  // namespace fs::gen
