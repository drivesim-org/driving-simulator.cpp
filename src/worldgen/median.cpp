// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/median.ts @ v1.7.7 (+17)
/**
 * @file median.cpp
 * @brief Implementation of opposing-carriageway ray queries and dual-road median meshing.
 *
 * Cross-sections linearly interpolate elevation between the two carriageways (`y0 -> y1`) so
 * sloped or split-grade boulevards connect smoothly without seams. When both carriageways carry
 * `Edge::median`, ownership of central features (hedges and trees) is deterministically assigned
 * to the carriageway with the smaller `Edge::osm` ID.
 */
#include "worldgen/median.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "core/geom.h"
#include "core/js.h"
#include "world/tilefmt.h"
#include "world/types.h"
#include "world/xsection.h"

namespace fs::gen {

namespace {

/** Foliage RGB color used for `Layer::struct_` median hedge prisms. */
const std::vector<double> HEDGE = {58, 84, 44};

/** Deterministic FNV-1a-derived hash in `[0, 1)` matching `mapgen/parking.ts` `mix01` for repeatable tree heights. */
double mix01(std::initializer_list<double> v) {
  int32_t h = static_cast<int32_t>(0x811c9dc5u);
  for (double x : v) {
    h = jsImul(h ^ static_cast<int32_t>(static_cast<int64_t>(std::floor(x))), 0x01000193);
    h = jsImul(h ^ static_cast<int32_t>(static_cast<uint32_t>(h) >> 15), 0x2c1b3c6d);
  }
  h ^= static_cast<int32_t>(static_cast<uint32_t>(h) >> 13);
  h = jsImul(h, 0x297a2d39);
  return static_cast<double>(static_cast<uint32_t>(h) ^ (static_cast<uint32_t>(h) >> 16)) / 4294967296.0;
}

/**
 * Emits ground strips, optional parking apron, hedge prism + collision segments, and median trees
 * for one contiguous sequence of `MedianCut` samples.
 *
 * - Raises a `GM_KERB` vertical lip (`KERB_H`) along `g0` when the edge has no sidewalk on its
 *   median side.
 * - Splits median parking into a centered `GM_PAVING` strip (`5.0 m` when gap `>= 5.6 m`, `2.0 m`
 *   when `>= 2.4 m`) flanked by grass or paving.
 * - Restricts central `MEDIAN_HEDGE` (`0.9 m x 1.2 m` prism with end caps and `collSeg` barriers)
 *   and `MEDIAN_TREES` (`10 m` young trees on paved strips, `12 m` tall trees on grass, shifted
 *   `+1.2 m` beside a hedge) to the leading carriageway (`!shared || e.osm <= partner->osm`).
 */
void fillRun(const World& world, TileSet& ts, const Edge& e, const std::vector<MedianCut>& run, MedianStats& stats) {
  const int bits = e.median;
  // half of the gap if the other carriageway fills its own half too
  bool shared = true, leads = true;
  for (const MedianCut& c : run) shared = shared && c.partner->median != 0;
  for (const MedianCut& c : run) leads = leads && e.osm <= c.partner->osm;
  leads = !shared || leads;
  const auto at = [](const MedianCut& c, double d, double lift, std::vector<double>& out) {
    const double g = (d - c.g0) / jsMax(0.01, c.g1 - c.g0);
    out.push_back(c.x + c.nx * d);
    out.push_back(c.y0 + (c.y1 - c.y0) * jsMax(0, jsMin(1, g)) + lift);
    out.push_back(c.z + c.nz * d);
  };
  const auto mid = [](const MedianCut& c) { return (c.g0 + c.g1) / 2; };
  const auto far = [&](const MedianCut& c) { return shared ? mid(c) : c.g1; };
  const auto line = [&](const std::function<double(const MedianCut&)>& d, double lift) {
    std::vector<double> out;
    for (const MedianCut& c : run) at(c, d(c), lift, out);
    return out;
  };
  const auto g0 = [](const MedianCut& c) { return c.g0; };
  stats.km += (run.back().s - run.front().s) / 1000;

  // the surface: grass (or paving where cars park), raised behind a kerb where the carriageway has no pavement there
  const double own = medianSide(e) > 0 ? e.swL : e.swR;
  const bool parking = (bits & MEDIAN_PARKING) != 0;
  const auto depthOf = [](const MedianCut& c) { return c.g1 - c.g0 >= 5.6 ? 5.0 : c.g1 - c.g0 >= 2.4 ? 2.0 : 0.0; };
  const double kerbLift = own > 0 ? 0 : KERB_H;
  if (own <= 0) addBand(ts, Layer::ground, line(g0, 0), line(g0, KERB_H), {static_cast<double>(GM_KERB)}, 0, 0, 0);
  // (paving_stones: a paved strip – with young trees when trees are said too)
  const bool paved = (bits & MEDIAN_PAVED) != 0 && (bits & MEDIAN_GRASS) == 0;
  const int ground = paved ? GM_PAVING : (bits & MEDIAN_GRASS) != 0 || !parking ? GM_VERGE : GM_PAVING;
  if (parking) {
    // the paved strip in the middle, grass (or paving) either side of it
    const auto pin = [&](const MedianCut& c) { return jsMax(c.g0, mid(c) - depthOf(c) / 2); };
    const auto pout = [&](const MedianCut& c) { return jsMin(far(c), mid(c) + depthOf(c) / 2); };
    addBand(ts, Layer::ground, line(g0, kerbLift), line(pin, kerbLift), {static_cast<double>(ground)});
    addBand(ts, Layer::ground, line(pin, kerbLift), line(pout, kerbLift), {static_cast<double>(GM_PAVING)});
    if (!shared) addBand(ts, Layer::ground, line(pout, kerbLift), line(far, kerbLift), {static_cast<double>(ground)});
  } else {
    addBand(ts, Layer::ground, line(g0, kerbLift), line(far, kerbLift), {static_cast<double>(ground)});
  }
  if (!leads) return;

  // a hedge along the middle
  if (bits & MEDIAN_HEDGE) {
    const double w = 0.45;
    const double h = 1.2;
    const std::vector<double> a = line([&](const MedianCut& c) { return mid(c) - w; }, kerbLift);
    const std::vector<double> b = line([&](const MedianCut& c) { return mid(c) + w; }, kerbLift);
    const std::vector<double> aTop = line([&](const MedianCut& c) { return mid(c) - w; }, kerbLift + h);
    const std::vector<double> bTop = line([&](const MedianCut& c) { return mid(c) + w; }, kerbLift + h);
    addBand(ts, Layer::struct_, aTop, bTop, HEDGE);
    addBand(ts, Layer::struct_, a, aTop, HEDGE, 0, 0, 0);
    addBand(ts, Layer::struct_, b, bTop, HEDGE, 0, 0, 0);
    for (size_t i = 0; i + 1 < run.size(); i++) {
      std::vector<double> p, q;
      at(run[i], mid(run[i]), 0, p);
      at(run[i + 1], mid(run[i + 1]), 0, q);
      std::vector<double>& coll = ts.at(p[0], p[2]).collSeg;
      coll.insert(coll.end(), {p[0], p[2], q[0], q[2], jsMin(p[1], q[1]) - 0.2});
      stats.hedgeKm += jsHypot(q[0] - p[0], q[2] - p[2]) / 1000;
    }
    // the hedge's ends
    for (const size_t k : {static_cast<size_t>(0), run.size() - 1}) {
      const MedianCut& c = run[k];
      std::vector<double> p;
      at(c, mid(c) - w, kerbLift, p);
      at(c, mid(c) + w, kerbLift, p);
      at(c, mid(c) + w, kerbLift + h, p);
      at(c, mid(c) - w, kerbLift + h, p);
      addQuad(ts, Layer::struct_, p, HEDGE, 0, 0, 0);
    }
  }

  // trees along the middle, every 12 m (beside the hedge if there is one)
  if (bits & MEDIAN_TREES) {
    const double shift = (bits & MEDIAN_HEDGE) ? 1.2 : 0;
    double next = run[0].s + 4;
    for (const MedianCut& c : run) {
      if (c.s < next) continue;
      if (c.g1 - c.g0 < 1.6 + shift) continue;
      std::vector<double> p;
      at(c, mid(c) + shift, 0, p);
      const double h = paved ? 5 + 2 * mix01({static_cast<double>(e.osm), jsRound(c.s), 23}) : 9 + 5 * mix01({static_cast<double>(e.osm), jsRound(c.s), 23});
      std::vector<double>& trees = ts.at(p[0], p[2]).trees;
      trees.insert(trees.end(), {p[0], p[1], p[2], h, paved ? 3.0 : 0.0});
      stats.trees++;
      next = c.s + (paved ? 10 : 12);
    }
  }
  // (parked cars in a row along the middle: things of the tiles' lists – see the header)
}

}  // namespace

int medianSide(const Edge& e) { return e.lanesF > 0 ? 1 : -1; }

/**
 * Performs a spatial-grid ray query (`World::segmentsInBox`) perpendicular to `e` toward its
 * median side, intersecting same-layer one-way edges traveling anti-parallel (`dot <= -0.7`).
 * Returns the closest intersection with kerb-to-kerb median width `>= 0.8 m`.
 */
std::optional<MedianCut> lookAcross(const World& world, const Edge& e, double s, double reach) {
  PolySample tmp;
  samplePolyline(e.pl, s, tmp);
  const int side = medianSide(e);
  const double x = tmp.x;
  const double z = tmp.z;
  // travel direction and the normal towards the median
  const int dir = e.lanesF > 0 ? 1 : -1;
  const double tx = tmp.tx * dir;
  const double tz = tmp.tz * dir;
  const double nx = tmp.tz * side;
  const double nz = -tmp.tx * side;
  const double ex = x + nx * reach;
  const double ez = z + nz * reach;
  double best = JS_INF;
  const Edge* partner = nullptr;
  int bestSeg = 0;
  world.segmentsInBox(jsMin(x, ex) - 1, jsMin(z, ez) - 1, jsMax(x, ex) + 1, jsMax(z, ez) + 1, [&](const Edge& o, int seg) {
    if (&o == &e || o.layer != e.layer) return;
    const std::vector<double>& p = o.pl.pts;
    const double ax = p[seg * 3];
    const double az = p[seg * 3 + 2];
    const double dx = p[seg * 3 + 3] - ax;
    const double dz = p[seg * 3 + 5] - az;
    const double l = jsHypot(dx, dz);
    if (l < 1e-6) return;
    // a road running the other way only (one-way, or with lanes in our opposite direction)
    const int odir = o.lanesB == 0 ? 1 : o.lanesF == 0 ? -1 : 0;
    if (odir == 0) return;
    if (((dx * odir) / l) * tx + ((dz * odir) / l) * tz > -0.7) return;
    const double den = nx * dz - nz * dx;
    if (std::abs(den) < 1e-9) return;
    const double t = ((ax - x) * dz - (az - z) * dx) / den;
    const double u = ((ax - x) * nz - (az - z) * nx) / den;
    if (t <= 0.5 || t > reach || u < 0 || u > 1) return;
    if (t < best) {
      best = t;
      partner = &o;
      bestSeg = seg;
    }
  });
  if (!partner) return std::nullopt;
  const Edge& o = *partner;
  const double own = medianSide(e) > 0 ? e.swL : e.swR;
  const double px = x + nx * best;
  const double pz = z + nz * best;
  PolyProjection proj;
  projectOnPolyline(o.pl, px, pz, proj, bestSeg, bestSeg);
  // which side of the other carriageway faces this one: the side our centreline lies on
  const double theirs = medianSide(o) > 0 ? o.swL : o.swR;
  const double g0 = e.width / 2 + own;
  const double g1 = best - o.width / 2 - theirs;
  if (g1 - g0 < 0.8) return std::nullopt;
  MedianCut c;
  c.s = s;
  c.x = x;
  c.z = z;
  c.nx = nx;
  c.nz = nz;
  c.g0 = g0;
  c.g1 = g1;
  c.y0 = world.edgeY(e, s, x, z) + (own > 0 ? KERB_H : 0);
  c.y1 = world.edgeY(o, proj.s, px, pz) + (theirs > 0 ? KERB_H : 0);
  c.partner = &o;
  return c;
}

/**
 * Samples `lookAcross()` every `<= 4 m` along `[e.cutA + 1, e.len - e.cutB - 1]` for a one-way
 * edge carrying `Edge::median`, flushing contiguous runs whenever the opposing carriageway disappears
 * or jumps laterally by more than `6 m`.
 */
void medianOf(const World& world, TileSet& ts, const Edge& e, MedianStats& stats) {
  if (!e.median || (e.lanesF > 0 && e.lanesB > 0)) return;
  const double s0 = e.cutA + 1;
  const double s1 = e.len - e.cutB - 1;
  if (s1 - s0 < 4) return;
  const int n = static_cast<int>(jsMax(1, std::ceil((s1 - s0) / 4)));
  std::vector<std::optional<MedianCut>> cuts;
  for (int i = 0; i <= n; i++) cuts.push_back(lookAcross(world, e, s0 + ((s1 - s0) * i) / n));
  // runs of stations with the other carriageway in sight
  std::vector<MedianCut> run;
  const auto flush = [&] {
    if (run.size() >= 2) fillRun(world, ts, e, run, stats);
    run.clear();
  };
  for (const std::optional<MedianCut>& c : cuts) {
    if (c && !run.empty() && std::abs(c->g1 - run.back().g1) > 6) flush();
    if (c) run.push_back(*c);
    else flush();
  }
  flush();
}

MedianStats addMedians(const World& world, TileSet& ts, const std::function<bool(const Edge&)>& only) {
  MedianStats stats;
  const int64_t ne = static_cast<int64_t>(world.edges.size());
  for (int64_t i = 0; i < ne; i++) {
    const Edge* e = world.edges[i];
    if (!e || (only && !only(*e))) continue;
    medianOf(world, ts, *e, stats);
  }
  return stats;
}

}  // namespace fs::gen
