// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/roadmesh.ts @ v1.7.7 (+17)
/**
 * @file roadmesh.cpp
 * @brief Implementation of procedural road, junction, bridge, and RMS lane-marking generation.
 *
 * ### Coordinate & Normal Conventions
 * - Edge station `s` increases from node `a` toward node `b` along `Edge::pl`.
 * - Lateral offset `off` is positive to the left of the forward tangent `(tx, tz)`, using the
 *   right-handed world-XZ left normal `(nx, nz) = (tz, -tx)`.
 * - At interior polyline vertices and zero-cut 2-arm joints, adjacent segment tangents are
 *   averaged and the mitre scale `min(2.2, 1 / max(dot, 0.2))` keeps ribbon half-widths exact
 *   without pinching or blowing up on hairpin turns.
 *
 * ### Layering & Material Strategy
 * - `Layer::ground`: carriageway halves (split at centreline so crests do not twist),
 *   `GM_PAVING` street-side bays, `GM_SETT` drainage gutters, 3D chamfered granite kerbs
 *   (`0.15 m` shelf, `0.02 m` chamfer), side cross-section strips from `sideLayout`, terrain
 *   skirts dropping `-0.5 m` into surrounding ground, and earcut-triangulated junction decks.
 * - `Layer::struct_`: bridge decks (`DECK = 1.1 m`), solid parapets (`PARAPET = 0.95 m`) or
 *   open walkway railings, and terrain-anchored rectangular concrete piers.
 * - `Layer::mark`: all painted markings lifted by `PAINT_LIFT = 0.018 m` above the road
 *   surface (plus `calmLift` over tables/humps) to eliminate Z-fighting at grazing angles.
 */
#include "worldgen/roadmesh.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "core/geom.h"
#include "core/js.h"
#include "world/roadfeatures.h"
#include "world/tilefmt.h"
#include "world/types.h"
#include "world/xsection.h"
#include "worldgen/earcut.h"

