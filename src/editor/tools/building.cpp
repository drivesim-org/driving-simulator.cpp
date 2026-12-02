// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/building.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

#include "core/geom.h"
#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/baked.h"
#include "world/grid.h"
#include "world/tilefmt.h"

namespace fs::ed {

namespace {

double r2(double v) { return std::round(v * 100) / 100; }

std::string hexOf(int r, int g, int b) {
  char buf[8];
  std::snprintf(buf, sizeof buf, "#%02x%02x%02x", std::clamp(r, 0, 255), std::clamp(g, 0, 255), std::clamp(b, 0, 255));
  return buf;
}

double distToRing(double x, double z, const std::vector<double>& ring) {
  double best = 1e300;
  const size_t n = ring.size() / 2;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double ax = ring[i * 2], az = ring[i * 2 + 1], bx = ring[j * 2], bz = ring[j * 2 + 1];
    const double t = projectOnSegment(x, z, ax, az, bx, bz);
    best = std::min(best, std::hypot(x - (ax + (bx - ax) * t), z - (az + (bz - az) * t)));
  }
  return best;
}

/** the baked mesh of a layer of a tile – not an overlay – and its whole index */
struct Baked {
  const BufferAttribute* pos = nullptr;
  const BufferAttribute* idx = nullptr;
  const BufferAttribute* style = nullptr;
};

Baked bakedMesh(const LoadedTile& tile, const std::string& layer) {
  Baked b;
  for (const ObjectPtr& child : tile.group->children) {
    if (child->name != layer) continue;
    bool overlay = false;
    for (const auto& o : tile.overlays) overlay = overlay || o.second.get() == child.get();
    if (overlay) continue;
    const auto mesh = std::dynamic_pointer_cast<Mesh>(child);
    if (!mesh || !mesh->geometry) continue;
    b.pos = mesh->geometry->position().get();
    b.idx = mesh->geometry->index.get();
    b.style = mesh->geometry->getAttribute("astyle").get();
  }
  for (const auto& f : tile.fullIndex)
    if (f.first == layer) b.idx = f.second.get();
  return b;
}

bool sameBuild(const patch::PatchSet& set, const patch::PatchDoc& d) {
  if (set.generated.empty()) return false;
  for (const patch::Base& b : d.base)
    if (b.generated == set.generated) return true;
  return false;
}

bool simple(const std::vector<double>& ring) {
  const size_t n = ring.size() / 2;
  const auto cross = [](double ax, double az, double bx, double bz, double cx, double cz, double dx, double dz) {
    const auto o = [](double px, double pz, double qx, double qz, double rx, double rz) { return (qx - px) * (rz - pz) - (qz - pz) * (rx - px); };
    const double d1 = o(cx, cz, dx, dz, ax, az), d2 = o(cx, cz, dx, dz, bx, bz), d3 = o(ax, az, bx, bz, cx, cz), d4 = o(ax, az, bx, bz, dx, dz);
    return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0)) && d1 != 0 && d2 != 0 && d3 != 0 && d4 != 0;
  };
  for (size_t i = 0; i < n; i++)
    for (size_t j = i + 2; j < n; j++) {
      if (i == 0 && j == n - 1) continue;
      const size_t a = i, b = (i + 1) % n, c = j, d = (j + 1) % n;
      if (cross(ring[a * 2], ring[a * 2 + 1], ring[b * 2], ring[b * 2 + 1], ring[c * 2], ring[c * 2 + 1], ring[d * 2], ring[d * 2 + 1])) return false;
    }
  return true;
}

}  // namespace

void specMembers(BuildingSpec& s, const Json& v) {
  if (!v.isObject()) return;
  if (v.at("p").isArray() && v.at("p").array.size() >= 6) {
    std::vector<double> p;
    for (const Json& n : v.at("p").array) p.push_back(n.asNum());
    // (counter-clockwise: the walls are named by their first corner's place)
    if (p.size() % 2 == 0) {
      gen::ccw(p);
      s.p = std::move(p);
    }
  }
  const auto four = [&](const char* key, std::optional<std::array<double, 4>>& out) {
    if (!v.has(key)) return;
    out.reset();
    const Json& a = v.at(key);
    if (!a.isArray() || a.array.size() != 4) return;
    std::array<double, 4> q{};
    for (size_t i = 0; i < 4; i++) {
      if (!a.array[i].isNumber()) return;
      q[i] = a.array[i].number;
    }
    out = q;
  };
  four("win", s.win);
  four("door", s.door);
  four("balc", s.balc);
  if (v.at("steps").isNumber()) s.steps = std::clamp(static_cast<int>(v.at("steps").number), 0, 6);
  if (v.at("h").isNumber()) s.h = std::clamp(v.at("h").number, 1.5, 120.0);
  if (v.at("r").isNumber()) s.r = std::clamp(v.at("r").number, 0.0, 30.0);
  if (v.at("roof").isString()) {
    const std::string& r = v.at("roof").str;
    if (r == "flat" || r == "gable" || r == "hip") s.roof = r;
  }
  if (v.has("dir")) s.dir = v.at("dir").isNumber() ? static_cast<int>(v.at("dir").number) : -1;
  if (v.at("st").isNumber()) s.st = static_cast<int>(v.at("st").number);
  if (v.has("rs")) s.rs = v.at("rs").isNumber() ? static_cast<int>(v.at("rs").number) : -1;
  if (v.at("wc").isString() && gen::rgbOf(v.at("wc").str)) s.wc = v.at("wc").str;
  if (v.has("rc")) s.rc = v.at("rc").isString() && gen::rgbOf(v.at("rc").str) ? v.at("rc").str : "";
}

