// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/streetpaint.ts @ v1.7.7 (+17)
/**
 * @file streetpaint.cpp
 * @brief Implementation of traffic-calming paint, kerb build-outs, flush mouths, road text, and cycle crossings.
 *
 * All surface paint runs in each edge's curvilinear `(station, offset)` frame via `Painter` and
 * is lifted by `LIFT = 0.018 m` above `World::edgeY` (+ `calmLift` on carriageways) or
 * `World::planeY`. Red bus-lane undercoats sit slightly lower (`LIFT * 0.6`) so white `"BUS"`
 * letters and boundary lines render cleanly on top without Z-fighting; dashed cycle-crossing
 * borders similarly sit `0.004 m` above the red crossing fill.
 */
#include "worldgen/streetpaint.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>

#include "core/geom.h"
#include "core/js.h"
#include "sim/clearlanes.h"
#include "world/narrowing.h"
#include "world/roadfeatures.h"
#include "world/tilefmt.h"
#include "world/types.h"
#include "world/xsection.h"
#include "worldgen/roadmesh.h"
#include "worldgen/roadside.h"

namespace fs::gen {

namespace {

/** Standard vertical paint lift (m) matching `RoadMesher::PAINT_LIFT`. */
const double LIFT = 0.018;
using P3 = std::array<double, 3>;
/** Vertex RGB for red beacon bands, white beacon bands, and build-out shrub volumes. */
const std::vector<double> RED = {196, 36, 32};
const std::vector<double> WHITE = {236, 236, 230};
const std::vector<double> SHRUB = {62, 96, 46};

/** Evaluates a 3D road-surface point at `(s, off)` (+ = left of a->b) lifted by `lift` plus `calmLift` when on the carriageway. */
P3 onRoad(World& world, const Edge& e, double s, double off, double lift = LIFT) {
  PolySample tmp;
  samplePolyline(e.pl, s, tmp);
  const double x = tmp.x + tmp.tz * off;
  const double z = tmp.z - tmp.tx * off;
  const double up = e.calm && std::abs(off) <= e.width / 2 + 0.01 ? calmLift(e, s) : 0;
  return {x, world.edgeY(e, s, x, z) + lift + up, z};
}

void push(std::vector<double>& out, const P3& p) { out.insert(out.end(), p.begin(), p.end()); }

/**
 * Helper emitting `Layer::mark` quads and convex polygons in an edge's `(station, offset)` frame.
 * Lines are automatically subdivided every `0.5 m` on traffic-calmed edges and `2.5 m` elsewhere
 * so strokes follow road curvature and vertical calming ramps closely.
 */
class Painter {
 public:
  int quads = 0;
  World& world;
  TileSet& ts;
  Painter(World& world_, TileSet& ts_) : world(world_), ts(ts_) {}

  /** A painted line from (sa, oa) to (sb, ob), `width` wide. */
  void line(const Edge& e, double sa, double oa, double sb, double ob, double width, int mat = GM_PAINT_WHITE) {
    const double ds = sb - sa;
    const double dO = ob - oa;
    const double l = jsHypot(ds, dO);
    if (l < 0.01) return;
    const double ns = (-dO / l) * (width / 2);
    const double no = (ds / l) * (width / 2);
    // (long lines in pieces, so they follow the road and its tables)
    const int n = static_cast<int>(jsMax(1, std::ceil(l / (e.calm ? 0.5 : 2.5))));
    std::vector<double> a, b;
    for (int k = 0; k <= n; k++) {
      const double s = sa + (ds * k) / n;
      const double o = oa + (dO * k) / n;
      push(a, onRoad(world, e, s + ns, o + no));
      push(b, onRoad(world, e, s - ns, o - no));
    }
    addBand(ts, Layer::mark, a, b, {static_cast<double>(mat)});
    quads += n;
  }

