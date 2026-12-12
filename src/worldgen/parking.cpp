// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/parking.ts @ v1.7.7 (+17)
/**
 * @file parking.cpp
 * @brief Implementation of street-side parking clearance runs, bay layout, and deterministic car placement.
 */
#include "worldgen/parking.h"

#include <algorithm>
#include <cmath>

#include <cstdint>

#include "core/js.h"

namespace fs::gen {

namespace {

/** Returns true when `a` represents a minor service road or driveway (`EF_MINOR_SERVICE` or `tier == 0`). */
bool minorArm(const Arm& a) { return (a.edge->flags & EF_MINOR_SERVICE) != 0 || a.edge->tier == 0; }

/**
 * Computes parking setback from `arm`'s junction node:
 * - Map boundary or cul-de-sac: `cut + 0.5 m`.
 * - Plain 2-arm continuation joint: `cut` (zero extra setback).
 * - Continuation with only minor driveways: `cut + 1.5 m`.
 * - Real intersection: `max(cut + 5 m, stopS + 3 m)` (German StVO 5 m intersection rule).
 */
double endClearance(const Arm& arm) {
  const Node& node = *arm.node;
  if (node.ctrl == CTRL_MAP_END || node.arms.size() <= 1) return arm.cut + 0.5;
  size_t others = 0;
  size_t real = 0;
  for (const Arm* a : node.arms) {
    if (a == &arm) continue;
    others++;
    if (!minorArm(*a)) real++;
  }
  // a plain joint, or the continuing road and driveways off it
  if (others == 1 && real == 1) return arm.cut;
  if (real <= 1) return arm.cut + 1.5;
  return jsMax(arm.cut + 5, arm.stopS + 3);
}

}  // namespace

double bayPitch(int orient) { return orient == ORIENT_PERPENDICULAR ? 2.5 : orient == ORIENT_DIAGONAL ? 2.5 / std::sin(DIAGONAL_ANGLE) : 5.8; }

/**
 * Computes usable parking intervals along `e` by sorting and merging exclusion cuts around
 * crossings (`+/-5 m` zebra, `+/-2 m` other), bus stops (`+/-15 m`), barriers/signals/level
 * crossings (`+/-5 m`), and calming tables/chokers/chicanes/islands (`+/-6 m`).
 */
std::vector<std::array<double, 2>> parkingRuns(const Edge& e, const std::vector<EdgeFeature>& features) {
  const double a = endClearance(*e.armA);
  const double b = e.len - endClearance(*e.armB);
  if (b - a < 2) return {};
  std::vector<std::array<double, 2>> cut;
  for (const CrossingJson& x : e.xings) {
    const double around = x.k == XING_ZEBRA ? 5 : 2;
    cut.push_back({x.s - x.w / 2 - around, x.s + x.w / 2 + around});
  }
  for (const EdgeFeature& f : features) {
    if (f.kind == "bus_stop") cut.push_back({f.s - 15, f.s + 15});
    else if (f.kind == "crossing") cut.push_back({f.s - 5, f.s + 5});
    else if (f.kind == "barrier" || f.kind == "level_crossing" || f.kind == "signal") cut.push_back({f.s - 5, f.s + 5});
    // (no car on a raised table, a build-out or beside an island: mapgen/streetpaint.ts)
    else if (f.kind == "bump" && (f.calming == "table" || f.calming == "choker" || f.calming == "chicane" || f.calming == "island")) cut.push_back({f.s - 6, f.s + 6});
  }
  std::stable_sort(cut.begin(), cut.end(), [](const std::array<double, 2>& p, const std::array<double, 2>& q) { return p[0] < q[0]; });
  std::vector<std::array<double, 2>> runs;
  double from = a;
  for (const auto& [c0, c1] : cut) {
    if (c1 <= from) continue;
    if (c0 >= b) break;
    if (c0 > from) runs.push_back({from, c0});
    from = jsMax(from, c1);
  }
  if (b > from) runs.push_back({from, b});
  std::vector<std::array<double, 2>> out;
  for (const auto& r : runs)
    if (r[1] - r[0] >= 1) out.push_back(r);
  return out;
}

/**
 * Computes the complete bay list for `side`, centering bay runs inside each clearance stretch,
 * reserving `slant = parkWidth / tan(60 deg)` for diagonal stalls, assigning periodic `pt` tree
 * bulbs, and snapping mapped `StripTree` entries within `3 m` (preferring interior matches).
 */
std::optional<SideParking> sideParking(const Edge& e, int side, const std::vector<EdgeFeature>& features, const std::vector<StripTree>& trees) {
  const RoadSideJson* xs = side > 0 ? e.xl.get() : e.xr.get();
  if (!xs || !xs->p || *xs->p == PARK_NONE) return std::nullopt;
  const SideLayout lay = sideLayout(e.width / 2, side > 0 ? e.swL : e.swR, xs);
  if (!lay.park) return std::nullopt;
  const int orient = xs->po ? *xs->po : ORIENT_PARALLEL;
  const double pitch = bayPitch(orient);
  // diagonal bays reach further along the road at their far end: they start that much later
  const double slant = orient == ORIENT_DIAGONAL ? parkWidth(xs) / std::tan(DIAGONAL_ANGLE) : 0;
  // (the traffic beside the bays goes along a→b on the right, and on the left of a one-way road)
  const bool oneway = e.lanesF == 0 || e.lanesB == 0;
  const int along = side < 0 || oneway ? (e.lanesF > 0 ? 1 : -1) : -1;
  std::vector<Bay> bays;
  const double every = xs->pt ? *xs->pt : 0;
  for (const auto& [r0, r1] : parkingRuns(e, features)) {
    const double room = r1 - r0 - slant;
    const double n = std::floor(room / pitch + 1e-6);
    if (n < 1) continue;
    const double start = r0 + (along < 0 ? slant : 0) + (room - n * pitch) / 2;
    // a tree bulb every `every` metres, the first half of that from the start of the run
    double next = every > 0 ? r0 + jsMin(every / 2, jsMax(0, room / 2 - pitch / 2)) : JS_INF;
    for (double i = 0; i < n; i++) {
      Bay bay{start + i * pitch, start + (i + 1) * pitch, std::nullopt};
      const double mid = (bay.s0 + bay.s1) / 2;
      if (mid >= next) {
        bay.tree = -1;
        next = mid + every;
      }
      bays.push_back(bay);
    }
  }
  // the mapped trees: in the bay they stand in (or the nearest within 3 m)
  for (const StripTree& t : trees) {
    if (t.side != side) continue;
    Bay* best = nullptr;
    double bd = 3;
    for (Bay& b : bays) {
      const double d = (t.s < b.s0 ? b.s0 - t.s : t.s > b.s1 ? t.s - b.s1 : 0) + 0.001 * std::abs(t.s - (b.s0 + b.s1) / 2);
      if (d < bd) {
        bd = d;
        best = &b;
      }
    }
    if (best && (!best->tree || *best->tree < 0)) best->tree = t.osm;
  }
  SideParking p;
  p.side = side;
  p.xs = xs;
  p.lay = lay;
  p.orient = orient;
  p.inner = (*lay.park)[0];
  p.outer = (*lay.park)[1];
  p.along = along;
  p.bays = std::move(bays);
  return p;
}

/**
 * Deterministic 32-bit mixing hash matching JS `Math.floor(x) | 0` integer truncation and
 * unsigned 32-bit arithmetic, returning a uniform double in `[0, 1)`.
 */
double parkMix01(std::initializer_list<double> v) {
  uint32_t h = 0x811c9dc5u;
  for (const double x : v) {
    // (as the original's `Math.floor(x) | 0`: the whole number's lowest 32 bits)
    const uint32_t n = static_cast<uint32_t>(static_cast<uint64_t>(static_cast<int64_t>(std::floor(x))));
    h = (h ^ n) * 0x01000193u;
    h = (h ^ (h >> 15)) * 0x2c1b3c6du;
  }
  h ^= h >> 13;
  h *= 0x297a2d39u;
  return static_cast<double>(h ^ (h >> 16)) / 4294967296.0;
}

// --- 2.6 lane n --- (Zeichen 299: nobody stands on a zigzag line – the bays it runs along stay free)
bool bayOnZigzag(const Edge& e, int side, double s0, double s1) {
  const int bit = side > 0 ? 1 : 2;
  if ((e.zigzag & bit) != 0) return true;
  const std::vector<double>& zs = e.zigzagRuns;
  for (size_t i = 0; i + 3 <= zs.size(); i += 3)
    if ((static_cast<int>(zs[i + 2]) & bit) != 0 && s1 > zs[i] && s0 < zs[i + 1]) return true;
  return false;
}
// --- lane n: end ---

/**
 * Spawns static `ParkedCar` records for occupied bays of `p`.
 *
 * Skips tree bulbs and Zeichen 299 zigzags, determines occupancy/model/color/nose-in reversal
 * via `parkMix01`, projects diagonal/perpendicular footprints across `depth` (rejecting models
 * that overhang by `> 2 cm`), lifts onto kerbs when parked on/half-on kerb, and encodes yaw as
 * `atan2(-dx, -dz)`.
 */
std::vector<ParkedCar> carsOf(const World& world, const Edge& e, const SideParking& p) {
  std::vector<ParkedCar> cars;
  if (!p.xs) return cars;
  const double osm = static_cast<double>(e.osm);
  const double share = p.xs->pq ? *p.xs->pq : 0.6 + 0.2 * parkMix01({osm, static_cast<double>(p.side), 17});
  const int along = p.along;
  const double mid = (p.inner + p.outer) / 2;
  const double kerbH = p.lay.kerbH;
  const int how = p.xs->p ? *p.xs->p : PARK_NONE;
  const double lift = how == PARK_ON_KERB ? kerbH : how == PARK_HALF_ON_KERB ? kerbH / 2 : 0;
  const double depth = p.outer - p.inner;
  PolySample tmp;
  for (size_t i = 0; i < p.bays.size(); i++) {
    const Bay& bay = p.bays[i];
    if (bay.tree) continue;
    if (bayOnZigzag(e, p.side, bay.s0, bay.s1)) continue;  // (2.6 lane n)
    const double n = static_cast<double>(i), side = static_cast<double>(p.side);
    if (parkMix01({osm, side, n, 3}) >= share) continue;
    const double r = parkMix01({osm, side, n, 5}), q = parkMix01({osm, side, n, 7});
    // (which kind and colour of car: white, black, grey and silver the most)
    const int model = r < 0.3 ? 0 : r < 0.62 ? 1 : r < 0.88 ? 2 : 3;
    const int colour = std::min(PARKED_COLOUR_COUNT - 1, static_cast<int>(std::floor(q * 12)));
    const ParkedModel& m = PARKED_MODELS[model];
    double s = (bay.s0 + bay.s1) / 2;
    double off = mid;
    samplePolyline(e.pl, s, tmp);
    double dx = tmp.tx * along;
    double dz = tmp.tz * along;
    if (p.orient != ORIENT_PARALLEL) {
      // nose towards the kerb (most), turned by the bay's angle in the direction of travel
      const double ang = p.orient == ORIENT_DIAGONAL ? DIAGONAL_ANGLE : 3.141592653589793 / 2;
      // outward normal of this side
      const double ox = tmp.tz * p.side;
      const double oz = -tmp.tx * p.side;
      const double nose = p.orient == ORIENT_PERPENDICULAR && parkMix01({osm, side, n, 11}) < 0.2 ? -1 : 1;
      dx = (std::cos(ang) * tmp.tx * along + std::sin(ang) * ox) * nose;
      dz = (std::cos(ang) * tmp.tz * along + std::sin(ang) * oz) * nose;
      // the middle of a slanted bay lies half its slant further along
      if (p.orient == ORIENT_DIAGONAL) s += (depth / std::tan(DIAGONAL_ANGLE) / 2) * along;
      // the car's length across the strip: keep it in, from the outer edge
      const double across = m.len * std::sin(ang) + m.wid * std::cos(ang);
      if (across > depth + 0.02) continue;
      off = jsMax(p.inner + across / 2, p.outer - across / 2 - 0.15);
    }
    samplePolyline(e.pl, s, tmp);
    ParkedCar c;
    c.x = tmp.x + tmp.tz * off * p.side;
    c.z = tmp.z - tmp.tx * off * p.side;
    c.y = world.edgeY(e, s, c.x, c.z) + lift;
    c.yaw = std::atan2(-dx, -dz);
    c.model = model;
    c.colour = colour;
    cars.push_back(c);
  }
  return cars;
}

}  // namespace fs::gen