Json specRecord(const BuildingSpec& s) {
  Json j = Json::makeObject();
  Json p = Json::makeArray();
  for (const double v : s.p) p.push(Json(r2(v)));
  j.set("p", std::move(p));
  j.set("h", Json(r2(s.h)));
  j.set("r", Json(r2(s.r)));
  j.set("roof", Json(s.roof));
  j.set("dir", s.dir < 0 ? Json() : Json(s.dir));
  j.set("st", Json(s.st));
  j.set("rs", s.rs < 0 ? Json() : Json(s.rs));
  j.set("wc", Json(s.wc));
  j.set("rc", s.rc.empty() ? Json() : Json(s.rc));
  const auto four = [&](const char* key, const std::optional<std::array<double, 4>>& q) {
    if (!q) {
      j.set(key, Json());
      return;
    }
    Json a = Json::makeArray();
    for (const double x : *q) a.push(Json(r2(x)));
    j.set(key, std::move(a));
  };
  four("win", s.win);
  four("door", s.door);
  j.set("steps", Json(s.steps));
  four("balc", s.balc);
  return j;
}

std::array<double, 4> defaultWindows() { return {1.1, 1.3, 0.9, 1.4}; }

gen::ObservedWall wallDetails(const BuildingSpec& spec, size_t wall, double L, double H) {
  gen::ObservedWall w;
  const size_t n = spec.p.size() / 2;
  const double STEP = 0.17, STOREY = 2.9, MARGIN = 0.5, CLEAR = 0.3;
  // the door, raised by its steps; kept on the wall
  std::array<double, 4> door{-1, -1, -1, -1};
  if (spec.door && n && static_cast<size_t>(spec.door->at(0)) % n == wall) {
    // (the door stays in the ground storey: under the next floor, with room for its frame – so as many steps as leave
    // a door of 1.8 m below it, five at most)
    const double top = std::min(STOREY - 0.2, H - 0.1);
    const int steps = std::clamp(spec.steps, 0, static_cast<int>(std::floor((top - 1.8) / STEP + 1e-9)));
    const double v0 = steps * STEP;
    const double dw = std::clamp(spec.door->at(2), 0.7, std::max(0.7, L - 2 * 0.2));
    const double dh = std::clamp(spec.door->at(3), 1.8, std::max(1.8, top - v0));
    const double mid = std::clamp(spec.door->at(1) < 0 ? L / 2 : spec.door->at(1), dw / 2 + 0.2, std::max(dw / 2 + 0.2, L - dw / 2 - 0.2));
    if (L >= dw + 0.4 && v0 + dh <= top + 1e-9) {
      door = {mid - dw / 2, v0, mid + dw / 2, v0 + dh};
      w.doors.push_back(door);
    }
  }
  // the storeys below the eaves
  const int storeys = std::max(1, static_cast<int>(std::floor((H - 0.4) / STOREY + 0.2)));
  // the balconies: on every storey above the ground, kept on the wall; the doors out to them (windows of their storey give way)
  std::vector<std::array<double, 2>> balcU;
  if (spec.balc && n && static_cast<size_t>(spec.balc->at(0)) % n == wall && storeys > 1) {
    const double bw = std::clamp(spec.balc->at(2), 1.0, std::max(1.0, L - 2 * MARGIN));
    const double depth = std::clamp(spec.balc->at(3), 0.6, 2.5);
    const double mid = std::clamp(spec.balc->at(1) < 0 ? L / 2 : spec.balc->at(1), bw / 2 + MARGIN, std::max(bw / 2 + MARGIN, L - bw / 2 - MARGIN));
    if (L >= bw + 2 * MARGIN)
      for (int k = 1; k < storeys; k++) {
        const double v = k * STOREY;
        if (v + 2.2 > H) break;
        w.balconies.push_back({mid - bw / 2, mid + bw / 2, v, depth});
        // the door out onto it
        w.doors.push_back({mid - 0.45, v + 0.02, mid + 0.45, v + 2.1});
        balcU.push_back({mid - bw / 2, mid + bw / 2});
      }
  }
  // the windows: whole columns, centred; on each storey whose window fits under the next floor and under the eaves
  const std::array<double, 4> win = spec.win ? *spec.win : defaultWindows();
  const double ww = std::clamp(win[0], 0.4, 4.0), wh = std::clamp(win[1], 0.4, 2.4), sill = std::clamp(win[2], 0.2, 2.0), gap = std::clamp(win[3], 0.3, 6.0);
  const int cols = static_cast<int>(std::floor((L - 2 * MARGIN + gap) / (ww + gap)));
  if (cols >= 1) {
    const double row = cols * ww + (cols - 1) * gap;
    const double u0 = (L - row) / 2;
    for (int k = 0; k < storeys; k++) {
      const double v0 = k * STOREY + sill, v1 = v0 + wh;
      if (v1 > std::min((k + 1) * STOREY - 0.2, H - 0.2)) continue;
      for (int c = 0; c < cols; c++) {
        const double a = u0 + c * (ww + gap), b = a + ww;
        // (none where a door is, with room for its frame; none behind a balcony's door)
        if (door[0] >= 0 && k == 0 && b > door[0] - CLEAR && a < door[2] + CLEAR) continue;
        bool behind = false;
        for (const auto& bu : balcU) behind = behind || (k >= 1 && b > (bu[0] + bu[1]) / 2 - 0.45 - CLEAR && a < (bu[0] + bu[1]) / 2 + 0.45 + CLEAR);
        if (behind) continue;
        w.windows.push_back({a, v0, b, v1});
      }
    }
  }
  return w;
}