  /** A filled polygon (convex, in station/offset pairs). */
  void poly(const Edge& e, const std::vector<double>& so, int mat = GM_PAINT_WHITE) {
    std::vector<double> p;
    for (size_t i = 0; i + 1 < so.size(); i += 2) push(p, onRoad(world, e, so[i], so[i + 1]));
    std::vector<uint32_t> tris;
    for (uint32_t i = 1; i + 1 < so.size() / 2; i++) {
      tris.push_back(0);
      tris.push_back(i);
      tris.push_back(i + 1);
    }
    addTriangles(ts, Layer::mark, p.data(), p.size() / 3, tris, {static_cast<double>(mat)});
    quads++;
  }
};

// ---------------------------------------------------------------------------
// road text: block letters drawn as strokes on a cell 1 wide and 1 high

using Glyph = std::vector<std::vector<std::array<double, 2>>>;
const std::vector<std::array<double, 2>> BOX = {{0, 0}, {1, 0}, {1, 1}, {0, 1}, {0, 0}};

/**
 * Returns the static single-stroke uppercase block-letter font (`0-9`, `A-Z`) defined on the
 * unit cell `[0, 1] x [0, 1]` for road-surface markings (`texts()` and `busLanePaint()`).
 */
const std::unordered_map<char, Glyph>& glyphs() {
  static const auto* g = new std::unordered_map<char, Glyph>{
      {'0', {BOX}},
      {'1', {{{0.55, 0}, {0.55, 1}, {0.2, 0.75}}}},
      {'2', {{{0, 1}, {1, 1}, {1, 0.5}, {0, 0.5}, {0, 0}, {1, 0}}}},
      {'3', {{{0, 1}, {1, 1}, {1, 0}, {0, 0}}, {{0.25, 0.5}, {1, 0.5}}}},
      {'4', {{{0, 1}, {0, 0.45}, {1, 0.45}}, {{0.75, 0}, {0.75, 0.75}}}},
      {'5', {{{1, 1}, {0, 1}, {0, 0.55}, {1, 0.55}, {1, 0}, {0, 0}}}},
      {'6', {{{1, 1}, {0, 1}, {0, 0}, {1, 0}, {1, 0.5}, {0, 0.5}}}},
      {'7', {{{0, 1}, {1, 1}, {0.35, 0}}}},
      {'8', {BOX, {{0, 0.5}, {1, 0.5}}}},
      {'9', {{{1, 0.5}, {0, 0.5}, {0, 1}, {1, 1}, {1, 0}, {0, 0}}}},
      {'A', {{{0, 0}, {0.5, 1}, {1, 0}}, {{0.22, 0.42}, {0.78, 0.42}}}},
      {'B', {{{0, 0}, {0, 1}, {0.8, 1}, {0.8, 0.55}, {0, 0.55}}, {{0, 0.55}, {1, 0.55}, {1, 0}, {0, 0}}}},
      {'C', {{{1, 1}, {0, 1}, {0, 0}, {1, 0}}}},
      {'D', {{{0, 0}, {0, 1}, {0.65, 1}, {1, 0.7}, {1, 0.3}, {0.65, 0}, {0, 0}}}},
      {'E', {{{1, 1}, {0, 1}, {0, 0}, {1, 0}}, {{0, 0.5}, {0.8, 0.5}}}},
      {'F', {{{1, 1}, {0, 1}, {0, 0}}, {{0, 0.5}, {0.8, 0.5}}}},
      {'G', {{{1, 1}, {0, 1}, {0, 0}, {1, 0}, {1, 0.45}, {0.55, 0.45}}}},
      {'H', {{{0, 0}, {0, 1}}, {{1, 0}, {1, 1}}, {{0, 0.5}, {1, 0.5}}}},
      {'I', {{{0.5, 0}, {0.5, 1}}}},
      {'J', {{{1, 1}, {1, 0}, {0, 0}, {0, 0.3}}}},
      {'K', {{{0, 0}, {0, 1}}, {{1, 1}, {0, 0.45}, {1, 0}}}},
      {'L', {{{0, 1}, {0, 0}, {1, 0}}}},
      {'M', {{{0, 0}, {0, 1}, {0.5, 0.45}, {1, 1}, {1, 0}}}},
      {'N', {{{0, 0}, {0, 1}, {1, 0}, {1, 1}}}},
      {'O', {BOX}},
      {'P', {{{0, 0}, {0, 1}, {1, 1}, {1, 0.5}, {0, 0.5}}}},
      {'Q', {BOX, {{0.6, 0.3}, {1.05, -0.05}}}},
      {'R', {{{0, 0}, {0, 1}, {1, 1}, {1, 0.5}, {0, 0.5}}, {{0.4, 0.5}, {1, 0}}}},
      {'S', {{{1, 1}, {0, 1}, {0, 0.55}, {1, 0.55}, {1, 0}, {0, 0}}}},
      {'T', {{{0, 1}, {1, 1}}, {{0.5, 1}, {0.5, 0}}}},
      {'U', {{{0, 1}, {0, 0}, {1, 0}, {1, 1}}}},
      {'V', {{{0, 1}, {0.5, 0}, {1, 1}}}},
      {'W', {{{0, 1}, {0.22, 0}, {0.5, 0.6}, {0.78, 0}, {1, 1}}}},
      {'X', {{{0, 0}, {1, 1}}, {{0, 1}, {1, 0}}}},
      {'Y', {{{0, 1}, {0.5, 0.5}, {1, 1}}, {{0.5, 0.5}, {0.5, 0}}}},
      {'Z', {{{0, 1}, {1, 1}, {0, 0}, {1, 0}}}},
  };
  return *g;
}

/**
 * The characters of a text as the original's `[...text.toUpperCase()]` gives them: one per code point, the
 * letters a–z as capitals, ß as SS; any other character beyond ASCII as itself (it has no glyph: a gap).
 */
std::vector<char> upperChars(const std::string& text) {
  std::vector<char> out;
  for (size_t i = 0; i < text.size();) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c < 0x80) {
      out.push_back(c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : static_cast<char>(c));
      i++;
      continue;
    }
    const size_t n = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
    if (c == 0xc3 && i + 1 < text.size() && static_cast<unsigned char>(text[i + 1]) == 0x9f) {
      out.push_back('S');
      out.push_back('S');
    } else {
      out.push_back('\0');
    }
    i += n;
  }
  return out;
}

