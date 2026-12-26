// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/parking.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "core/geom.h"
#include "patch/arearules.h"
#include "spatial/grid.h"
#include "world/parked.h"
#include "world/tilefmt.h"
#include "world/xsection.h"
#include "worldgen/parking.h"

namespace fs::ed {

namespace {

/** how far above the ground the paint lies */
constexpr double LIFT = 0.04;
constexpr double LINE = 0.12;

struct Painter {
  BayPaint& out;
  double x0, z0, x1, z1;
  const std::function<double(double x, double z)>& ground;

  void quad(const double (&p)[8], int mat) {
    const double mx = (p[0] + p[2] + p[4] + p[6]) / 4, mz = (p[1] + p[3] + p[5] + p[7]) / 4;
    if (mx < x0 || mx >= x1 || mz < z0 || mz >= z1) return;
    // (2.6, lane s: a corner over ground that is not loaded – the next tile's – lies as high as the others, not at
    //  the height 0: such a piece was a spike down to sea level; a piece over no ground at all is left out)
    double ys[4], sum = 0;
    int known = 0;
    for (int k = 0; k < 4; k++) {
      ys[k] = ground ? ground(p[k * 2], p[k * 2 + 1]) : 0;
      if (ys[k] == ys[k]) {
        sum += ys[k];
        known++;
      }
    }
    if (known == 0) return;
    const uint32_t base = static_cast<uint32_t>(out.pos.size() / 3);
    for (int k = 0; k < 4; k++) {
      out.pos.insert(out.pos.end(), {p[k * 2], (ys[k] == ys[k] ? ys[k] : sum / known) + LIFT, p[k * 2 + 1]});
      out.a8.push_back(mat);
    }
    // (both windings: the paint is seen from above whichever way the corners were given)
    const double cross = (p[2] - p[0]) * (p[5] - p[1]) - (p[3] - p[1]) * (p[4] - p[0]);
    if (cross < 0) out.idx.insert(out.idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
    else out.idx.insert(out.idx.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
  }
  /** a painted line from a to b, `w` wide, in pieces of at most 1.5 m (it follows the ground) */
  void line(double ax, double az, double bx, double bz, double w, int mat) {
    const double l = std::hypot(bx - ax, bz - az);
    if (l < 0.01) return;
    const double nx = -(bz - az) / l * w / 2, nz = (bx - ax) / l * w / 2;
    const int k = std::max(1, static_cast<int>(std::ceil(l / 1.5)));
    for (int i = 0; i < k; i++) {
      const double t0 = static_cast<double>(i) / k, t1 = static_cast<double>(i + 1) / k;
      const double px = ax + (bx - ax) * t0, pz = az + (bz - az) * t0, qx = ax + (bx - ax) * t1, qz = az + (bz - az) * t1;
      const double q[8] = {px + nx, pz + nz, qx + nx, qz + nz, qx - nx, qz - nz, px - nx, pz - nz};
      quad(q, mat);
    }
  }
};

/** a bay's own frame: its middle, the way the car faces (f) and its right (r) */
struct Frame {
  double cx, cz, fx, fz, rx, rz;
  /** a place `right` metres to the right and `ahead` metres ahead of the middle */
  void at(double right, double ahead, double& x, double& z) const {
    x = cx + rx * right + fx * ahead;
    z = cz + rz * right + fz * ahead;
  }
};

void strokeIn(Painter& pt, const Frame& f, double r0, double a0, double r1, double a1, double w, int mat) {
  double ax, az, bx, bz;
  f.at(r0, a0, ax, az);
  f.at(r1, a1, bx, bz);
  pt.line(ax, az, bx, bz, w, mat);
}

/** the wheelchair of a bay for the disabled (Sinnbild of § 39 StVO), about 1.4 m tall, read from the bay's open side */
void wheelchair(Painter& pt, const Frame& f, double scale) {
  const int W = GM_PAINT_WHITE;
  const double s = scale;
  // the wheel
  constexpr double PI_ = 3.141592653589793;
  const double wr = 0.38 * s, wc = -0.25 * s;
  for (int k = 0; k < 14; k++) {
    const double a = k * 2 * PI_ / 14, b = (k + 1) * 2 * PI_ / 14;
    strokeIn(pt, f, 0.05 * s + std::cos(a) * wr, wc + std::sin(a) * wr, 0.05 * s + std::cos(b) * wr, wc + std::sin(b) * wr, 0.09 * s, W);
  }
  // back, seat, leg, head
  strokeIn(pt, f, -0.15 * s, -0.1 * s, -0.15 * s, 0.55 * s, 0.12 * s, W);
  strokeIn(pt, f, -0.15 * s, -0.05 * s, 0.35 * s, -0.05 * s, 0.12 * s, W);
  strokeIn(pt, f, 0.35 * s, -0.05 * s, 0.5 * s, -0.5 * s, 0.12 * s, W);
  strokeIn(pt, f, -0.18 * s, 0.75 * s, -0.12 * s, 0.75 * s, 0.2 * s, W);
  strokeIn(pt, f, -0.15 * s, 0.3 * s, 0.25 * s, 0.3 * s, 0.1 * s, W);
}

/** the word BUS, the letters stretched along the bay as the road's words are */
void busWord(Painter& pt, const Frame& f) {
  const int W = GM_PAINT_WHITE;
  const double lw = 0.5, lh = 2.2, gap = 0.3, st = 0.14;
  // each letter's strokes on a grid 1 wide and 1 high (x to the right, y ahead)
  const std::vector<std::array<double, 4>> B = {{0, 0, 0, 1}, {0, 1, 0.8, 1}, {0.8, 1, 1, 0.85}, {1, 0.85, 1, 0.6}, {1, 0.6, 0.8, 0.5}, {0, 0.5, 0.8, 0.5}, {0.8, 0.5, 1, 0.4}, {1, 0.4, 1, 0.15}, {1, 0.15, 0.8, 0}, {0.8, 0, 0, 0}};
  const std::vector<std::array<double, 4>> U = {{0, 1, 0, 0.1}, {0, 0.1, 0.15, 0}, {0.15, 0, 0.85, 0}, {0.85, 0, 1, 0.1}, {1, 0.1, 1, 1}};
  const std::vector<std::array<double, 4>> S = {{1, 0.95, 0.85, 1}, {0.85, 1, 0.15, 1}, {0.15, 1, 0, 0.9}, {0, 0.9, 0, 0.6}, {0, 0.6, 0.15, 0.5}, {0.15, 0.5, 0.85, 0.5}, {0.85, 0.5, 1, 0.4}, {1, 0.4, 1, 0.1}, {1, 0.1, 0.85, 0}, {0.85, 0, 0.15, 0}, {0.15, 0, 0, 0.05}};
  const double total = 3 * lw + 2 * gap;
  double left = -total / 2;
  for (const auto* letter : {&B, &U, &S}) {
    for (const auto& s : *letter) strokeIn(pt, f, left + s[0] * lw, -lh / 2 + s[1] * lh, left + s[2] * lw, -lh / 2 + s[3] * lh, st, W);
    left += lw + gap;
  }
}

}  // namespace

BayPaint bayPaint(const patch::PatchSet& set, double cx, double cz, double size, const std::function<double(double x, double z)>& ground) {
  BayPaint out;
  const double half = size / 2;
  Painter pt{out, cx - half, cz - half, cx + half, cz + half, ground};
  for (const patch::AreaRule& a : patch::areaRulesOf(set)) {
    if (!patch::isParking(a.rule)) continue;
    if (a.x1 < cx - half - 15 || a.x0 > cx + half + 15 || a.z1 < cz - half - 15 || a.z0 > cz + half + 15) continue;
    const Json& pk = a.rule.at("parking");
    const bool lines = !(pk.at("lines").isBool() && !pk.at("lines").boolean);
    for (const patch::ParkBay& b : patch::parkingBays(a.ring, pk)) {
      Frame f{b.x, b.z, -std::sin(b.yaw), -std::cos(b.yaw), 0, 0};
      f.rx = -f.fz;
      f.rz = f.fx;
      const double hw = b.w / 2, hl = b.len / 2;
      if (lines) {
        if (b.open == 0) {
          // (a bay along the row: its two ends, and the side away from the aisle)
          strokeIn(pt, f, -hw, hl, hw, hl, LINE, GM_PAINT_WHITE);
          strokeIn(pt, f, -hw, -hl, hw, -hl, LINE, GM_PAINT_WHITE);
          strokeIn(pt, f, hw, -hl, hw, hl, LINE, GM_PAINT_WHITE);
        } else {
          // (its two sides and its end; the side it is driven into by is open)
          strokeIn(pt, f, -hw, -hl, -hw, hl, LINE, GM_PAINT_WHITE);
          strokeIn(pt, f, hw, -hl, hw, hl, LINE, GM_PAINT_WHITE);
          strokeIn(pt, f, -hw, hl, hw, hl, LINE, GM_PAINT_WHITE);
        }
      }
      if (b.kind == patch::BAY_DISABLED) {
        // (read by whoever drives in: "up" is the way the car faces)
        Frame g = f;
        if (b.open == 0) {
          // (a bay along the row is read from the aisle: up is to its right)
          g.fx = f.rx;
          g.fz = f.rz;
          g.rx = -f.fx;
          g.rz = -f.fz;
        }
        wheelchair(pt, g, std::min(b.w, b.len) > 3 ? 1.4 : 1.1);
      } else if (b.kind == patch::BAY_BUS) {
        busWord(pt, f);
      }
    }
  }
  return out;
}

void paintParking(TileManager& tiles, const patch::PatchSet& set, LoadedTile& tile) {
  bool had = false;
  for (const auto& o : tile.overlays) had = had || o.first == "pmark";
  bool any = false;
  for (const patch::Loaded& l : set.patches)
    for (const patch::Op& o : l.doc->ops) any = any || (o.op == "area" && patch::isParking(o.rule));
  if (!any && !had) return;
  const BayPaint p = any ? bayPaint(set, tile.header.cx, tile.header.cz, tile.header.size, [&tiles](double x, double z) { return tiles.heightAt(x, z); }) : BayPaint();
  if (p.empty() && !had) return;
  tiles.overlay(tile.key, "pmark", p.pos, p.idx, p.a8);
}

Json parkingRule(const std::string& kind, int angle, bool one) {
  Json v = Json::makeObject();
  v.set("kind", Json(kind));
  v.set("angle", Json(angle));
  if (one) v.set("one", Json(true));
  return v;
}

std::vector<double> bayOutline(const World* world, double x, double z, const std::string& kind, double viewYaw) {
  const int k = patch::bayKind(kind);
  const double len = k == patch::BAY_BUS ? 12 : k == patch::BAY_DISABLED ? 7.5 : 5.75;
  const double depth = k == patch::BAY_CAR ? 2.2 : 3.5;
  // along the nearest road, beyond its kerb on the side of the place
  double ux = -std::sin(viewYaw), uz = -std::cos(viewYaw), cx = x, cz = z;
  if (world) {
    const Edge* best = nullptr;
    PolyProjection bp;
    world->edgesInBox(x - 12, z - 12, x + 12, z + 12, [&](const Edge& e) {
      if (e.flags & (EF_BRIDGE | EF_TUNNEL)) return;
      PolyProjection p;
      projectOnPolyline(e.pl, x, z, p);
      if (std::abs(p.off) > e.width / 2 + 8 || (best && std::abs(p.off) - best->width / 2 >= std::abs(bp.off) - e.width / 2)) return;
      best = &e;
      bp = p;
    });
    if (best) {
      PolySample s;
      samplePolyline(best->pl, bp.s, s);
      ux = s.tx;
      uz = s.tz;
      const double side = bp.off >= 0 ? 1 : -1;
      const double off = std::max(std::abs(bp.off), best->width / 2 + 0.1 + depth / 2) * side;
      // (left of the road's way is (tz, -tx))
      cx = s.x + s.tz * off;
      cz = s.z - s.tx * off;
    }
  }
  const double l = std::hypot(ux, uz);
  ux = l > 0 ? ux / l : 1;
  uz = l > 0 ? uz / l : 0;
  const double vx = -uz, vz = ux;
  const double hl = len / 2, hd = depth / 2;
  std::vector<double> out;
  for (const auto& c : {std::array<double, 2>{-hl, -hd}, std::array<double, 2>{hl, -hd}, std::array<double, 2>{hl, hd}, std::array<double, 2>{-hl, hd}})
    out.insert(out.end(), {std::round((cx + ux * c[0] + vx * c[1]) * 100) / 100, std::round((cz + uz * c[0] + vz * c[1]) * 100) / 100});
  return out;
}

std::array<int, 3> bayCounts(const std::vector<double>& ring, const Json& parking) {
  std::array<int, 3> n{0, 0, 0};
  for (const patch::ParkBay& b : patch::parkingBays(ring, parking)) n[static_cast<size_t>(std::clamp(b.kind, 0, 2))]++;
  return n;
}

// --- 2.6, lane s: the cars of the roads' parking strips ---

namespace {

bool hasStrip(const RoadSideJson* xs) { return xs && xs->p && *xs->p != PARK_NONE; }

/** a line's length on the ground, its ends and the box round it (x, y, z per point) */
struct LineFacts {
  double len = 0, ax = 0, az = 0, bx = 0, bz = 0;
  double x0 = 1e18, z0 = 1e18, x1 = -1e18, z1 = -1e18;
};
LineFacts lineFacts(const std::vector<double>& p) {
  LineFacts f;
  const size_t n = p.size() / 3;
  if (n == 0) return f;
  f.ax = p[0];
  f.az = p[2];
  f.bx = p[(n - 1) * 3];
  f.bz = p[(n - 1) * 3 + 2];
  for (size_t i = 0; i < n; i++) {
    f.x0 = std::min(f.x0, p[i * 3]);
    f.x1 = std::max(f.x1, p[i * 3]);
    f.z0 = std::min(f.z0, p[i * 3 + 2]);
    f.z1 = std::max(f.z1, p[i * 3 + 2]);
    if (i > 0) f.len += std::hypot(p[i * 3] - p[(i - 1) * 3], p[i * 3 + 2] - p[(i - 1) * 3 + 2]);
  }
  return f;
}

std::string signatureOf(const RoadSideJson* xs, double width, double walk, int lanesF, int lanesB, const std::vector<double>& line) {
  const LineFacts f = lineFacts(line);
  char buf[256];
  if (!hasStrip(xs)) {
    std::snprintf(buf, sizeof buf, "-|%.0f|%.0f,%.0f|%.0f,%.0f", f.len * 5, f.ax * 5, f.az * 5, f.bx * 5, f.bz * 5);
    return buf;
  }
  std::snprintf(buf, sizeof buf, "%d,%d,%.2f,%.2f,%.1f|%.2f,%.2f,%d,%d|%.0f|%.0f,%.0f|%.0f,%.0f", *xs->p, xs->po ? *xs->po : 0, xs->pw ? *xs->pw : -1.0, xs->pq ? *xs->pq : -1.0,
                xs->pt ? *xs->pt : 0.0, width, walk, lanesF, lanesB, f.len * 5, f.ax * 5, f.az * 5, f.bx * 5, f.bz * 5);
  return buf;
}

std::vector<double> recordLine(const EdgeJson& j) { return !j.p.empty() ? j.p : j.q ? edgePoints(*j.q) : std::vector<double>(); }

/** Does a car stand in a junction or in another road's lanes (tools/mapgen/parking.ts carMisplaced)? */
bool carMisplaced(const World& w, const Edge& e, const ParkedCar& c) {
  std::vector<double> pts = parkedOutline(c, 0.15);
  pts.push_back(c.x);
  pts.push_back(c.z);
  SurfaceHit hit;
  for (size_t i = 0; i + 1 < pts.size(); i += 2) {
    // (the world's question changes nothing of it but its own notes of where it last looked)
    if (!const_cast<World&>(w).surfaceAt(pts[i], pts[i + 1], c.y + 2, hit)) continue;
    if (hit.node) return true;
    if (hit.edge && hit.edge != &e && hit.zone == 0) return true;
  }
  return false;
}

/** Does a car stand on a sign's post or a thing of the tile (tools/mapgen/parking.ts carOnPost, without the trees)? */
bool carOnPost(const ParkedCar& c, const std::vector<SignPost>& signs, const std::vector<TileObject>& objects) {
  const std::vector<double> ring = parkedOutline(c, -0.3);
  for (const SignPost& s : signs)
    if (std::abs(s.x - c.x) < 4 && std::abs(s.z - c.z) < 4 && pointInRing(s.x, s.z, ring)) return true;
  for (const TileObject& o : objects)
    if (std::abs(o.x - c.x) < 4 && std::abs(o.z - c.z) < 4 && pointInRing(o.x, o.z, ring)) return true;
  return false;
}

/** The map's own cars of one side of a road as its files have it: out of the tile's list. */
void takeStripCars(const EdgeJson& was, int side, double cx, double cz, double size, std::vector<ParkedCar>& cars, std::vector<int32_t>& carIds) {
  const RoadSideJson* xs = side > 0 ? was.xl.get() : was.xr.get();
  if (!hasStrip(xs)) return;
  const std::vector<double> line = recordLine(was);
  const LineFacts f = lineFacts(line);
  const double reach = was.w / 2 + std::max(was.sl, was.sr) + 8;
  if (line.size() < 6 || f.x1 < cx - size / 2 - reach || f.x0 > cx + size / 2 + reach || f.z1 < cz - size / 2 - reach || f.z0 > cz + size / 2 + reach) return;
  const SideLayout lay = sideLayout(was.w / 2, side > 0 ? was.sl : was.sr, xs);
  if (!lay.park) return;
  const Polyline3 pl = makePolyline(line);
  PolyProjection pr;
  PolySample at;
  for (size_t i = cars.size(); i-- > 0;) {
    if (i >= carIds.size() || carIds[i] < 0) continue;
    const ParkedCar& c = cars[i];
    if (c.x < f.x0 - reach || c.x > f.x1 + reach || c.z < f.z0 - reach || c.z > f.z1 + reach) continue;
    projectOnPolyline(pl, c.x, c.z, pr);
    const double off = pr.off * side;
    if (pr.s < 0.2 || pr.s > pl.len - 0.2 || off < (*lay.park)[0] - 0.7 || off > (*lay.park)[1] + 0.7) continue;
    samplePolyline(pl, pr.s, at);
    if (std::abs(at.y - c.y) > 4) continue;
    cars.erase(cars.begin() + static_cast<long>(i));
    carIds.erase(carIds.begin() + static_cast<long>(i));
  }
}

}  // namespace

std::string stripSignature(const Edge& e, int side) { return signatureOf(side > 0 ? e.xl.get() : e.xr.get(), e.width, side > 0 ? e.swL : e.swR, e.lanesF, e.lanesB, e.pl.pts); }

std::string stripSignature(const EdgeJson& j, int side) { return signatureOf(side > 0 ? j.xl.get() : j.xr.get(), j.w, side > 0 ? j.sl : j.sr, j.lf, j.lb, recordLine(j)); }

void stripCarsIntoTile(const World& w, const patch::PatchSet& set, double cx, double cz, double size, const std::vector<SignPost>& signs, const std::vector<TileObject>& objects,
                       std::vector<ParkedCar>& cars, std::vector<int32_t>& carIds) {
  const double half = size / 2;
  for (const auto& [id, was] : set.netGone)
    if (!w.edges[id])
      for (const int side : {1, -1}) takeStripCars(was, side, cx, cz, size, cars, carIds);
  for (const auto& [id, was] : set.netBase) {
    const Edge* e = w.edges[id];
    if (!e) continue;
    for (const int side : {1, -1}) {
      const RoadSideJson* now = side > 0 ? e->xl.get() : e->xr.get();
      const RoadSideJson* then = side > 0 ? was.xl.get() : was.xr.get();
      if ((!hasStrip(now) && !hasStrip(then)) || stripSignature(*e, side) == stripSignature(was, side)) continue;
      takeStripCars(was, side, cx, cz, size, cars, carIds);
      if (!hasStrip(now) || !e->armA || !e->armB) continue;
      const std::optional<gen::SideParking> strip = gen::sideParking(*e, side);
      if (!strip) continue;
      for (const ParkedCar& c : gen::carsOf(w, *e, *strip)) {
        if (c.x < cx - half || c.x >= cx + half || c.z < cz - half || c.z >= cz + half) continue;
        if (!(c.y == c.y) || carMisplaced(w, *e, c) || carOnPost(c, signs, objects)) continue;
        ParkedCar put = c;
        put.x = std::round(c.x * 100) / 100;
        put.y = std::round(c.y * 100) / 100;
        put.z = std::round(c.z * 100) / 100;
        cars.push_back(put);
        carIds.push_back(patch::ED_PARKING);
      }
    }
  }
}

namespace {

/**
 * A road's strips as the tiles' cars are made from them: the sides' signatures and where the bays of each side lie –
 * they move when a junction at the road's end becomes whole (the clearance there), which says nothing of the road itself.
 */
std::string watchedSignature(const Edge& e) {
  std::string sig = stripSignature(e, 1) + " " + stripSignature(e, -1);
  for (const int side : {1, -1}) {
    const RoadSideJson* xs = side > 0 ? e.xl.get() : e.xr.get();
    if (!hasStrip(xs) || !e.armA || !e.armB) continue;
    const std::optional<gen::SideParking> strip = gen::sideParking(e, side);
    char buf[96];
    if (strip && !strip->bays.empty()) std::snprintf(buf, sizeof buf, " %zu:%.1f-%.1f", strip->bays.size(), strip->bays.front().s0, strip->bays.back().s1);
    else std::snprintf(buf, sizeof buf, " 0");
    sig += buf;
  }
  return sig;
}

}  // namespace

std::vector<std::string> StripWatch::stale(const World& w, const patch::PatchSet& set) {
  std::vector<std::string> keys;
  const auto tilesOf = [&](double x0, double z0, double x1, double z1) {
    if (!(x1 >= x0) || !(z1 >= z0) || (x1 - x0) > 20 * TILE || (z1 - z0) > 20 * TILE) return;
    for (int ix = gridIndex(x0 - 12, TILE); ix <= gridIndex(x1 + 12, TILE); ix++)
      for (int iz = gridIndex(z0 - 12, TILE); iz <= gridIndex(z1 + 12, TILE); iz++) {
        const std::string key = tileKey(ix, iz);
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
      }
  };
  // what each road of the patches is now: its sides' strips, or "gone"
  std::unordered_map<int, Seen> now;
  for (const auto& [id, was] : set.netBase) {
    const Edge* e = w.edges[id];
    // (a road that has not arrived yet is as the tiles' lists had to take it: as the map's files have it)
    const LineFacts f = lineFacts(e ? e->pl.pts : recordLine(was));
    const std::string base = stripSignature(was, 1) + " " + stripSignature(was, -1);
    Seen s{e ? watchedSignature(*e) : base, f.x0, f.z0, f.x1, f.z1};
    // (first heard of: the tiles had it as the files have it – unless they are made by now, which costs one making anew)
    if (!seen_.count(id)) seen_[id] = Seen{base, f.x0, f.z0, f.x1, f.z1};
    now[id] = std::move(s);
  }
  for (const auto& [id, was] : set.netGone) {
    if (w.edges[id]) continue;
    const LineFacts f = lineFacts(recordLine(was));
    if (!seen_.count(id)) seen_[id] = Seen{stripSignature(was, 1) + " " + stripSignature(was, -1), f.x0, f.z0, f.x1, f.z1};
    now[id] = Seen{"gone", f.x0, f.z0, f.x1, f.z1};
  }
  for (auto it = seen_.begin(); it != seen_.end();) {
    const auto n = now.find(it->first);
    if (n == now.end()) {
      // (no patch changes it any more – an edit undone: its tiles are as the files have them again)
      tilesOf(it->second.x0, it->second.z0, it->second.x1, it->second.z1);
      it = seen_.erase(it);
      continue;
    }
    if (n->second.sig != it->second.sig) {
      tilesOf(it->second.x0, it->second.z0, it->second.x1, it->second.z1);
      tilesOf(n->second.x0, n->second.z0, n->second.x1, n->second.z1);
      it->second = n->second;
    }
    ++it;
  }
  return keys;
}

}  // namespace fs::ed