std::vector<double> plainRing(std::vector<double> ring) {
  if (ring.size() >= 4 && ring[0] == ring[ring.size() - 2] && ring[1] == ring[ring.size() - 1]) ring.resize(ring.size() - 2);
  bool changed = true;
  while (changed && ring.size() > 6) {
    changed = false;
    const size_t n = ring.size() / 2;
    for (size_t i = 0; i < n; i++) {
      const size_t h = (i + n - 1) % n, j = (i + 1) % n;
      const double ax = ring[h * 2], az = ring[h * 2 + 1], bx = ring[i * 2], bz = ring[i * 2 + 1], cx = ring[j * 2], cz = ring[j * 2 + 1];
      const double l1 = std::hypot(bx - ax, bz - az), l2 = std::hypot(cx - bx, cz - bz);
      // (how far the corner lies off the line between its neighbours)
      const double lc = std::hypot(cx - ax, cz - az);
      const double off = lc > 1e-9 ? std::abs((cx - ax) * (bz - az) - (cz - az) * (bx - ax)) / lc : 0;
      if (l1 < 0.3 || l2 < 0.3 || off < 0.08) {
        ring.erase(ring.begin() + static_cast<long>(i * 2), ring.begin() + static_cast<long>(i * 2 + 2));
        changed = true;
        break;
      }
    }
  }
  gen::ccw(ring);
  return ring;
}

double tileGroundAt(const LoadedTile& tile, double x, double z) {
  const TileHeader& h = tile.header;
  const int n = h.terrainN;
  if (n < 2 || tile.heights.size() < static_cast<size_t>(n) * static_cast<size_t>(n)) return JS_NAN;
  const double step = h.size / (n - 1);
  const double fx0 = (x - (h.cx - h.size / 2)) / step, fz0 = (z - (h.cz - h.size / 2)) / step;
  if (fx0 < -0.5 || fz0 < -0.5 || fx0 > n - 0.5 || fz0 > n - 0.5) return JS_NAN;
  const double fx = std::clamp(fx0, 0.0, n - 1.0001), fz = std::clamp(fz0, 0.0, n - 1.0001);
  const int i = static_cast<int>(fx), j = static_cast<int>(fz);
  const double tx = fx - i, tz = fz - j;
  const size_t k = static_cast<size_t>(j * n + i);
  const double h00 = tile.heights[k], h10 = tile.heights[k + 1], h01 = tile.heights[k + static_cast<size_t>(n)], h11 = tile.heights[k + static_cast<size_t>(n) + 1];
  return tx + tz <= 1 ? h00 + (h10 - h00) * tx + (h01 - h00) * tz : h11 + (h01 - h11) * (1 - tx) + (h10 - h11) * (1 - tz);
}