struct LaneOffsets {
  double oR = 0, oD = 0, oL = 0;
};

LaneOffsets lanesOf(const Edge& e) {
  const double oR = -e.width / 2 + e.marginR;
  return {oR, oR + e.lanesF * e.laneW, e.width / 2 - e.marginL};
}

/** Shark teeth on the up-ramps of each raised table, in the lanes that climb it. */
int tableTeeth(Painter& p, const Edge& e) {
  if (!e.calm) return 0;
  int n = 0;
  const LaneOffsets lo = lanesOf(e);
  const std::vector<double>& calm = *e.calm;
  for (size_t i = 0; i + CALM_STRIDE <= calm.size(); i += CALM_STRIDE) {
    if (calm[i + 1] != CALM_TABLE) continue;
    const double mid = calmCentre(e, i);
    if (std::isnan(mid)) continue;
    const double top = calm[i + 2] / 2;
    for (const int dir : {1, -1}) {
      const int lanes = dir > 0 ? e.lanesF : e.lanesB;
      if (lanes == 0) continue;
      // forward traffic climbs the ramp before the table, on the right; backward the one after it, on the left
      const double o0 = dir > 0 ? lo.oR : lo.oD;
      const double o1 = dir > 0 ? lo.oD : lo.oL;
      const double foot = mid - dir * (top + TABLE_RAMP);
      const double tip = mid - dir * (top + 0.15);
      for (double o = o0 + 0.2; o + 0.5 <= o1 - 0.1; o += 0.75) p.poly(e, {foot + dir * 0.1, o, foot + dir * 0.1, o + 0.5, tip, o + 0.25});
    }
    n++;
  }
  return n;
}

/** Where traffic beside a side of a road runs: the offset of the middle of its outer lane (m from the centreline). */
double laneMiddle(const Edge& e, int side) {
  const double margin = side > 0 ? e.marginL : e.marginR;
  return e.width / 2 - margin - e.laneW / 2;
}

/**
 * Deterministic 32-bit hash in `[0, 1)` matching JS `Math.imul` wraparound semantics, used to
 * vary planted build-out tree/shrub heights consistently across rebuilds.
 */
double mix(int32_t a, int32_t b) {
  // (b + 0x632be5ab wraps as the original's number does when Math.imul takes it)
  const int32_t bb = static_cast<int32_t>(static_cast<uint32_t>(static_cast<int64_t>(b) + 0x632be5abLL));
  int32_t h = jsImul(a ^ static_cast<int32_t>(0x9e3779b9u), static_cast<int32_t>(0x85ebca6bu)) ^ jsImul(bb, static_cast<int32_t>(0xc2b2ae35u));
  h ^= static_cast<int32_t>(static_cast<uint32_t>(h) >> 15);
  h = jsImul(h, 0x2c1b3c6d);
  return static_cast<double>(static_cast<uint32_t>(h) ^ (static_cast<uint32_t>(h) >> 13)) / 4294967296.0;
}