namespace fs::gen {

namespace {

/** Vertical offset (m) lifting painted road markings and corner gutters above road asphalt to prevent Z-fighting. */
const double PAINT_LIFT = 0.018;
/** Concrete vertex RGB for bridge parapets, fascias, and walkway edge curbs. */
const std::vector<double> CONCRETE = {168, 166, 160};
/** Metallic grey vertex RGB for open bridge walkway railings and posts. */
const std::vector<double> RAIL_GREY = {196, 200, 202};

/** Mapping from compact `SURF_*` surface enum (`0..6`) to ground-layer material IDs (`GM_*`). */
const int SURF_TO_GM[7] = {GM_ASPHALT, GM_CONCRETE, GM_PAVING, GM_SETT, GM_GRAVEL, GM_DIRT, GM_GRASS};
int surfMat(int surf) { return surf >= 0 && surf < 7 ? SURF_TO_GM[surf] : GM_ASPHALT; }
/** Returns true for smooth carriageways where a contrasting cobblestone (`GM_SETT`) drainage gutter is visible along kerbs. */
bool guttered(int mat) { return mat == GM_ASPHALT || mat == GM_CONCRETE || mat == GM_ASPHALT_OLD; }

/** Wraps a single ground/mark material ID into the 1-element attribute vector expected by `addBand` / `addQuad`. */
std::vector<double> m1(int mat) { return {static_cast<double>(mat)}; }

/** Computes the unit XZ direction vector `(dx, dz)` of polyline segment `seg` on `e`, clamped to valid segment indices. */
void segDir(const Edge& e, long seg, double& dx, double& dz) {
  const std::vector<double>& p = e.pl.pts;
  const long n = static_cast<long>(e.pl.cum.size());
  const size_t i = static_cast<size_t>(std::max(0L, std::min(seg, n - 2)));
  dx = p[i * 3 + 3] - p[i * 3];
  dz = p[i * 3 + 5] - p[i * 3 + 2];
  double l = jsHypot(dx, dz);
  if (l == 0) l = 1;
  dx /= l;
  dz /= l;
}

/** Direction of the *other* arm at a plain 2-arm joint, pointing away from the node. */
bool jointPartnerDir(const Node& node, const Arm& self, double& dx, double& dz) {
  if (node.arms.size() != 2 || self.cut > 1e-3) return false;
  const Arm& other = node.arms[0] == &self ? *node.arms[1] : *node.arms[0];
  if (other.cut > 1e-3) return false;
  const Edge& oe = *other.edge;
  segDir(oe, other.out ? 0 : static_cast<long>(oe.pl.cum.size()) - 2, dx, dz);
  if (!other.out) {
    dx = -dx;
    dz = -dz;
  }
  return true;
}

/** The material of the pavement around corner `i` of a junction (between arm i's left and arm i+1's right side). */
int cornerWalk(const Node& n, size_t i) {
  const Arm* a = i < n.arms.size() ? n.arms[i] : nullptr;
  const Arm* b = n.arms.empty() ? nullptr : n.arms[(i + 1) % n.arms.size()];
  const RoadSideJson* left = a ? (a->out ? a->edge->xl.get() : a->edge->xr.get()) : nullptr;
  const RoadSideJson* right = b ? (b->out ? b->edge->xr.get() : b->edge->xl.get()) : nullptr;
  if (left && left->wm) return *left->wm;
  if (right && right->wm) return *right->wm;
  return GM_SIDEWALK;
}

/** Like addBand, but each quad faces towards (or away from) a reference line. */
void addBandFacing(TileSet& ts, Layer layer, const double* a, const double* b, size_t n, const std::vector<double>& attrs, const double* ref, bool away = false) {
  for (size_t i = 0; i + 1 < n; i++) {
    const size_t i3 = i * 3;
    double nx = ref[i3] + ref[i3 + 3] - a[i3] - a[i3 + 3];
    double nz = ref[i3 + 2] + ref[i3 + 5] - a[i3 + 2] - a[i3 + 5];
    if (away) {
      nx = -nx;
      nz = -nz;
    }
    const double q[12] = {a[i3], a[i3 + 1], a[i3 + 2], a[i3 + 3], a[i3 + 4], a[i3 + 5], b[i3 + 3], b[i3 + 4], b[i3 + 5], b[i3], b[i3 + 1], b[i3 + 2]};
    addQuad(ts, layer, q, attrs, nx, 0, nz);
  }
}

void addBandFacing(TileSet& ts, Layer layer, const std::vector<double>& a, const std::vector<double>& b, const std::vector<double>& attrs, const std::vector<double>& ref, bool away = false) {
  addBandFacing(ts, layer, a.data(), b.data(), a.size() / 3, attrs, ref.data(), away);
}

bool truthy(const std::optional<int>& v) { return v && *v != 0; }

std::vector<std::string> splitBar(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == '|') {
      out.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  out.push_back(cur);
  return out;
}

bool hasWord(const std::string& s, const char* w) { return s.find(w) != std::string::npos; }

}  // namespace

/**
 * Samples mitred cross-section stations along `e` on `[s0, s1]`.
 *
 * Emits:
 * - Start station `s0` (mitred if aligned with a polyline vertex or a zero-cut 2-arm partner).
 * - Intermediate subdivisions at spacing `<= maxStep`, merged in sorted order with `extra`
 *   break stations (calming ramp inflection points and driveway drop-kerb transitions).
 * - Every polyline vertex strictly inside `(s0, s1)` with bisected tangent and clamped mitre
 *   scale `min(2.2, 1 / max(dot, 0.2))`.
 * - End station `s1` (similarly mitred if aligned with a polyline vertex).
 */
std::vector<Station> stationsOf(const Edge& e, double s0, double s1, double maxStep, const std::vector<double>* extra) {
  std::vector<Station> out;
  const std::vector<double>& cum = e.pl.cum;
  const long n = static_cast<long>(cum.size());
  PolySample tmp;
  const auto push = [&](double s, double tx, double tz, double scale) {
    samplePolyline(e.pl, s, tmp);
    out.push_back(Station{s, tmp.x, tmp.z, tz, -tx, scale});
  };
  const auto atVertex = [&](long i) {
    double tx;
    double tz;
    double scale = 1;
    if (i > 0 && i < n - 1) {
      double ax, az, bx, bz;
      segDir(e, i - 1, ax, az);
      segDir(e, i, bx, bz);
      tx = ax + bx;
      tz = az + bz;
      const double l = jsHypot(tx, tz);
      if (l < 1e-6) {
        tx = ax;
        tz = az;
      } else {
        tx /= l;
        tz /= l;
        scale = jsMin(2.2, 1 / jsMax(tx * ax + tz * az, 0.2));
      }
    } else {
      // edge end: at plain joints use the bisector with the continuing road
      const bool first = i == 0;
      double dx, dz;
      segDir(e, first ? 0 : n - 2, dx, dz);
      double px = 0, pz = 0;
      const bool partner = jointPartnerDir(first ? *e.a : *e.b, first ? *e.armA : *e.armB, px, pz);
      tx = dx;
      tz = dz;
      if (partner) {
        // through direction: at the start we come from the partner, at the end we continue into it
        double bx = first ? dx - px : dx + px;
        double bz = first ? dz - pz : dz + pz;
        const double l = jsHypot(bx, bz);
        if (l > 1e-6) {
          bx /= l;
          bz /= l;
          const double c = bx * dx + bz * dz;
          if (c > 0.3) {
            tx = bx;
            tz = bz;
            scale = jsMin(2.2, 1 / c);
          }
        }
      }
    }
    push(cum[static_cast<size_t>(i)], tx, tz, scale);
  };
  const auto between = [&](double sa, double sb, long seg) {
    const double steps = std::ceil((sb - sa) / maxStep - 1e-9);
    double dx, dz;
    segDir(e, seg, dx, dz);
    std::vector<double> at;
    for (double k = 1; k < steps; k++) at.push_back(sa + ((sb - sa) * k) / steps);
    // (where the carriageway bends over a raised table or hump: src/world/roadfeatures.ts)
    if (extra) {
      for (double s : *extra)
        if (s > sa + 0.02 && s < sb - 0.02) at.push_back(s);
      std::stable_sort(at.begin(), at.end());
    }
    for (double s : at) push(s, dx, dz, 1);
  };
  // first station
  long seg = 0;
  while (seg < n - 2 && cum[static_cast<size_t>(seg + 1)] <= s0 + 1e-6) seg++;
  if (std::abs(cum[static_cast<size_t>(seg)] - s0) < 1e-6) atVertex(seg);
  else {
    double dx, dz;
    segDir(e, seg, dx, dz);
    push(s0, dx, dz, 1);
  }
  double prev = s0;
  for (long i = seg + 1; i < n; i++) {
    const double sv = cum[static_cast<size_t>(i)];
    if (sv >= s1 - 1e-6) {
      between(prev, s1, i - 1);
      if (std::abs(sv - s1) < 1e-6) atVertex(i);
      else {
        double dx, dz;
        segDir(e, i - 1, dx, dz);
        push(s1, dx, dz, 1);
      }
      return out;
    }
    between(prev, sv, i - 1);
    atVertex(i);
    prev = sv;
  }
  return out;
}

RoadMesher::RoadMesher(World& world_, TileSet& ts_, RoadMeshOptions opt_) : world(world_), ts(ts_), opt(std::move(opt_)) {}

/**
 * Executes the complete multi-stage road-generation pass over `world`.
 *
 * Wraps every edge (`1 + 2*edgeId`) and node (`2 + 2*nodeId`) in an `OwnerScope` so Tile v3
 * serialization records exact triangle ownership for incremental editor patching. Crossings
 * similarly bind their edge owner; `addStreetDetail` runs last for secondary surface features.
 */
void RoadMesher::build() {
  // (in the order of the roads' and junctions' numbers, as the original goes through its arrays)
  const int64_t ne = static_cast<int64_t>(world.edges.size());
  const int64_t nn = static_cast<int64_t>(world.nodes.size());
  // (2.6.x maps lane, G6: each road's and junction's triangles carry it as their owner – world/tileown.h)
  for (int64_t i = 0; i < ne; i++) {
    const Edge* e = world.edges[i];
    const OwnerScope owner(e ? 1 + 2 * static_cast<uint64_t>(e->id) : 0);
    if (e && (!opt.only || opt.only->edge(*e))) edge(*e);
  }
  for (int64_t i = 0; i < nn; i++) {
    const Node* n = world.nodes[i];
    const OwnerScope owner(n ? 2 + 2 * static_cast<uint64_t>(n->id) : 0);
    if (n && (!opt.only || opt.only->node(*n))) junction(*n);
  }
  for (int64_t i = 0; i < ne; i++) {
    const Edge* e = world.edges[i];
    const OwnerScope owner(e ? 1 + 2 * static_cast<uint64_t>(e->id) : 0);
    if (e && (!opt.only || opt.only->edge(*e))) markings(*e);
  }
  crossings();
  detail = addStreetDetail(world, ts, opt.only ? &*opt.only : nullptr);
}

std::vector<double> RoadMesher::line(const Edge& e, const std::vector<Station>& st, double off, double dy, bool carriageway) {
  std::vector<double> out(st.size() * 3);
  const bool lift = carriageway && e.calm.has_value();
  for (size_t i = 0; i < st.size(); i++) {
    const Station& q = st[i];
    const double x = q.x + q.nx * off * q.scale;
    const double z = q.z + q.nz * off * q.scale;
    out[i * 3] = x;
    out[i * 3 + 1] = world.edgeY(e, q.s, x, z) + dy + (lift ? calmLift(e, q.s) : 0);
    out[i * 3 + 2] = z;
  }
  return out;
}

// -------------------------------------------------------------------------
/**
 * Meshes a single road edge between its junction cutoffs `[e.cutA, e.len - e.cutB]`.
 *
 * For each side (`+1` left, `-1` right):
 * 1. Carriageway half from centreline to kerb edge, optionally splitting out a `GM_PAVING`
 *    street-side parking bay (`PARK_STREET_SIDE`) or a `GM_SETT` drainage gutter (`guttered`).
 * 2. When `sw > 0`, emits either a 3-band chamfered granite kerb (`KERB_TOP_W = 0.15 m`,
 *    `KERB_CHAMFER = 0.02 m`, height modulated by `drivewayFactor` across `dw` spans) or a
 *    single vertical kerb riser when narrow/flush.
 * 3. Outward cross-section strips from `sideLayout` (on-pavement parking, verge, cycle track,
 *    and remaining sidewalk width) in their per-side materials.
 * 4. For non-bridges, a `-0.5 m` sloped verge skirt sealing the ribbon edge into the terrain
 *    mesh; for bridges (`EF_BRIDGE`), delegates to `bridge()` for parapets/railings/soffit/piers.
 */
void RoadMesher::edge(const Edge& e) {
  const double s0 = e.cutA;
  const double s1 = e.len - e.cutB;
  if (s1 - s0 < 0.05) return;
  std::vector<double> breaks;
  if (e.calm) breaks = calmBreaks(e);
  // --- 2.4 (lane e): driveways – the kerb goes down and up again where a side's `dw` says (stations there) ---
  for (const RoadSideJson* xs : {e.xl.get(), e.xr.get()})
    if (xs && xs->dw)
      for (size_t i = 0; i + 1 < xs->dw->size(); i += 2)
        breaks.insert(breaks.end(), {(*xs->dw)[i] - DRIVEWAY_RAMP, (*xs->dw)[i], (*xs->dw)[i + 1], (*xs->dw)[i + 1] + DRIVEWAY_RAMP});
  const bool driveways = (e.xl && e.xl->dw) || (e.xr && e.xr->dw);
  // --- lane e: end ---
  const std::vector<Station> st = stationsOf(e, s0, s1, 6, e.calm || driveways ? &breaks : nullptr);
  if (st.size() < 2) return;
  stats.edges++;
  const double half = e.width / 2;
  const bool isBridge = (e.flags & EF_BRIDGE) != 0;
  const int mat = surfMat(e.surf);
  const std::vector<double> centre = line(e, st, 0, 0, true);
  const std::vector<double> left = line(e, st, half, 0, true);
  const std::vector<double> right = line(e, st, -half, 0, true);
  // (lane H, N7: the verges as a world rule has them)
  const std::array<double, 2> verges = opt.verges ? opt.verges(e) : std::array<double, 2>{1.7, 0.5};

  for (int side : {1, -1}) {
    const double sw = side > 0 ? e.swL : e.swR;
    const RoadSideJson* xs = side > 0 ? e.xl.get() : e.xr.get();
    const SideLayout lay = sideLayout(half, sw, xs);
    const std::vector<double>& edgeLine = side > 0 ? left : right;
    // the carriageway from the centreline to the kerb (split there: keeps wide roads well-shaped on
    // crests), parking bays beside the road in their own lighter paving
    if (xs && xs->p && *xs->p == PARK_STREET_SIDE && lay.park) {
      const std::vector<double> bay = line(e, st, side * (*lay.park)[0], 0, true);
      addBand(ts, Layer::ground, centre, bay, m1(mat));
      addBand(ts, Layer::ground, bay, edgeLine, m1(GM_PAVING));
    } else {
      // the paved gutter (Rinne) along the kerb: part of the carriageway, in its own material
      const double gw = guttered(mat) ? gutterWidth(xs, (e.flags & EF_URBAN) != 0, lay.kerbH) : 0;
      if (gw > 0.05 && gw < half - 0.5) {
        const std::vector<double> gutter = line(e, st, side * (half - gw), 0, true);
        addBand(ts, Layer::ground, centre, gutter, m1(mat));
        addBand(ts, Layer::ground, gutter, edgeLine, m1(GM_SETT));
      } else {
        addBand(ts, Layer::ground, centre, edgeLine, m1(mat));
      }
    }
    if (sw > 0) {
      const double kh = lay.kerbH;
      const bool hasKerbTop = kh > 0.005 && sw > 0.25;
      constexpr double KERB_TOP_W = 0.15;
      constexpr double KERB_CHAMFER = 0.02;
      std::vector<double> top = line(e, st, side * half, kh);
      // (2.4, lane e: lowered over a driveway – the first strip beyond the kerb ramps up to the pavement)
      if (xs && xs->dw)
        for (size_t i = 0; i < st.size(); i++) top[i * 3 + 1] -= kh * (1 - drivewayFactor(xs, kh, st[i].s));
      std::vector<double> back;
      double at = half;
      if (hasKerbTop) {
        // Full 3D granite kerb: vertical face -> 2 cm chamfer -> 15 cm horizontal top shelf
        std::vector<double> riserTop(st.size() * 3), chamfTop(st.size() * 3), kerbBack(st.size() * 3);
        for (size_t i = 0; i < st.size(); i++) {
          const Station& q = st[i];
          const double factor = (xs && xs->dw) ? drivewayFactor(xs, kh, q.s) : 1.0;
          const double khi = kh * factor;
          const double ch = std::min(KERB_CHAMFER, khi * 0.45);
          const double rx = q.x + q.nx * (side * half) * q.scale;
          const double rz = q.z + q.nz * (side * half) * q.scale;
          riserTop[i * 3] = rx;
          riserTop[i * 3 + 1] = world.edgeY(e, q.s, rx, rz) + khi - ch;
          riserTop[i * 3 + 2] = rz;
          const double cx = q.x + q.nx * (side * (half + ch)) * q.scale;
          const double cz = q.z + q.nz * (side * (half + ch)) * q.scale;
          chamfTop[i * 3] = cx;
          chamfTop[i * 3 + 1] = world.edgeY(e, q.s, cx, cz) + khi;
          chamfTop[i * 3 + 2] = cz;
          const double bx = q.x + q.nx * (side * (half + KERB_TOP_W)) * q.scale;
          const double bz = q.z + q.nz * (side * (half + KERB_TOP_W)) * q.scale;
          kerbBack[i * 3] = bx;
          kerbBack[i * 3 + 1] = world.edgeY(e, q.s, bx, bz) + khi;
          kerbBack[i * 3 + 2] = bz;
        }
        addBandFacing(ts, Layer::ground, edgeLine, riserTop, m1(GM_KERB), centre);
        addBand(ts, Layer::ground, riserTop, chamfTop, m1(GM_KERB));
        addBand(ts, Layer::ground, chamfTop, kerbBack, m1(GM_KERB));
        at = half + KERB_TOP_W;
        back = std::move(kerbBack);
      } else {
        if (kh > 0.005) addBandFacing(ts, Layer::ground, edgeLine, top, m1(GM_KERB), centre);
        back = std::move(top);
      }
      // beyond the kerb, outwards: cars on the pavement, verge, cycle track, pavement (src/world/xsection.ts)
      std::vector<std::array<double, 3>> strips;
      const int walkMat = xs && xs->wm ? *xs->wm : GM_SIDEWALK;
      const auto put = [&](const std::optional<std::array<double, 2>>& r, int m) {
        if (!r || (*r)[1] <= at + 0.01) return;
        if ((*r)[0] > at + 0.01) strips.push_back({at, (*r)[0], static_cast<double>(walkMat)});
        strips.push_back({jsMax(at, (*r)[0]), (*r)[1], static_cast<double>(m)});
        at = (*r)[1];
      };
      // (the pavement in its own material where the side says so: sidewalk:<side>:surface / :colour)
      if (lay.park && (*lay.park)[1] > at + 0.01) put(std::array<double, 2>{at, (*lay.park)[1]}, walkMat);
      put(lay.verge, xs && truthy(xs->vp) ? GM_PAVING : GM_VERGE);
      put(lay.track, xs && truthy(xs->cr) ? GM_CYCLE : xs && truthy(xs->cs) ? GM_PAVING : GM_ASPHALT_OLD);
      if (half + sw > at + 0.01) strips.push_back({at, half + sw, static_cast<double>(walkMat)});
      for (const auto& strip : strips) {
        std::vector<double> next = line(e, st, side * strip[1], kh);
        addBand(ts, Layer::ground, back, next, {strip[2]});
        back = std::move(next);
      }
      if (!isBridge) {
        const std::vector<double> skirt = line(e, st, side * (half + sw + verges[1]), -0.5);
        addBand(ts, Layer::ground, back, skirt, m1(GM_VERGE));
      }
    } else if (!isBridge) {
      const std::vector<double> skirt = line(e, st, side * (half + verges[0]), -0.5);
      addBand(ts, Layer::ground, edgeLine, skirt, m1(e.surf >= SURF_GRAVEL ? mat : GM_VERGE));
    }
  }
  if (isBridge) bridge(e, st, centre);
}

/**
 * An open railing along a bridge's walkway: a concrete edge (fascia down to
 * the deck's underside, a curb 0.15 m above the walkway), posts every
 * 2 m, a handrail at 1.0 m and a rail half way – the stations i0…i1.
 */
void RoadMesher::railing(const Edge& e, const std::vector<Station>& st, int side, double out, double yWalk, size_t i0, size_t i1, const std::vector<double>& centre, double deck) {
  const size_t n = i1 - i0 + 1;
  const auto part = [&](const std::vector<double>& l) { return l.data() + i0 * 3; };
  const std::vector<double> edgeTop = line(e, st, side * out, yWalk + 0.15);
  const std::vector<double> edgeIn = line(e, st, side * (out - 0.3), yWalk + 0.15);
  const std::vector<double> edgeInBot = line(e, st, side * (out - 0.3), yWalk);
  const std::vector<double> edgeBot = line(e, st, side * out, -deck);
  addBandFacing(ts, Layer::struct_, part(edgeTop), part(edgeBot), n, CONCRETE, part(centre), true);
  addBandFacing(ts, Layer::struct_, part(edgeIn), part(edgeInBot), n, CONCRETE, part(centre), false);
  addBand(ts, Layer::struct_, part(edgeTop), part(edgeIn), n, CONCRETE);
  const double o = out - 0.15;
  const double rails[2][2] = {{yWalk + 1.0, 0.07}, {yWalk + 0.55, 0.04}};
  for (const auto& rail : rails) {
    const double y = rail[0];
    const double h = rail[1];
    const std::vector<double> top = line(e, st, side * o, y);
    const std::vector<double> bot = line(e, st, side * o, y - h);
    addBandFacing(ts, Layer::struct_, part(top), part(bot), n, RAIL_GREY, part(centre), true);
    addBandFacing(ts, Layer::struct_, part(top), part(bot), n, RAIL_GREY, part(centre), false);
    const std::vector<double> topOut = line(e, st, side * (o + 0.04), y);
    addBand(ts, Layer::struct_, part(top), part(topOut), n, RAIL_GREY);
  }
  // posts
  const double s0 = st[i0].s;
  const double s1 = st[i1].s;
  const double count = jsMax(1, jsRound((s1 - s0) / 2));
  PolySample tmp;
  for (double k = 0; k <= count; k++) {
    const double s = s0 + ((s1 - s0) * k) / count;
    samplePolyline(e.pl, s, tmp);
    const double y0 = world.edgeY(e, s, tmp.x, tmp.z) + yWalk + 0.15;
    const double px = tmp.x + tmp.tz * o * side;
    const double pz = tmp.z - tmp.tx * o * side;
    const double r = 0.035;
    const double c[4][2] = {{px - r, pz - r}, {px + r, pz - r}, {px + r, pz + r}, {px - r, pz + r}};
    for (int q = 0; q < 4; q++) {
      const double ax = c[q][0], az = c[q][1];
      const double bx = c[(q + 1) % 4][0], bz = c[(q + 1) % 4][1];
      const double quad[12] = {ax, y0 + 0.85, az, bx, y0 + 0.85, bz, bx, y0, bz, ax, y0, az};
      addQuad(ts, Layer::struct_, quad, RAIL_GREY, (ax + bx) / 2 - px, 0, (az + bz) / 2 - pz);
    }
  }
  // (it stops whoever walks or drives into it)
  const std::vector<double> l = line(e, st, side * o, yWalk);
  for (size_t i = i0; i < i1; i++) {
    std::vector<double>& seg = ts.at(l[i * 3], l[i * 3 + 2]).collSeg;
    seg.insert(seg.end(), {l[i * 3], l[i * 3 + 2], l[i * 3 + 3], l[i * 3 + 5], l[i * 3 + 1] - yWalk});
  }
}

/**
 * Emits bridge superstructure and substructure for an `EF_BRIDGE` edge.
 *
 * - Deck overhang extends `0.3 m` beyond carriageway + sidewalks; soffit lies `DECK = 1.1 m`
 *   below carriageway elevation and faces straight down `(0, -1, 0)`.
 * - Parapet runs (`PARAPET = 0.95 m`) or open walkway railings (`railing()` whenever a side
 *   has a sidewalk `sw > 0`) are broken into contiguous spans excluding segments where
 *   `opt.inLane` reports overlap with an adjacent/crossing carriageway (e.g. twin parallel bridges).
 * - Each active parapet/railing span appends horizontal barrier segments to `TileData::collSeg`.
 * - For spans `>= 34 m`, places rectangular concrete piers every ~28 m anchored `1 m` below
 *   natural terrain `opt.ground(x, z)`, skipping any pier whose clearance is `< 1.8 m` or where
 *   `World::surfaceAt` detects an underlying road deck below `deckY - 1.5 m`.
 */
void RoadMesher::bridge(const Edge& e, const std::vector<Station>& st, const std::vector<double>& centre) {
  stats.bridges++;
  const double half = e.width / 2;
  const double outL = half + e.swL + 0.3;
  const double outR = half + e.swR + 0.3;
  const double DECK = 1.1;
  const double PARAPET = 0.95;
  for (int side : {1, -1}) {
    const double out = side > 0 ? outL : outR;
    const double inner = out - 0.3;
    const bool base = side > 0 ? e.swL > 0 : e.swR > 0;
    const double yIn = base ? KERB_H : 0;
    const std::vector<double> outerTop = line(e, st, side * out, PARAPET);
    const std::vector<double> outerBot = line(e, st, side * out, -DECK);
    const std::vector<double> innerTop = line(e, st, side * inner, PARAPET);
    const std::vector<double> innerBot = line(e, st, side * inner, yIn);
    // Where the parapet would stand in a lane (two bridges side by side whose decks overlap in
    // this model) it is left out: the runs of the bridge's length where it may stand.
    std::vector<std::array<size_t, 2>> runs;
    long from = -1;
    for (size_t i = 0; i + 1 < st.size(); i++) {
      const bool bad = opt.inLane ? opt.inLane(innerTop[i * 3], innerTop[i * 3 + 2], innerTop[i * 3 + 3], innerTop[i * 3 + 5], innerTop[i * 3 + 1] - PARAPET) : false;
      if (!bad && from < 0) from = static_cast<long>(i);
      if (bad && from >= 0) {
        runs.push_back({static_cast<size_t>(from), i});
        from = -1;
      }
    }
    if (from >= 0) runs.push_back({static_cast<size_t>(from), st.size() - 1});
    // (beside a walkway an open railing on a low concrete edge, as on most town bridges; at the carriageway the parapet)
    const bool isRailing = base;
    for (const auto& [i0, i1] : runs) {
      const size_t n = i1 - i0 + 1;
      const auto part = [&](const std::vector<double>& l) { return l.data() + i0 * 3; };
      if (isRailing) {
        railing(e, st, side, out, yIn, i0, i1, centre, DECK);
        continue;
      }
      // outside fascia faces away from the road, inside face towards it
      addBandFacing(ts, Layer::struct_, part(outerTop), part(outerBot), n, CONCRETE, part(centre), true);
      addBandFacing(ts, Layer::struct_, part(innerTop), part(innerBot), n, CONCRETE, part(centre), false);
      addBand(ts, Layer::struct_, part(outerTop), part(innerTop), n, CONCRETE);
      // collision line of the parapet
      for (size_t i = i0; i < i1; i++) {
        std::vector<double>& seg = ts.at(innerTop[i * 3], innerTop[i * 3 + 2]).collSeg;
        seg.insert(seg.end(), {innerTop[i * 3], innerTop[i * 3 + 2], innerTop[i * 3 + 3], innerTop[i * 3 + 5], innerTop[i * 3 + 1] - PARAPET});
      }
    }
  }
  const std::vector<double> underL = line(e, st, outL, -DECK);
  const std::vector<double> underR = line(e, st, -outR, -DECK);
  addBand(ts, Layer::struct_, underL, underR, {118, 116, 112}, 0, -1, 0);

  // piers every ~28 m, never standing on a road that passes below
  const double span = st.back().s - st[0].s;
  if (span < 34) return;
  const double count = jsMax(1, jsRound(span / 28) - 1);
  SurfaceHit hit = newSurfaceHit();
  PolySample tmp;
  for (double k = 1; k <= count; k++) {
    const double s = st[0].s + (span * k) / (count + 1);
    samplePolyline(e.pl, s, tmp);
    const double deckY = world.edgeY(e, s, tmp.x, tmp.z) - DECK;
    const double gy = opt.ground ? opt.ground(tmp.x, tmp.z) : JS_NAN;
    if (gy != gy || deckY - gy < 1.8) continue;
    if (world.surfaceAt(tmp.x, tmp.z, deckY - 1.5, hit) && hit.y < deckY - 1.5) continue;
    const double hw = jsMax(1.2, half - 0.8);
    const double ht = 0.55;
    const double nx = tmp.tz;
    const double nz = -tmp.tx;
    const double corners[4][2] = {
        {tmp.x + nx * hw + tmp.tx * ht, tmp.z + nz * hw + tmp.tz * ht},
        {tmp.x - nx * hw + tmp.tx * ht, tmp.z - nz * hw + tmp.tz * ht},
        {tmp.x - nx * hw - tmp.tx * ht, tmp.z - nz * hw - tmp.tz * ht},
        {tmp.x + nx * hw - tmp.tx * ht, tmp.z + nz * hw - tmp.tz * ht},
    };
    for (int c = 0; c < 4; c++) {
      const double* p = corners[c];
      const double* q = corners[(c + 1) % 4];
      const double mx = (p[0] + q[0]) / 2 - tmp.x;
      const double mz = (p[1] + q[1]) / 2 - tmp.z;
      const double quad[12] = {p[0], deckY, p[1], q[0], deckY, q[1], q[0], gy - 1, q[1], p[0], gy - 1, p[1]};
      addQuad(ts, Layer::struct_, quad, {150, 148, 143}, mx, 0, mz);
    }
  }
}

// -------------------------------------------------------------------------
/**
 * Meshes a junction node's paved deck, cul-de-sac skirt, corner gutters, kerbs, and pavements.
 *
 * - Triangulates `Node::shape->ring` using `earcut(ring, 2)` draped onto `World::planeY`, using
 *   the surface material of the highest-tier incident arm.
 * - For 1-arm cul-de-sacs, wraps the entire turning-circle perimeter with a `-0.5 m` verge skirt.
 * - For multi-arm junctions, iterates `JunctionShape::corners`: computes the shared narrowest
 *   gutter width across arms (`nodeGutter`), sweeps the corner fillet using radial outward normals
 *   on `[arc0, arc1]` (clamping pavement width to `r - 0.25 m` to avoid self-intersection inside
 *   tight fillets), emits the cobblestone gutter in `Layer::ground` lifted by `PAINT_LIFT`,
 *   constructs either a 3D chamfered granite kerb or simple riser + sidewalk strip, and appends
 *   a `-0.5 m` verge skirt unless any incident arm is a bridge.
 */
void RoadMesher::junction(const Node& n) {
  if (!n.shape) return;
  const JunctionShape& sh = *n.shape;
  stats.junctions++;
  // surface material of the most important arm
  const Arm* best = nullptr;
  for (const Arm* a : n.arms)
    if (!best || a->edge->tier > best->edge->tier) best = a;
  const int mat = best ? surfMat(best->edge->surf) : GM_ASPHALT;
  const std::vector<double>& ring = sh.ring;
  const size_t count = ring.size() / 2;
  std::vector<double> p3(count * 3);
  for (size_t i = 0; i < count; i++) {
    p3[i * 3] = ring[i * 2];
    p3[i * 3 + 1] = world.planeY(n, ring[i * 2], ring[i * 2 + 1]);
    p3[i * 3 + 2] = ring[i * 2 + 1];
  }
  // (cut as the map's build cuts it: worldgen/earcut.h)
  const std::vector<uint32_t> tris = earcut(ring, 2);
  addTriangles(ts, Layer::ground, p3.data(), count, tris, m1(mat));

  bool anyBridge = false;
  for (const Arm* a : n.arms) anyBridge = anyBridge || (a->edge->flags & EF_BRIDGE) != 0;
  // (lane H, N7: the verges as a world rule has them – of the arm a corner begins at)
  const auto vergesOf = [&](const Arm* a) { return opt.verges && a ? opt.verges(*a->edge) : std::array<double, 2>{1.7, 0.5}; };
  if (n.arms.size() == 1) {
    const double verge = vergesOf(n.arms[0])[0];
    // turning circle: grass skirt all round
    std::vector<double> a((count + 1) * 3);
    std::vector<double> b((count + 1) * 3);
    for (size_t i = 0; i <= count; i++) {
      const size_t j = i % count;
      const double x = ring[j * 2];
      const double z = ring[j * 2 + 1];
      const double dx = x - n.x;
      const double dz = z - n.z;
      double l = jsHypot(dx, dz);
      if (l == 0) l = 1;
      const double y = world.planeY(n, x, z);
      a[i * 3] = x;
      a[i * 3 + 1] = y;
      a[i * 3 + 2] = z;
      b[i * 3] = x + (dx / l) * verge;
      b[i * 3 + 1] = y - 0.5;
      b[i * 3 + 2] = z + (dz / l) * verge;
    }
    addBand(ts, Layer::ground, a, b, m1(GM_VERGE));
    return;
  }

  // the gutter along the kerbs of the corners: the narrowest of the arms' (none if one of them has none)
  double nodeGutter = JS_INF;
  for (const Arm* a : n.arms) {
    const Edge& e = *a->edge;
    const bool urban = (e.flags & EF_URBAN) != 0;
    if (e.swL > 0) nodeGutter = jsMin(nodeGutter, gutterWidth(e.xl.get(), urban, e.kerbL));
    if (e.swR > 0) nodeGutter = jsMin(nodeGutter, gutterWidth(e.xr.get(), urban, e.kerbR));
  }
  if (!std::isfinite(nodeGutter) || nodeGutter < 0.05) nodeGutter = 0;
  size_t ci = 0;
  for (const JunctionCorner& c : sh.corners) {
    // (the corner's pavement in the material of the pavements it joins: sidewalk:<side>:surface)
    const int walkMat = cornerWalk(n, ci);
    // (lane H, N7: its verges, and its kerb where a world rule gives the pavements of its arms another height)
    const Arm* armA = n.arms.empty() ? nullptr : n.arms[ci % n.arms.size()];
    const Arm* armB = n.arms.empty() ? nullptr : n.arms[(ci + 1) % n.arms.size()];
    const std::array<double, 2> verges = vergesOf(armA);
    double kerbH = KERB_H;
    {
      const RoadSideJson* sa = armA ? (armA->out ? armA->edge->xl.get() : armA->edge->xr.get()) : nullptr;
      const RoadSideJson* sb = armB ? (armB->out ? armB->edge->xr.get() : armB->edge->xl.get()) : nullptr;
      if (sa && sa->kh) kerbH = *sa->kh;
      else if (sb && sb->kh) kerbH = *sb->kh;
    }
    ci++;
    const std::vector<double>& k = c.kerb;
    const size_t m = k.size() / 2;
    if (m < 2) continue;
    // outward (block-side) normal = right of the walking direction
    std::vector<double> kerb(m * 3), top(m * 3), back(m * 3), skirt(m * 3), inner(m * 3);
    double total = 0;
    std::vector<double> acc(m, 0);
    for (size_t i = 1; i < m; i++) {
      total += jsHypot(k[i * 2] - k[i * 2 - 2], k[i * 2 + 1] - k[i * 2 - 1]);
      acc[i] = total;
    }
    const bool hasWalk = c.swA > 0.05 || c.swB > 0.05;
    const bool cornerKerbTop = hasWalk && kerbH > 0.005 && (c.swA > 0.25 || c.swB > 0.25);
    const double gw = hasWalk && guttered(mat) ? nodeGutter : 0;
    std::vector<double> gutter, riserTop, chamfTop, kerbBack;
    if (gw > 0) gutter.assign(m * 3, 0);
    if (cornerKerbTop) {
      riserTop.assign(m * 3, 0);
      chamfTop.assign(m * 3, 0);
      kerbBack.assign(m * 3, 0);
    }
    const auto set3 = [](std::vector<double>& v, size_t i, double x, double y, double z) {
      v[i * 3] = x;
      v[i * 3 + 1] = y;
      v[i * 3 + 2] = z;
    };
    for (size_t i = 0; i < m; i++) {
      const double x = k[i * 2];
      const double z = k[i * 2 + 1];
      const size_t ip = i == 0 ? 0 : i - 1;
      const size_t iq = std::min(m - 1, i + 1);
      double tx = k[iq * 2] - k[ip * 2];
      double tz = k[iq * 2 + 1] - k[ip * 2 + 1];
      double tl = jsHypot(tx, tz);
      if (tl == 0) tl = 1;
      tx /= tl;
      tz /= tl;
      double ox = -tz;  // right of (tx,tz)
      double oz = tx;
      double w = total > 0 ? c.swA + (c.swB - c.swA) * (acc[i] / total) : jsMax(c.swA, c.swB);
      if (c.arc0 >= 0 && static_cast<long>(i) >= c.arc0 && static_cast<long>(i) <= c.arc1 && c.r > 0) {
        // on the fillet the outward direction points at the arc centre
        const double dx = c.ox - x;
        const double dz = c.oz - z;
        double dl = jsHypot(dx, dz);
        if (dl == 0) dl = 1;
        ox = dx / dl;
        oz = dz / dl;
        w = jsMin(w, jsMax(0.05, c.r - 0.25));
      }
      const double y = world.planeY(n, x, z);
      set3(kerb, i, x, y, z);
      set3(inner, i, x - ox, y, z - oz);
      if (!gutter.empty()) {
        const double gx = x - ox * gw;
        const double gz = z - oz * gw;
        set3(gutter, i, gx, world.planeY(n, gx, gz) + PAINT_LIFT, gz);
      }
      if (hasWalk) {
        set3(top, i, x, y + kerbH, z);
        if (cornerKerbTop) {
          const double kw = std::min(0.15, std::max(0.02, w - 0.04));
          const double ch = std::min({0.02, kerbH * 0.45, kw * 0.45});
          set3(riserTop, i, x, y + kerbH - ch, z);
          const double cx = x + ox * ch, cz = z + oz * ch;
          set3(chamfTop, i, cx, world.planeY(n, cx, cz) + kerbH, cz);
          const double kx = x + ox * kw, kz = z + oz * kw;
          set3(kerbBack, i, kx, world.planeY(n, kx, kz) + kerbH, kz);
        }
        const double bx = x + ox * w;
        const double bz = z + oz * w;
        set3(back, i, bx, world.planeY(n, bx, bz) + kerbH, bz);
        set3(skirt, i, bx + ox * verges[1], world.planeY(n, bx, bz) - 0.5, bz + oz * verges[1]);
      } else {
        set3(skirt, i, x + ox * verges[0], y - 0.5, z + oz * verges[0]);
      }
    }
    if (!gutter.empty()) {
      std::vector<double> lifted = kerb;
      for (size_t j = 1; j < lifted.size(); j += 3) lifted[j] += PAINT_LIFT;
      // Move GM_SETT gutter from Layer::mark to Layer::ground so it receives Poly Haven cobblestone.
      addBand(ts, Layer::ground, gutter, lifted, m1(GM_SETT));
    }
    if (hasWalk) {
      if (cornerKerbTop) {
        addBandFacing(ts, Layer::ground, kerb, riserTop, m1(GM_KERB), inner);
        addBand(ts, Layer::ground, riserTop, chamfTop, m1(GM_KERB));
        addBand(ts, Layer::ground, chamfTop, kerbBack, m1(GM_KERB));
        addBand(ts, Layer::ground, kerbBack, back, m1(walkMat));
      } else {
        addBandFacing(ts, Layer::ground, kerb, top, m1(GM_KERB), inner);
        addBand(ts, Layer::ground, top, back, m1(walkMat));
      }
      if (!anyBridge) addBand(ts, Layer::ground, back, skirt, m1(GM_VERGE));
    } else if (!anyBridge) {
      addBand(ts, Layer::ground, kerb, skirt, m1(GM_VERGE));
    }
  }
}

// -------------------------------------------------------------------------
void RoadMesher::pt(const Edge& e, double s, double off, std::vector<double>& out) {
  PolySample tmp;
  samplePolyline(e.pl, s, tmp);
  const double x = tmp.x + tmp.tz * off;
  const double z = tmp.z - tmp.tx * off;
  const double lift = e.calm && std::abs(off) <= e.width / 2 + 0.01 ? calmLift(e, s) : 0;
  out.push_back(x);
  out.push_back(world.edgeY(e, s, x, z) + PAINT_LIFT + lift);
  out.push_back(z);
}

void RoadMesher::stripe(const Edge& e, double sa, double sb, double off, double width, int mat) {
  if (sb - sa < 0.05) return;
  // (finer over raised tables and humps, so the paint follows them)
  const double steps = jsMax(1, std::ceil((sb - sa) / (e.calm ? 0.5 : 2.5)));
  std::vector<double> a;
  std::vector<double> b;
  for (double k = 0; k <= steps; k++) {
    const double s = sa + ((sb - sa) * k) / steps;
    pt(e, s, off + width / 2, a);
    pt(e, s, off - width / 2, b);
  }
  addBand(ts, Layer::mark, a, b, m1(mat));
  stats.paintQuads += static_cast<int>(steps);
}

void RoadMesher::dashed(const Edge& e, double sa, double sb, double off, double width, double dash, double gap) {
  const double period = dash + gap;
  for (double s = std::ceil(sa / period) * period; s < sb; s += period) stripe(e, jsMax(sa, s), jsMin(sb, s + dash), off, width, GM_PAINT_WHITE);
}

void RoadMesher::bar(const Edge& e, double s, double o0, double o1, double len, int mat) {
  std::vector<double> p;
  pt(e, s - len / 2, o0, p);
  pt(e, s - len / 2, o1, p);
  pt(e, s + len / 2, o1, p);
  pt(e, s + len / 2, o0, p);
  addQuad(ts, Layer::mark, p, m1(mat));
  stats.paintQuads++;
}

/**
 * Emits all painted lane, boundary, control, merge, turn-arrow, and side markings for `e`.
 *
 * Follows German RMS (Richtlinien fuer die Markierung von Strassen) conventions:
 * - Bus-lane boundaries (`25 cm` solid transitioning to `3 m / 3 m` dashes over `BUS_LANE_OPEN`
 *   ahead of intersections so right-turning traffic may cross), emitted even on unmarked roads.
 * - Centerlines: double `12 cm` solid lines on 4+ lane roads and `EF_PASSING` 2+1 corridors,
 *   single solid when `EF_SOLID_CENTER`, or dashed (`3 m / 6 m` urban, `6 m / 12 m` rural/motorway)
 *   with `24 m` solid lead-ins ahead of signalized stop lines (`arm.sg >= 0`).
 * - Lane dividers per direction (solid under `EF_SOLID_LANES`, else dashed with `24 m` solid approach).
 * - Outer edge lines (`30 cm` right / `15 cm` left on motorways, `12 cm` elsewhere) governed by
 *   `EF_EDGE_LINES` and per-side `edgeLineOn` overrides.
 * - Solid `0.5 m` stop lines for signals/stop signs and `0.5 m / 0.25 m` dashed give-way lines.
 * - Zeichen 297.1 `mergeArrow` warnings at `30 m`, `80 m`, and `130 m` before 2+1 passing-lane ends.
 * - OSM `turn:lanes` directional arrows (`arrows()`) and cycle/parking markings (`sideMarkings()`).
 */
void RoadMesher::markings(const Edge& e) {
  const bool marked = (e.flags & EF_MARKED) != 0;
  const int F = e.lanesF;
  const int B = e.lanesB;
  const double W = e.width;
  const double lw = e.laneW;
  // (beside the lanes up to the kerb: hard strips, cycle lanes, parked cars – src/world/xsection.ts)
  const double oR = -W / 2 + e.marginR;
  const double oD = oR + F * lw;
  const double oL = W / 2 - e.marginL;
  const bool motorway = e.cls <= TRUNK_LINK;
  const bool urban = (e.flags & EF_URBAN) != 0;
  const double s0 = e.cutA;
  const double s1 = e.len - e.cutB;
  const Arm& armA = *e.armA;
  const Arm& armB = *e.armB;
  // where traffic waits: forward traffic stops before node b, backward before node a
  const double stopB = e.len - armB.stopS;
  const double stopA = armA.stopS;
  const bool ctlB = armB.isApproach && (armB.sg >= 0 || armB.role == ROLE_STOP || armB.role == ROLE_YIELD);
  const bool ctlA = armA.isApproach && (armA.sg >= 0 || armA.role == ROLE_STOP || armA.role == ROLE_YIELD);

  // (2.4, lane u: a bus lane's boundary – a broad line (Zeichen 295 / 340, 25 cm), broken before the junction where
  // who turns right crosses it; part of the bus lane, so drawn on a road otherwise not marked too)
  const bool busF = busLaneOf(e, 1);
  const bool busB = busLaneOf(e, -1);
  const auto busBoundary = [&](int dir) {
    if (dir > 0) {
      const double b = ctlB ? jsMin(s1, stopB) : s1;
      const double off = oR + lw;
      const double open = jsMax(s0, b - BUS_LANE_OPEN);
      stripe(e, s0, open, off, 0.25, GM_PAINT_WHITE);
      for (double s = open; s < b; s += 6) stripe(e, s, jsMin(b, s + 3), off, 0.25, GM_PAINT_WHITE);
    } else {
      const double a = ctlA ? jsMax(s0, stopA) : s0;
      const double off = oD + (B - 1) * lw;
      const double open = jsMin(s1, a + BUS_LANE_OPEN);
      stripe(e, open, s1, off, 0.25, GM_PAINT_WHITE);
      for (double s = open; s > a; s -= 6) stripe(e, jsMax(a, s - 3), s, off, 0.25, GM_PAINT_WHITE);
    }
  };
  if (!marked && s1 - s0 > 1) {
    if (busF) busBoundary(1);
    if (busB) busBoundary(-1);
  }
  // --- lane u: end ---
  if (marked && s1 - s0 > 1) {
    // Leitlinien (RMS): 3 m of line and 6 m of gap in towns, 6 m and 12 m outside them and on motorways
    const double dash = urban && !motorway ? 3 : 6;
    const double gap = urban && !motorway ? 6 : 12;
    const double lineW = motorway ? 0.15 : 0.12;
    // lines turn solid ahead of a controlled stop line
    const double solidLenB = armB.sg >= 0 ? 24 : 0;
    const double solidLenA = armA.sg >= 0 ? 24 : 0;
    if (F > 0 && B > 0) {
      const double a = ctlA ? jsMax(s0, stopA) : s0;
      const double b = ctlB ? jsMin(s1, stopB) : s1;
      // (2.5.0, lane z: a 2+1 road's stretch – a double line between the directions, as on a road of four lanes)
      const bool passing = (e.flags & EF_PASSING) != 0;
      if ((e.flags & EF_SOLID_CENTER) != 0 || F + B >= 4 || passing) {
        if (F + B >= 4 || passing) {
          stripe(e, a, b, oD + 0.12, 0.12, GM_PAINT_WHITE);
          stripe(e, a, b, oD - 0.12, 0.12, GM_PAINT_WHITE);
        } else {
          stripe(e, a, b, oD, lineW, GM_PAINT_WHITE);
        }
      } else {
        const double sa = a + solidLenA;
        const double sb = b - solidLenB;
        if (solidLenA > 0) stripe(e, a, jsMin(sa, b), oD, lineW, GM_PAINT_WHITE);
        if (solidLenB > 0) stripe(e, jsMax(sb, a), b, oD, lineW, GM_PAINT_WHITE);
        if (sb > sa) dashed(e, sa, sb, oD, lineW, dash, gap);
      }
    }
    // (2.4, the world editor: solid lines between the lanes of one direction – EF_SOLID_LANES)
    const bool solidLanes = (e.flags & EF_SOLID_LANES) != 0;
    for (int k = 1; k < F; k++) {
      const double b = ctlB ? jsMin(s1, stopB) : s1;
      // (2.4, lane u: the bus lane's boundary)
      if (k == 1 && busF) {
        busBoundary(1);
        continue;
      }
      if (solidLanes) {
        stripe(e, s0, b, oR + k * lw, lineW, GM_PAINT_WHITE);
        continue;
      }
      const double sb = b - solidLenB;
      dashed(e, s0, jsMax(s0, sb), oR + k * lw, lineW, dash, gap);
      if (solidLenB > 0) stripe(e, jsMax(sb, s0), b, oR + k * lw, lineW, GM_PAINT_WHITE);
    }
    for (int k = 1; k < B; k++) {
      const double a = ctlA ? jsMax(s0, stopA) : s0;
      if (k == B - 1 && busB) {
        busBoundary(-1);
        continue;
      }
      if (solidLanes) {
        stripe(e, a, s1, oD + k * lw, lineW, GM_PAINT_WHITE);
        continue;
      }
      const double sa = a + solidLenA;
      dashed(e, jsMin(sa, s1), s1, oD + k * lw, lineW, dash, gap);
      if (solidLenA > 0) stripe(e, a, jsMin(sa, s1), oD + k * lw, lineW, GM_PAINT_WHITE);
    }
  }
  // edge lines: by the road's class, or as lane_markings:edge says for each side (src/world/xsection.ts)
  const bool byClass = (e.flags & EF_EDGE_LINES) != 0;
  if (s1 - s0 > 1) {
    const double wR = motorway ? 0.3 : 0.12;
    const double wL = motorway ? 0.15 : 0.12;
    if (edgeLineOn(e.xr.get(), byClass)) stripe(e, s0, s1, oR + (motorway ? -wR / 2 : wR / 2 + 0.1), wR, GM_PAINT_WHITE);
    if (edgeLineOn(e.xl.get(), byClass)) stripe(e, s0, s1, oL + (motorway ? wL / 2 : -wL / 2 - 0.1), wL, GM_PAINT_WHITE);
  }

  // stop and give-way lines
  const auto stopLine = [&](const Arm& arm, bool atB) {
    if (!arm.isApproach) return;
    const Node& node = *arm.node;
    const double s = atB ? e.len - arm.stopS : arm.stopS;
    // lanes of the approaching direction
    const double from = atB ? oR : oD;
    const double to = atB ? oD : oL;
    const double lo = F > 0 && B > 0 ? from : oR + 0.05;
    const double hi = F > 0 && B > 0 ? to : oL - 0.05;
    const double dir = atB ? -1 : 1;  // keep the bar on the approach side of the line
    if (arm.sg >= 0 || arm.role == ROLE_STOP) {
      bar(e, s + dir * 0.25, lo, hi, 0.5, GM_PAINT_WHITE);
    } else if (arm.role == ROLE_YIELD) {
      bool paint = node.ctrl == CTRL_ROUNDABOUT || marked;
      for (const Arm* a : node.arms) paint = paint || ((a->edge->flags & EF_MARKED) != 0 && a->edge->tier >= 3);
      // (or as the road says: markings:give_way, or a give-way or stop sign mapped on it – mapgen/roadextras.ts)
      const std::optional<int>& said = e.giveWayLine;
      if (said && *said == 0) return;
      if (!(said && *said == 1) && (!paint || e.tier < 2)) return;
      for (double o = lo + 0.1; o + 0.5 <= hi; o += 0.75) bar(e, s + dir * 0.25, o, o + 0.5, 0.5, GM_PAINT_WHITE);
    }
  };
  stopLine(armB, true);
  stopLine(armA, false);

  // (2.5.0, lane z: the passing lane of a 2+1 road's stretch ends – arrows bent to the right before its end, Zeichen 297.1)
  if (marked && (e.flags & EF_PASSING) != 0) {
    const double stretch = urban ? 1.0 : 1.5;
    for (const double back : {30.0, 80.0, 130.0}) {
      if (F == 2 && B >= 1 && s1 - back > s0 + 20) mergeArrow(e, s1 - back, oD - lw / 2, 1, stretch, lw);
      if (B == 2 && F >= 1 && s0 + back < s1 - 20) mergeArrow(e, s0 + back, oD + lw / 2, -1, stretch, lw);
    }
  }
  // lane arrows from turn:lanes
  arrows(e, e.turnF, true, oR, lw, F, ctlB ? stopB : s1);
  arrows(e, e.turnB, false, oL, lw, B, ctlA ? stopA : s0);

  sideMarkings(e, s0, s1);
}

void RoadMesher::paintLine(const Edge& e, double sa, double oa, double sb, double ob, double width, int mat) {
  const double ds = sb - sa;
  const double dO = ob - oa;
  const double l = jsHypot(ds, dO);
  if (l < 0.01) return;
  // (in the road's own frame of station and offset, which is near enough metric for short lines)
  const double ns = (-dO / l) * (width / 2);
  const double no = (ds / l) * (width / 2);
  std::vector<double> p;
  pt(e, sa + ns, oa + no, p);
  pt(e, sb + ns, ob + no, p);
  pt(e, sb - ns, ob - no, p);
  pt(e, sa - ns, oa - no, p);
  addQuad(ts, Layer::mark, p, m1(mat));
  stats.paintQuads++;
}

void RoadMesher::bicycle(const Edge& e, double s, double off, int dir) {
  // u: across (the bicycle's height), v: along (its length)
  const auto ln = [&](double u1, double v1, double u2, double v2) { paintLine(e, s + v1 * dir, off + u1 * dir, s + v2 * dir, off + u2 * dir, 0.07, GM_PAINT_WHITE); };
  const double PI = 3.141592653589793;
  for (double vc : {-0.55, 0.55}) {
    const int k = 10;
    for (int i = 0; i < k; i++) {
      const double a0 = (static_cast<double>(i) / k) * PI * 2;
      const double a1 = (static_cast<double>(i + 1) / k) * PI * 2;
      ln(std::sin(a0) * 0.33, vc + std::cos(a0) * 0.33, std::sin(a1) * 0.33, vc + std::cos(a1) * 0.33);
    }
  }
  ln(0, -0.55, 0, -0.02);        // chain stay
  ln(0, -0.02, 0.45, -0.22);     // seat tube
  ln(0.45, -0.22, 0, -0.55);     // seat stay
  ln(0.45, -0.22, 0.45, 0.32);   // top tube
  ln(0, -0.02, 0.45, 0.32);      // down tube
  ln(0.45, 0.32, 0, 0.55);       // fork
  ln(0.45, 0.32, 0.6, 0.25);     // handlebar
  ln(0.5, -0.32, 0.5, -0.1);     // saddle
}

/**
 * Emits cycle-lane markings and marked parking-bay ticks on both sides of `e`.
 *
 * - Cycle lanes (`CYCLE_LANE`): optional red `GM_CYCLE` undercoat, `1 m / 1 m` dashed `12 cm`
 *   `Schutzstreifen` (`ca`) or solid `25 cm` `Radfahrstreifen`, outer boundary when parking abuts
 *   the lane, and directional bicycle pictograms starting `6 m` past `s0` every `50 m`.
 * - Marked parking bays (`pm && p != PARK_ON_KERB`): queries `sideParking()` with mapped bus-stop
 *   features and strip trees, draws continuous inner border stripes (omitted on `PARK_STREET_SIDE`
 *   where paving contrast already delineates the bay), and draws perpendicular or `DIAGONAL_ANGLE`
 *   bay dividers deduplicated at `1 cm` station precision.
 */
void RoadMesher::sideMarkings(const Edge& e, double s0, double s1) {
  if (s1 - s0 < 1) return;
  const double half = e.width / 2;
  for (int side : {1, -1}) {
    const RoadSideJson* xs = side > 0 ? e.xl.get() : e.xr.get();
    if (!xs) continue;
    const SideLayout lay = sideLayout(half, side > 0 ? e.swL : e.swR, xs);
    if (lay.cycleLane && xs->c && *xs->c == CYCLE_LANE) {
      const double c0 = (*lay.cycleLane)[0];
      const double c1 = (*lay.cycleLane)[1];
      if (truthy(xs->cr)) stripe(e, s0, s1, side * ((c0 + c1) / 2), c1 - c0, GM_CYCLE);
      // Schutzstreifen: a narrow line, 1 m of line and 1 m of gap; Radfahrstreifen: a broad solid line
      if (truthy(xs->ca)) dashed(e, s0, s1, side * (c0 + 0.06), 0.12, 1, 1);
      else stripe(e, s0, s1, side * (c0 + 0.125), 0.25, GM_PAINT_WHITE);
      // where cars park beside it: its outer edge too
      if (lay.park && (*lay.park)[0] < c1 + 0.3) stripe(e, s0, s1, side * (c1 - 0.06), 0.12, GM_PAINT_WHITE);
      // the bicycle after each junction and every 50 m, pointing the way traffic goes on that side
      const int dir = side < 0 || e.lanesB == 0 ? (e.lanesF > 0 ? 1 : -1) : -1;
      for (double s = s0 + 6; s < s1 - 4; s += 50) bicycle(e, dir > 0 ? s : s1 - (s - s0), side * ((c0 + c1) / 2), dir);
    }
    if (!truthy(xs->pm) || !truthy(xs->p) || *xs->p == PARK_ON_KERB) continue;
    static const std::vector<EdgeFeature> noFeatures;
    static const std::vector<StripTree> noTrees;
    const std::vector<EdgeFeature>* features = opt.features ? opt.features(e.id) : nullptr;
    const std::vector<StripTree>* trees = opt.stripTrees ? opt.stripTrees(e.id) : nullptr;
    const std::optional<SideParking> p = sideParking(e, side, features ? *features : noFeatures, trees ? *trees : noTrees);
    if (!p || p->bays.empty()) continue;
    // (on the road only: up to the kerb)
    const double inner = p->inner;
    const double outer = jsMin(p->outer, half);
    const double slant = p->orient == ORIENT_DIAGONAL ? (outer - inner) / std::tan(DIAGONAL_ANGLE) : 0;
    // the line along the lanes' side of the bays (not where the bays have their own paving)
    if (*xs->p != PARK_STREET_SIDE) {
      double runStart = p->bays[0].s0;
      for (size_t i = 0; i < p->bays.size(); i++) {
        const double end = p->bays[i].s1;
        const Bay* next = i + 1 < p->bays.size() ? &p->bays[i + 1] : nullptr;
        if (!next || next->s0 > end + 0.05) {
          stripe(e, runStart, end, side * (inner + 0.06), 0.12, GM_PAINT_WHITE);
          if (next) runStart = next->s0;
        }
      }
    }
    // the lines between the bays
    std::set<double> seen;
    for (const Bay& b : p->bays) {
      for (double s : {b.s0, b.s1}) {
        const double k = jsRound(s * 100);
        if (seen.count(k)) continue;
        seen.insert(k);
        paintLine(e, s, side * inner, s + slant * p->along, side * outer, 0.12, GM_PAINT_WHITE);
      }
    }
  }
}

/**
 * Direction arrows.  `turn` is the OSM turn:lanes string, listed left→right
 * in driving direction.  `fwd`: lanes run a→b; `edgeRight`: lateral offset of
 * the right lane edge (fwd) or of the left carriageway edge (backward lanes).
 */
/**
 * Emits smooth RMS/StVO Zeichen 297 directional lane arrows and Zeichen 297.1 merge arrows.
 *
 * Geometry features:
 * - Proportional stem width (~0.24 m) with 8-segment cubic-Bezier swept bends for
 *   turn and merge arrows so stems flow smoothly into sleek integrated barbed
 *   RMS arrowheads with zero gaps or detached elbow notches.
 * - Lateral extent is scaled and hard-clamped inside `uMax = min(0.95, 0.36 * lw)`
 *   so painted arrows stay cleanly inside the lane and never clip kerbs or dividers.
 * - Every emitted triangle is explicitly oriented upward (`cross.y > 0`) regardless
 *   of driving direction (`dir`) or left/right mirroring (`sgn`).
 */
void RoadMesher::arrows(const Edge& e, const std::string& turn, bool fwd, double edgeOff, double lw, int lanes, double stopS) {
  if (turn.empty() || lanes < 1) return;
  const std::vector<std::string> parts = splitBar(turn);
  if (static_cast<int>(parts.size()) != lanes) return;
  const bool urbanArrow = (e.flags & EF_URBAN) != 0;
  const double stretch = urbanArrow ? 1.0 : 1.5;
  const double segLen = e.len - e.cutA - e.cutB;
  const double sMin = e.cutA + 1.5;
  const double sMax = e.len - e.cutB - 1.5;
  for (int li = 0; li < lanes; li++) {
    const std::string& spec = parts[static_cast<size_t>(li)];
    if (spec.empty() || spec == "none") continue;
    const bool left = hasWord(spec, "left") && !hasWord(spec, "merge");
    const bool right = hasWord(spec, "right") && !hasWord(spec, "merge");
    const bool through = hasWord(spec, "through");
    if (!left && !right && !through) continue;
    const bool isTurnOnly = !through && (left || right);
    if (isTurnOnly && (lw < 2.1 || segLen < 5.0 * stretch + 3.0)) continue;
    // lane index from the right: OSM lists left->right
    const int fromRight = lanes - 1 - li;
    const double off = fwd ? edgeOff + (fromRight + 0.5) * lw : edgeOff - (fromRight + 0.5) * lw;
    const double backs[2] = {urbanArrow ? 7.0 : 9.5, urbanArrow ? 32.0 : 40.0};
    for (double back : backs) {
      const double s = fwd ? stopS - back : stopS + back;
      const double vEnd = s + 5.0 * stretch * (fwd ? 1.0 : -1.0);
      // Full arrow-length bounds check: never overlap stop bars, crosswalks, or junction aprons.
      if (std::min(s, vEnd) < sMin || std::max(s, vEnd) > sMax) continue;
      // (5 m long in towns, 7.5 m outside them - RMS)
      arrow(e, s, off, fwd ? 1 : -1, through, left, right, stretch, lw);
    }
  }
}

void RoadMesher::arrow(const Edge& e, double s, double off, int dir, bool through, bool left, bool right, double stretch, double lw) {
  // Local coordinates: u = lateral (+ = left of driving direction), v = along driving direction.
  const double uMax = jsMin(0.95, 0.36 * lw);
  const double uScale = jsMin(1.0, uMax / 0.90);

  // Collect world-space triangles and guarantee strictly upward (+Y) normal winding.
  std::vector<double> pts;
  std::vector<uint32_t> tris;
  auto ptUV = [&](double u, double v) -> uint32_t {
    std::vector<double> out;
    const double uc = jsMax(-uMax, jsMin(uMax, u * uScale));
    pt(e, s + v * stretch * dir, off + uc * dir, out);
    const uint32_t idx = static_cast<uint32_t>(pts.size() / 3);
    pts.push_back(out[0]);
    pts.push_back(out[1]);
    pts.push_back(out[2]);
    return idx;
  };
  auto addTriUp = [&](uint32_t a, uint32_t b, uint32_t c) {
    const double ux = pts[b * 3] - pts[a * 3], uz = pts[b * 3 + 2] - pts[a * 3 + 2];
    const double vx = pts[c * 3] - pts[a * 3], vz = pts[c * 3 + 2] - pts[a * 3 + 2];
    const double ny = uz * vx - ux * vz;
    if (ny >= 1e-12) {
      tris.insert(tris.end(), {a, b, c});
    } else if (ny <= -1e-12) {
      tris.insert(tris.end(), {a, c, b});
    }
  };
  auto addQuadUp = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    addTriUp(a, b, c);
    addTriUp(a, c, d);
  };
  auto addUVQuad = [&](double u0, double v0, double u1, double v1, double u2, double v2, double u3, double v3) {
    addQuadUp(ptUV(u0, v0), ptUV(u1, v1), ptUV(u2, v2), ptUV(u3, v3));
  };
  auto addUVTri = [&](double u0, double v0, double u1, double v1, double u2, double v2) {
    addTriUp(ptUV(u0, v0), ptUV(u1, v1), ptUV(u2, v2));
  };

