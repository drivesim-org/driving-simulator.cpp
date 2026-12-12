// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/roadside.ts @ v1.7.7 (+17)
/**
 * @file roadside.cpp
 * @brief Implementation of kerbed roadside beds, verge trees, and parking-strip tree bulbs.
 *
 * Uses `parkMix01` (`worldgen/parking.h`) seeded by `(e.osm, side, round(s), salt)` so generated
 * tree heights are bit-identical between offline map builds and live editor regenerations.
 */
#include "worldgen/roadside.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

#include "core/geom.h"
#include "core/js.h"
#include "world/tilefmt.h"
#include "world/xsection.h"
#include "worldgen/parking.h"

namespace fs::gen {

namespace {

/** Samples a point at `(s, off)` along `e` at height `World::edgeY + lift` and appends `(x, y, z)` to `out`. */
void at(World& world, const Edge& e, double s, double off, double lift, std::vector<double>& out) {
  PolySample tmp;
  samplePolyline(e.pl, s, tmp);
  const double x = tmp.x + tmp.tz * off;
  const double z = tmp.z - tmp.tx * off;
  out.push_back(x);
  out.push_back(world.edgeY(e, s, x, z) + lift);
  out.push_back(z);
}

}  // namespace

/**
 * Subdivides `[s0, s1]` into `<= 3 m` steps to emit a curved kerbed bed (`GM_KERB` lane-facing
 * wall, `top` surface deck, and `GM_KERB` front/back caps) into `Layer::ground`.
 */
void kerbedBox(World& world, TileSet& ts, const Edge& e, int side, double s0, double s1, double o0, double o1, double h, int top) {
  const int k = static_cast<int>(jsMax(1, std::ceil((s1 - s0) / 3)));
  std::vector<double> inner, innerTop, outerTop;
  for (int i = 0; i <= k; i++) {
    const double s = s0 + ((s1 - s0) * i) / k;
    at(world, e, s, side * o0, 0, inner);
    at(world, e, s, side * o0, h, innerTop);
    at(world, e, s, side * o1, h, outerTop);
  }
  // (the kerb faces the lanes; the top lies level with the kerb)
  PolySample tmp;
  samplePolyline(e.pl, (s0 + s1) / 2, tmp);
  const double nx = -tmp.tz * side;
  const double nz = tmp.tx * side;
  addBand(ts, Layer::ground, inner, innerTop, {static_cast<double>(GM_KERB)}, nx, 0, nz);
  addBand(ts, Layer::ground, innerTop, outerTop, {static_cast<double>(top)});
  const double ends[2][2] = {{s0, -1}, {s1, 1}};
  for (const auto& end : ends) {
    const double s = end[0], dir = end[1];
    std::vector<double> q;
    at(world, e, s, side * o0, 0, q);
    at(world, e, s, side * o1, 0, q);
    at(world, e, s, side * o1, h, q);
    at(world, e, s, side * o0, h, q);
    addQuad(ts, Layer::ground, q, {static_cast<double>(GM_KERB)}, tmp.tx * dir, 0, tmp.tz * dir);
  }
}

// --- 2.6 lane n ---
/**
 * Places young verge trees every `10 m` (starting `4 m` past `e.cutA + 1`, stopping `3 m` before
 * `e.len - e.cutB - 1`), verifying each trunk against `World::surfaceAt` so trees never spawn in
 * intersecting side roads or junction decks.
 */
int vergeTreesOf(World& world, TileSet& ts, const Edge& e) {
  int count = 0;
  const double s0 = e.cutA + 1;
  const double s1 = e.len - e.cutB - 1;
  if (s1 - s0 < 3) return 0;
  SurfaceHit hit;
  for (const int side : {1, -1}) {
    const RoadSideJson* xs = side > 0 ? e.xl.get() : e.xr.get();
    if (!xs || !xs->vt || *xs->vt == 0) continue;
    const double sw = side > 0 ? e.swL : e.swR;
    const double lift = sw > 0 ? (side > 0 ? e.kerbL : e.kerbR) : 0;
    const SideLayout lay = sideLayout(e.width / 2, sw, xs);
    if (!lay.verge || (*lay.verge)[1] - (*lay.verge)[0] < 0.8) continue;
    const double mid = ((*lay.verge)[0] + (*lay.verge)[1]) / 2;
    for (double s = s0 + 4; s < s1 - 3; s += 10) {
      std::vector<double> p;
      at(world, e, s, side * mid, lift, p);
      // (free of other roads and junctions)
      if (world.surfaceAt(p[0], p[2], p[1] + 0.5, hit) && (hit.node || (hit.edge && hit.edge != &e))) continue;
      const double h = 5 + 2 * parkMix01({static_cast<double>(e.osm), static_cast<double>(side), jsRound(s), 41});
      std::vector<double>& trees = ts.at(p[0], p[2]).trees;
      trees.insert(trees.end(), {jsRound(p[0] * 10) / 10, jsRound(p[1] * 10) / 10, jsRound(p[2] * 10) / 10, jsRound(h * 10) / 10, 3.0});
      count++;
    }
  }
  return count;
}

/**
 * Converts `Bay::tree` slots produced by `sideParking(e, side)` into kerbed `GM_VERGE` beds
 * (clamped to `<= 4.5 m` length and skipped for `PARK_ON_KERB` strips) plus `8..13 m` street trees.
 */
int treeBulbsOf(World& world, TileSet& ts, const Edge& e) {
  int count = 0;
  for (const int side : {1, -1}) {
    const RoadSideJson* xs = side > 0 ? e.xl.get() : e.xr.get();
    if (!xs || !xs->p || *xs->p == PARK_NONE || !xs->pt || !(*xs->pt > 0)) continue;
    const std::optional<SideParking> p = sideParking(e, side);
    if (!p) continue;
    const double half = e.width / 2;
    const double kh = p->lay.kerbH > 0.05 ? p->lay.kerbH : KERB_H;
    for (const Bay& b : p->bays) {
      if (!b.tree) continue;
      const double sm = (b.s0 + b.s1) / 2;
      // (the bed reaches from just beside the lanes to the kerb; on the pavement only the tree)
      const double o0 = p->inner + 0.15;
      const double o1 = jsMin(p->outer, half);
      const double len = jsMin(b.s1 - b.s0 - 0.3, 4.5);
      if (o1 - o0 > 0.6 && *xs->p != PARK_ON_KERB) kerbedBox(world, ts, e, side, sm - len / 2, sm + len / 2, o0, o1, kh, GM_VERGE);
      std::vector<double> q;
      at(world, e, sm, side * ((p->inner + p->outer) / 2), kh, q);
      const double h = 8 + 5 * parkMix01({static_cast<double>(e.osm), static_cast<double>(side), jsRound(sm), 31});
      std::vector<double>& trees = ts.at(q[0], q[2]).trees;
      trees.insert(trees.end(), {jsRound(q[0] * 10) / 10, jsRound(q[1] * 10) / 10, jsRound(q[2] * 10) / 10, jsRound(h * 10) / 10, 0.0});
      count++;
    }
  }
  return count;
}
// --- lane n: end ---

}  // namespace fs::gen
