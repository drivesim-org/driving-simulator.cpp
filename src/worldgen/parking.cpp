// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/parking.ts @ v1.7.7 (+17)
#include "worldgen/parking.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"

namespace fs::gen {

namespace {

/** The minor roads that make a junction a mere driveway. */
bool minorArm(const Arm& a) { return (a.edge->flags & EF_MINOR_SERVICE) != 0 || a.edge->tier == 0; }

/** How far from its node parking keeps at one end of a road. */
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

}  // namespace fs::gen