/** A box standing on four corners (at their heights + y0, up to + y1). */
void box(TileSet& ts, const std::array<P3, 4>& c, double y0, double y1, const std::vector<double>& rgb) {
  std::vector<double> top;
  for (const P3& p : c) {
    top.push_back(p[0]);
    top.push_back(p[1] + y1);
    top.push_back(p[2]);
  }
  addQuad(ts, Layer::struct_, top, rgb);
  for (size_t i = 0; i < 4; i++) {
    const P3& p = c[i];
    const P3& q = c[(i + 1) % 4];
    const double mx = (p[0] + q[0]) / 2 - (c[0][0] + c[2][0]) / 2;
    const double mz = (p[2] + q[2]) / 2 - (c[0][2] + c[2][2]) / 2;
    addQuad(ts, Layer::struct_, {p[0], p[1] + y1, p[2], q[0], q[1] + y1, q[2], q[0], q[1] + y0, q[2], p[0], p[1] + y0, p[2]}, rgb, mx, 0, mz);
  }
}

/** A red-white beacon post, 1 m high, standing at (x, y, z). */
void beacon(TileSet& ts, double x, double y, double z) {
  const double r = 0.06;
  const std::array<P3, 4> foot = {P3{x - r, y, z - r}, P3{x + r, y, z - r}, P3{x + r, y, z + r}, P3{x - r, y, z + r}};
  for (int k = 0; k < 4; k++) box(ts, foot, k * 0.25, (k + 1) * 0.25, k % 2 == 0 ? RED : WHITE);
}

/**
 * Emits 3D kerbed build-out beds (`Edge::narrow`) for chokers and chicanes.
 *
 * Each build-out creates:
 * - A kerbed `GM_VERGE` prism via `kerbedBox` extending `nb.depth` inward from the kerb.
 * - A low `0.55 m` shrub volume when wide/long enough (`depth >= 0.9 m`, length `>= 2.5 m`) and
 *   not flagged `BO_BARE`.
 * - A tree or bush record appended to `TileData::trees` (demoted to a shrub unless trunk offset
 *   clears the outer lane center by `POST_CLEAR + 0.1 m` to prevent lane intrusion).
 * - A 1 m red-and-white striped beacon post on the nose when `BO_BEACON` is set.
 */
int buildOuts(World& world, TileSet& ts, const Edge& e) {
  int n = 0;
  if (!e.narrow) return 0;
  const double half = e.width / 2;
  // (the same beds the game finds again from EdgeJson.bo)
  for (const Narrowing& nb : *e.narrow) {
    const int side = nb.side;
    const double depth = nb.depth, at = nb.at;
    const double a = nb.s0;
    const double b = nb.s1;
    const bool planted = (nb.flags & BO_BARE) == 0;
    const double o0 = half - depth;
    kerbedBox(world, ts, e, side, a, b, o0, half, KERB_H, GM_VERGE);
    n++;
    // planting: a low shrub bed where there is room
    if (depth >= 0.9 && b - a >= 2.5 && planted) {
      const P3 c0 = onRoad(world, e, a + 0.5, side * (o0 + 0.3), 0);
      const P3 c1 = onRoad(world, e, b - 0.5, side * (o0 + 0.3), 0);
      const P3 c2 = onRoad(world, e, b - 0.5, side * (half - 0.2), 0);
      const P3 c3 = onRoad(world, e, a + 0.5, side * (half - 0.2), 0);
      box(ts, {c0, c1, c2, c3}, KERB_H, KERB_H + 0.55, SHRUB);
    }
    // a small tree in the bed (a shrub where its trunk would stand in a lane – mapgen clears trunks there)
    if (depth >= 0.9 && b - a >= 2.5 && planted && (nb.flags & BO_NO_TREE) == 0) {
      const double off = half - jsMin(0.6, depth / 2);
      const P3 at3 = onRoad(world, e, (a + b) / 2 + (b - a) * 0.15, side * off, 0);
      const double r = mix(e.id, static_cast<int32_t>(jsRound(at)));
      const bool tree = off - laneMiddle(e, side) >= POST_CLEAR + 0.1;
      std::vector<double>& trees = ts.at(at3[0], at3[2]).trees;
      trees.push_back(jsRound(at3[0] * 10) / 10);
      trees.push_back(jsRound((at3[1] + KERB_H) * 10) / 10);
      trees.push_back(jsRound(at3[2] * 10) / 10);
      trees.push_back(jsRound((tree ? 4.5 + 2 * r : 2.2 + 0.6 * r) * 10) / 10);
      trees.push_back(tree ? 3 : 2);
    }
    // the beacon on the nose, towards the lanes
    if (nb.flags & BO_BEACON) {
      const P3 p = onRoad(world, e, (a + b) / 2, side * (o0 + 0.25), 0);
      beacon(ts, p[0], p[1] + KERB_H, p[2]);
    }
  }
  return n;
}

