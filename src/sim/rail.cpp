// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/sim/rail.ts @ v1.7.7
/**
 * @file src/sim/rail.cpp
 * @brief Implementation of rail track graph geometry, curvature limits, switch/diamond
 *        interlocking, Dijkstra line routing, articulated trail kinematics, AI
 *        braking/dwell control, and 2D SAT car-vs-rail collision detection.
 */
#include "sim/rail.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <unordered_set>

#include "core/js.h"
#include "core/random.h"
#include "world/stops.h"

namespace fs {

namespace {

constexpr double INF = std::numeric_limits<double>::infinity();
constexpr double TRAIL_STEP = 0.5;
/** switches are followed up to this change of direction (cos 42°): sharper is a crossing track, not a way on */
constexpr double MAX_TURN_COS = 0.74;
/** the slowest a tram of the timetable runs to keep to it (m/s) – earlier than that, it waits at the stop */
constexpr double PACE_MIN = 4;
/** a tram whose trip has ended goes when it is further than this from the player (m) */
constexpr double RETIRE_NEAR = 120;
/** (2.2.0) how long a rail vehicle stands nose to nose with another before it gives way (s) */
constexpr double HEAD_ON_GIVE = 30;
/** a tram this far from where its trip is by the timetable (m) is put there anew, out of the player's sight */
constexpr double MISPLACED = 300;
/** a tram of a line on its way to its next stop: each metre off its line counts as this many (RailTraffic::wayTo) … */
constexpr double LINE_GAP_COST = 50;
/** … and at most about this many metres off it are taken (over a gap in the line's list of pieces) */
constexpr double LINE_GAP_REACH = 300;

double clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

RailSample tmp;

std::string key(int path, int dir) { return std::to_string(path) + ":" + std::to_string(dir); }

}  // namespace

// ---------------------------------------------------------------------------
// consists
// ---------------------------------------------------------------------------

/**
 * Returns the baseline `Consist` table keyed by rail kind (`RAIL_TRAM`,
 * `RAIL_LIGHT`, `RAIL_TRAIN`). Units: lengths/widths/heights in `m`, `vmax` in
 * `m/s`, `accel`/`brake` in `m/s^2`.
 */
const std::map<int, Consist>& CONSISTS() {
  static auto* t = new std::map<int, Consist>{
      // a low-floor city tram of three sections
      {RAIL_TRAM, Consist{3, 9.4, 0.7, 2.4, 3.35, 13.9, 1.0, 1.3, {RAIL_TRAM, RAIL_LIGHT}, {}, {}, {}}},
      // a regional tram that also uses railway lines
      {RAIL_LIGHT, Consist{3, 11.8, 0.8, 2.65, 3.6, 19.4, 1.0, 1.2, {RAIL_TRAM, RAIL_LIGHT, RAIL_TRAIN}, {}, {}, {}}},
      // a regional train of three coaches
      {RAIL_TRAIN, Consist{3, 23, 1.0, 2.85, 4.0, 25, 0.7, 0.9, {RAIL_TRAIN, RAIL_LIGHT}, {}, {}, {}}},
  };
  return *t;
}

/**
 * Builds and caches the ordered `CarRole` array (front-to-back) for consist `c`,
 * accounting for multi-unit double traction (`units`) with inter-unit couplings
 * (`couple`, default `1.3 m`) and optional unpowered rear `trailer` bodies.
 */
const std::vector<CarRole>& carLayout(const Consist& c) {
  static auto* layouts = new std::unordered_map<const Consist*, std::vector<CarRole>>();
  auto it = layouts->find(&c);
  if (it != layouts->end()) return it->second;
  std::vector<CarRole> list;
  const int units = std::max(1, c.units.value_or(1));
  const double couple = c.couple.value_or(1.3);
  double at = 0;
  for (int u = 0; u < units; u++) {
    for (int i = 0; i < c.cars; i++) {
      const bool last = i == c.cars - 1;
      CarRole r;
      r.unit = u;
      r.start = at;
      r.len = c.carLen;
      r.front = i == 0;
      r.back = last;
      r.lampsFront = u == 0 && i == 0;
      r.lampsBack = false;
      r.trailer = false;
      r.panto = c.cars == 1 || i == (c.cars - 1) / 2;
      r.bellows = !last;
      list.push_back(r);
      at += c.carLen + (last ? couple : c.gap);
    }
  }
  if (c.trailer && *c.trailer != 0) {
    CarRole r;
    r.unit = units;
    r.start = at;
    r.len = *c.trailer;
    r.trailer = true;
    list.push_back(r);
  }
  list.back().lampsBack = true;
  return layouts->emplace(&c, std::move(list)).first->second;
}

double consistLength(const Consist& c) {
  const std::vector<CarRole>& l = carLayout(c);
  const CarRole& last = l.back();
  return last.start + last.len;
}

const Consist* consistOf(int kind, const TramSet& set) {
  const std::map<int, Consist>& all = CONSISTS();
  auto it = all.find(kind);
  const Consist& base = it != all.end() ? it->second : all.at(RAIL_TRAM);
  if (set == "single" || kind == RAIL_TRAIN) return &base;
  static auto* variants = new std::map<std::string, Consist>();
  const std::string k = std::to_string(kind) + ":" + set;
  auto v = variants->find(k);
  if (v == variants->end()) {
    Consist c = base;
    if (set == "double") {
      c.units = 2;
      c.couple = 1.3;
    } else {
      c.trailer = kind == RAIL_LIGHT ? 14 : 12.4;
      c.couple = 1.1;
    }
    v = variants->emplace(k, c).first;
  }
  return &v->second;
}

/**
 * Computes relative total mass and motorized (driven) mass in units of one
 * single powered consist (`trailer` contributes `0.8 * trailerLen / unitLen`
 * unpowered mass). Used by `TramDriver::step()` to scale tractive acceleration.
 */
ConsistMass consistMass(const Consist& c) {
  const int units = std::max(1, c.units.value_or(1));
  const double unitLen = c.cars * c.carLen;
  const double trailer = c.trailer && *c.trailer != 0 ? (*c.trailer / unitLen) * 0.8 : 0;
  return ConsistMass{units + trailer, static_cast<double>(units)};
}

// ---------------------------------------------------------------------------
// Trail
// ---------------------------------------------------------------------------

Trail::Trail(int nIn)
    : n(nIn),
      x(static_cast<size_t>(nIn), 0),
      y(static_cast<size_t>(nIn), 0),
      z(static_cast<size_t>(nIn), 0),
      path(static_cast<size_t>(nIn), 0),
      s(static_cast<size_t>(nIn), 0),
      dir(static_cast<size_t>(nIn), 0) {}

void Trail::push(double px, double py, double pz, int pathIn, double sIn, int dirIn) {
  head = (head + 1) % n;
  const size_t h = static_cast<size_t>(head);
  x[h] = px;
  y[h] = py;
  z[h] = pz;
  path[h] = pathIn;
  s[h] = static_cast<float>(sIn);
  dir[h] = static_cast<int8_t>(dirIn);
  if (count < n) count++;
}

// ---------------------------------------------------------------------------
// RailNetwork
// ---------------------------------------------------------------------------

/**
 * Constructs the track graph from map `RailJson` polylines:
 *  1. Computes cumulative planar arc lengths `cum` (m) and local curve speed
 *     limits `cap[i] = sqrt(1.1 * ((la + lb) / 2) / turn)` over `+-2` vertex
 *     spans (limiting lateral acceleration to `1.1 m/s^2` where `turn > 0.01 rad`).
 *  2. Indexes every 4th vertex into 200 m spatial hash buckets (`cells_`).
 *  3. Detects parallel double-track pairs (`2..8 m` apart, `|dot| >= 0.9`) at
 *     each piece's midpoint and sets `p.way` (`+1` or `-1`) for right-hand
 *     running; isolated single tracks stay `way = 0` (bidirectional).
 *  4. Discovers all switches and level diamond crossings via `findCrossings()`.
 */
RailNetwork::RailNetwork(const std::vector<RailJson>& rails) {
  for (const RailJson& r : rails) {
    const size_t n = r.p.size() / 3;
    RailPath p;
    p.kind = r.k;
    p.pts.assign(r.p.begin(), r.p.begin() + static_cast<long>(n * 3));
    p.cum.assign(n, 0);
    const std::vector<double>& pts = p.pts;
    for (size_t i = 1; i < n; i++) p.cum[i] = p.cum[i - 1] + std::hypot(pts[i * 3] - pts[i * 3 - 3], pts[i * 3 + 2] - pts[i * 3 - 1]);
    p.cap.assign(n, 99.0f);
    // radius of the curve through the points a dozen metres before and behind: v² / r stays gentle
    for (size_t i = 0; i < n; i++) {
      const size_t a = i >= 2 ? i - 2 : 0;
      const size_t b = std::min(n - 1, i + 2);
      if (a == i || b == i) continue;
      const double ax = pts[i * 3] - pts[a * 3];
      const double az = pts[i * 3 + 2] - pts[a * 3 + 2];
      const double bx = pts[b * 3] - pts[i * 3];
      const double bz = pts[b * 3 + 2] - pts[i * 3 + 2];
      const double la = std::hypot(ax, az);
      const double lb = std::hypot(bx, bz);
      if (la < 0.5 || lb < 0.5) continue;
      const double turn = std::abs(std::atan2(ax * bz - az * bx, ax * bx + az * bz));
      if (turn > 0.01) p.cap[i] = static_cast<float>(std::sqrt(1.1 * ((la + lb) / 2 / turn)));
    }
    p.len = n > 0 ? p.cum[n - 1] : 0;
    p.a = r.a;
    p.b = r.b;
    p.stops = r.st;
    for (size_t i = 0; i < p.stops.size(); i++) {
      p.stopNames.push_back(i < r.sn.size() ? r.sn[i] : "");
      p.stopSides.push_back(i < r.ss.size() ? r.ss[i] : 0);
    }
    p.wire = r.e ? *r.e : -1;
    p.way = 0;
    paths.push_back(std::move(p));
  }
  for (size_t pi = 0; pi < paths.size(); pi++) {
    const RailPath& p = paths[pi];
    const size_t n = p.cum.size();
    for (size_t i = 0; i < n; i += 4) {
      std::vector<double>& list = cells_[cell(p.pts[i * 3], p.pts[i * 3 + 2])];
      list.push_back(static_cast<double>(pi));
      list.push_back(p.cum[i]);
    }
  }
  // double track: on which side does the neighbouring track lie?
  for (size_t pi = 0; pi < paths.size(); pi++) {
    RailPath& p = paths[pi];
    const size_t n = p.cum.size();
    if (n < 2) continue;
    const size_t m = n >> 1;
    const size_t a = m >= 1 ? m - 1 : 0;
    const double mx = (p.pts[a * 3] + p.pts[m * 3]) / 2;
    const double mz = (p.pts[a * 3 + 2] + p.pts[m * 3 + 2]) / 2;
    double tx = p.pts[m * 3] - p.pts[a * 3];
    double tz = p.pts[m * 3 + 2] - p.pts[a * 3 + 2];
    double tl = std::hypot(tx, tz);
    if (tl == 0) tl = 1;
    tx /= tl;
    tz /= tl;
    double best = 9;
    int side = 0;
    std::unordered_set<int> seen;
    for (int cx = -1; cx <= 1; cx++) {
      for (int cz = -1; cz <= 1; cz++) {
        const std::vector<double>& list = near(mx + cx * 200, mz + cz * 200);
        for (size_t k = 0; k < list.size(); k += 2) {
          const int qi = static_cast<int>(list[k]);
          if (qi == static_cast<int>(pi) || seen.count(qi)) continue;
          seen.insert(qi);
          const RailPath& q = paths[static_cast<size_t>(qi)];
          for (size_t j = 1; j < q.cum.size(); j++) {
            // nearest point of this stretch of the other track
            const double x0 = q.pts[j * 3 - 3];
            const double z0 = q.pts[j * 3 - 1];
            const double dx = q.pts[j * 3] - x0;
            const double dz = q.pts[j * 3 + 2] - z0;
            const double l2 = dx * dx + dz * dz;
            if (l2 < 1e-6) continue;
            const double u = clamp(((mx - x0) * dx + (mz - z0) * dz) / l2, 0, 1);
            const double ox = x0 + dx * u - mx;
            const double oz = z0 + dz * u - mz;
            const double d = std::hypot(ox, oz);
            // a neighbour runs alongside, two to eight metres away
            if (d < 2 || d >= best || std::abs(dx * tx + dz * tz) / std::sqrt(l2) < 0.9) continue;
            best = d;
            // left of the drawn direction (x east, z south): the cross product tells
            side = tx * oz - tz * ox < 0 ? 1 : -1;
          }
        }
      }
    }
    p.way = side;
  }
  findCrossings();
}

namespace {

/**
 * Computes the stand-off clearance radius (m) ahead of a track crossing or
 * switch converging at angle `theta` (rad):
 *   `r = clamp((H + 0.4) / sin(theta) + H * |cos(theta)| / sin(theta), 3.5, 30.0)`,
 * where `H = 1.6 m` covers half the widest rail vehicle plus margin and `sin(theta)`
 * is floored at `sin(5 deg)` so shallow turnouts remain bounded at `30 m`.
 */
double crossingRoom(double theta) {
  const double H = 1.6;
  const double sn = std::max(std::sin(theta), std::sin(5 * M_PI / 180));
  const double cs = std::abs(std::cos(theta));
  return std::clamp((H + 0.4) / sn + (H * cs) / sn, 3.5, 30.0);
}

}  // namespace

/**
 * Populates `crossings` and per-path lookup `crossingsOn`:
 *  1. **Junctions / switches**: every track endpoint where `>= 3` pieces meet;
 *     clearance radius uses the shallowest divergence angle among outgoing arms.
 *  2. **Level diamond crossings**: hashes all segments into 25 m grid cells and
 *     finds interior 2D segment intersections (`sp, sq` at least `1 m` from ends)
 *     within `2 m` elevation (`|yp - yq| <= 2 m`, excluding grade-separated bridges).
 */
void RailNetwork::findCrossings() {
  crossings.clear();
  crossingsOn.assign(paths.size(), {});
  RailSample a;
  // ---- the nodes where three or more pieces join: their ends, and the flattest angle between two of them
  for (size_t pi = 0; pi < paths.size(); pi++) {
    const RailPath& p = paths[pi];
    if (p.cum.size() < 2) continue;
    for (int end = 0; end < 2; end++) {
      const std::vector<int>& joins = end == 0 ? p.a : p.b;
      if (joins.size() < 2) continue;
      const int self = static_cast<int>(pi) * 2 + end;
      bool first = true;
      for (int j : joins)
        if (j < self) first = false;
      if (!first) continue;
      std::vector<int> ends = joins;
      ends.push_back(self);
      Crossing x;
      x.x = end == 0 ? p.pts[0] : p.pts[(p.cum.size() - 1) * 3];
      x.z = end == 0 ? p.pts[2] : p.pts[(p.cum.size() - 1) * 3 + 2];
      // (the way each piece leaves the node, a few metres along it)
      std::vector<std::array<double, 2>> away;
      for (int e : ends) {
        const int q = e >> 1;
        if (q < 0 || q >= static_cast<int>(paths.size())) continue;
        const RailPath& qp = paths[static_cast<size_t>(q)];
        const double s = (e & 1) == 0 ? 0 : qp.len;
        x.at.push_back({q, s});
        sample(q, (e & 1) == 0 ? std::min(6.0, qp.len) : std::max(0.0, qp.len - 6), a);
        const double dx = a.x - x.x;
        const double dz = a.z - x.z;
        const double l = std::hypot(dx, dz);
        if (l > 0.1) away.push_back({dx / l, dz / l});
      }
      double flat = -1;
      for (size_t i = 0; i < away.size(); i++)
        for (size_t k = i + 1; k < away.size(); k++) flat = std::max(flat, away[i][0] * away[k][0] + away[i][1] * away[k][1]);
      x.r = crossingRoom(std::acos(std::clamp(flat, -1.0, 1.0)));
      crossings.push_back(std::move(x));
    }
  }
  // ---- two pieces over each other on the level, away from their ends (a diamond): stretches in 25 m cells
  struct Seg {
    int path;
    int i;
  };
  std::unordered_map<int64_t, std::vector<Seg>> grid;
  const auto key = [](int cx, int cz) { return (static_cast<int64_t>(cx) + (1 << 20)) * (1 << 21) + (cz + (1 << 20)); };
  for (size_t pi = 0; pi < paths.size(); pi++) {
    const RailPath& p = paths[pi];
    for (size_t i = 1; i < p.cum.size(); i++) {
      const double x0 = p.pts[i * 3 - 3], z0 = p.pts[i * 3 - 1], x1 = p.pts[i * 3], z1 = p.pts[i * 3 + 2];
      for (int cx = static_cast<int>(std::floor(std::min(x0, x1) / 25)); cx <= static_cast<int>(std::floor(std::max(x0, x1) / 25)); cx++)
        for (int cz = static_cast<int>(std::floor(std::min(z0, z1) / 25)); cz <= static_cast<int>(std::floor(std::max(z0, z1) / 25)); cz++)
          grid[key(cx, cz)].push_back({static_cast<int>(pi), static_cast<int>(i)});
    }
  }
  std::unordered_set<int64_t> found;
  for (const auto& [k, list] : grid) {
    for (size_t m = 0; m < list.size(); m++) {
      for (size_t n = m + 1; n < list.size(); n++) {
        const Seg& u = list[m];
        const Seg& w = list[n];
        if (u.path == w.path) continue;
        const RailPath& p = paths[static_cast<size_t>(u.path)];
        const RailPath& q = paths[static_cast<size_t>(w.path)];
        const size_t i = static_cast<size_t>(u.i), j = static_cast<size_t>(w.i);
        const double px = p.pts[i * 3 - 3], pz = p.pts[i * 3 - 1], rx = p.pts[i * 3] - px, rz = p.pts[i * 3 + 2] - pz;
        const double qx = q.pts[j * 3 - 3], qz = q.pts[j * 3 - 1], sx = q.pts[j * 3] - qx, sz = q.pts[j * 3 + 2] - qz;
        const double den = rx * sz - rz * sx;
        if (std::abs(den) < 1e-9) continue;
        const double t = ((qx - px) * sz - (qz - pz) * sx) / den;
        const double v = ((qx - px) * rz - (qz - pz) * rx) / den;
        if (t < 0 || t >= 1 || v < 0 || v >= 1) continue;
        const double sp = p.cum[i - 1] + t * (p.cum[i] - p.cum[i - 1]);
        const double sq = q.cum[j - 1] + v * (q.cum[j] - q.cum[j - 1]);
        // (at the ends of a piece: a node – above; on a bridge over the other: no crossing)
        if (sp < 1 || sp > p.len - 1 || sq < 1 || sq > q.len - 1) continue;
        const double yp = p.pts[i * 3 - 2] + t * (p.pts[i * 3 + 1] - p.pts[i * 3 - 2]);
        const double yq = q.pts[j * 3 - 2] + v * (q.pts[j * 3 + 1] - q.pts[j * 3 - 2]);
        if (std::abs(yp - yq) > 2) continue;
        const double cx = px + rx * t, cz = pz + rz * t;
        const int lo = std::min(u.path, w.path), hi = std::max(u.path, w.path);
        const int64_t id = (static_cast<int64_t>(lo) * 1000003 + hi) * 4096 + ((static_cast<int64_t>(std::floor(cx)) * 31 + static_cast<int64_t>(std::floor(cz))) & 4095);
        if (!found.insert(id).second) continue;
        Crossing x;
        x.x = cx;
        x.z = cz;
        const double cosA = (rx * sx + rz * sz) / (std::hypot(rx, rz) * std::hypot(sx, sz));
        x.r = crossingRoom(std::acos(std::clamp(std::abs(cosA), 0.0, 1.0)));
        x.at.push_back({u.path, sp});
        x.at.push_back({w.path, sq});
        crossings.push_back(std::move(x));
      }
    }
  }
  for (size_t xi = 0; xi < crossings.size(); xi++)
    for (const auto& [path, s] : crossings[xi].at) {
      std::vector<int>& on = crossingsOn[static_cast<size_t>(path)];
      if (std::find(on.begin(), on.end(), static_cast<int>(xi)) == on.end()) on.push_back(static_cast<int>(xi));
    }
}

int64_t RailNetwork::cell(double x, double z) {
  return (static_cast<int64_t>(std::floor(x / 200)) + 4096) * 8192 + static_cast<int64_t>(std::floor(z / 200)) + 4096;
}

const std::vector<double>& RailNetwork::near(double x, double z) const {
  static const auto* none = new std::vector<double>();
  auto it = cells_.find(cell(x, z));
  return it != cells_.end() ? it->second : *none;
}

/**
 * Evaluates position `(x, y, z)`, unit horizontal track tangent `(tx, tz)`,
 * and conservative segment curve speed limit `min(cap[lo], cap[hi])` (m/s)
 * at arc-length `s` (m) via binary search over `RailPath::cum`.
 */
void RailNetwork::sample(int path, double s, RailSample& out) const {
  const RailPath& p = paths[static_cast<size_t>(path)];
  const int n = static_cast<int>(p.cum.size());
  int lo = 0;
  int hi = n - 1;
  while (hi - lo > 1) {
    const int mid = (lo + hi) >> 1;
    if (p.cum[static_cast<size_t>(mid)] <= s) lo = mid;
    else hi = mid;
  }
  const double seg = p.cum[static_cast<size_t>(hi)] - p.cum[static_cast<size_t>(lo)];
  const double t = seg > 1e-6 ? clamp((s - p.cum[static_cast<size_t>(lo)]) / seg, 0, 1) : 0;
  const size_t a = static_cast<size_t>(lo) * 3;
  const size_t b = static_cast<size_t>(hi) * 3;
  out.x = p.pts[a] + (p.pts[b] - p.pts[a]) * t;
  out.y = p.pts[a + 1] + (p.pts[b + 1] - p.pts[a + 1]) * t;
  out.z = p.pts[a + 2] + (p.pts[b + 2] - p.pts[a + 2]) * t;
  double l = std::hypot(p.pts[b] - p.pts[a], p.pts[b + 2] - p.pts[a + 2]);
  if (l == 0) l = 1;
  out.tx = (p.pts[b] - p.pts[a]) / l;
  out.tz = (p.pts[b + 2] - p.pts[a + 2]) / l;
  out.cap = std::min(p.cap[static_cast<size_t>(lo)], p.cap[static_cast<size_t>(hi)]);
}

int RailNetwork::stopDoorSide(int path, double mark, int dir, double tol) const {
  if (path < 0 || path >= static_cast<int>(paths.size())) return 1;
  const RailPath& p = paths[static_cast<size_t>(path)];
  const int sign = dir >= 0 ? 1 : -1;
  // 3.1.5: Resolve the closest stop mark with known platform side first, and only return
  // both sides (0) for an explicitly verified dual-side platform (raw == ±2) or two
  // co-located opposite marks within 1.5 m (never merging staggered opposing platforms).
  int bestIdx = -1;
  int bestRaw = 0;
  double bestDist = tol + 1e-6;
  for (size_t i = 0; i < p.stops.size(); i++) {
    const double d = std::abs(p.stops[i] - mark);
    if (d > tol) continue;
    const int raw = i < p.stopSides.size() ? p.stopSides[i] : 0;
    if (raw == 0) continue;
    if (d < bestDist) {
      bestDist = d;
      bestIdx = static_cast<int>(i);
      bestRaw = raw;
    }
  }
  if (bestIdx < 0) return 1;
  if (std::abs(bestRaw) >= 2) return 0;
  const double bestMark = p.stops[static_cast<size_t>(bestIdx)];
  for (size_t j = 0; j < p.stops.size(); j++) {
    if (static_cast<int>(j) == bestIdx) continue;
    if (std::abs(p.stops[j] - bestMark) > 1.5) continue;
    const int raw = j < p.stopSides.size() ? p.stopSides[j] : 0;
    if (raw == -bestRaw) return 0;
  }
  return (bestRaw > 0 ? 1 : -1) * sign;
}

void RailNetwork::attachStopPlatforms(const Stops& stops) {
  std::vector<StopPlace*> nearPlaces;
  RailSample smp;
  for (size_t pi = 0; pi < paths.size(); pi++) {
    RailPath& p = paths[pi];
    if (p.stops.empty() || p.len < 1.0) continue;
    if (p.stopSides.size() < p.stops.size()) p.stopSides.resize(p.stops.size(), 0);
    for (size_t si = 0; si < p.stops.size(); si++) {
      const double mark = p.stops[si];
      sample(static_cast<int>(pi), clamp(mark, 0.0, p.len), smp);
      nearPlaces.clear();
      stops.near(smp.x, smp.z, 36.0, nearPlaces);
      if (nearPlaces.empty()) continue;

      // Sample up to 3 points along the track around the stop mark so curved platforms match accurately.
      std::array<RailSample, 3> trackPts{};
      int nTrackPts = 0;
      for (const double off : {0.0, -8.0, 8.0}) {
        const double sProbe = clamp(mark + off, 0.0, p.len);
        if (nTrackPts > 0 && std::abs(sProbe - mark) < 1.0) continue;
        sample(static_cast<int>(pi), sProbe, trackPts[static_cast<size_t>(nTrackPts++)]);
      }

      double minPlatL = INF;
      double minPlatR = INF;
      double minPoleL = INF;
      double minPoleR = INF;

      const auto testPoint = [&](double px, double pz, double maxAlong, double& bestL, double& bestR) {
        for (int ti = 0; ti < nTrackPts; ti++) {
          const RailSample& ts = trackPts[static_cast<size_t>(ti)];
          const double ox = px - ts.x;
          const double oz = pz - ts.z;
          const double along = ox * ts.tx + oz * ts.tz;
          if (std::abs(along) > maxAlong) continue;
          // signedRight > 0 lies to the right of the path's drawn direction (dir = +1), < 0 to the left.
          const double signedRight = ts.tx * oz - ts.tz * ox;
          const double absLat = std::abs(signedRight);
          // 0.65..4.25 m corridor captures immediate side & island platforms while rejecting opposite-track outer platforms.
          if (absLat < 0.65 || absLat > 4.25) continue;
          if (signedRight > 0) bestR = std::min(bestR, absLat);
          else bestL = std::min(bestL, absLat);
        }
      };

      const auto testSegment = [&](double ax, double az, double bx, double bz, double& bestL, double& bestR) {
        const double dx = bx - ax;
        const double dz = bz - az;
        const double l2 = dx * dx + dz * dz;
        for (int ti = 0; ti < nTrackPts; ti++) {
          const RailSample& ts = trackPts[static_cast<size_t>(ti)];
          const double u = l2 > 1e-6 ? clamp(((ts.x - ax) * dx + (ts.z - az) * dz) / l2, 0.0, 1.0) : 0.0;
          const double qx = ax + dx * u;
          const double qz = az + dz * u;
          const double ox = qx - ts.x;
          const double oz = qz - ts.z;
          const double along = ox * ts.tx + oz * ts.tz;
          if (std::abs(along) > 9.0) continue;
          const double signedRight = ts.tx * oz - ts.tz * ox;
          const double absLat = std::abs(signedRight);
          if (absLat < 0.65 || absLat > 4.25) continue;
          if (signedRight > 0) bestR = std::min(bestR, absLat);
          else bestL = std::min(bestL, absLat);
        }
      };

      for (const StopPlace* pl : nearPlaces) {
        if (!pl) continue;
        // Skip bus-only places when a tram/rail track passes nearby.
        if (pl->kind != 0 && !(pl->kind & (STOP_FLAG_TRAM | STOP_FLAG_RAIL))) continue;
        for (const StopPlatform& pf : pl->platforms) {
          if (pf.flags != 0 && !(pf.flags & (STOP_FLAG_TRAM | STOP_FLAG_RAIL)) && (pf.flags & STOP_FLAG_BUS)) continue;
          const size_t n = pf.pts.size() / 2;
          if (n == 0) continue;
          if (n == 1) {
            testPoint(pf.pts[0], pf.pts[1], 16.0, minPlatL, minPlatR);
          } else {
            for (size_t k = 0; k + 1 < n; k++) {
              testSegment(pf.pts[k * 2], pf.pts[k * 2 + 1], pf.pts[(k + 1) * 2], pf.pts[(k + 1) * 2 + 1], minPlatL, minPlatR);
            }
            if (pf.area && n >= 3) {
              testSegment(pf.pts[(n - 1) * 2], pf.pts[(n - 1) * 2 + 1], pf.pts[0], pf.pts[1], minPlatL, minPlatR);
            }
          }
        }
        for (const StopPole& pole : pl->poles) {
          if (pole.flags != 0 && !(pole.flags & (STOP_FLAG_TRAM | STOP_FLAG_RAIL)) && (pole.flags & STOP_FLAG_BUS)) continue;
          testPoint(pole.x, pole.z, 18.0, minPoleL, minPoleR);
        }
      }

      const bool hasPlatL = minPlatL < 4.25;
      const bool hasPlatR = minPlatR < 4.25;
      if (hasPlatL || hasPlatR) {
        if (hasPlatL && !hasPlatR) p.stopSides[si] = -1;
        else if (hasPlatR && !hasPlatL) p.stopSides[si] = 1;
        else if (minPlatL < 3.1 && minPlatR < 3.1 && std::abs(minPlatL - minPlatR) <= 0.85) p.stopSides[si] = 2;
        else p.stopSides[si] = (minPlatR <= minPlatL) ? 1 : -1;
      } else if (minPoleL < 4.25 || minPoleR < 4.25) {
        if (minPoleL < 4.25 && minPoleR >= 4.25) p.stopSides[si] = -1;
        else if (minPoleR < 4.25 && minPoleL >= 4.25) p.stopSides[si] = 1;
        else p.stopSides[si] = (minPoleR <= minPoleL) ? 1 : -1;
      }
    }
  }
}

/**
 * Returns valid outgoing track continuations from the exit end of `(path, dir)`
 * whose kind is in `tracks` and whose turn cosine satisfies `straight >= MAX_TURN_COS`
 * (`cos 42 deg ≈ 0.74`, rejecting acute reverse/crossing branches), sorted straightest first.
 */
std::vector<RailNetwork::Way> RailNetwork::waysOn(int path, int dir, const std::vector<int>& tracks) const {
  const RailPath& p = paths[static_cast<size_t>(path)];
  const size_t n = p.cum.size();
  if (n < 2) return {};
  // direction of travel at the end that is being left
  const size_t e = dir > 0 ? n - 1 : 0;
  const size_t f = dir > 0 ? n - 2 : 1;
  double hx = p.pts[e * 3] - p.pts[f * 3];
  double hz = p.pts[e * 3 + 2] - p.pts[f * 3 + 2];
  double hl = std::hypot(hx, hz);
  if (hl == 0) hl = 1;
  hx /= hl;
  hz /= hl;
  std::vector<Way> out;
  for (int link : dir > 0 ? p.b : p.a) {
    const int qi = link >> 1;
    if (qi < 0 || qi >= static_cast<int>(paths.size())) continue;
    const RailPath& q = paths[static_cast<size_t>(qi)];
    if (q.cum.size() < 2 || std::find(tracks.begin(), tracks.end(), q.kind) == tracks.end()) continue;
    // entered at its start it is run along, entered at its end against
    const int qdir = (link & 1) == 0 ? 1 : -1;
    const size_t m = q.cum.size();
    const size_t i0 = qdir > 0 ? 0 : m - 1;
    const size_t i1 = qdir > 0 ? 1 : m - 2;
    const double dx = q.pts[i1 * 3] - q.pts[i0 * 3];
    const double dz = q.pts[i1 * 3 + 2] - q.pts[i0 * 3 + 2];
    double dl = std::hypot(dx, dz);
    if (dl == 0) dl = 1;
    const double straight = (dx * hx + dz * hz) / dl;
    if (straight >= MAX_TURN_COS) out.push_back(Way{qi, qdir, straight});
  }
  std::stable_sort(out.begin(), out.end(), [](const Way& x, const Way& y) { return y.straight < x.straight; });
  return out;
}

// ---------------------------------------------------------------------------
// RailTraffic
// ---------------------------------------------------------------------------

RailTraffic::RailTraffic(const std::vector<RailJson>& rails, std::function<double()> random)
    : net(rails), random_(random ? std::move(random) : std::function<double()>(rnd)) {}

void RailTraffic::clear() {
  vehicles.clear();
  holders_.clear();
  fresh_ = true;
}

void RailTraffic::resync() {
  for (size_t i = vehicles.size(); i-- > 0;)
    if (!vehicles[i]->player && (keepId == 0 || vehicles[i]->id != keepId)) vehicles.erase(vehicles.begin() + static_cast<long>(i));
  fresh_ = true;
  spawnT_ = 0;
}

RailVehicle* RailTraffic::byId(int id) const {
  for (const auto& v : vehicles)
    if (v->id == id) return v.get();
  return nullptr;
}

std::unique_ptr<RailVehicle> RailTraffic::remove(const RailVehicle* v) {
  for (size_t i = 0; i < vehicles.size(); i++) {
    if (vehicles[i].get() == v) {
      std::unique_ptr<RailVehicle> out = std::move(vehicles[i]);
      vehicles.erase(vehicles.begin() + static_cast<long>(i));
      return out;
    }
  }
  return nullptr;
}

std::optional<LineSpot> RailTraffic::lineSpot(int line, const PathMark& a, const PathMark& b, double frac) const {
  if (line < 0 || line >= static_cast<int>(lines.size())) return std::nullopt;
  const std::vector<PathDir>& seq = lines[static_cast<size_t>(line)].seq;
  const auto len = [&](int k) -> double {
    const int p = seq[static_cast<size_t>(k)].path;
    return p >= 0 && p < static_cast<int>(net.paths.size()) ? net.paths[static_cast<size_t>(p)].len : 0;
  };
  /** metres from the start of seq[k] (in its direction) to a mark on it */
  const auto into = [&](int k, double mark) { return seq[static_cast<size_t>(k)].dir > 0 ? mark : len(k) - mark; };
  // Lines with loops or shared stretches may contain a path multiple times: pick the shortest valid (ka, kb) span.
  int bestKa = -1, bestKb = -1;
  double bestTotal = INF;
  for (int ka = 0; ka < static_cast<int>(seq.size()); ka++) {
    if (seq[static_cast<size_t>(ka)].path != a.path) continue;
    double acc = 0;
    for (int kb = ka; kb < static_cast<int>(seq.size()); kb++) {
      if (kb > ka) acc += (kb == ka + 1 ? len(ka) - into(ka, a.mark) : len(kb - 1));
      if (seq[static_cast<size_t>(kb)].path != b.path) continue;
      if (ka == kb && (b.mark - a.mark) * seq[static_cast<size_t>(ka)].dir < -1.0) continue;
      const double total = ka == kb ? std::max(0.0, into(kb, b.mark) - into(ka, a.mark)) : acc + into(kb, b.mark);
      if (total < bestTotal) {
        bestTotal = total;
        bestKa = ka;
        bestKb = kb;
      }
      break;
    }
  }
  if (bestKa < 0 || bestKb < 0) return std::nullopt;
  const int ka = bestKa, kb = bestKb;
  const double total = bestTotal;
  double left = std::max(0.0, std::min(1.0, frac)) * std::max(0.0, total);
  int k = ka;
  double at = into(ka, a.mark);
  while (k < kb && at + left > len(k)) {
    left -= len(k) - at;
    at = 0;
    k++;
  }
  const double pos = std::min(len(k), at + left);
  const int dir = seq[static_cast<size_t>(k)].dir;
  return LineSpot{seq[static_cast<size_t>(k)].path, dir > 0 ? pos : len(k) - pos, dir, k};
}

void RailTraffic::setLines(std::vector<RailLine> linesIn) {
  lines = std::move(linesIn);
  onLine_.clear();
  for (size_t i = 0; i < lines.size(); i++)
    for (size_t k = 0; k < lines[i].seq.size(); k++) onLine_[key(lines[i].seq[k].path, lines[i].seq[k].dir)].emplace_back(static_cast<int>(i), static_cast<int>(k));
  for (auto& v : vehicles)
    if (!v->player) assignLine(*v);
}

void RailTraffic::waitsFor(std::vector<std::array<double, 2>>& out, int kind) const {
  out.clear();
  for (const auto& v : vehicles)
    if (!v->player && v->blocked && v->blockedKind == kind && v->speed < 0.3) out.push_back({v->blockedX, v->blockedZ});
}

void RailTraffic::waitsFor(std::vector<std::array<double, 6>>& out, int kind) const {
  out.clear();
  for (const auto& v : vehicles) {
    if (v->player || !v->blocked || v->blockedKind != kind || v->speed > 0.3) continue;
    out.push_back({v->blockedX, v->blockedZ, v->blockedTx, v->blockedTz, v->blockedHx, v->blockedHz});
    // (the people: everybody there on its track, not only the one it saw first – somebody waiting at the kerb behind
    //  the one walking up to them, a queue on a pavement the tracks run over)
    if (kind != 3 || !v->consist) continue;
    const double halfW = v->consist->width / 2;
    for (const RailObstacle& o : people) {
      const double dx = o.x - v->blockedTx;
      const double dz = o.z - v->blockedTz;
      const double along = dx * v->blockedHx + dz * v->blockedHz;
      const double across = -dx * v->blockedHz + dz * v->blockedHx;
      if ((o.x != v->blockedX || o.z != v->blockedZ) && along > -2.5 && along < 5 && std::abs(across) < o.r + halfW + 0.25)
        out.push_back({o.x, o.z, v->blockedTx, v->blockedTz, v->blockedHx, v->blockedHz});
    }
  }
}

bool RailTraffic::hasLine(int path, int dir) const {
  auto it = onLine_.find(key(path, dir));
  return it != onLine_.end() && !it->second.empty();
}

std::optional<RailLineAt> RailTraffic::assignLine(RailVehicle& v, const std::string& prefer) {
  std::vector<std::pair<int, int>> here;
  auto it = onLine_.find(key(v.path, v.dir));
  if (it != onLine_.end())
    for (const auto& e : it->second)
      if (lines[static_cast<size_t>(e.first)].kind == (v.kind == RAIL_LIGHT ? 1 : 0) || v.player) here.push_back(e);
  const std::pair<int, int>* pick = nullptr;
  for (const auto& e : here)
    if (lines[static_cast<size_t>(e.first)].ref == prefer) {
      pick = &e;
      break;
    }
  if (!pick) {
    // (as the original: here[floor(random * length)] – a draw is taken even when the list is empty)
    const size_t i = static_cast<size_t>(std::floor(random_() * static_cast<double>(here.size())));
    if (i < here.size()) pick = &here[i];
  }
  if (pick) v.line = RailLineAt{pick->first, pick->second};
  else v.line.reset();
  return v.line;
}

void RailTraffic::steer(RailVehicle& v, RailSchedule& sch) {
  const std::optional<PathMark> tg = sch.toward(v);
  // a tram of a line keeps to that line: its way to the next stop is not a short cut over any track it may use
  const std::vector<PathDir>* onLine = nullptr;
  bool atLine = false;
  if (tg && tg->line >= 0 && tg->line < static_cast<int>(lines.size())) {
    onLine = &lines[static_cast<size_t>(tg->line)].seq;
    // (and its line is the one the timetable puts it on, not one drawn at random where two run)
    for (size_t j = 0; j < onLine->size(); j++)
      if ((*onLine)[j].path == v.path && (*onLine)[j].dir == v.dir) {
        v.line = RailLineAt{tg->line, static_cast<int>(j)};
        atLine = true;
        break;
      }
    if (!atLine) v.line = RailLineAt{tg->line, 0};
  }
  // (worked out anew when it comes back onto its line: the way back to it is not the way on along it)
  const std::string k = tg ? std::to_string(tg->path) + ":" + jsStr(tg->mark) + ":" + std::to_string(tg->line) + (onLine && !atLine ? ":off" : "") : "";
  // (the same stop – and it is still on the way it worked out: nothing to do.  Off that way – it changed ends to let
  //  another one by, or ran on past the way's end – it works it out anew from where it is)
  const auto onRoute = [&] {
    if (!v.route) return true;
    for (const PathDir& q : *v.route)
      if (q.path == v.path && q.dir == v.dir) return true;
    return false;
  };
  if (v.routeFor && k == *v.routeFor && onRoute()) return;
  v.routeFor = k;
  v.route = tg ? wayTo(v.path, v.dir, tg->path, v.consist->tracks, 9000, onLine) : std::nullopt;
  // (none along its line – it is off it, having changed ends to let another one by on a single track: the shortest
  //  way back to the stop, as before 2.2.2, which brings it back onto its line)
  if (!v.route && tg && onLine && !atLine) v.route = wayTo(v.path, v.dir, tg->path, v.consist->tracks);
  // (what was planned beyond the piece it is on is planned anew along that way)
  if (v.route) v.plan.clear();
}

/**
 * Shortest-path Dijkstra over directed track states `(path, dir)` from `(path, dir)`
 * to any arrival direction on piece `to` within cost budget `reach` (capped at 40,000
 * heap pops). When `line` is supplied, on-line pieces cost `1 * len` while off-line
 * pieces cost `LINE_GAP_COST * len` (`50x`), bridging small map-topology gaps up to
 * `LINE_GAP_REACH` (`300 m`) without ever shortcutting across the line.
 */
std::optional<std::vector<PathDir>> RailTraffic::wayTo(int path, int dir, int to, const std::vector<int>& tracks, double reach,
                                                       const std::vector<PathDir>* line) const {
  const int start = path * 2 + (dir > 0 ? 1 : 0);
  std::unordered_set<int> allowed;
  std::unordered_set<int> allowedPaths;
  if (line) {
    for (const PathDir& p : *line) {
      allowed.insert(p.path * 2 + (p.dir > 0 ? 1 : 0));
      allowedPaths.insert(p.path);
    }
  }
  const auto onLine = [&](int p, int d) { return !line || allowed.contains(p * 2 + (d > 0 ? 1 : 0)); };
  // (a line's list of pieces has gaps here and there – two pieces after each other that no switch joins, a piece
  //  listed the wrong way round: the map's line builder.  Over such a gap the way bridges a few hundred metres of
  //  other track, each metre counted LINE_GAP_COST times: never a short cut that leaves out a part of the line)
  if (line) reach += LINE_GAP_COST * LINE_GAP_REACH;
  if (path == to && (!line || allowedPaths.contains(to))) return std::vector<PathDir>{PathDir{path, dir}};
  std::unordered_map<int, double> cost{{start, 0}};
  std::unordered_map<int, int> from;
  const auto costOf = [&](int s) {
    auto it = cost.find(s);
    return it != cost.end() ? it->second : INF;
  };
  // (a small heap of [cost, state])
  std::vector<std::pair<double, int>> heap{{0, start}};
  const auto push = [&](double c, int s) {
    heap.emplace_back(c, s);
    size_t i = heap.size() - 1;
    while (i > 0) {
      const size_t up = (i - 1) >> 1;
      if (heap[up].first <= heap[i].first) break;
      std::swap(heap[up], heap[i]);
      i = up;
    }
  };
  const auto pop = [&]() {
    const std::pair<double, int> top = heap[0];
    const std::pair<double, int> last = heap.back();
    heap.pop_back();
    if (!heap.empty()) {
      heap[0] = last;
      size_t i = 0;
      for (;;) {
        const size_t l = i * 2 + 1;
        const size_t r = l + 1;
        size_t m = i;
        if (l < heap.size() && heap[l].first < heap[m].first) m = l;
        if (r < heap.size() && heap[r].first < heap[m].first) m = r;
        if (m == i) break;
        std::swap(heap[m], heap[i]);
        i = m;
      }
    }
    return top;
  };
  int goal = -1;
  for (int guard = 0; !heap.empty() && guard < 40000; guard++) {
    const auto [c, s] = pop();
    if (c > costOf(s) || c > reach) continue;
    const int p = s >> 1;
    if (p == to && (!line || allowedPaths.contains(to))) {
      goal = s;
      break;
    }
    for (const RailNetwork::Way& w : net.waysOn(p, (s & 1) == 1 ? 1 : -1, tracks)) {
      const int ns = w.path * 2 + (w.dir > 0 ? 1 : 0);
      const double nc = c + net.paths[static_cast<size_t>(w.path)].len * (onLine(w.path, w.dir) ? 1 : LINE_GAP_COST);
      if (nc < costOf(ns)) {
        cost[ns] = nc;
        from[ns] = s;
        push(nc, ns);
      }
    }
  }
  if (goal < 0) return std::nullopt;
  std::vector<PathDir> out;
  for (int s = goal;;) {
    out.push_back(PathDir{s >> 1, (s & 1) == 1 ? 1 : -1});
    if (s == start) break;
    auto it = from.find(s);
    if (it == from.end()) break;
    s = it->second;
  }
  std::reverse(out.begin(), out.end());
  return out;
}

std::optional<PathDir> RailTraffic::routeNext(const RailVehicle& v, int path, int dir) const {
  if (!v.route) return std::nullopt;
  const std::vector<PathDir>& r = *v.route;
  for (size_t i = 0; i + 1 < r.size(); i++)
    if (r[i].path == path && r[i].dir == dir) return r[i + 1];
  return std::nullopt;
}

std::optional<PathDir> RailTraffic::lineNext(const RailVehicle& v, int path, int dir) const {
  if (!v.line || v.line->index < 0 || v.line->index >= static_cast<int>(lines.size())) return std::nullopt;
  const RailLine& l = lines[static_cast<size_t>(v.line->index)];
  const int end = std::min(static_cast<int>(l.seq.size()) - 1, v.line->k + 16);
  for (int j = v.line->k; j < end; j++)
    if (l.seq[static_cast<size_t>(j)].path == path && l.seq[static_cast<size_t>(j)].dir == dir) return l.seq[static_cast<size_t>(j) + 1];
  return std::nullopt;
}

void RailTraffic::followLine(RailVehicle& v) {
  if (!v.line || v.line->index < 0 || v.line->index >= static_cast<int>(lines.size())) return;
  const RailLine& l = lines[static_cast<size_t>(v.line->index)];
  const int end = std::min(static_cast<int>(l.seq.size()), v.line->k + 16);
  for (int j = v.line->k; j < end; j++) {
    if (l.seq[static_cast<size_t>(j)].path == v.path && l.seq[static_cast<size_t>(j)].dir == v.dir) {
      v.line->k = j;
      return;
    }
  }
  // (a tram of the timetable keeps its line – and its number – wherever its way to its next stop leads)
  if (!v.trip.empty()) {
    for (size_t j = 0; j < l.seq.size(); j++)
      if (l.seq[j].path == v.path && l.seq[j].dir == v.dir) {
        v.line->k = static_cast<int>(j);
        break;
      }
    return;
  }
  // off its line (or past its end): the line back from here, else any that runs here
  const std::string ref = l.ref;
  auto it = onLine_.find(key(v.path, v.dir));
  if (it != onLine_.end())
    for (const auto& e : it->second)
      if (lines[static_cast<size_t>(e.first)].ref == ref) {
        v.line = RailLineAt{e.first, e.second};
        return;
      }
  assignLine(v);
}

/**
 * Spawns a rail vehicle with its front end at `(path, s, dir)` by walking
 * backward along connected track pieces in `TRAIL_STEP = 0.5 m` increments to
 * seed its full consist trail (`length + 6 m`), placing all car bodies via
 * `place()`. Returns `nullptr` if the track behind terminates before fitting.
 */
RailVehicle* RailTraffic::spawnAt(int path, double s, int dir, double speed, const TramSet& set) {
  if (path < 0 || path >= static_cast<int>(net.paths.size())) return nullptr;
  const RailPath& p = net.paths[static_cast<size_t>(path)];
  if (p.len < 2) return nullptr;
  const Consist* consist = consistOf(p.kind, set);
  const double length = consistLength(*consist);
  const int n = static_cast<int>(std::ceil((length + 6) / TRAIL_STEP)) + 8;
  Trail trail(n);
  // lay the vehicle out behind its front end: walk back along the track
  struct Back {
    double x, y, z;
    int path;
    double s;
    int dir;
  };
  std::vector<Back> back;
  int cp = path;
  double cs = clamp(s, 0, p.len);
  int cd = dir > 0 ? -1 : 1;
  for (int k = 0; k < n; k++) {
    net.sample(cp, cs, tmp);
    // (recorded with the direction the vehicle faces, not the one walked)
    back.push_back(Back{tmp.x, tmp.y, tmp.z, cp, cs, -cd});
    double step = TRAIL_STEP;
    while (step > 0) {
      const RailPath& q = net.paths[static_cast<size_t>(cp)];
      const double room = cd > 0 ? q.len - cs : cs;
      if (room >= step) {
        cs += cd * step;
        step = 0;
      } else {
        step -= room;
        const std::vector<RailNetwork::Way> on = net.waysOn(cp, cd, consist->tracks);
        if (on.empty()) return nullptr;
        cp = on[0].path;
        cd = on[0].dir;
        cs = cd > 0 ? 0 : net.paths[static_cast<size_t>(cp)].len;
      }
    }
  }
  for (size_t k = back.size(); k-- > 0;) trail.push(back[k].x, back[k].y, back[k].z, back[k].path, back[k].s, back[k].dir);
  auto v = std::make_unique<RailVehicle>();
  v->id = nextId_++;
  v->kind = p.kind;
  v->consist = consist;
  v->path = path;
  v->s = clamp(s, 0, p.len);
  v->dir = dir;
  v->speed = speed;
  v->dwell = 0;
  v->noStop = 30;
  v->cars.assign(carLayout(*consist).size(), RailCar{});
  v->trail = std::move(trail);
  v->blocked = false;
  place(*v);
  vehicles.push_back(std::move(v));
  return vehicles.back().get();
}

void RailTraffic::circles(const RailVehicle* skip, std::vector<RailObstacle>& out) const {
  for (const auto& vp : vehicles) {
    const RailVehicle& v = *vp;
    if (&v == skip) continue;
    const std::vector<CarRole>& roles = carLayout(*v.consist);
    for (size_t i = 0; i < v.cars.size(); i++) {
      const RailCar& c = v.cars[i];
      const double half = roles[i].len / 2;
      const double fx = -std::sin(c.yaw);
      const double fz = -std::cos(c.yaw);
      for (double k : {-0.7, 0.0, 0.7}) out.push_back(RailObstacle{c.x + fx * half * k, c.z + fz * half * k, v.consist->width / 2 + 0.2});
    }
  }
}

void RailTraffic::trackPoints(const RailVehicle* skip, std::vector<RailObstacle>& out, double pad, std::vector<int>* owners) const {
  RailSample at;
  if (owners) owners->clear();
  for (const auto& vp : vehicles) {
    const RailVehicle& v = *vp;
    if (&v == skip) continue;
    const size_t had = out.size();
    const double r = v.consist->width / 2 + pad;
    const double length = consistLength(*v.consist);
    const Trail& t = v.trail;
    // the front end, then the trail behind it (the front is `since` metres past its newest entry)
    net.sample(v.path, v.s, at);
    out.push_back(RailObstacle{at.x, at.z, r});
    double last = 0;
    for (int i = 0; i < t.count; i++) {
      const double d = t.since + i * TRAIL_STEP;
      if (d > length) {
        // (the rear end itself, between two entries)
        const int a = t.at(std::max(0, i - 1)), b = t.at(i);
        const double prev = t.since + std::max(0, i - 1) * TRAIL_STEP;
        const double u = d > prev ? (length - prev) / (d - prev) : 0;
        out.push_back(RailObstacle{t.x[static_cast<size_t>(a)] + (t.x[static_cast<size_t>(b)] - t.x[static_cast<size_t>(a)]) * u, t.z[static_cast<size_t>(a)] + (t.z[static_cast<size_t>(b)] - t.z[static_cast<size_t>(a)]) * u, r});
        break;
      }
      if (d - last < 1 && i > 0) continue;
      last = d;
      const int e = t.at(i);
      out.push_back(RailObstacle{t.x[static_cast<size_t>(e)], t.z[static_cast<size_t>(e)], r});
    }
    if (owners) owners->insert(owners->end(), out.size() - had, v.id);
  }
}

/**
 * Traces ahead along `v`'s route up to `reach` (m) to locate the next contiguous
 * stretch of bidirectional single track (`way == 0`), recording entry distance
 * (`0` if already on it), ordered pieces, and whether it terminates at a buffer (`deadEnd`).
 */
RailTraffic::SingleStretch RailTraffic::singleAhead(const RailVehicle& v, double reach) const {
  SingleStretch out;
  const auto single = [&](int path) { return path >= 0 && path < static_cast<int>(net.paths.size()) && net.paths[static_cast<size_t>(path)].way == 0; };
  if (!single(v.path) && v.path >= 0 && v.path < static_cast<int>(net.paths.size()) && (v.dir > 0 ? net.paths[static_cast<size_t>(v.path)].len - v.s : v.s) > reach) return out;
  int cp = v.path;
  double cs = v.s;
  int cd = v.dir;
  double dist = 0;
  size_t planned = 0;
  bool on = single(cp);
  if (on) out.pieces.push_back(PathDir{cp, cd});
  for (int guard = 0; guard < 80; guard++) {
    if (cp < 0 || cp >= static_cast<int>(net.paths.size())) break;
    const RailPath& p = net.paths[static_cast<size_t>(cp)];
    dist += cd > 0 ? p.len - cs : cs;
    // (not yet on one: only one that begins within reach; on one: as far as it goes – a few km at most)
    if ((!on && dist > reach) || dist > 6000) break;
    std::optional<PathDir> next;
    if (planned < v.plan.size()) next = v.plan[planned];
    planned++;
    if (!next) next = routeNext(v, cp, cd);
    if (!next) next = lineNext(v, cp, cd);
    if (!next && !v.line && v.trip.empty()) {
      const std::vector<RailNetwork::Way> w = net.waysOn(cp, cd, v.consist->tracks);
      if (!w.empty()) next = PathDir{w[0].path, w[0].dir};
    }
    if (!next) {
      // (a buffer at the end: it comes back along the stretch)
      if (on) out.deadEnd = true;
      break;
    }
    if (single(next->path)) {
      if (!on) out.entry = dist;
      on = true;
      if (std::any_of(out.pieces.begin(), out.pieces.end(), [&](const PathDir& q) { return q.path == next->path && q.dir == next->dir; })) break;
      out.pieces.push_back(*next);
    } else if (on) break;
    cp = next->path;
    cd = next->dir;
    cs = cd > 0 ? 0 : net.paths[static_cast<size_t>(cp)].len;
  }
  return out;
}

bool RailTraffic::singleTaken(const RailVehicle& v, const SingleStretch& st) const {
  const auto against = [&](int path, int dir) {
    for (const PathDir& q : st.pieces)
      if (q.path == path && (st.deadEnd || q.dir != dir)) return true;
    return false;
  };
  for (const auto& wp : vehicles) {
    const RailVehicle& w = *wp;
    if (&w == &v) continue;
    if (against(w.path, w.dir)) return true;
    // (what it holds ahead – not the player's tram: it is not stepped here, what it held when it was taken over is old)
    if (!w.player)
      for (const PathDir& q : w.singlesAhead)
        if (against(q.path, q.dir)) return true;
    // (its cars behind its front: the pieces of its trail as long as it is)
    const Trail& t = w.trail;
    const double length = consistLength(*w.consist);
    for (int i = 0; i < t.count && t.since + i * TRAIL_STEP <= length + TRAIL_STEP; i++) {
      const size_t e = static_cast<size_t>(t.at(i));
      if (against(t.path[e], t.dir[e])) return true;
    }
  }
  return false;
}

/**
 * Per-frame rail traffic manager tick (`dt` in seconds):
 *  1. Despawns out-of-range (`> far`) or retired (`> RETIRE_NEAR`) AI vehicles.
 *  2. Spawns timetable-active trips (`schedule->due`, resynchronizing misplaced
 *     vehicles > `300 m` off-schedule out of sight) or stochastic ring traffic.
 *  3. Releases stale crossing reservations (`holders_`) and lets player trams
 *     pre-claim free crossings ahead (`claimAhead`).
 *  4. Builds per-vehicle obstacle lists (2 player-car circles, nearby road
 *     traffic `others`, `people`, and other rail vehicles' `trackPoints`) and
 *     advances each AI vehicle via `step()`.
 *  5. Resolves prolonged nose-to-nose deadlocks (`headOnT > HEAD_ON_GIVE = 30 s`,
 *     one vehicle per tick) by reversing ends (`changeEnds` + `15 s` dwell) or
 *     quietly removing an out-of-sight trapped vehicle.
 */
void RailTraffic::update(double dt, const RailPlayer& player, const std::vector<RailObstacle>& others) {
  // come and go with the player
  for (size_t i = vehicles.size(); i-- > 0;) {
    const RailVehicle& v = *vehicles[i];
    const RailCar& c = v.cars[0];
    const double d = std::hypot(c.x - player.x, c.z - player.z);
    // (a tram whose trip has ended goes once it has left the player's side)
    if (!v.player && (d > far || (v.retire && v.dwell <= 0 && d > RETIRE_NEAR))) vehicles.erase(vehicles.begin() + static_cast<long>(i));
  }
  spawnT_ -= dt;
  if (schedule && schedule->hasService() && !lines.empty()) {
    // by the timetable: the trips under way round the player – each once, the nearest first
    if (spawnT_ <= 0 && target > 0) {
      spawnT_ = 2;
      const bool all = fresh_;
      fresh_ = false;
      const std::vector<RailDue> list = schedule->due(player.x, player.z, ringMin, ringMax, all);
      struct Near {
        const RailDue* d;
        double r;
      };
      std::vector<Near> near;
      for (const RailDue& d : list) {
        net.sample(d.path, d.s, tmp);
        near.push_back(Near{&d, std::hypot(tmp.x - player.x, tmp.z - player.z)});
      }
      std::stable_sort(near.begin(), near.end(), [](const Near& a, const Near& b) { return a.r < b.r; });
      // (as many as the timetable has about: a tram missing at a stop whose board announces it is worse than a few more to draw)
      const size_t cap = static_cast<size_t>(std::max(target + 8, target * 6));
      for (const Near& nr : near) {
        const RailDue& d = *nr.d;
        RailVehicle* had = nullptr;
        for (auto& v : vehicles)
          if (v->trip == d.trip) {
            had = v.get();
            break;
          }
        net.sample(d.path, d.s, tmp);
        if (had) {
          // a tram far behind (or ahead of) its trip – the game stood still a while, something blocked it – is put
          // where its trip is now, if the player sees neither place close up
          const RailCar& f = had->cars[0];
          const double off = std::hypot(f.x - tmp.x, f.z - tmp.z);
          const bool liveNvv = d.trip.rfind("nvv:", 0) == 0;
          const double misp = liveNvv ? 140.0 : MISPLACED;
          const double safe = liveNvv ? std::min(ringMin, 140.0) : ringMin;
          if (had->player || off < misp || std::hypot(f.x - player.x, f.z - player.z) < safe || std::hypot(tmp.x - player.x, tmp.z - player.z) < safe) continue;
          remove(had);
        }
        if (vehicles.size() >= cap) break;
        // (not into a tram that is there already – one whose trip has ended makes room: it turns into this one)
        const auto close = [&](const RailVehicle& v) {
          for (const RailCar& c : v.cars)
            if (std::hypot(c.x - tmp.x, c.z - tmp.z) < 60) return true;
          return false;
        };
        bool taken = false;
        for (auto& v : vehicles)
          if (close(*v) && (!v->retire || v->player)) {
            taken = true;
            break;
          }
        if (taken) continue;
        for (size_t i = vehicles.size(); i-- > 0;)
          if (vehicles[i]->retire && !vehicles[i]->player && close(*vehicles[i])) vehicles.erase(vehicles.begin() + static_cast<long>(i));
        RailVehicle* v = spawnAt(d.path, d.s, d.dir, 0, random_() < doubleShare ? "double" : "single");
        if (!v) continue;
        v->trip = d.trip;
        v->dest = d.dest;
        v->line = RailLineAt{d.line, d.k};
        v->speed = std::min({d.speed, v->consist->vmax * 0.6, tmp.cap});
        if (d.dwell && *d.dwell > 0) {
          // standing at a stop until its time
          v->speed = 0;
          v->dwell = std::min(600.0, std::max(*d.dwell, 3.0));
          v->doorSide = net.stopDoorSide(d.path, d.s, d.dir, 8.0);
          v->noStop = 70;
        }
      }
    }
  } else if (spawnT_ <= 0 && static_cast<int>(vehicles.size()) < target) {
    spawnT_ = 1.5;
    spawnNear(player);
  }

  // the crossings of tracks (2.1.2): who held one and no longer asks for it nor stands on it – or has gone – lets it go
  for (auto it = holders_.begin(); it != holders_.end();) {
    const RailVehicle* h = byId(it->second);
    const bool keep = h && (std::find(h->crossingsAhead.begin(), h->crossingsAhead.end(), it->first) != h->crossingsAhead.end() ||
                                occupies(*h, net.crossings[static_cast<size_t>(it->first)]));
    it = keep ? std::next(it) : holders_.erase(it);
  }
  // (the player's tram takes the crossings ahead of it that are free: it is not held back by the logic here)
  for (const auto& vp : vehicles)
    if (vp->player) claimAhead(*vp);

  // (by index: a step neither adds nor takes vehicles)
  for (size_t vi = 0; vi < vehicles.size(); vi++) {
    RailVehicle& v = *vehicles[vi];
    if (v.player) continue;
    std::vector<RailObstacle>& obstacles = obstacles_;
    obstacles.clear();
    // the player's car: two circles along its length
    const double px = -std::sin(player.yaw);
    const double pz = -std::cos(player.yaw);
    const double off = std::max(0.0, player.length / 2 - player.width / 2);
    obstacles.push_back(RailObstacle{player.x + px * off, player.z + pz * off, player.width / 2 + 0.15});
    obstacles.push_back(RailObstacle{player.x - px * off, player.z - pz * off, player.width / 2 + 0.15});
    firstOther_ = obstacles.size();
    for (const RailObstacle& o : others)
      if (std::abs(o.x - v.cars[0].x) < 120 && std::abs(o.z - v.cars[0].z) < 120) obstacles.push_back(o);
    // (and the people on foot: 2.1.2)
    firstPerson_ = obstacles.size();
    for (const RailObstacle& o : people)
      if (std::abs(o.x - v.cars[0].x) < 120 && std::abs(o.z - v.cars[0].z) < 120) obstacles.push_back(o);
    // (the other rail vehicles: along their tracks – one on the neighbouring track is not in the way; 2.1.2)
    firstPoint_ = obstacles.size();
    trackPoints(&v, obstacles, -0.15, &pointOwners_);
    step(v, dt, obstacles);
  }
  // (2.2.0, issue #3 item 10) one that has stood nose to nose with another long enough gives way – one at a time: it
  // changes ends and, after the driver has walked through, goes back the way it came (to the switch, the passing
  // place, and on: the timetable finds it a way to its next stop again); where it cannot (something behind it too)
  // and the player is not near, it is taken out quietly – its trip is put in again where the timetable has it
  for (size_t vi = 0; vi < vehicles.size(); vi++) {
    RailVehicle& v = *vehicles[vi];
    if (v.player || v.headOnT <= HEAD_ON_GIVE) continue;
    v.headOnT = 0;
    if (changeEnds(v)) {
      // (it stands a little while, its doors shut, as the driver walks to the other end)
      v.dwell = 15;
      v.noStop = 0;
      v.singlesAhead.clear();
    } else if (std::hypot(v.cars[0].x - player.x, v.cars[0].z - player.z) > RETIRE_NEAR) {
      vehicles.erase(vehicles.begin() + static_cast<long>(vi));
    }
    break;
  }
}

RailVehicle* RailTraffic::spawnNear(const RailPlayer& player) {
  for (int tries = 0; tries < 10; tries++) {
    const double ang = random_() * M_PI * 2;
    const double rad = ringMin + random_() * (ringMax - ringMin);
    const std::vector<double>& list = net.near(player.x + std::cos(ang) * rad, player.z + std::sin(ang) * rad);
    if (list.empty()) continue;
    const size_t k = static_cast<size_t>(std::floor(random_() * static_cast<double>(list.size() / 2))) * 2;
    const int path = static_cast<int>(list[k]);
    const double s = list[k + 1];
    net.sample(path, s, tmp);
    const double d = std::hypot(tmp.x - player.x, tmp.z - player.z);
    if (d < ringMin || d > ringMax + 150) continue;
    // not into another one
    bool inWay = false;
    for (const auto& v : vehicles)
      for (const RailCar& c : v->cars)
        if (std::hypot(c.x - tmp.x, c.z - tmp.z) < 160) inWay = true;
    if (inWay) continue;
    // on a double track keep to the right-hand one; a single track is run both ways
    const int way = net.paths[static_cast<size_t>(path)].way;
    const int dir = way != 0 ? way : random_() < 0.5 ? 1 : -1;
    // (now and then two units coupled together, as on the busy lines)
    RailVehicle* v = spawnAt(path, s, dir, 0, random_() < doubleShare ? "double" : "single");
    if (v) {
      v->speed = std::min(v->consist->vmax * 0.6, tmp.cap);
      assignLine(*v);
      return v;
    }
  }
  return nullptr;
}

bool RailTraffic::wired(int path) const {
  if (path < 0 || path >= static_cast<int>(net.paths.size())) return false;
  const RailPath& p = net.paths[static_cast<size_t>(path)];
  return p.wire == 1 || (p.wire == -1 && p.kind != RAIL_TRAIN);
}

/**
 * Advances one AI rail vehicle over `dt` (s):
 *  1. Animates doors (`DOOR_TIME = 1.6 s`) and hybrid pantograph (`3 s` up / `1.5 s` down),
 *     and ticks stop/turnaround `dwell` countdown (clearing `crossingsAhead` while stopped).
 *  2. Scans ahead over stopping distance `(v^2 / (2 * brake)) + 25 m` in `2.5 m` steps,
 *     updating timetable pacing (`v.pace`), curve braking envelopes (`0.7 * brake`),
 *     first obstacle (`blockIn` / `blockedKind`), crossings (`xs`), stops, and track ends.
 *  3. Acquires/yields single-track corridor reservations (`singlesAhead`) and
 *     track-crossing locks (`holders_`, releasing upstream crossings when the gap
 *     between consecutive crossings cannot clear `consistLength + r + 2 m`).
 *  4. Computes target speed from the tightest kinematic stopping curve
 *     `sqrt(2 * b * max(0, d - margin))` (halving gap for head-on rail vehicles
 *     at `1.9 * brake`), ramps `v.speed` by `accel` or `brake` (`2 * brake` when
 *     blocked), triggers stop dwells / terminal `reverse()`, advances trail, and
 *     places all car bodies.
 */
void RailTraffic::step(RailVehicle& v, double dt, const std::vector<RailObstacle>& obstacles) {
  const Consist& c = *v.consist;
  // 3.1.5: Realistic door cycle + hard door interlock for AI trams (warning before close,
  // never depart until leaves have fully closed to <= 0.001).
  const bool wantOpen = v.dwell > 2.3 && v.speed == 0 && v.noStop > 0;
  const bool closingWarn = !wantOpen && v.dwell > 1.75 && v.doors > 0.001;
  if (wantOpen) {
    v.doors = std::min(1.0, v.doors + dt / DOOR_TIME);
    v.doorPhase = v.doors >= 0.999 ? 2 : 1;
  } else if (closingWarn) {
    v.doorPhase = 3;
  } else if (v.doors > 0.0) {
    v.doors = std::max(0.0, v.doors - dt / 1.25);
    v.doorPhase = v.doors > 0.001 ? 4 : 0;
  } else {
    v.doorPhase = 0;
  }
  // (the regional trams run on their engine where there is no wire: the pantographs come down there)
  if (v.kind != RAIL_TRAIN) {
    const double want = wired(v.path) ? 1 : 0;
    const double now = v.panto;
    if (now != want) v.panto = want > now ? std::min(1.0, now + dt / 3) : std::max(0.0, now - dt / 1.5);
  }
  if (v.dwell > 0 || v.doors > 0.001) {
    if (v.dwell > 0) v.dwell = std::max(0.0, v.dwell - dt);
    v.speed = 0;
    // (standing at a stop: it asks for no crossing ahead – another may go over it meanwhile)
    v.crossingsAhead.clear();
    place(v);
    return;
  }
  // A timetable tram whose trip ended at its terminus waits calmly at the platform until replaced by the return trip or despawned out of sight.
  if (v.retire && !v.trip.empty()) {
    v.speed = 0;
    v.crossingsAhead.clear();
    place(v);
    return;
  }
  // ---- look ahead along the way it will take: curves, stops, the end of the line, things on the track
  const double reach = (v.speed * v.speed) / (2 * c.brake) + 25;
  // (the crossings of tracks on the way, and how far ahead – 2.1.2)
  std::vector<std::pair<int, double>>& xs = xs_;
  xs.clear();
  double allowed = c.vmax;
  // (a tram of the timetable: no faster than it needs to be at its next stop on time – now and then worked out anew)
  RailSchedule* sch = !v.trip.empty() ? schedule : nullptr;
  if (sch && sch->hasToward()) steer(v, *sch);
  if (sch && sch->hasPace()) {
    v.paceT = v.paceT - dt;
    if (v.paceT <= 0 || !v.pace) {
      v.paceT = 1;
      std::function<bool(int, double)> accept = nullptr;
      if (sch->hasCalls()) accept = [&](int path, double mark) { return sch->calls(v, path, mark); };
      const std::optional<NextStop> next = nextStop(v, 4000, accept);
      v.pace = next ? sch->pace(v, next->path, next->mark, next->dist) : INF;
    }
    allowed = std::min(allowed, std::max(PACE_MIN, *v.pace));
  }
  double stopIn = INF;
  // (the stop it brakes for: a stop at the very start of the next piece is stood at from the end of this one)
  int stopPath = -1;
  double stopMark = 0;
  int stopDir = v.dir;
  double blockIn = INF;
  size_t blockedBy = obstacles.size();
  double endIn = INF;
  int cp = v.path;
  double cs = v.s;
  int cd = v.dir;
  size_t planned = 0;
  double dist = 0;
  const double halfW = c.width / 2;
  while (dist <= reach) {
    const RailPath& p = net.paths[static_cast<size_t>(cp)];
    net.sample(cp, cs, tmp);
    // a curve further on limits the speed now by what braking takes
    allowed = std::min(allowed, std::sqrt(tmp.cap * tmp.cap + 2 * c.brake * 0.7 * dist));
    if (dist > 1) {
      for (size_t oi = 0; oi < obstacles.size(); oi++) {
        const RailObstacle& o = obstacles[oi];
        const double od = std::hypot(o.x - tmp.x, o.z - tmp.z);
        if (od < o.r + halfW + 0.25) {
          blockIn = std::min(blockIn, dist);
          blockedBy = oi;
          // (where on the track, and the way it runs there: RailVehicle::blockedTx …)
          const double tl = std::hypot(tmp.tx, tmp.tz);
          v.blockedTx = tmp.x;
          v.blockedTz = tmp.z;
          v.blockedHx = tl > 0 ? cd * tmp.tx / tl : 0;
          v.blockedHz = tl > 0 ? cd * tmp.tz / tl : 0;
          break;
        }
      }
      if (blockIn < INF) break;
    }
    const double step = 2.5;
    const double room = cd > 0 ? p.len - cs : cs;
    crossingsBetween(cp, cs, cd, std::min(step, room), dist, xs);
    // stops on this piece within the next step
    if (v.noStop <= dist) {
      for (double st : p.stops) {
        // (a stop its trip does not call at it passes)
        if (sch && sch->hasCalls() && !sch->calls(v, cp, st)) continue;
        const double ahead = (st - cs) * cd;
        if (ahead >= 0 && ahead <= std::min(step, room) + 0.01 && dist + ahead < stopIn) {
          stopIn = dist + ahead;
          stopPath = cp;
          stopMark = st;
          stopDir = cd;
        }
      }
    }
    if (room > step) {
      cs += cd * step;
      dist += step;
      continue;
    }
    // onto the next piece: the one planned, or choose now
    dist += room;
    std::optional<PathDir> next;
    if (planned < v.plan.size()) next = v.plan[planned];
    if (!next) {
      const std::vector<RailNetwork::Way> ways = net.waysOn(cp, cd, c.tracks);
      if (!ways.empty()) {
        // its line's way – else mostly straight on, now and then the branch
        std::optional<PathDir> want = routeNext(v, cp, cd);
        if (!want) want = lineNext(v, cp, cd);
        const RailNetwork::Way* onLine = nullptr;
        if (want)
          for (const RailNetwork::Way& w : ways)
            if (w.path == want->path && w.dir == want->dir) {
              onLine = &w;
              break;
            }
        // a tram of a line does not leave it where it has no way on: it stops at the end
        if (!onLine && (v.line || !v.trip.empty())) {
          endIn = dist;
          break;
        }
        const RailNetwork::Way* pick = onLine;
        if (!pick) pick = ways.size() > 1 && random_() < 0.3 ? &ways[1 + static_cast<size_t>(std::floor(random_() * static_cast<double>(ways.size() - 1)))] : &ways[0];
        next = PathDir{pick->path, pick->dir};
        v.plan.push_back(*next);
      }
    }
    if (!next) {
      endIn = dist;
      break;
    }
    planned++;
    cp = next->path;
    cd = next->dir;
    cs = cd > 0 ? 0 : net.paths[static_cast<size_t>(cp)].len;
  }

  // ---- a single track ahead (2.2.0, issue #3 item 10): one direction at a time on it – it is held by the first that
  // comes to it (and by one that stands on it); one coming the other way waits before it, before the switch where it
  // begins (and asks for no crossing from there on, so that the one coming out can pass)
  double singleIn = INF;
  double singleRoom = 6;
  {
    const SingleStretch st = singleAhead(v, reach + 80);
    if (st.pieces.empty()) v.singlesAhead.clear();
    else if (st.entry <= 0 || !singleTaken(v, st)) v.singlesAhead = st.pieces;
    else {
      v.singlesAhead.clear();
      singleIn = st.entry;
      for (const auto& [xi, d] : xs)
        if (std::abs(d - singleIn) < 2) singleRoom = std::max(singleRoom, net.crossings[static_cast<size_t>(xi)].r + 1);
      std::erase_if(xs, [&](const std::pair<int, double>& x) { return x.second >= singleIn - singleRoom; });
    }
  }
  // ---- nose to nose with another rail vehicle on one track: how long (RailTraffic::update lets it give way)
  // (one coming at it brakes too: each keeps to its half of the gap – else the two closed it twice as fast as either
  // braked for, and ran into each other)
  bool headOn = false;
  {
    const size_t k = blockedBy >= firstPoint_ ? blockedBy - firstPoint_ : pointOwners_.size();
    const RailVehicle* by = blockIn < INF && k < pointOwners_.size() ? byId(pointOwners_[k]) : nullptr;
    headOn = by && !by->cars.empty() && std::cos(by->cars[0].yaw - v.cars[0].yaw) < -0.3;
    v.headOnT = headOn && v.speed < 0.3 ? v.headOnT + dt : 0;
    // (what it is that it stands for, for a log)
    v.blockedKind = 0;
    v.blockedId = 0;
    if (blockIn < INF && blockedBy < obstacles.size()) {
      const RailObstacle& o = obstacles[blockedBy];
      v.blockedKind = blockedBy >= firstPoint_ ? 4 : blockedBy >= firstPerson_ ? 3 : blockedBy >= firstOther_ ? 2 : 1;
      v.blockedId = v.blockedKind == 4 && k < pointOwners_.size() ? pointOwners_[k] : 0;
      v.blockedX = o.x;
      v.blockedZ = o.z;
      v.blockedIn = blockIn;
    }
  }

  // ---- the crossings of tracks ahead (2.1.2): one vehicle at a time over each – it takes those that are free, in turn,
  // and waits before the first that another holds or stands on (and before a crossing just before that one, too
  // close to stand between them, if it can still stop there)
  double crossIn = INF;
  {
    std::vector<int>& wants = v.crossingsAhead;
    wants.clear();
    const double length = consistLength(c);
    for (size_t k = 0; k < xs.size(); k++) {
      const int xi = xs[k].first;
      const double r = net.crossings[static_cast<size_t>(xi)].r;
      if (xs[k].second - r < 0.5 || !crossingTaken(xi, v)) {
        // (free – or it is on it already, and must go on over it)
        if (!holders_.count(xi)) holders_[xi] = v.id;
        wants.push_back(xi);
        continue;
      }
      size_t j = k;
      while (j > 0 && xs[j].second - xs[j - 1].second < length + net.crossings[static_cast<size_t>(xs[j].first)].r + 2 &&
             xs[j - 1].second - net.crossings[static_cast<size_t>(xs[j - 1].first)].r >= 0.5)
        j--;
      for (size_t m = j; m < k; m++) {
        auto h = holders_.find(xs[m].first);
        if (h != holders_.end() && h->second == v.id) holders_.erase(h);
      }
      wants.resize(j);
      crossIn = xs[j].second - net.crossings[static_cast<size_t>(xs[j].first)].r;
      break;
    }
  }

  // ---- speed
  v.blocked = blockIn < INF;
  const auto stopFor = [](double dd, double margin, double brake) { return std::sqrt(2 * brake * std::max(0.0, dd - margin)); };
  double target = allowed;
  if (crossIn < INF) target = std::min(target, stopFor(crossIn, 0.5, c.brake * 0.9));
  if (singleIn < INF) target = std::min(target, stopFor(singleIn, singleRoom, c.brake * 0.9));
  if (stopIn < INF) target = std::min(target, stopFor(stopIn, 0.3, c.brake * 0.8));
  if (endIn < INF) target = std::min(target, stopFor(endIn, 1.5, c.brake * 0.8));
  if (blockIn < INF) target = std::min(target, headOn ? stopFor(blockIn / 2, 2.5, c.brake * 1.9) : stopFor(blockIn, 4.5, c.brake * 1.6));
  // (a level crossing whose barriers are not down yet: it waits before it)
  const double holdIn = hold ? hold(v) : INF;
  if (holdIn < INF) target = std::min(target, stopFor(holdIn, 12, c.brake * 0.9));
  if (v.speed < target) v.speed = std::min(target, v.speed + c.accel * dt);
  else v.speed = std::max(target, v.speed - (blockIn < INF ? c.brake * 2 : c.brake) * dt);
  if (v.speed < 0.05 && target < 0.3) v.speed = 0;

  // ---- arrived?
  if (v.speed == 0) {
    if (stopIn < 1.2) {
      v.dwell = 12 + random_() * 8;
      // Resolve the stop mark (on this piece or at the start of the next) for both platform-side doors and timetable wait.
      int path = stopPath;
      double mark = stopMark;
      int dirAtStop = stopDir;
      if (path < 0) {
        const RailPath& p = net.paths[static_cast<size_t>(v.path)];
        for (double m : p.stops)
          if (std::abs(m - v.s) < 4) {
            path = v.path;
            mark = m;
            dirAtStop = v.dir;
          }
      }
      v.doorSide = path >= 0 ? net.stopDoorSide(path, mark, dirAtStop) : 1;
      // (by the timetable: not before its time – and no longer than the doors take when it is late; at the end of its trip it goes)
      if (sch) {
        if (path >= 0) v.dwell = std::max(TIMED_DWELL, std::min(600.0, sch->wait(v, path, mark)));
        if (sch->hasEnds() && sch->ends(v)) v.retire = true;
      }
      v.pace.reset();
      v.noStop = 70;
    } else if (endIn < 3 && blockIn == INF) {
      // the end of the line: wait, then go back the way it came
      reverse(v);
      v.dwell = 20 + random_() * 10;
      v.noStop = 40;
    }
    place(v);
    return;
  }

  // ---- move the front end, leaving the trail the cars follow
  const double move = v.speed * dt;
  v.noStop = std::max(0.0, v.noStop - move);
  v.wheelSpin += move / 0.33;
  advance(v, move);
  place(v);
}

std::optional<RailTraffic::NextStop> RailTraffic::nextStop(const RailVehicle& v, double reach, const std::function<bool(int, double)>& accept) const {
  int cp = v.path;
  double cs = v.s;
  int cd = v.dir;
  double dist = 0;
  size_t planned = 0;
  for (int guard = 0; guard < 400 && dist <= reach; guard++) {
    if (cp < 0 || cp >= static_cast<int>(net.paths.size())) return std::nullopt;
    const RailPath& p = net.paths[static_cast<size_t>(cp)];
    std::optional<NextStop> best;
    for (double st : p.stops) {
      const double ahead = (st - cs) * cd;
      const double d = dist + ahead;
      if (ahead >= 0 && d > (v.dwell > 0 ? 2 : 0.5) && (!best || d < best->dist) && (!accept || accept(cp, st))) best = NextStop{cp, st, d};
    }
    if (best) return best;
    dist += cd > 0 ? p.len - cs : cs;
    std::optional<PathDir> next;
    if (planned < v.plan.size()) next = v.plan[planned];
    planned++;
    if (!next) next = routeNext(v, cp, cd);
    if (!next) next = lineNext(v, cp, cd);
    if (!next && !v.line && v.trip.empty()) {
      const std::vector<RailNetwork::Way> w = net.waysOn(cp, cd, v.consist->tracks);
      if (!w.empty()) next = PathDir{w[0].path, w[0].dir};
    }
    if (!next) return std::nullopt;
    cp = next->path;
    cd = next->dir;
    cs = cd > 0 ? 0 : net.paths[static_cast<size_t>(cp)].len;
  }
  return std::nullopt;
}

void RailTraffic::crossingsBetween(int path, double s0, int dir, double span, double dist0, std::vector<std::pair<int, double>>& out) const {
  if (path < 0 || static_cast<size_t>(path) >= net.crossingsOn.size()) return;
  for (int xi : net.crossingsOn[static_cast<size_t>(path)]) {
    for (const auto& [p, s] : net.crossings[static_cast<size_t>(xi)].at) {
      if (p != path) continue;
      const double ahead = (s - s0) * dir;
      if (ahead < 0 || ahead > span + 0.01) continue;
      bool had = false;
      for (const auto& e : out)
        if (e.first == xi) had = true;
      if (!had) out.push_back({xi, dist0 + ahead});
    }
  }
}

bool RailTraffic::occupies(const RailVehicle& w, const RailNetwork::Crossing& x) const {
  // (2.1.2: only a vehicle on one of the crossing's pieces – one on a neighbouring track, near a switch or a crossing
  //  on the other, does not hold it: the room round a switch reaches 30 m and more)
  {
    bool on = false;
    const double length = consistLength(*w.consist);
    const auto through = [&x](int path) {
      for (const auto& a : x.at)
        if (a.first == path) return true;
      return false;
    };
    on = through(w.path);
    const Trail& t = w.trail;
    for (int i = 0; !on && i < t.count && t.since + i * TRAIL_STEP <= length + TRAIL_STEP; i++) on = through(t.path[static_cast<size_t>(t.at(i))]);
    if (!on) return false;
  }
  const std::vector<CarRole>& roles = carLayout(*w.consist);
  for (size_t i = 0; i < w.cars.size(); i++) {
    const RailCar& c = w.cars[i];
    const double half = roles[i].len / 2;
    const double fx = -std::sin(c.yaw);
    const double fz = -std::cos(c.yaw);
    // (along the car, from its front end to its rear end: is any of it within the crossing's room?)
    const double ax = c.x + fx * half, az = c.z + fz * half;
    const double bx = c.x - fx * half, bz = c.z - fz * half;
    const double dx = bx - ax, dz = bz - az;
    const double l2 = dx * dx + dz * dz;
    const double u = l2 > 0 ? std::clamp(((x.x - ax) * dx + (x.z - az) * dz) / l2, 0.0, 1.0) : 0;
    if (std::hypot(ax + dx * u - x.x, az + dz * u - x.z) < x.r - 0.3) return true;
  }
  return false;
}

bool RailTraffic::crossingTaken(int xi, const RailVehicle& v) const {
  auto h = holders_.find(xi);
  if (h != holders_.end() && h->second != v.id) return true;
  const RailNetwork::Crossing& x = net.crossings[static_cast<size_t>(xi)];
  for (const auto& w : vehicles)
    if (w.get() != &v && occupies(*w, x)) return true;
  return false;
}

void RailTraffic::claimAhead(RailVehicle& v) {
  std::vector<std::pair<int, double>>& xs = xs_;
  xs.clear();
  const double reach = (v.speed * v.speed) / (2 * 1.6) + 40;
  int cp = v.path;
  double cs = v.s;
  int cd = v.dir;
  double dist = 0;
  size_t planned = 0;
  for (int guard = 0; guard < 50 && dist <= reach; guard++) {
    const RailPath& p = net.paths[static_cast<size_t>(cp)];
    const double room = cd > 0 ? p.len - cs : cs;
    crossingsBetween(cp, cs, cd, std::min(room, reach - dist), dist, xs);
    dist += room;
    std::optional<PathDir> next;
    if (planned < v.plan.size()) next = v.plan[planned++];
    else {
      const std::vector<RailNetwork::Way> ways = net.waysOn(cp, cd, v.consist->tracks);
      if (ways.empty()) break;
      next = PathDir{ways[0].path, ways[0].dir};
    }
    cp = next->path;
    cd = next->dir;
    cs = cd > 0 ? 0 : net.paths[static_cast<size_t>(cp)].len;
  }
  v.crossingsAhead.clear();
  for (const auto& [xi, d] : xs) {
    // (one another holds, or stands on: not its – the player must wait there, or runs into it)
    if (crossingTaken(xi, v)) break;
    holders_[xi] = v.id;
    v.crossingsAhead.push_back(xi);
  }
}

double RailTraffic::clearAhead(const RailVehicle& v, double reach) const {
  // what it could touch: the cars of the other vehicles, and the people – those near its front
  std::vector<RailObstacle> near;
  {
    std::vector<RailObstacle> all;
    // (the other rail vehicles along their tracks – 2.1.2: not those on the neighbouring track –, so wide that the test
    //  below is touching + 0.1 m; the people as they are)
    trackPoints(&v, all, 0.3);
    all.insert(all.end(), people.begin(), people.end());
    const RailCar& f = v.cars[0];
    const double lim = reach + 40;
    for (const RailObstacle& o : all)
      if (std::abs(o.x - f.x) < lim && std::abs(o.z - f.z) < lim) near.push_back(o);
  }
  if (near.empty()) return INF;
  const double halfW = v.consist->width / 2;
  int cp = v.path;
  double cs = v.s;
  int cd = v.dir;
  double dist = 0;
  size_t planned = 0;
  RailSample at;
  for (int guard = 0; guard < 20000 && dist <= reach; guard++) {
    net.sample(cp, cs, at);
    for (const RailObstacle& o : near)
      if (std::hypot(o.x - at.x, o.z - at.z) < o.r + halfW - 0.2) return dist;
    const RailPath& p = net.paths[static_cast<size_t>(cp)];
    const double room = cd > 0 ? p.len - cs : cs;
    const double step = 0.5;
    if (room > step) {
      cs += cd * step;
      dist += step;
      continue;
    }
    dist += room;
    std::optional<PathDir> next;
    if (planned < v.plan.size()) next = v.plan[planned++];
    else {
      const std::vector<RailNetwork::Way> ways = net.waysOn(cp, cd, v.consist->tracks);
      if (ways.empty()) break;
      next = PathDir{ways[0].path, ways[0].dir};
    }
    cp = next->path;
    cd = next->dir;
    cs = cd > 0 ? 0 : net.paths[static_cast<size_t>(cp)].len;
  }
  return INF;
}

double RailTraffic::clearBehind(const RailVehicle& v, double reach) const {
  if (!v.consist || v.trail.count == 0 || v.cars.empty()) return INF;
  std::vector<RailObstacle> near;
  {
    std::vector<RailObstacle> all;
    trackPoints(&v, all, 0.3);
    all.insert(all.end(), people.begin(), people.end());
    const RailCar& b = v.cars.back();
    const double lim = reach + 40;
    for (const RailObstacle& o : all)
      if (std::abs(o.x - b.x) < lim && std::abs(o.z - b.z) < lim) near.push_back(o);
  }
  if (near.empty()) return INF;

  const Trail& t = v.trail;
  const double length = consistLength(*v.consist);
  const int kRear = std::clamp(static_cast<int>(std::floor(std::max(0.0, length - t.since) / TRAIL_STEP)), 0, t.count - 1);
  const size_t eRear = static_cast<size_t>(t.at(kRear));
  int cp = t.path[eRear];
  double cs = static_cast<double>(t.s[eRear]);
  int cd = t.dir[eRear] > 0 ? -1 : 1;
  // Walk from trail sample `kRear` to the exact rear bumper at `length`.
  double toRear = std::max(0.0, length - (t.since + kRear * TRAIL_STEP));
  while (toRear > 1e-6) {
    if (cp < 0 || cp >= static_cast<int>(net.paths.size())) return INF;
    const RailPath& p = net.paths[static_cast<size_t>(cp)];
    const double room = cd > 0 ? p.len - cs : cs;
    if (room >= toRear) {
      cs += cd * toRear;
      toRear = 0;
    } else {
      toRear -= room;
      const std::vector<RailNetwork::Way> ways = net.waysOn(cp, cd, v.consist->tracks);
      if (ways.empty()) return INF;
      cp = ways[0].path;
      cd = ways[0].dir;
      cs = cd > 0 ? 0 : net.paths[static_cast<size_t>(cp)].len;
    }
  }

  const double halfW = v.consist->width / 2;
  double dist = 0;
  RailSample at;
  for (int guard = 0; guard < 20000 && dist <= reach; guard++) {
    if (cp < 0 || cp >= static_cast<int>(net.paths.size())) break;
    net.sample(cp, cs, at);
    for (const RailObstacle& o : near)
      if (std::hypot(o.x - at.x, o.z - at.z) < o.r + halfW - 0.2) return dist;
    const RailPath& p = net.paths[static_cast<size_t>(cp)];
    const double room = cd > 0 ? p.len - cs : cs;
    const double step = 0.5;
    if (room > step) {
      cs += cd * step;
      dist += step;
      continue;
    }
    dist += room;
    const std::vector<RailNetwork::Way> ways = net.waysOn(cp, cd, v.consist->tracks);
    if (ways.empty()) break;
    cp = ways[0].path;
    cd = ways[0].dir;
    cs = cd > 0 ? 0 : net.paths[static_cast<size_t>(cp)].len;
  }
  return INF;
}

/**
 * Advances `v`'s front end by `move` metres along `v.path` and `v.plan`,
 * pushing a new `Trail` sample every `TRAIL_STEP = 0.5 m` and updating
 * line progression (`followLine`) on piece transitions. Returns `false` and
 * zeroes speed if `v.plan` runs out at a track boundary.
 */
bool RailTraffic::advance(RailVehicle& v, double move) {
  while (move > 0) {
    const RailPath& p = net.paths[static_cast<size_t>(v.path)];
    const double room = v.dir > 0 ? p.len - v.s : v.s;
    const double go = std::min({move, room, TRAIL_STEP - v.trail.since});
    v.s += v.dir * go;
    move -= go;
    v.trail.since += go;
    if (v.trail.since >= TRAIL_STEP - 1e-9) {
      net.sample(v.path, v.s, tmp);
      v.trail.push(tmp.x, tmp.y, tmp.z, v.path, v.s, v.dir);
      v.trail.since = 0;
    }
    if (go >= room - 1e-9 && move > 0) {
      if (v.plan.empty()) {
        v.speed = 0;
        return false;
      }
      const PathDir next = v.plan.front();
      v.plan.erase(v.plan.begin());
      v.path = next.path;
      v.dir = next.dir;
      v.s = v.dir > 0 ? 0 : net.paths[static_cast<size_t>(v.path)].len;
      followLine(v);
    }
  }
  return true;
}

bool RailTraffic::retreat(RailVehicle& v, double move) {
  if (!v.consist || v.trail.count < 2) {
    v.speed = 0;
    return false;
  }
  Trail& t = v.trail;
  const double length = consistLength(*v.consist);

  // Prepends one older trail sample TRAIL_STEP behind the oldest recorded entry.
  const auto prependTail = [&]() -> bool {
    if (t.count >= t.n) return true;
    const size_t oldIdx = static_cast<size_t>(t.at(t.count - 1));
    int cp = t.path[oldIdx];
    double cs = static_cast<double>(t.s[oldIdx]);
    int cd = t.dir[oldIdx] > 0 ? -1 : 1;
    double step = TRAIL_STEP;
    while (step > 1e-9) {
      if (cp < 0 || cp >= static_cast<int>(net.paths.size())) return false;
      const RailPath& q = net.paths[static_cast<size_t>(cp)];
      const double room = cd > 0 ? q.len - cs : cs;
      if (room >= step) {
        cs += cd * step;
        step = 0;
      } else {
        step -= room;
        const std::vector<RailNetwork::Way> on = net.waysOn(cp, cd, v.consist->tracks);
        if (on.empty()) return false;
        cp = on[0].path;
        cd = on[0].dir;
        cs = cd > 0 ? 0 : net.paths[static_cast<size_t>(cp)].len;
      }
    }
    net.sample(cp, cs, tmp);
    const size_t slot = static_cast<size_t>((t.head - t.count + t.n * 4) % t.n);
    t.x[slot] = tmp.x;
    t.y[slot] = tmp.y;
    t.z[slot] = tmp.z;
    t.path[slot] = cp;
    t.s[slot] = static_cast<float>(cs);
    t.dir[slot] = static_cast<int8_t>(-cd);
    t.count++;
    return true;
  };

  while (move > 1e-9) {
    // Keep spare trail behind the rear bumper so `place()` and articulated bogies stay continuous.
    bool tailBlocked = false;
    while (t.since + (t.count - 1) * TRAIL_STEP < length + 5.0 && t.count < t.n) {
      if (!prependTail()) {
        tailBlocked = true;
        break;
      }
    }
    const double tailAvail = (t.since + (t.count - 1) * TRAIL_STEP) - length;
    if (tailBlocked && tailAvail <= 0.15) {
      v.speed = 0;
      return false;
    }

    if (t.since <= 1e-9) {
      if (t.count < 2) {
        v.speed = 0;
        return false;
      }
      // Step across newest sample into the preceding TRAIL_STEP interval.
      t.head = (t.head - 1 + t.n) % t.n;
      t.count--;
      t.since = TRAIL_STEP;
      // Prepend behind the tail right after popping head so ring buffer stays full.
      while (t.since + (t.count - 1) * TRAIL_STEP < length + 5.0 && t.count < t.n) {
        if (!prependTail()) break;
      }
    }

    double go = std::min(move, t.since);
    if (tailBlocked) {
      const double safe = std::max(0.0, (t.since + (t.count - 1) * TRAIL_STEP) - length - 0.15);
      if (go > safe) {
        go = safe;
        if (go <= 1e-9) {
          v.speed = 0;
          return false;
        }
      }
    }

    const size_t h = static_cast<size_t>(t.at(0));
    const int hp = t.path[h];
    const double hs = static_cast<double>(t.s[h]);
    const int hdir = t.dir[h];

    if (v.path == hp && v.dir == hdir) {
      const RailPath& p = net.paths[static_cast<size_t>(v.path)];
      v.s = clamp(v.s - v.dir * go, 0.0, p.len);
      t.since = std::max(0.0, t.since - go);
    } else {
      // Crossed a track piece boundary within this < TRAIL_STEP interval: walk back onto `hp`.
      const RailPath& cur = net.paths[static_cast<size_t>(v.path)];
      const double backOnCur = v.dir > 0 ? v.s : cur.len - v.s;
      if (go <= backOnCur + 1e-9) {
        v.s = clamp(v.s - v.dir * go, 0.0, cur.len);
        t.since = std::max(0.0, t.since - go);
      } else {
        const double rem = go - backOnCur;
        const RailPath& prev = net.paths[static_cast<size_t>(hp)];
        v.path = hp;
        v.dir = hdir;
        v.s = clamp(hdir > 0 ? prev.len - rem : rem, 0.0, prev.len);
        t.since = std::max(0.0, t.since - go);
        v.plan.clear();
        followLine(v);
      }
    }
    if (t.since <= 1e-9) {
      v.path = hp;
      v.s = hs;
      v.dir = hdir;
      t.since = 0.0;
    }
    move -= go;
  }
  return true;
}

/**
 * Reverses `v` in place by inverting the `Trail` buffer over `consistLength`:
 * the old tail entry becomes the new front `(path, s, -dir)`, leaving every
 * car body in its exact world pose, and re-binds the opposing line direction.
 */
void RailTraffic::reverse(RailVehicle& v) {
  Trail& t = v.trail;
  const double length = consistLength(*v.consist);
  const int k = std::min(t.count - 1, static_cast<int>(std::lround(length / TRAIL_STEP)));
  const int tail = t.at(k);
  struct E {
    double x, y, z;
    int path;
    double s;
    int dir;
  };
  std::vector<E> entries;
  // from the old front end to the old rear end: that is oldest … newest of the way back
  for (int i = 0; i <= k; i++) {
    const size_t e = static_cast<size_t>(t.at(i));
    entries.push_back(E{t.x[e], t.y[e], t.z[e], t.path[e], t.s[e], -t.dir[e]});
  }
  v.path = t.path[static_cast<size_t>(tail)];
  v.s = t.s[static_cast<size_t>(tail)];
  v.dir = t.dir[static_cast<size_t>(tail)] > 0 ? -1 : 1;
  t.count = 0;
  t.since = 0;
  for (const E& e : entries) t.push(e.x, e.y, e.z, e.path, e.s, e.dir);
  v.plan.clear();
  // (at the end of its line: the line back)
  if (v.line) {
    const std::string ref = v.line->index >= 0 && v.line->index < static_cast<int>(lines.size()) ? lines[static_cast<size_t>(v.line->index)].ref : "";
    assignLine(v, ref);
  }
}

bool RailTraffic::overlaps(const RailVehicle& v, double margin) const {
  // the others along their tracks, and `v` along its own – lengthened by `margin` at both ends
  std::vector<RailObstacle> others;
  trackPoints(&v, others, 0.05);
  if (others.empty()) return false;
  const double halfW = v.consist->width / 2;
  const double length = consistLength(*v.consist);
  const Trail& t = v.trail;
  RailSample at;
  const auto touches = [&](double x, double z) {
    for (const RailObstacle& o : others)
      if (std::hypot(o.x - x, o.z - z) < o.r + halfW) return true;
    return false;
  };
  net.sample(v.path, v.s, at);
  if (touches(at.x, at.z)) return true;
  for (int i = 0; i < t.count; i++) {
    const double d = t.since + i * TRAIL_STEP;
    if (d > length + margin) break;
    const int e = t.at(i);
    if (touches(t.x[static_cast<size_t>(e)], t.z[static_cast<size_t>(e)])) return true;
  }
  // (ahead of its front)
  return margin > 0 && clearAhead(v, margin) < margin;
}

bool RailTraffic::changeEnds(RailVehicle& v) {
  const RailVehicle before = v;
  reverse(v);
  v.speed = 0;
  v.route.reset();
  v.routeFor.reset();
  place(v);
  // (the crossings it had asked for lie behind it now: it asks again for those ahead – RailTraffic::update)
  if (clearAhead(v, 0.5) < 0.3) {
    v = before;
    return false;
  }
  v.crossingsAhead.clear();
  return true;
}

/**
 * Reconstructs every car body's world pose `(x, y, z, yaw, pitch)` by
 * interpolating two bogie pivot points at `14%` and `86%` of each car's length
 * along the recorded `Trail` ring buffer behind the front end.
 */
void RailTraffic::place(RailVehicle& v) const {
  const Consist& c = *v.consist;
  const Trail& t = v.trail;
  struct P {
    double x = 0, y = 0, z = 0;
  };
  const auto at = [&](double dist, P& out) {
    // (the front end is `since` metres past the newest entry of the trail)
    const double f = clamp((dist - t.since) / TRAIL_STEP, 0, t.count - 1.001);
    const int i = static_cast<int>(std::floor(f));
    const double u = f - i;
    const size_t a = static_cast<size_t>(t.at(i));
    const size_t b = static_cast<size_t>(t.at(i + 1));
    out.x = t.x[a] + (t.x[b] - t.x[a]) * u;
    out.y = t.y[a] + (t.y[b] - t.y[a]) * u;
    out.z = t.z[a] + (t.z[b] - t.z[a]) * u;
  };
  const std::vector<CarRole>& roles = carLayout(c);
  P pivotA;
  P pivotB;
  for (size_t i = 0; i < roles.size(); i++) {
    const double start = roles[i].start;
    const double len = roles[i].len;
    // each car rides on two pivots a little in from its ends
    at(start + len * 0.14, pivotA);
    at(start + len * 0.86, pivotB);
    RailCar& car = v.cars[i];
    const double fx = pivotA.x - pivotB.x;
    const double fy = pivotA.y - pivotB.y;
    const double fz = pivotA.z - pivotB.z;
    car.x = (pivotA.x + pivotB.x) / 2;
    car.y = (pivotA.y + pivotB.y) / 2;
    car.z = (pivotA.z + pivotB.z) / 2;
    const double flat = std::hypot(fx, fz);
    if (flat > 1e-6) {
      car.yaw = std::atan2(-fx, -fz);
      car.pitch = std::atan2(fy, flat);
    }
  }
}

/**
 * Tests the player's road vehicle rectangle against every active rail car body
 * within `4 m` vertically via `boxOverlap()` (2D 4-axis SAT), returning the
 * deepest penetration separation normal `(nx, nz)`, `depth` (m), and rail car
 * velocity `(vx, vz)` (m/s) for collision impulse response in `game_drive.cpp`.
 */
std::optional<RailTraffic::Touch> RailTraffic::touching(const RailPlayer& player) const {
  std::optional<Touch> best;
  for (const auto& vp : vehicles) {
    const RailVehicle& v = *vp;
    const std::vector<CarRole>& roles = carLayout(*v.consist);
    for (size_t i = 0; i < v.cars.size(); i++) {
      const RailCar& car = v.cars[i];
      if (std::abs(car.y - player.y) > 4) continue;
      const double half = roles[i].len / 2;
      const double reach = half + player.length;
      if (std::abs(car.x - player.x) > reach || std::abs(car.z - player.z) > reach) continue;
      double nx = 0;
      double nz = 0;
      double depth = 0;
      const bool hit = boxOverlap(player.x, player.z, player.yaw, player.length / 2, player.width / 2, car.x, car.z, car.yaw, half, v.consist->width / 2, nx, nz, depth);
      const double vSigned = v.reversing ? -v.speed : v.speed;
      if (hit && (!best || depth > best->depth)) best = Touch{nx, nz, depth, -std::sin(car.yaw) * vSigned, -std::cos(car.yaw) * vSigned};
    }
  }
  return best;
}

/**
 * 2D Oriented Bounding Box (OBB) overlap test using the 4-axis Separating Axis
 * Theorem. On overlap, writes the minimum-translation separation unit normal
 * `(nxOut, nzOut)` pushing box A away from box B and penetration `depthOut` (m).
 */
bool boxOverlap(double ax, double az, double ayaw, double ahl, double ahw, double bx, double bz, double byaw, double bhl, double bhw, double& nxOut, double& nzOut, double& depthOut) {
  // forward and right of each rectangle
  const std::array<std::array<double, 2>, 4> axes = {{
      {-std::sin(ayaw), -std::cos(ayaw)},
      {std::cos(ayaw), -std::sin(ayaw)},
      {-std::sin(byaw), -std::cos(byaw)},
      {std::cos(byaw), -std::sin(byaw)},
  }};
  const double dx = ax - bx;
  const double dz = az - bz;
  double depth = INF;
  double nx = 0;
  double nz = 0;
  for (const auto& u : axes) {
    const double ux = u[0];
    const double uz = u[1];
    // half extent of each rectangle along this axis
    const double ra = ahl * std::abs(axes[0][0] * ux + axes[0][1] * uz) + ahw * std::abs(axes[1][0] * ux + axes[1][1] * uz);
    const double rb = bhl * std::abs(axes[2][0] * ux + axes[2][1] * uz) + bhw * std::abs(axes[3][0] * ux + axes[3][1] * uz);
    const double d = dx * ux + dz * uz;
    const double over = ra + rb - std::abs(d);
    if (over <= 0) return false;
    if (over < depth) {
      depth = over;
      const double sign = d >= 0 ? 1 : -1;
      nx = ux * sign;
      nz = uz * sign;
    }
  }
  nxOut = nx;
  nzOut = nz;
  depthOut = depth;
  return true;
}

bool railTrailSample(const RailVehicle& v, double distBehindFront, double& x, double& y, double& z, const RailNetwork* net) {
  const Trail& t = v.trail;
  if (t.count <= 0) return false;
  if (t.count == 1) {
    const size_t a = static_cast<size_t>(t.at(0));
    x = t.x[a];
    y = t.y[a];
    z = t.z[a];
    return true;
  }
  if (net && distBehindFront <= t.since && t.since > 1e-6 && v.path >= 0 && v.path < static_cast<int>(net->paths.size())) {
    RailSample front;
    net->sample(v.path, v.s, front);
    const size_t a = static_cast<size_t>(t.at(0));
    const double u = clamp(distBehindFront / t.since, 0.0, 1.0);
    x = front.x + (t.x[a] - front.x) * u;
    y = front.y + (t.y[a] - front.y) * u;
    z = front.z + (t.z[a] - front.z) * u;
    return true;
  }
  const double f = clamp((distBehindFront - t.since) / TRAIL_STEP, 0.0, static_cast<double>(t.count) - 1.0001);
  const int i = static_cast<int>(std::floor(f));
  const double u = f - i;
  const size_t a = static_cast<size_t>(t.at(i));
  const size_t b = static_cast<size_t>(t.at(std::min(i + 1, t.count - 1)));
  x = t.x[a] + (t.x[b] - t.x[a]) * u;
  y = t.y[a] + (t.y[b] - t.y[a]) * u;
  z = t.z[a] + (t.z[b] - t.z[a]) * u;
  return true;
}

}  // namespace fs