BuildingSpec measureBuilding(const LoadedTile& tile, size_t ring) {
  BuildingSpec s;
  const std::vector<double> outline = buildingRing(tile, ring);
  s.p = plainRing(outline);
  for (double& v : s.p) v = r2(v);
  if (outline.size() < 6) return s;
  double base = 1e300;
  for (size_t i = 0; i + 1 < s.p.size(); i += 2) base = std::min(base, tileGroundAt(tile, s.p[i], s.p[i + 1]));
  const Baked b = bakedMesh(tile, "bldg");
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  for (size_t i = 0; i + 1 < outline.size(); i += 2) {
    x0 = std::min(x0, outline[i] - 0.3);
    x1 = std::max(x1, outline[i] + 0.3);
    z0 = std::min(z0, outline[i + 1] - 0.3);
    z1 = std::max(z1, outline[i + 1] + 0.3);
  }
  double roofLo = 1e300, roofHi = -1e300, wallHi = -1e300;
  std::map<int, int> wallStyles, roofStyles;
  std::map<uint32_t, int> wallCols, roofCols;
  if (b.pos && b.idx && b.style) {
    const TileHeader& h = tile.header;
    const size_t n = b.idx->length() / 3;
    for (size_t t = 0; t < n; t++) {
      size_t v[3];
      double cx = 0, cz = 0;
      for (int k = 0; k < 3; k++) {
        v[k] = static_cast<size_t>(b.idx->at(t * 3 + static_cast<size_t>(k)));
        cx += (h.cx + b.pos->at(v[k] * 3) * POS_XZ_SCALE) / 3;
        cz += (h.cz + b.pos->at(v[k] * 3 + 2) * POS_XZ_SCALE) / 3;
      }
      if (cx < x0 || cx > x1 || cz < z0 || cz > z1) continue;
      if (!pointInRing(cx, cz, outline) && distToRing(cx, cz, outline) > 0.3) continue;
      for (const size_t c : v) {
        const double y = h.yBase + b.pos->at(c * 3 + 1) * POS_Y_SCALE;
        const int st = static_cast<int>(b.style->at(c * 4));
        const uint32_t col = (static_cast<uint32_t>(b.style->at(c * 4 + 1)) << 16) | (static_cast<uint32_t>(b.style->at(c * 4 + 2)) << 8) | static_cast<uint32_t>(b.style->at(c * 4 + 3));
        if (st >= BS_ROOF_TILES) {
          roofLo = std::min(roofLo, y);
          roofHi = std::max(roofHi, y);
          roofStyles[st]++;
          roofCols[col]++;
        } else {
          wallHi = std::max(wallHi, y);
          wallStyles[st]++;
          wallCols[col]++;
        }
      }
    }
  }
  const auto most = [](const auto& m, auto none) {
    auto best = none;
    int n = -1;
    for (const auto& [k, c] : m)
      if (c > n) {
        best = k;
        n = c;
      }
    return best;
  };
  if (!(base < 1e299)) base = roofLo < 1e299 ? roofLo - 6 : 0;
  const double eave = roofLo < 1e299 ? roofLo : wallHi > -1e299 ? wallHi : base + 6;
  s.h = r2(std::clamp(eave - base, 2.2, 120.0));
  s.r = roofHi > -1e299 ? r2(std::max(0.0, roofHi - eave)) : 0;
  if (s.r < 0.4) {
    s.r = 0;
    s.roof = "flat";
  } else {
    // (gable ends are walls that reach above the eaves; a hipped roof has none)
    s.roof = wallHi > eave + 0.4 ? "gable" : "hip";
  }
  s.st = most(wallStyles, 0);
  if (s.st == BS_WALL_BRICK) s.st = BS_WALL_HOUSE;
  const int rs = most(roofStyles, -1);
  s.rs = rs;
  // (walls are a little lighter or darker by the way they face: 0.94 … 1.02 of their colour)
  const uint32_t wc = most(wallCols, 0xe9e1cfu);
  if (!wallCols.empty()) s.wc = hexOf(static_cast<int>(std::round(((wc >> 16) & 255) / 0.98)), static_cast<int>(std::round(((wc >> 8) & 255) / 0.98)), static_cast<int>(std::round((wc & 255) / 0.98)));
  if (!roofCols.empty()) {
    const uint32_t rc = most(roofCols, 0u);
    s.rc = hexOf(static_cast<int>((rc >> 16) & 255), static_cast<int>((rc >> 8) & 255), static_cast<int>(rc & 255));
  }
  return s;
}