/**
 * Emits continuous-pavement crossings across side-road arms flagged `flushMouth(arm)`.
 *
 * Runs the neighbouring main road's sidewalk material across the side-road entrance at a lowered
 * `LOW = 0.03 m` kerb height over depth `d = min(4, max(prev.swL, next.swR))`, followed by a
 * `0.4 m` ramp descending back to the minor carriageway (`+0.005 m`).
 */
int mouthBands(World& world, TileSet& ts, const Node& n) {
  int count = 0;
  const std::vector<Arm*>& arms = n.arms;
  for (size_t i = 0; i < arms.size(); i++) {
    const Arm& arm = *arms[i];
    if (!flushMouth(arm)) continue;
    const Arm& prev = *arms[(i + arms.size() - 1) % arms.size()];
    const Arm& next = *arms[(i + 1) % arms.size()];
    const double d = jsMin(4, jsMax(prev.swL, next.swR));
    if (d < 0.5) continue;
    const Edge& e = *arm.edge;
    const double half = e.width / 2;
    const double room = e.len - e.cutA - e.cutB;
    if (room < d + 0.6) continue;
    // stations from the junction outwards
    const auto at = [&](double dist) { return arm.out ? e.cutA + dist : e.len - e.cutB - dist; };
    const RoadSideJson* ps = prev.out ? prev.edge->xl.get() : prev.edge->xr.get();
    const RoadSideJson* ns = next.out ? next.edge->xr.get() : next.edge->xl.get();
    const int wm = ps && ps->wm ? *ps->wm : ns && ns->wm ? *ns->wm : static_cast<int>(GM_SIDEWALK);
    const double LOW = 0.03;
    const int steps = static_cast<int>(jsMax(2, std::ceil(half)));
    const auto row = [&](double dist, double dy) {
      std::vector<double> out;
      for (int k = 0; k <= steps; k++) push(out, onRoad(world, e, at(dist), -half + (2 * half * k) / steps, dy));
      return out;
    };
    const std::vector<double> kerbFoot = row(0, 0.005);
    const std::vector<double> kerbTop = row(0, LOW);
    const std::vector<double> walkEnd = row(d, LOW);
    const std::vector<double> rampEnd = row(d + 0.4, 0.005);
    addBand(ts, Layer::ground, kerbFoot, kerbTop, {static_cast<double>(GM_KERB)});
    addBand(ts, Layer::ground, kerbTop, walkEnd, {static_cast<double>(wm)});
    addBand(ts, Layer::ground, walkEnd, rampEnd, {static_cast<double>(wm)});
    count++;
  }
  return count;
}

/** Zigzag lines along a kerb from station a to b; `side` +1 left of a→b. */
void zigzag(Painter& p, const Edge& e, double a, double b, int side) {
  const double half = e.width / 2;
  const double outer = half - 0.2;
  const double inner = half - 0.95;
  const double step = 1.5;
  const int n = static_cast<int>(std::floor((b - a) / step));
  if (n < 2) return;
  const double start = a + (b - a - n * step) / 2;
  // (along the kerb at both ends, zigzag in between)
  p.line(e, start - 0.06, side * outer, start + step, side * outer, 0.12);
  for (int k = 1; k < n - 1; k++) {
    const double s = start + k * step;
    const double o0 = k % 2 ? outer : inner;
    const double o1 = k % 2 ? inner : outer;
    p.line(e, s, side * o0, s + step, side * o1, 0.12);
  }
  p.line(e, start + (n - 1) * step, side * ((n - 2) % 2 ? inner : outer), start + n * step + 0.06, side * outer, 0.12);
}