  // Sleek integrated barbed RMS/StVO arrowhead rooted at (uC, vC) pointing along (du, dv).
  // Local arrowhead coords: a along tip direction [0..Lah], b perpendicular [-Wah..+Wah].
  auto addArrowhead = [&](double uC, double vC, double du, double dv, double Lah, double Wah) {
    const double dl = jsHypot(du, dv);
    const double au = du / jsMax(dl, 1e-6);
    const double av = dv / jsMax(dl, 1e-6);
    const double bu = -av;
    const double bv = au;
    const auto mapAB = [&](double a, double b) -> std::pair<double, double> {
      return {uC + au * a + bu * b, vC + av * a + bv * b};
    };
    // Smooth swallowtail dart: Tip, TopBarb, RearNotch, BotBarb (2 exact triangles).
    const auto pTip = mapAB(Lah, 0.0);
    const auto pTop = mapAB(0.0, Wah);
    const auto pNotch = mapAB(0.22 * Lah, 0.0);
    const auto pBot = mapAB(0.0, -Wah);
    addUVTri(pTip.first, pTip.second, pTop.first, pTop.second, pNotch.first, pNotch.second);
    addUVTri(pTip.first, pTip.second, pNotch.first, pNotch.second, pBot.first, pBot.second);
  };

  const double stemHW = 0.12;  // 0.24 m proportional stem width