bool makeBuilding(const BuildingSpec& spec, const std::function<double(double x, double z)>& ground, gen::BldgTileSet& ts) {
  std::vector<double> ring = spec.p;
  if (ring.size() < 6) return false;
  gen::ccw(ring);
  double base = 1e300;
  for (size_t i = 0; i + 1 < ring.size(); i += 2) {
    const double g = ground ? ground(ring[i], ring[i + 1]) : JS_NAN;
    if (g == g) base = std::min(base, g);
  }
  if (!(base < 1e299)) return false;
  gen::Extrusion o;
  o.base = base;
  o.wall = spec.h;
  o.ridge = spec.roof == "flat" ? 0 : spec.r;
  o.roof = spec.roof == "gable" ? gen::RoofShape::gable : spec.roof == "hip" ? gen::RoofShape::hip : gen::RoofShape::flat;
  o.style = spec.st;
  o.wallCol = gen::rgbOf(spec.wc).value_or(gen::RGB{233, 225, 207});
  if (!spec.rc.empty()) o.roofCol = gen::rgbOf(spec.rc);
  if (spec.rs >= 0) o.roofStyle = spec.rs;
  if (spec.dir == 0 || spec.dir == 1) o.ridgeAxis = spec.dir;
  double cx = 0, cz = 0;
  for (size_t i = 0; i + 1 < ring.size(); i += 2) {
    cx += ring[i];
    cz += ring[i + 1];
  }
  // (the corners: x, z each – the mean of them is the middle the map's build seeds its colours by)
  const size_t corners = ring.size() / 2;
  o.seed = gen::buildingSeed(cx / static_cast<double>(corners), cz / static_cast<double>(corners));
  gen::BuildingStats stats;
  gen::BldgTile& tile = ts.at(cx / static_cast<double>(corners), cz / static_cast<double>(corners));
  const size_t first = tile.bldg.count();
  gen::extrude(ts, ring, o, stats);
  if (!spec.detailed()) return true;
  // the facade's details: on every wall, as geometry – and no window grid of the shader's there (style + 16)
  for (size_t i = first; i < tile.bldg.count(); i++)
    if (tile.bldg.a8[i * 4] < 8) tile.bldg.a8[i * 4] += 16;
  const size_t n = ring.size() / 2;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const gen::XZ A{ring[i * 2], ring[i * 2 + 1]}, B{ring[j * 2], ring[j * 2 + 1]};
    const double L = std::hypot(B[0] - A[0], B[1] - A[1]);
    if (L < 0.3) continue;
    const double nx = -(B[1] - A[1]) / L, nz = (B[0] - A[0]) / L;
    const gen::ObservedWall w = wallDetails(spec, i, L, spec.h);
    gen::emitWallDetail(tile.fdet, w, A, B, nx, nz, base, base + spec.h, o.wallCol);
    // the steps up to the door: slabs out from the wall, the highest at the door
    const int steps = w.doors.empty() ? 0 : static_cast<int>(std::lround(w.doors[0][1] / 0.17));
    if (!w.doors.empty() && spec.door && static_cast<size_t>(spec.door->at(0)) % n == i && steps > 0) {
      const auto& d = w.doors[0];
      const double tx = (B[0] - A[0]) / L, tz = (B[1] - A[1]) / L;
      const std::vector<double> stone{172, 170, 164};
      for (int k = 0; k < steps; k++) {
        const double top = base + (steps - k) * 0.17, out0 = k * 0.3, out1 = (k + 1) * 0.3 + (k + 1 == steps ? 0.1 : 0);
        const double u0 = d[0] - 0.25, u1 = d[2] + 0.25;
        const auto at = [&](double u, double y, double out) { return std::array<double, 3>{A[0] + tx * u + nx * out, y, A[1] + tz * u + nz * out}; };
        const auto quad = [&](const std::array<double, 3>& p0, const std::array<double, 3>& p1, const std::array<double, 3>& p2, const std::array<double, 3>& p3, double qx, double qy, double qz) {
          const uint32_t a = tile.fdet.vert(p0[0], p0[1], p0[2], stone), b = tile.fdet.vert(p1[0], p1[1], p1[2], stone), c = tile.fdet.vert(p2[0], p2[1], p2[2], stone),
                         e = tile.fdet.vert(p3[0], p3[1], p3[2], stone);
          tile.fdet.quad(a, b, c, e, qx, qy, qz);
        };
        const double low = base - 0.3;
        // its top, its front, its two ends
        quad(at(u0, top, out0), at(u1, top, out0), at(u1, top, out1), at(u0, top, out1), 0, 1, 0);
        quad(at(u0, low, out1), at(u1, low, out1), at(u1, top, out1), at(u0, top, out1), nx, 0, nz);
        quad(at(u0, low, out0), at(u0, low, out1), at(u0, top, out1), at(u0, top, out0), -tx, 0, -tz);
        quad(at(u1, low, out0), at(u1, low, out1), at(u1, top, out1), at(u1, top, out0), tx, 0, tz);
      }
    }
  }
  return true;
}