/**
 * Emits German Zeichen 299 no-stopping/no-parking zigzag runs along full edges (`Edge::zigzag`)
 * and explicit `[s0, s1, sideMask]` intervals (`Edge::zigzagRuns`) where bit 1 = left, bit 2 = right.
 */
int zigzags(Painter& p, const Edge& e) {
  if (!e.zigzag && e.zigzagRuns.empty()) return 0;
  const double s0 = e.cutA + 0.5;
  const double s1 = e.len - e.cutB - 0.5;
  int n = 0;
  const auto run = [&](double a, double b, int bits) {
    a = jsMax(a, s0);
    b = jsMin(b, s1);
    if (b - a < 3) return;
    if (bits & 1) zigzag(p, e, a, b, 1);
    if (bits & 2) zigzag(p, e, a, b, -1);
    n++;
  };
  if (e.zigzag) run(s0, s1, e.zigzag);
  const std::vector<double>& zs = e.zigzagRuns;
  for (size_t i = 0; i + 3 <= zs.size(); i += 3) run(zs[i], zs[i + 1], static_cast<int>(zs[i + 2]));
  return n;
}

/**
 * Emits painted block-letter lane texts (`Edge::roadTexts`), automatically compressing letter
 * cell/gap widths to fit within the directional lane width (clamped to `3.6 m - 0.5 m` margin)
 * and orienting characters to read upright for traffic traveling in `dir`.
 */
int texts(Painter& p, const Edge& e) {
  if (e.roadTexts.empty()) return 0;
  const LaneOffsets lo = lanesOf(e);
  int n = 0;
  for (const auto& [text, s, dir] : e.roadTexts) {
    const int lanes = dir > 0 ? e.lanesF : e.lanesB;
    // (in the lanes of that direction; a road without them – a one-way road read against it – in the middle)
    const double o0 = lanes > 0 ? (dir > 0 ? lo.oR : lo.oD) : lo.oR;
    const double o1 = lanes > 0 ? (dir > 0 ? lo.oD : lo.oL) : lo.oL;
    const double room = jsMin(o1 - o0, 3.6) - 0.5;
    TextStrokes t = textStrokes(text);
    if (t.width > room) t = textStrokes(text, (0.75 * room) / t.width, (0.3 * room) / t.width);
    if (t.strokes.empty()) continue;
    const double H = 2.6;
    const double sc = jsMax(e.cutA + H / 2 + 0.5, jsMin(e.len - e.cutB - H / 2 - 0.5, s));
    const double oc = (o0 + o1) / 2;
    const double width = t.width;
    // across: the reader's right is −dir in offset; along: the glyph's top lies ahead of the reader
    const auto S = [&](double y) { return sc + dir * (y - 0.5) * H; };
    const auto O = [&](double x) { return oc - dir * (x - width / 2); };
    for (const std::vector<double>& st : t.strokes)
      for (size_t k = 0; k + 3 < st.size(); k += 2) p.line(e, S(st[k + 1]), O(st[k]), S(st[k + 3]), O(st[k + 2]), 0.16);
    n++;
  }
  return n;
}

/**
 * 2.4 (lane u): a bus lane's paint – "BUS" in it, read by who drives there, every 60 m (one at least), and where its
 * record says so its surface red (under the lines and letters).  Its boundary is the road's markings (roadmesh).
 */