  if (through) {
    // Straight through stem from v=0 to v=3.32, seamlessly entering barbed head up to v=5.0.
    addUVQuad(-stemHW, 0.0, stemHW, 0.0, stemHW, 3.32, -stemHW, 3.32);
    // Vertical arrowhead: base at v=3.32 (Lah=1.68 -> base=3.32, notch=3.32+0.22*1.68=3.69, tip=5.0).
    addArrowhead(0.0, 3.32, 0.0, 1.0, 1.68, 0.42);
  } else if (left || right) {
    // Turn-only entry stem from v=0.0 to v=1.70, feeding smoothly into the Bezier bend.
    addUVQuad(-stemHW, 0.0, stemHW, 0.0, stemHW, 1.70, -stemHW, 1.70);
  }

  // Smooth swept turn branches: 8-segment cubic-Bezier bend flowing into horizontal arrowhead.
  const auto addTurnBranch = [&](double sgn) {
    // sgn = +1 -> left (+u), sgn = -1 -> right (-u).
    const double vStart = through ? 1.10 : 1.70;
    const double vMid = through ? 3.25 : 3.72;
    const double uNeck = 0.40;
    const double uEnd = 0.51;  // Ribbon terminates seamlessly inside arrowhead notch/body.
    // Bezier control points (canonical left turn; u mirrored by sgn).
    const double P0u = 0.0, P0v = vStart;
    const double C1u = 0.0, C1v = (through ? 2.25 : 2.75);
    const double C2u = 0.06, C2v = vMid;
    const double P3u = uEnd, P3v = vMid;
    const int SEGS = 8;
    std::vector<double> cu(SEGS + 1), cv(SEGS + 1);
    for (int i = 0; i <= SEGS; i++) {
      const double t = static_cast<double>(i) / SEGS;
      const double it = 1.0 - t;
      cu[i] = it * it * it * P0u + 3 * it * it * t * C1u + 3 * it * t * t * C2u + t * t * t * P3u;
      cv[i] = it * it * it * P0v + 3 * it * it * t * C1v + 3 * it * t * t * C2v + t * t * t * P3v;
    }
    double prevLu = 0, prevLv = 0, prevRu = 0, prevRv = 0;
    for (int i = 0; i <= SEGS; i++) {
      const double i0 = jsMax(0, i - 1);
      const double i1 = jsMin(SEGS, i + 1);
      double tu = cu[i1] - cu[i0];
      double tv = cv[i1] - cv[i0];
      const double tl = jsHypot(tu, tv);
      if (tl > 1e-6) {
        tu /= tl;
        tv /= tl;
      } else {
        tu = 0;
        tv = 1;
      }
      // Left/right normal in (u,v) plane; taper very slightly toward arrowhead neck.
      const double t = static_cast<double>(i) / SEGS;
      const double hw = stemHW * (1.0 - 0.08 * t);
      const double nu = -tv;
      const double nv = tu;
      const double Lu = sgn * (cu[i] + nu * hw);
      const double Lv = cv[i] + nv * hw;
      const double Ru = sgn * (cu[i] - nu * hw);
      const double Rv = cv[i] - nv * hw;
      if (i > 0) {
        addUVQuad(prevLu, prevLv, Lu, Lv, Ru, Rv, prevRu, prevRv);
      }
      prevLu = Lu;
      prevLv = Lv;
      prevRu = Ru;
      prevRv = Rv;
    }
    // Horizontal arrowhead extending from uNeck to uNeck + Lah = 0.90.
    const double Lah = 0.50;
    const double Wah = 0.21;
    addArrowhead(sgn * uNeck, vMid, sgn * 1.0, 0.0, Lah, Wah);
  };