std::vector<Remade> remadeBuildings(patch::PatchSet& set, const LoadedTile& tile, bool report) {
  std::vector<Remade> out;
  for (size_t pi = 0; pi < set.patches.size(); pi++) {
    const patch::PatchDoc& d = *set.patches[pi].doc;
    for (size_t oi = 0; oi < d.ops.size(); oi++) {
      const patch::Op& o = d.ops[oi];
      if (o.op != "set" || o.t.k != "building") continue;
      const std::vector<std::string> keys = bakedTiles(o.t);
      if (keys.empty() || keys[0] != tile.key) continue;
      const long ring = findBuilding(tile, o.t, sameBuild(set, d));
      if (report && oi < set.patches[pi].report.size()) {
        patch::OpReport& r = set.patches[pi].report[oi];
        r.state = ring >= 0 ? patch::OpState::Applied : patch::OpState::Orphaned;
        r.why = ring >= 0 ? "" : "no such building is there";
      }
      if (ring < 0) continue;
      auto it = std::find_if(out.begin(), out.end(), [&](const Remade& m) { return m.ring == static_cast<size_t>(ring); });
      if (it == out.end()) {
        out.push_back(Remade{static_cast<size_t>(ring), measureBuilding(tile, static_cast<size_t>(ring))});
        it = out.end() - 1;
      }
      specMembers(it->spec, o.v);
    }
  }
  return out;
}

std::vector<Remade> remadeBuildings(const patch::PatchSet& set, const LoadedTile& tile) { return remadeBuildings(const_cast<patch::PatchSet&>(set), tile, false); }

void overlayRemade(TileManager& tiles, LoadedTile& tile, const std::vector<Remade>& remade, const std::function<double(double x, double z)>& ground) {
  static const std::vector<double> none;
  static const std::vector<uint32_t> noIdx;
  if (remade.empty()) {
    tiles.overlay(tile.key, "bldg", none, noIdx, none);
    tiles.overlay(tile.key, "fdet", none, noIdx, none);
    return;
  }
  const size_t bar = tile.key.find('_');
  const int ix = std::atoi(tile.key.substr(0, bar).c_str()), iz = std::atoi(tile.key.substr(bar + 1).c_str());
  // (all of them into this one tile, wherever their middles are now: the tile is where their names are)
  gen::BldgTileSet ts(gridStart(ix, TILE), gridStart(iz, TILE), gridStart(ix + 1, TILE), gridStart(iz + 1, TILE), TILE);
  const LoadedTile* self = &tile;
  const auto at = [&](double x, double z) {
    const double g = ground ? ground(x, z) : JS_NAN;
    return g == g ? g : tileGroundAt(*self, x, z);
  };
  for (const Remade& m : remade) makeBuilding(m.spec, at, ts);
  gen::BldgTile* t = ts.find(0, 0);
  // the facades' details (windows, doors, steps, balconies drawn as geometry): a mesh of their own
  if (t && !t->fdet.idx.empty()) tiles.overlay(tile.key, "fdet", t->fdet.pos, t->fdet.idx, t->fdet.a8);
  else tiles.overlay(tile.key, "fdet", none, noIdx, none);
  if (!t || t->bldg.idx.empty()) {
    tiles.overlay(tile.key, "bldg", none, noIdx, none);
    return;
  }
  // ("bldg": eight numbers per corner – style, r, g, b, and u, v, the wall's length and height in metres)
  std::vector<double> attrs;
  attrs.reserve(t->bldg.count() * 8);
  for (size_t i = 0; i < t->bldg.count(); i++) {
    for (size_t k = 0; k < 4; k++) attrs.push_back(t->bldg.a8[i * 4 + k]);
    for (size_t k = 0; k < 4; k++) attrs.push_back(t->bldg.a16[i * 4 + k]);
  }
  tiles.overlay(tile.key, "bldg", t->bldg.pos, t->bldg.idx, attrs);
}

long remadeAt(const std::vector<Remade>& remade, double x, double z, double reach) {
  long best = -1;
  double bestD = reach;
  for (size_t i = 0; i < remade.size(); i++) {
    const std::vector<double>& p = remade[i].spec.p;
    if (p.size() < 6) continue;
    if (pointInRing(x, z, p)) return static_cast<long>(i);
    const double d = distToRing(x, z, p);
    if (d < bestD) {
      bestD = d;
      best = static_cast<long>(i);
    }
  }
  return best;
}

// --- the editor's changes ---