int busLanePaint(Painter& p, const Edge& e) {
  if (!busLaneOf(e, 1) && !busLaneOf(e, -1)) return 0;
  const LaneOffsets lo = lanesOf(e);
  const double s0 = e.cutA + 0.5;
  const double s1 = e.len - e.cutB - 0.5;
  if (s1 - s0 < 8) return 0;
  int n = 0;
  for (const int dir : {1, -1}) {
    if (!busLaneOf(e, dir)) continue;
    const double o0 = dir > 0 ? lo.oR : lo.oL - e.laneW;
    const double o1 = dir > 0 ? lo.oR + e.laneW : lo.oL;
    const double oc = (o0 + o1) / 2;
    if ((e.busLanes & BL_RED) != 0) {
      // (a little below the paint of lines and letters, a little above the asphalt)
      const double half = jsMax(0.3, (o1 - o0) / 2 - 0.2);
      const int steps = static_cast<int>(jsMax(1, std::ceil((s1 - s0) / (e.calm ? 0.5 : 2.5))));
      std::vector<double> a, b;
      for (int k = 0; k <= steps; k++) {
        const double s = s0 + ((s1 - s0) * k) / steps;
        push(a, onRoad(p.world, e, s, oc + half, LIFT * 0.6));
        push(b, onRoad(p.world, e, s, oc - half, LIFT * 0.6));
      }
      addBand(p.ts, Layer::mark, a, b, {static_cast<double>(GM_PAINT_RED)});
      p.quads += steps;
    }
    const double room = jsMin(o1 - o0, 3.6) - 0.5;
    TextStrokes t = textStrokes("BUS");
    if (t.width > room) t = textStrokes("BUS", (0.75 * room) / t.width, (0.3 * room) / t.width);
    if (t.strokes.empty()) continue;
    const double H = 2.6;
    const double len = s1 - s0 - H - 2;
    if (len < 0) continue;
    const int count = std::max(1, static_cast<int>(std::floor(len / 60)) + 1);
    for (int i = 0; i < count; i++) {
      // (from the start of the lane as it is driven: the first a few metres in)
      const double along = count == 1 ? len / 2 : jsMin(len, 6 + i * 60.0);
      const double sc = dir > 0 ? s0 + 1 + H / 2 + along : s1 - 1 - H / 2 - along;
      const double width = t.width;
      const auto S = [&](double y) { return sc + dir * (y - 0.5) * H; };
      const auto O = [&](double x) { return oc - dir * (x - width / 2); };
      for (const std::vector<double>& st : t.strokes)
        for (size_t k = 0; k + 3 < st.size(); k += 2) p.line(e, S(st[k + 1]), O(st[k]), S(st[k + 3]), O(st[k + 2]), 0.16);
      n++;
    }
  }
  return n;
}

/** Point at distance `d` along an arm from the node and `off` to its left (looking away from the node), on the junction plane. */
P3 armSidePoint(World& world, const Arm& arm, double off) {
  const Edge& e = *arm.edge;
  PolySample tmp;
  samplePolyline(e.pl, arm.out ? arm.cut : e.len - arm.cut, tmp);
  const double tx = arm.out ? tmp.tx : -tmp.tx;
  const double tz = arm.out ? tmp.tz : -tmp.tz;
  const double x = tmp.x + tz * off;
  const double z = tmp.z - tx * off;
  return {x, world.planeY(*arm.node, x, z) + LIFT, z};
}

/**
 * Emits cycle crossings (`Radfahrerfurt`) across multi-arm junctions.
 *
 * Scans pairs of opposite arms (`|wrap2Pi(q.ang - p.ang) - pi| <= 0.5 rad`) separated on `p`'s
 * left by at least one genuine side road (ignoring `mouth` and `EF_MINOR_SERVICE` driveways).
 * When both arms carry `CYCLE_LANE`, spans a `2..40 m` crossing quad (red `GM_CYCLE` when either
 * arm is colored red) flanked by `0.5 m / 0.2 m` dashed white borders lifted `+0.004 m` above it.
 */