  if (left) addTurnBranch(1.0);
  if (right) addTurnBranch(-1.0);

  if (!tris.empty()) {
    // Since uScale = min(1, uMax/0.90) and canonical max |u| = 0.90 (turn tip),
    // every vertex is already strictly within [-uMax, +uMax].
    addTriangles(ts, Layer::mark, pts.data(), pts.size() / 3, tris, m1(GM_PAINT_WHITE), 0, 1, 0);
    stats.paintQuads += static_cast<int>(tris.size() / 3);
  }
}

void RoadMesher::mergeArrow(const Edge& e, double s, double off, int dir, double stretch, double lw) {
  // Smooth 8-segment swept Zeichen 297.1 merge arrow: shaft bends smoothly to the right (u < 0)
  // and flows into an integrated barbed arrowhead pointing forwards and to the right.
  const double uMax = jsMin(0.95, 0.36 * lw);
  const double uScale = jsMin(1.0, uMax / 0.90);
  const auto scaleU = [&](double u) { return jsMax(-uMax, jsMin(uMax, u * uScale)); };

  std::vector<double> pts;
  std::vector<uint32_t> tris;
  auto ptUV = [&](double u, double v) -> uint32_t {
    std::vector<double> out;
    pt(e, s + v * stretch * dir, off + scaleU(u) * dir, out);
    const uint32_t idx = static_cast<uint32_t>(pts.size() / 3);
    pts.push_back(out[0]);
    pts.push_back(out[1]);
    pts.push_back(out[2]);
    return idx;
  };
  auto addTriUp = [&](uint32_t a, uint32_t b, uint32_t c) {
    const double ux = pts[b * 3] - pts[a * 3], uz = pts[b * 3 + 2] - pts[a * 3 + 2];
    const double vx = pts[c * 3] - pts[a * 3], vz = pts[c * 3 + 2] - pts[a * 3 + 2];
    const double ny = uz * vx - ux * vz;
    if (ny >= 1e-12) {
      tris.insert(tris.end(), {a, b, c});
    } else if (ny <= -1e-12) {
      tris.insert(tris.end(), {a, c, b});
    }
  };
  auto addQuadUp = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    addTriUp(a, b, c);
    addTriUp(a, c, d);
  };

  // Smooth cubic-Bezier centerline from (0, 0) bending right to (-0.52, 4.05).
  const double P0u = 0.0, P0v = 0.0;
  const double C1u = 0.0, C1v = 1.60;
  const double C2u = -0.22, C2v = 3.55;
  const double P3u = -0.52, P3v = 4.05;
  const int SEGS = 8;
  const double stemHW = 0.12;

  double endTu = -0.5145, endTv = 0.8575;
  double prevLu = 0, prevLv = 0, prevRu = 0, prevRv = 0;
  for (int i = 0; i <= SEGS; i++) {
    const double t = static_cast<double>(i) / SEGS;
    const double it = 1.0 - t;
    const double cu = it * it * it * P0u + 3 * it * it * t * C1u + 3 * it * t * t * C2u + t * t * t * P3u;
    const double cv = it * it * it * P0v + 3 * it * it * t * C1v + 3 * it * t * t * C2v + t * t * t * P3v;
    const double i0 = jsMax(0, i - 1);
    const double i1 = jsMin(SEGS, i + 1);
    const double t0 = static_cast<double>(i0) / SEGS;
    const double t1 = static_cast<double>(i1) / SEGS;
    const auto bez = [&](double tt, double& bu, double& bv) {
      const double u = 1.0 - tt;
      bu = u * u * u * P0u + 3 * u * u * tt * C1u + 3 * u * tt * tt * C2u + tt * tt * tt * P3u;
      bv = u * u * u * P0v + 3 * u * u * tt * C1v + 3 * u * tt * tt * C2v + tt * tt * tt * P3v;
    };
    double au, av, bu, bv;
    bez(t0, au, av);
    bez(t1, bu, bv);
    double tu = bu - au, tv = bv - av;
    const double tl = jsHypot(tu, tv);
    if (tl > 1e-6) {
      tu /= tl;
      tv /= tl;
    } else {
      tu = 0;
      tv = 1;
    }
    if (i == SEGS) {
      endTu = tu;
      endTv = tv;
    }
    const double nu = -tv;
    const double nv = tu;
    const double hw = stemHW * (1.0 - 0.06 * t);
    const double Lu = cu + nu * hw;
    const double Lv = cv + nv * hw;
    const double Ru = cu - nu * hw;
    const double Rv = cv - nv * hw;
    if (i > 0) {
      addQuadUp(ptUV(prevLu, prevLv), ptUV(Lu, Lv), ptUV(Ru, Rv), ptUV(prevRu, prevRv));
    }
    prevLu = Lu;
    prevLv = Lv;
    prevRu = Ru;
    prevRv = Rv;
  }

  // Integrated barbed arrowhead at (P3u, P3v) pointing along (endTu, endTv).
  const double Lah = 0.58;
  const double Wah = 0.22;
  const auto mapAB = [&](double a, double b) -> std::pair<double, double> {
    const double perpU = -endTv;
    const double perpV = endTu;
    return {P3u + endTu * a + perpU * b, P3v + endTv * a + perpV * b};
  };
  const auto pTip = mapAB(Lah, 0.0);
  const auto pTop = mapAB(0.0, Wah);
  const auto pNotch = mapAB(0.22 * Lah, 0.0);
  const auto pBot = mapAB(0.0, -Wah);
  addTriUp(ptUV(pTip.first, pTip.second), ptUV(pTop.first, pTop.second), ptUV(pNotch.first, pNotch.second));
  addTriUp(ptUV(pTip.first, pTip.second), ptUV(pNotch.first, pNotch.second), ptUV(pBot.first, pBot.second));

  if (!tris.empty()) {
    addTriangles(ts, Layer::mark, pts.data(), pts.size() / 3, tris, m1(GM_PAINT_WHITE), 0, 1, 0);
    stats.paintQuads += static_cast<int>(tris.size() / 3);
  }
}

