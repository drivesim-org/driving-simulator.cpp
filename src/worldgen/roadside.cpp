// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/roadside.ts @ v1.7.7 (+17)
#include "worldgen/roadside.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "core/js.h"
#include "world/tilefmt.h"

namespace fs::gen {

namespace {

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

}  // namespace fs::gen