int cycleCrossings(World& world, TileSet& ts, const Node& n) {
  const std::vector<Arm*>& arms = n.arms;
  if (arms.size() < 3) return 0;
  int count = 0;
  for (size_t i = 0; i < arms.size(); i++) {
    for (size_t k = 2; k < arms.size(); k++) {
      // p and q opposite each other, with the arms i+1 … i+k−1 between them on p's left
      const Arm& p = *arms[i];
      const Arm& q = *arms[(i + k) % arms.size()];
      const double turn = wrap2Pi(q.ang - p.ang);
      if (std::abs(turn - M_PI) > 0.5) continue;
      // (a side road between them, not only driveways and mouths over the pavement)
      bool road = false;
      for (size_t m = 1; m < k; m++) {
        const Arm& a = *arms[(i + m) % arms.size()];
        if (!a.edge->mouth && !(a.edge->flags & EF_MINOR_SERVICE)) road = true;
      }
      if (!road) continue;
      const RoadSideJson* ps = p.out ? p.edge->xl.get() : p.edge->xr.get();
      const RoadSideJson* qs = q.out ? q.edge->xr.get() : q.edge->xl.get();
      if (!ps || !qs || ps->c.value_or(-1) != CYCLE_LANE || qs->c.value_or(-1) != CYCLE_LANE) continue;
      const std::optional<std::array<double, 2>> pl = sideLayout(p.edge->width / 2, p.swL, ps).cycleLane;
      const std::optional<std::array<double, 2>> ql = sideLayout(q.edge->width / 2, q.swR, qs).cycleLane;
      if (!pl || !ql) continue;
      const P3 a0 = armSidePoint(world, p, (*pl)[0]);
      const P3 a1 = armSidePoint(world, p, (*pl)[1]);
      const P3 b0 = armSidePoint(world, q, -(*ql)[0]);
      const P3 b1 = armSidePoint(world, q, -(*ql)[1]);
      const double len = jsHypot(b0[0] - a0[0], b0[2] - a0[2]);
      if (len < 2 || len > 40) continue;
      if (ps->cr.value_or(0) || qs->cr.value_or(0)) {
        std::vector<double> quad;
        push(quad, a0);
        push(quad, b0);
        push(quad, b1);
        push(quad, a1);
        addQuad(ts, Layer::mark, quad, {static_cast<double>(GM_CYCLE)});
      }
      // the dashed edges (0.5 m of line, 0.2 m of gap), a little above the red
      const std::array<std::array<const P3*, 2>, 2> sides = {{{&a0, &b0}, {&a1, &b1}}};
      for (const auto& uv : sides) {
        const P3& u = *uv[0];
        const P3& v = *uv[1];
        const double l = jsHypot(v[0] - u[0], v[2] - u[2]);
        const double nx = (-(v[2] - u[2]) / l) * 0.06;
        const double nz = ((v[0] - u[0]) / l) * 0.06;
        for (double t = 0; t + 0.5 <= l; t += 0.7) {
          const double f0 = t / l;
          const double f1 = (t + 0.5) / l;
          std::vector<double> quad;
          const auto P = [&](double f, double sgn) {
            const double x = u[0] + (v[0] - u[0]) * f + nx * sgn;
            const double z = u[2] + (v[2] - u[2]) * f + nz * sgn;
            quad.push_back(x);
            quad.push_back(world.planeY(n, x, z) + LIFT + 0.004);
            quad.push_back(z);
          };
          P(f0, 1);
          P(f1, 1);
          P(f1, -1);
          P(f0, -1);
          addQuad(ts, Layer::mark, quad, {static_cast<double>(GM_PAINT_WHITE)});
        }
      }
      count++;
    }
  }
  return count;
}

}  // namespace

TextStrokes textStrokes(const std::string& text, double cell, double gap) {
  TextStrokes out;
  double x = 0;
  const std::vector<char> chars = upperChars(text);
  for (size_t i = 0; i < chars.size(); i++) {
    const auto g = glyphs().find(chars[i]);
    if (g != glyphs().end()) {
      for (const auto& line : g->second) {
        std::vector<double> flat;
        for (const std::array<double, 2>& uv : line) {
          flat.push_back(x + uv[0] * cell);
          flat.push_back(uv[1]);
        }
        out.strokes.push_back(std::move(flat));
      }
    }
    x += cell + (i + 1 < chars.size() ? gap : 0);
  }
  out.width = x;
  return out;
}

void streetDetailOf(World& world, TileSet& ts, const Edge& e, StreetDetailStats& stats) {
  Painter p(world, ts);
  stats.tables += tableTeeth(p, e);
  stats.buildOuts += buildOuts(world, ts, e);
  stats.zigzags += zigzags(p, e);
  stats.texts += texts(p, e);
  stats.texts += busLanePaint(p, e);
}

void streetDetailAt(World& world, TileSet& ts, const Node& n, StreetDetailStats& stats) {
  stats.mouths += mouthBands(world, ts, n);
  stats.cycleCrossings += cycleCrossings(world, ts, n);
}

StreetDetailStats addStreetDetail(World& world, TileSet& ts, const RoadMeshOnly* only) {
  StreetDetailStats stats;
  const int64_t ne = static_cast<int64_t>(world.edges.size());
  const int64_t nn = static_cast<int64_t>(world.nodes.size());
  for (int64_t i = 0; i < ne; i++) {
    const Edge* e = world.edges[i];
    if (!e || (only && !only->edge(*e))) continue;
    streetDetailOf(world, ts, *e, stats);
  }
  for (int64_t i = 0; i < nn; i++) {
    const Node* n = world.nodes[i];
    if (!n || (only && !only->node(*n))) continue;
    streetDetailAt(world, ts, *n, stats);
  }
  return stats;
}

}  // namespace fs::gen