/**
 * Emits pedestrian crossing markings (`XING_ZEBRA` solid 50 cm stripes on 1 m pitch; `XING_SIGNAL`
 * dual flanking dashed lines 12 cm wide on 0.7 m pitch) for a single edge.
 */
void RoadMesher::crossingsOf(const Edge& e) {
  for (const CrossingJson& c : e.xings) {
    if (c.s < e.cutA + 0.3 || c.s > e.len - e.cutB - 0.3) continue;
    const double half = e.width / 2;
    if (c.k == XING_ZEBRA) {
      for (double o = -half + 0.3; o + 0.5 <= half - 0.2; o += 1.0) bar(e, c.s, o, o + 0.5, c.w, GM_PAINT_WHITE);
    } else if (c.k == XING_SIGNAL) {
      for (double ds : {-c.w / 2, c.w / 2}) {
        for (double o = -half + 0.2; o + 0.5 <= half - 0.1; o += 0.7) bar(e, c.s + ds, o, o + 0.5, 0.12, GM_PAINT_WHITE);
      }
    }
  }
}

/**
 * Emits pedestrian crossings across the whole `world.crossings` list (filtered by `opt.only`),
 * binding each crossing's edge `OwnerScope` for Tile v3 attribution.
 */
void RoadMesher::crossings() {
  // (the original goes through world.crossings – all of them, in the order of the roads they came with)
  for (const CrossingJson* c : world.crossings) {
    const Edge* e = world.edges[c->e];
    if (!e || (opt.only && !opt.only->edge(*e))) continue;
    const OwnerScope owner(1 + 2 * static_cast<uint64_t>(e->id));  // (2.6.x maps lane, G6)
    if (c->s < e->cutA + 0.3 || c->s > e->len - e->cutB - 0.3) continue;
    const double half = e->width / 2;
    if (c->k == XING_ZEBRA) {
      for (double o = -half + 0.3; o + 0.5 <= half - 0.2; o += 1.0) bar(*e, c->s, o, o + 0.5, c->w, GM_PAINT_WHITE);
    } else if (c->k == XING_SIGNAL) {
      for (double ds : {-c->w / 2, c->w / 2}) {
        for (double o = -half + 0.2; o + 0.5 <= half - 0.1; o += 0.7) bar(*e, c->s + ds, o, o + 0.5, 0.12, GM_PAINT_WHITE);
      }
    }
  }
}

}  // namespace fs::gen