namespace {

struct Selected {
  LoadedTile* tile = nullptr;
  long ring = -1;
  BuildingSpec spec;
  /** a `set` of a patch in use changes it already */
  bool remade = false;
};

std::optional<Selected> selectedBuilding(const Editor& ed) {
  if (!ed.selected || ed.selected->kind != "building" || !ed.selected->editable() || !ed.host().tiles || !ed.host().patches) return std::nullopt;
  const patch::Ref& ref = ed.selected->ref;
  const std::vector<std::string> keys = bakedTiles(ref);
  if (keys.empty()) return std::nullopt;
  const auto it = ed.host().tiles->tiles.find(keys[0]);
  if (it == ed.host().tiles->tiles.end()) return std::nullopt;
  Selected s;
  s.tile = it->second.get();
  s.ring = findBuilding(*s.tile, ref, true);
  if (s.ring < 0) return std::nullopt;
  for (const Remade& m : remadeBuildings(*ed.host().patches, *s.tile))
    if (m.ring == static_cast<size_t>(s.ring)) {
      s.spec = m.spec;
      s.remade = true;
    }
  if (!s.remade) s.spec = measureBuilding(*s.tile, static_cast<size_t>(s.ring));
  return s;
}

/** the outline's middle (of its corners) */
void middleOf(const std::vector<double>& p, double& cx, double& cz) {
  cx = cz = 0;
  const size_t n = p.size() / 2;
  for (size_t i = 0; i < n; i++) {
    cx += p[i * 2] / static_cast<double>(n);
    cz += p[i * 2 + 1] / static_cast<double>(n);
  }
}

bool setOutline(Editor& ed, std::vector<double> p, const std::string& label) {
  for (double& v : p) v = r2(v);
  if (p.size() < 6 || !simple(p) || std::abs(ringArea(p)) < 2) return false;
  Json m = Json::makeObject();
  Json arr = Json::makeArray();
  for (const double v : p) arr.push(Json(v));
  m.set("p", std::move(arr));
  return changeBuilding(ed, m, label);
}

}  // namespace

std::optional<BuildingSpec> buildingNow(const Editor& ed) {
  const std::optional<Selected> s = selectedBuilding(ed);
  if (!s) return std::nullopt;
  return s->spec;
}

bool changeBuilding(Editor& ed, const Json& members, const std::string& label) {
  const std::optional<Selected> s = selectedBuilding(ed);
  if (!s || !members.isObject()) return false;
  const Json now = specRecord(s->spec);
  BuildingSpec next = s->spec;
  specMembers(next, members);
  const Json after = specRecord(next);
  patch::Op o;
  o.op = "set";
  o.t = ed.selected->ref;
  o.v = Json::makeObject();
  o.was = Json::makeObject();
  // (the first change says the whole building; later ones what they change)
  bool any = false;
  for (const auto& entry : after.object) {
    const std::string key(entry.first);
    const bool differs = entry.second.stringify() != now.at(key).stringify();
    any = any || differs;
    if (!s->remade || differs) {
      o.v.set(key, entry.second);
      o.was.set(key, now.at(key));
    }
  }
  if (!any) return false;
  Step step;
  step.label = label;
  step.what = ed.selected->label;
  step.ops = {o};
  // (a copy: `apply` lets go of the selection before it selects the thing named here again)
  const patch::Ref ref = ed.selected->ref;
  return ed.apply(std::move(step), ref);
}

bool moveBuilding(Editor& ed, double dx, double dz) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s || std::hypot(dx, dz) < 0.01) return false;
  std::vector<double> p = s->p;
  for (size_t i = 0; i + 1 < p.size(); i += 2) {
    p[i] += dx;
    p[i + 1] += dz;
  }
  return setOutline(ed, p, "ed.step.move");
}

bool turnBuilding(Editor& ed, double degrees) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s || std::abs(degrees) < 1e-6) return false;
  double cx = 0, cz = 0;
  middleOf(s->p, cx, cz);
  const double a = degrees * 3.141592653589793 / 180, c = std::cos(a), sn = std::sin(a);
  std::vector<double> p = s->p;
  for (size_t i = 0; i + 1 < p.size(); i += 2) {
    const double x = p[i] - cx, z = p[i + 1] - cz;
    // (anticlockwise seen from above: x east, z south)
    p[i] = cx + x * c + z * sn;
    p[i + 1] = cz - x * sn + z * c;
  }
  return setOutline(ed, p, "ed.step.turn");
}

bool resizeBuilding(Editor& ed, bool across, double by) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s || s->p.size() < 6) return false;
  // the axes: along its longest side, and across it
  const size_t n = s->p.size() / 2;
  double ux = 1, uz = 0, best = -1;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double dx = s->p[j * 2] - s->p[i * 2], dz = s->p[j * 2 + 1] - s->p[i * 2 + 1], l = std::hypot(dx, dz);
    if (l > best) {
      best = l;
      ux = dx / l;
      uz = dz / l;
    }
  }
  const double ax = across ? -uz : ux, az = across ? ux : uz;
  double cx = 0, cz = 0;
  middleOf(s->p, cx, cz);
  double lo = 1e300, hi = -1e300;
  for (size_t i = 0; i < n; i++) {
    const double t = (s->p[i * 2] - cx) * ax + (s->p[i * 2 + 1] - cz) * az;
    lo = std::min(lo, t);
    hi = std::max(hi, t);
  }
  const double len = hi - lo;
  if (len + by < 2 || len < 1e-6) return false;
  const double f = (len + by) / len, mid = (lo + hi) / 2;
  std::vector<double> p = s->p;
  for (size_t i = 0; i < n; i++) {
    const double t = (p[i * 2] - cx) * ax + (p[i * 2 + 1] - cz) * az;
    const double moved = (mid + (t - mid) * f) - t;
    p[i * 2] += ax * moved;
    p[i * 2 + 1] += az * moved;
  }
  return setOutline(ed, p, "ed.step.size");
}

bool moveCorner(Editor& ed, size_t corner, double x, double z) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s || corner * 2 + 1 >= s->p.size()) return false;
  std::vector<double> p = s->p;
  p[corner * 2] = x;
  p[corner * 2 + 1] = z;
  // (no side shorter than half a metre)
  const size_t n = p.size() / 2;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    if (std::hypot(p[j * 2] - p[i * 2], p[j * 2 + 1] - p[i * 2 + 1]) < 0.5) return false;
  }
  if (ringArea(p) < 0) return false;
  return setOutline(ed, p, "ed.step.corner");
}

bool canPitch(const BuildingSpec& spec) { return spec.p.size() == 8; }

int ridgeAxisOf(const BuildingSpec& spec) {
  if (spec.roof == "flat" || spec.r <= 0 || !canPitch(spec)) return -1;
  if (spec.dir == 0 || spec.dir == 1) return spec.dir;
  const std::vector<double>& r = spec.p;
  return std::hypot(r[2] - r[0], r[3] - r[1]) >= std::hypot(r[4] - r[2], r[5] - r[3]) ? 0 : 1;
}

bool setRoofForm(Editor& ed, const std::string& form) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s || (form != "flat" && form != "gable" && form != "hip") || (form != "flat" && !canPitch(*s))) return false;
  Json m = Json::makeObject();
  m.set("roof", Json(form));
  if (form != "flat" && s->r < 0.5) {
    // (as high as the map's build makes a ridge of a footprint: 3.5 m, on a narrow house less – extrude: 0.39 of its width)
    const std::vector<double>& r = s->p;
    const double narrow = std::min(std::hypot(r[2] - r[0], r[3] - r[1]), std::hypot(r[4] - r[2], r[5] - r[3]));
    m.set("r", Json(r2(std::min(3.5, 0.5 * narrow * 0.78))));
    // (tiles on a roof that was flat)
    if (s->rs == BS_ROOF_FLAT || s->rs < 0) {
      m.set("rs", Json(static_cast<int>(BS_ROOF_TILES)));
      const gen::RGB c = gen::paletteRoof("tile", gen::buildingSeed(r[0], r[1]));
      m.set("rc", Json(hexOf(c[0], c[1], c[2])));
    }
  }
  return changeBuilding(ed, m, "ed.step.roof");
}

bool turnRidge(Editor& ed) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s) return false;
  const int now = ridgeAxisOf(*s);
  if (now < 0) return false;
  Json m = Json::makeObject();
  m.set("dir", Json(1 - now));
  return changeBuilding(ed, m, "ed.step.roof");
}

bool nearestWall(const BuildingSpec& spec, double x, double z, size_t& wall, double& u) {
  const size_t n = spec.p.size() / 2;
  if (n < 3) return false;
  double best = 1e300;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double ax = spec.p[i * 2], az = spec.p[i * 2 + 1], bx = spec.p[j * 2], bz = spec.p[j * 2 + 1];
    const double t = projectOnSegment(x, z, ax, az, bx, bz);
    const double d = std::hypot(x - (ax + (bx - ax) * t), z - (az + (bz - az) * t));
    if (d < best) {
      best = d;
      wall = i;
      u = t * std::hypot(bx - ax, bz - az);
    }
  }
  return true;
}

bool placeDoor(Editor& ed, double x, double z) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  size_t wall = 0;
  double u = 0;
  if (!s || !nearestWall(*s, x, z, wall, u)) return false;
  Json m = Json::makeObject();
  Json d = Json::makeArray();
  for (const double v : {static_cast<double>(wall), r2(u), s->door ? s->door->at(2) : 1.0, s->door ? s->door->at(3) : 2.1}) d.push(Json(v));
  m.set("door", std::move(d));
  return changeBuilding(ed, m, "ed.step.facade");
}

bool placeBalcony(Editor& ed, double x, double z) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  size_t wall = 0;
  double u = 0;
  if (!s || !nearestWall(*s, x, z, wall, u)) return false;
  Json m = Json::makeObject();
  Json b = Json::makeArray();
  for (const double v : {static_cast<double>(wall), r2(u), s->balc ? s->balc->at(2) : 2.5, s->balc ? s->balc->at(3) : 1.2}) b.push(Json(v));
  m.set("balc", std::move(b));
  return changeBuilding(ed, m, "ed.step.facade");
}

double storeysHeight(int storeys) { return std::max(1, storeys) * 2.9 + 0.4; }
int storeysOf(double h) { return std::max(1, static_cast<int>(std::lround((h - 0.4) / 2.9))); }

}  // namespace fs::ed
