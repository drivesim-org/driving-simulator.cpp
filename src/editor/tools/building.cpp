// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/building.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <type_traits>

#include "core/geom.h"
#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/baked.h"
#include "editor/tools/building_roof.h"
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

WallFacade wallFacadeOf(const Json& r) {
  WallFacade f;
  if (!r.isObject()) return f;
  // (a list of items of `n` numbers each – at most 64)
  const auto items = [&](const char* key, size_t n, auto& out) {
    const Json& a = r.at(key);
    if (!a.isArray()) return;
    for (const Json& it : a.array) {
      if (!it.isArray() || it.array.size() != n || out.size() >= 64) continue;
      typename std::remove_reference_t<decltype(out)>::value_type q{};
      bool ok = true;
      for (size_t i = 0; i < n; i++) {
        ok = ok && it.array[i].isNumber() && std::isfinite(it.array[i].number);
        if (ok) q[i] = it.array[i].number;
      }
      if (ok) out.push_back(q);
    }
  };
  const Json& win = r.at("win");
  if (win.isArray() && win.array.size() == 4 && std::all_of(win.array.begin(), win.array.end(), [](const Json& x) { return x.isNumber(); }))
    f.win = std::array<double, 4>{win.array[0].number, win.array[1].number, win.array[2].number, win.array[3].number};
  if (r.at("cols").isNumber()) f.cols = std::clamp(static_cast<int>(r.at("cols").number), -1, 60);
  const Json& rows = r.at("rows");
  if (rows.isArray() && rows.array.size() == 2 && rows.array[0].isNumber() && rows.array[1].isNumber()) {
    f.from = std::clamp(static_cast<int>(rows.array[0].number), 0, 60);
    f.to = std::clamp(static_cast<int>(rows.array[1].number), -1, 60);
  }
  items("one", 4, f.one);
  items("doors", 4, f.doors);
  items("balc", 4, f.balc);
  items("shops", 3, f.shops);
  return f;
}

Json wallFacadeRecord(const WallFacade& f) {
  Json j = Json::makeObject();
  const auto list = [&](const char* key, const auto& items) {
    if (items.empty()) return;
    Json a = Json::makeArray();
    for (const auto& q : items) {
      Json one = Json::makeArray();
      for (const double v : q) one.push(Json(r2(v)));
      a.push(std::move(one));
    }
    j.set(key, std::move(a));
  };
  if (f.win) {
    Json a = Json::makeArray();
    for (const double v : *f.win) a.push(Json(r2(v)));
    j.set("win", std::move(a));
  }
  if (f.cols >= 0) j.set("cols", Json(f.cols));
  if (f.from != 0 || f.to >= 0) {
    Json a = Json::makeArray();
    a.push(Json(f.from));
    a.push(Json(f.to));
    j.set("rows", std::move(a));
  }
  list("one", f.one);
  list("doors", f.doors);
  list("balc", f.balc);
  list("shops", f.shops);
  return j;
}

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
  four("shop", s.shop);
  if (v.at("steps").isNumber()) s.steps = std::clamp(static_cast<int>(v.at("steps").number), 0, 6);
  if (v.at("h").isNumber()) s.h = std::clamp(v.at("h").number, 1.5, 120.0);
  if (v.at("r").isNumber()) s.r = std::clamp(v.at("r").number, 0.0, 30.0);
  if (v.at("roof").isString()) {
    const std::string& r = v.at("roof").str;
    if (knownRoof(r)) s.roof = r;
  }
  if (v.has("dir")) s.dir = v.at("dir").isNumber() ? std::clamp(static_cast<int>(v.at("dir").number), -1, 3) : -1;
  // (2.4.0: the eaves out over the walls; the facade wall by wall)
  if (v.has("ov")) s.ov = v.at("ov").isNumber() ? std::clamp(v.at("ov").number, 0.0, 1.5) : 0;
  if (v.has("fw")) {
    s.fw.clear();
    const Json& fw = v.at("fw");
    if (fw.isObject())
      for (const auto& entry : fw.object) {
        const std::string key(entry.first);
        char* end = nullptr;
        const unsigned long wall = std::strtoul(key.c_str(), &end, 10);
        if (key.empty() || !end || *end != 0 || wall > 4096) continue;
        WallFacade f = wallFacadeOf(entry.second);
        if (!f.empty()) s.fw[static_cast<size_t>(wall)] = std::move(f);
      }
  }
  if (v.at("st").isNumber()) s.st = static_cast<int>(v.at("st").number);
  if (v.has("rs")) s.rs = v.at("rs").isNumber() ? static_cast<int>(v.at("rs").number) : -1;
  if (v.at("wc").isString() && gen::rgbOf(v.at("wc").str)) s.wc = v.at("wc").str;
  if (v.has("rc")) s.rc = v.at("rc").isString() && gen::rgbOf(v.at("rc").str) ? v.at("rc").str : "";
  // (B4: imported pictures on the walls and the roof)
  if (v.has("wt")) s.wt = v.at("wt").asStr();
  if (v.has("rt")) s.rt = v.at("rt").asStr();
  if (v.at("tm").isNumber()) s.tm = std::clamp(v.at("tm").number, 0.25, 50.0);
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
  four("shop", s.shop);
  // (B4: only where a picture is on it – a record of a building without stays as it was)
  if (!s.wt.empty()) j.set("wt", Json(s.wt));
  if (!s.rt.empty()) j.set("rt", Json(s.rt));
  if (!s.wt.empty() || !s.rt.empty()) j.set("tm", Json(r2(s.tm)));
  // (2.4.0: only where there is any – a record of a building without stays as it was)
  if (s.ov > 0) j.set("ov", Json(r2(s.ov)));
  if (!s.fw.empty()) {
    Json fw = Json::makeObject();
    for (const auto& [wall, f] : s.fw)
      if (!f.empty()) fw.set(std::to_string(wall), wallFacadeRecord(f));
    if (!fw.object.empty()) j.set("fw", std::move(fw));
  }
  return j;
}

std::array<double, 4> defaultWindows() { return {1.1, 1.3, 0.9, 1.4}; }

gen::ObservedWall wallDetails(const BuildingSpec& spec, size_t wall, double L, double H) { return wallLayout(spec, wall, L, H).w; }

WallLayout wallLayout(const BuildingSpec& spec, size_t wall, double L, double H) {
  WallLayout out;
  gen::ObservedWall& w = out.w;
  const size_t n = spec.p.size() / 2;
  const double STEP = 0.17, STOREY = 2.9, MARGIN = 0.5, CLEAR = 0.3;
  const auto here = [&](const std::optional<std::array<double, 4>>& q) { return q && n && static_cast<size_t>(std::max(0.0, q->at(0))) % n == wall; };
  const auto fit = spec.fw.find(wall);
  const WallFacade* f = fit != spec.fw.end() ? &fit->second : nullptr;
  // (the ground storey's doors and shop fronts stay under the next floor, with room for their frames)
  const double groundTop = std::min(STOREY - 0.2, H - 0.1);
  // the storeys below the eaves
  const int storeys = std::max(1, static_cast<int>(std::floor((H - 0.4) / STOREY + 0.2)));
  out.storeys = storeys;
  // what is placed: windows give way to it (with room for its frame beside it), and nothing else may lie on it
  std::vector<std::array<double, 4>> fixed;
  const auto clash = [&](double a, double v0, double b, double v1, double clear) {
    for (const auto& r : fixed)
      if (b > r[0] - clear && a < r[2] + clear && v1 > r[1] && v0 < r[3]) return true;
    return false;
  };
  // --- the doors, each raised by its steps; kept on the wall ---
  const auto door = [&](double u, double dw0, double dh0, int steps0, const std::string& from) {
    // (as many steps as leave a door of 1.8 m below the next floor)
    const int most = std::max(0, static_cast<int>(std::floor((groundTop - 1.8) / STEP + 1e-9)));
    const int steps = std::clamp(steps0, 0, most);
    const double v0 = steps * STEP;
    const double dw = std::clamp(dw0, 0.7, std::max(0.7, L - 2 * 0.2));
    const double dh = std::clamp(dh0, 1.8, std::max(1.8, groundTop - v0));
    const double mid = std::clamp(u < 0 ? L / 2 : u, dw / 2 + 0.2, std::max(dw / 2 + 0.2, L - dw / 2 - 0.2));
    if (L < dw + 0.4 || v0 + dh > groundTop + 1e-9) return;
    const std::array<double, 4> r{mid - dw / 2, v0, mid + dw / 2, v0 + dh};
    if (clash(r[0], r[1], r[2], r[3], 0.1)) return;
    w.doors.push_back(r);
    out.steps.push_back(steps);
    out.doorFrom.push_back(from);
    fixed.push_back(r);
  };
  if (here(spec.door)) door(spec.door->at(1), spec.door->at(2), spec.door->at(3), spec.steps, "door");
  if (f)
    for (size_t i = 0; i < f->doors.size(); i++) door(f->doors[i][0], f->doors[i][1], f->doors[i][2], static_cast<int>(f->doors[i][3]), "doors:" + std::to_string(i));
  // --- the shop fronts: on the ground storey, kept on the wall and beside the doors ---
  const auto shop = [&](double u, double sw0, double sh, const std::string& from) {
    const double sw = std::clamp(sw0, 1.0, std::max(1.0, L - 2 * 0.3));
    const double v0 = 0.25, v1 = std::min(groundTop, v0 + std::clamp(sh, 1.2, 3.0));
    const double mid = std::clamp(u < 0 ? L / 2 : u, sw / 2 + 0.3, std::max(sw / 2 + 0.3, L - sw / 2 - 0.3));
    double a = mid - sw / 2, b = mid + sw / 2;
    for (const auto& d : w.doors)
      if (b > d[0] - CLEAR && a < d[2] + CLEAR) {
        // (the door stays: the shop front is the larger piece beside it)
        const double left = d[0] - CLEAR - a, right = b - (d[2] + CLEAR);
        if (left >= right) b = d[0] - CLEAR;
        else a = d[2] + CLEAR;
      }
    if (b - a < 1.0 || v1 - v0 < 1.0 || L < sw + 0.6 - 1e-9 || clash(a, v0, b, v1, 0.1)) return;
    w.shopfront.push_back({a, v0, b, v1});
    out.shopFrom.push_back(from);
    fixed.push_back({a, v0, b, v1});
  };
  if (here(spec.shop)) shop(spec.shop->at(1), spec.shop->at(2), spec.shop->at(3), "shop");
  if (f)
    for (size_t i = 0; i < f->shops.size(); i++) shop(f->shops[i][0], f->shops[i][1], f->shops[i][2], "shops:" + std::to_string(i));
  // --- the balconies, each with the door out onto it (the windows of its storey give way) ---
  std::vector<std::array<double, 4>> slabs;
  const auto balcony = [&](double u, int storey, double bw0, double depth0, const std::string& from) {
    const double bw = std::clamp(bw0, 1.0, std::max(1.0, L - 2 * MARGIN));
    const double depth = std::clamp(depth0, 0.6, 2.5);
    const double mid = std::clamp(u < 0 ? L / 2 : u, bw / 2 + MARGIN, std::max(bw / 2 + MARGIN, L - bw / 2 - MARGIN));
    const double v = storey * STOREY;
    if (storey < 1 || storey >= storeys || v + 2.2 > H || L < bw + 2 * MARGIN) return false;
    for (const auto& sl : slabs)
      if (std::abs(sl[2] - v) < 1e-6 && mid + bw / 2 > sl[0] && mid - bw / 2 < sl[1]) return false;
    const std::array<double, 4> d{mid - 0.45, v + 0.02, mid + 0.45, v + 2.1};
    if (clash(d[0], d[1], d[2], d[3], 0.1)) return false;
    w.balconies.push_back({mid - bw / 2, mid + bw / 2, v, depth});
    slabs.push_back({mid - bw / 2, mid + bw / 2, v, depth});
    out.balcFrom.push_back(from);
    w.doors.push_back(d);
    out.steps.push_back(0);
    out.doorFrom.push_back("balc");
    fixed.push_back(d);
    return true;
  };
  if (here(spec.balc))
    for (int k = 1; k < storeys; k++)
      if (!balcony(spec.balc->at(1), k, spec.balc->at(2), spec.balc->at(3), "balc") && k * STOREY + 2.2 > H) break;
  if (f)
    for (size_t i = 0; i < f->balc.size(); i++) balcony(f->balc[i][0], static_cast<int>(f->balc[i][1]), f->balc[i][2], f->balc[i][3], "balc:" + std::to_string(i));
  // --- windows of the wall's own: where they are said, kept on the wall, not on anything placed ---
  if (f)
    for (size_t i = 0; i < f->one.size(); i++) {
      const double ww = std::clamp(f->one[i][2], 0.3, 4.0), wh = std::clamp(f->one[i][3], 0.3, 3.0);
      if (L < ww + 0.4 || H - 0.2 - wh < 0.3) continue;
      const double a = std::clamp(f->one[i][0] - ww / 2, 0.2, L - 0.2 - ww), v0 = std::clamp(f->one[i][1], 0.3, H - 0.2 - wh);
      if (clash(a, v0, a + ww, v0 + wh, 0.1)) continue;
      w.windows.push_back({a, v0, a + ww, v0 + wh});
      out.winFrom.push_back("one:" + std::to_string(i));
      fixed.push_back({a, v0, a + ww, v0 + wh});
    }
  // --- the windows by rule: whole columns, centred; on each storey whose window fits under the next floor and the eaves ---
  const std::array<double, 4> win = f && f->win ? *f->win : spec.win ? *spec.win : defaultWindows();
  const double ww = std::clamp(win[0], 0.4, 4.0), wh = std::clamp(win[1], 0.4, 2.4), sill = std::clamp(win[2], 0.2, 2.0), gap = std::clamp(win[3], 0.3, 6.0);
  int cols = static_cast<int>(std::floor((L - 2 * MARGIN + gap) / (ww + gap)));
  double step = ww + gap;
  if (f && f->cols >= 0) {
    // (so many columns, as far apart as the wall gives – no closer than 0.3 m, no nearer its ends than half a metre)
    cols = f->cols;
    while (cols > 0 && cols * ww + (cols - 1) * 0.3 > L - 2 * MARGIN + 1e-9) cols--;
    step = cols > 1 ? std::min(ww + (L - 2 * MARGIN - cols * ww) / (cols - 1), L / cols) : 0;
  }
  const int first = f ? f->from : 0, last = f && f->to >= 0 ? std::min(f->to, storeys - 1) : storeys - 1;
  if (cols >= 1) {
    const double row = cols * ww + (cols - 1) * (step - ww);
    const double u0 = (L - row) / 2;
    for (int k = std::max(0, first); k <= last; k++) {
      const double v0 = k * STOREY + sill, v1 = v0 + wh;
      if (v1 > std::min((k + 1) * STOREY - 0.2, H - 0.2)) continue;
      for (int c = 0; c < cols; c++) {
        const double a = u0 + c * step, b = a + ww;
        // (none where a door, a shop front, a balcony's door or a window of the wall's own is, with room for its frame)
        if (clash(a, v0, b, v1, CLEAR)) continue;
        w.windows.push_back({a, v0, b, v1});
        out.winFrom.push_back("");
      }
    }
  }
  return out;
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

std::vector<bool> partyWalls(const std::vector<double>& p, const std::vector<std::vector<double>>& others) {
  const size_t n = p.size() / 2;
  std::vector<bool> out(n, false);
  for (size_t i = 0; i < n && !others.empty(); i++) {
    const size_t j = (i + 1) % n;
    const double ax = p[i * 2], az = p[i * 2 + 1], bx = p[j * 2], bz = p[j * 2 + 1];
    if (std::hypot(bx - ax, bz - az) < 0.3) continue;
    // (seven places along it; most of them on another building's outline)
    int on = 0;
    for (int k = 1; k <= 7; k++) {
      const double t = k / 8.0, x = ax + (bx - ax) * t, z = az + (bz - az) * t;
      bool hit = false;
      for (const std::vector<double>& o : others) hit = hit || (o.size() >= 6 && distToRing(x, z, o) < 0.25);
      on += hit ? 1 : 0;
    }
    out[i] = on >= 4;
  }
  return out;
}

namespace {

double areaOf(const std::vector<double>& p) { return p.size() >= 6 ? std::abs(ringArea(p)) : 0; }

/** the part of a ring on the outer side of the line through a → b (a ring counter-clockwise or not: `sign` the other ring's turn) */
std::vector<double> cutBy(const std::vector<double>& p, double ax, double az, double bx, double bz, double sign) {
  std::vector<double> out;
  const size_t n = p.size() / 2;
  const auto side = [&](double x, double z) { return sign * ((bx - ax) * (z - az) - (bz - az) * (x - ax)); };
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double px = p[i * 2], pz = p[i * 2 + 1], qx = p[j * 2], qz = p[j * 2 + 1];
    const double sp = side(px, pz), sq = side(qx, qz);
    if (sp >= -1e-9) out.insert(out.end(), {px, pz});
    if ((sp > 1e-9 && sq < -1e-9) || (sp < -1e-9 && sq > 1e-9)) {
      const double t = sp / (sp - sq);
      out.insert(out.end(), {px + (qx - px) * t, pz + (qz - pz) * t});
    }
  }
  return out;
}

/** does a ring reach into another by more than a few centimetres (a corner well inside, or sides crossing)? */
bool overlaps(const std::vector<double>& a, const std::vector<double>& b) {
  const double IN = 0.1;
  for (size_t i = 0; i + 1 < a.size(); i += 2)
    if (pointInRing(a[i], a[i + 1], b) && distToRing(a[i], a[i + 1], b) > IN) return true;
  for (size_t i = 0; i + 1 < b.size(); i += 2)
    if (pointInRing(b[i], b[i + 1], a) && distToRing(b[i], b[i + 1], a) > IN) return true;
  // (sides that cross: the middle of a side of one well inside the other)
  for (const auto* r : {&a, &b}) {
    const std::vector<double>& o = r == &a ? b : a;
    const size_t n = r->size() / 2;
    for (size_t i = 0; i < n; i++) {
      const size_t j = (i + 1) % n;
      const double mx = ((*r)[i * 2] + (*r)[j * 2]) / 2, mz = ((*r)[i * 2 + 1] + (*r)[j * 2 + 1]) / 2;
      if (pointInRing(mx, mz, o) && distToRing(mx, mz, o) > IN) return true;
    }
  }
  return false;
}

}  // namespace

std::vector<double> clipToNeighbours(const std::vector<double>& p0, const std::vector<std::vector<double>>& others) {
  std::vector<double> p = p0;
  const double whole = areaOf(p0);
  if (whole <= 0) return {};
  for (const std::vector<double>& o : others) {
    if (o.size() < 6 || !overlaps(p, o)) continue;
    const double sign = ringArea(o) > 0 ? 1 : -1;
    const size_t n = o.size() / 2;
    std::vector<double> best;
    double bestArea = -1;
    for (size_t i = 0; i < n; i++) {
      const size_t j = (i + 1) % n;
      std::vector<double> cut = cutBy(p, o[i * 2], o[i * 2 + 1], o[j * 2], o[j * 2 + 1], sign);
      const double a = areaOf(cut);
      if (a > bestArea) {
        bestArea = a;
        best = std::move(cut);
      }
    }
    if (bestArea <= 0) return {};
    p = std::move(best);
  }
  if (areaOf(p) < 0.5 * whole) return {};
  p = plainRing(p);
  for (double& v : p) v = r2(v);
  return p.size() >= 6 ? p : std::vector<double>{};
}

bool makeBuilding(const BuildingSpec& spec, const std::function<double(double x, double z)>& ground, gen::BldgTileSet& ts, const std::vector<std::vector<double>>& others) {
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
  // (2.4.0: a pent roof's way is one of four – the map's roofs take the ridge's two)
  o.style = spec.st;
  o.wallCol = gen::rgbOf(spec.wc).value_or(gen::RGB{233, 225, 207});
  if (!spec.rc.empty()) o.roofCol = gen::rgbOf(spec.rc);
  if (spec.rs >= 0) o.roofStyle = spec.rs;
  if (spec.dir >= 0 && spec.dir <= 3) o.ridgeAxis = spec.roof == "pent" ? spec.dir : spec.dir % 2;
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
  // (the map's mesher for the map's roofs; the others, and eaves out over the walls: building_roof.h)
  raiseBuilding(ts, ring, o, spec.roof, spec.ov, stats);
  const size_t n = ring.size() / 2;
  // the walls that stand against a neighbour: blank – no window grid of the shader's (style + 16), no details
  const std::vector<bool> party = partyWalls(ring, others);
  if (std::find(party.begin(), party.end(), true) != party.end())
    for (size_t v = first; v < tile.bldg.count(); v++) {
      if (tile.bldg.a8[v * 4] >= 8) continue;
      const double x = tile.bldg.pos[v * 3], z = tile.bldg.pos[v * 3 + 2], u = tile.bldg.a16[v * 4], L = tile.bldg.a16[v * 4 + 2];
      for (size_t i = 0; i < n; i++) {
        if (!party[i]) continue;
        const size_t j = (i + 1) % n;
        const double ax = ring[i * 2], az = ring[i * 2 + 1], bx = ring[j * 2], bz = ring[j * 2 + 1], li = std::hypot(bx - ax, bz - az);
        // (a corner of this wall: on its line, as far along it as its u says, and of its length)
        const double t = projectOnSegment(x, z, ax, az, bx, bz);
        if (std::hypot(x - (ax + (bx - ax) * t), z - (az + (bz - az) * t)) < 0.05 && std::abs(L - li) < 0.05 && std::abs(u - t * li) < 0.05) {
          tile.bldg.a8[v * 4] += 16;
          break;
        }
      }
    }
  if (!spec.detailed()) return true;
  // the facade's details: on every wall, as geometry – and no window grid of the shader's there (style + 16)
  for (size_t i = first; i < tile.bldg.count(); i++)
    if (tile.bldg.a8[i * 4] < 8) tile.bldg.a8[i * 4] += 16;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const gen::XZ A{ring[i * 2], ring[i * 2 + 1]}, B{ring[j * 2], ring[j * 2 + 1]};
    const double L = std::hypot(B[0] - A[0], B[1] - A[1]);
    if (L < 0.3 || party[i]) continue;
    const double nx = -(B[1] - A[1]) / L, nz = (B[0] - A[0]) / L;
    const WallLayout lay = wallLayout(spec, i, L, spec.h);
    const gen::ObservedWall& w = lay.w;
    gen::emitWallDetail(tile.fdet, w, A, B, nx, nz, base, base + spec.h, o.wallCol);
    // the steps up to each door that has them: slabs out from the wall, the highest at the door
    for (size_t di = 0; di < w.doors.size() && di < lay.steps.size(); di++) {
      const int steps = lay.steps[di];
      if (steps <= 0) continue;
      const auto& d = w.doors[di];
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

namespace {

/** does a record say the whole building (then nothing needs to be measured under it)? */
bool whole(const Json& v) { return v.isObject() && v.at("p").isArray() && v.at("h").isNumber() && v.at("r").isNumber() && v.at("roof").isString() && v.at("wc").isString(); }

/** the tile a new building is listed in: said by its record, else where the middle of its outline lies */
std::string newTile(const Json& v) {
  if (v.at("tile").isString()) return v.at("tile").str;
  if (!v.at("p").isArray() || v.at("p").array.size() < 6) return "";
  double cx = 0, cz = 0;
  const size_t n = v.at("p").array.size() / 2;
  for (size_t i = 0; i < n; i++) {
    cx += v.at("p").array[i * 2].asNum() / static_cast<double>(n);
    cz += v.at("p").array[i * 2 + 1].asNum() / static_cast<double>(n);
  }
  return tileKey(gridIndex(cx, TILE), gridIndex(cz, TILE));
}

}  // namespace

std::vector<Remade> remadeBuildings(patch::PatchSet& set, const LoadedTile& tile, bool report) {
  std::vector<Remade> out;
  for (size_t pi = 0; pi < set.patches.size(); pi++) {
    const patch::PatchDoc& d = *set.patches[pi].doc;
    const auto say = [&](size_t oi, bool ok, const char* why) {
      if (!report || oi >= set.patches[pi].report.size()) return;
      patch::OpReport& r = set.patches[pi].report[oi];
      r.state = ok ? patch::OpState::Applied : patch::OpState::Orphaned;
      r.why = ok ? "" : why;
    };
    for (size_t oi = 0; oi < d.ops.size(); oi++) {
      const patch::Op& o = d.ops[oi];
      // --- a new building (B1): its whole record, listed in one tile ---
      if (o.op == "add" && o.k == "building") {
        if (newTile(o.v) != tile.key) continue;
        Remade m;
        m.ring = NEW_BUILDING;
        m.made = d.id + ":" + o.id;
        specMembers(m.spec, o.v);
        if (m.spec.p.size() < 6) {
          say(oi, false, "a new building without an outline");
          continue;
        }
        out.push_back(std::move(m));
        say(oi, true, "");
        continue;
      }
      if (o.t.k != "building") continue;
      // (lane F, B3: its collision switched off or on changes nothing of how it looks – editor/tools/collision.h)
      if (o.op == "set" && patch::collisionOnly(o.v)) continue;
      // --- a change of a new one, or the new one taken away ---
      if (!o.t.p.empty()) {
        const auto it = std::find_if(out.begin(), out.end(), [&](const Remade& m) { return m.made == o.t.p; });
        if (it == out.end()) {
          const std::vector<std::string> keys = bakedTiles(o.t);
          if (!keys.empty() && keys[0] == tile.key && o.op != "hide") say(oi, false, "no such building is there");
          continue;
        }
        if (o.op == "set") {
          specMembers(it->spec, o.v);
          say(oi, true, "");
        } else if (o.op == "del" || (o.op == "hide" && set.hiding)) {
          out.erase(it);
          if (o.op == "del") say(oi, true, "");
        }
        continue;
      }
      if (o.op != "set") continue;
      const std::vector<std::string> keys = bakedTiles(o.t);
      if (keys.empty() || keys[0] != tile.key) continue;
      const long ring = findBuilding(tile, o.t, sameBuild(set, d));
      say(oi, ring >= 0, "no such building is there");
      if (ring < 0) continue;
      auto it = std::find_if(out.begin(), out.end(), [&](const Remade& m) { return m.ring == static_cast<size_t>(ring); });
      if (it == out.end()) {
        // (the first change says the whole building: nothing to measure then)
        out.push_back(Remade{static_cast<size_t>(ring), whole(o.v) ? BuildingSpec{} : measureBuilding(tile, static_cast<size_t>(ring)), ""});
        it = out.end() - 1;
      }
      specMembers(it->spec, o.v);
    }
  }
  return out;
}

std::vector<Remade> remadeBuildings(const patch::PatchSet& set, const LoadedTile& tile) { return remadeBuildings(const_cast<patch::PatchSet&>(set), tile, false); }

std::vector<Remade> standingRemade(const patch::PatchSet& set, const LoadedTile& tile) {
  std::vector<Remade> out = remadeBuildings(set, tile);
  const BakedGone gone = bakedGone(set, tile);
  std::erase_if(out, [&](const Remade& m) { return !m.fresh() && std::find(gone.rings.begin(), gone.rings.end(), m.ring) != gone.rings.end(); });
  return out;
}

std::vector<std::vector<double>> standingOutlines(const TileManager& tiles, const patch::PatchSet& set, double x0, double z0, double x1, double z1, const patch::Ref& self) {
  std::vector<std::vector<double>> out;
  const auto near = [&](const std::vector<double>& r) {
    if (r.size() < 6) return false;
    double a0 = 1e300, b0 = 1e300, a1 = -1e300, b1 = -1e300;
    for (size_t i = 0; i + 1 < r.size(); i += 2) {
      a0 = std::min(a0, r[i]);
      a1 = std::max(a1, r[i]);
      b0 = std::min(b0, r[i + 1]);
      b1 = std::max(b1, r[i + 1]);
    }
    return a1 >= x0 - 0.5 && a0 <= x1 + 0.5 && b1 >= z0 - 0.5 && b0 <= z1 + 0.5;
  };
  for (const auto& entry : tiles.tiles) {
    const LoadedTile& tile = *entry.second;
    const double h = tile.header.size / 2 + 120;
    if (x1 < tile.header.cx - h || x0 > tile.header.cx + h || z1 < tile.header.cz - h || z0 > tile.header.cz + h) continue;
    const std::vector<Remade> remade = remadeBuildings(set, tile);
    const BakedGone gone = bakedGone(set, tile);
    // (the one meant itself: its number in this tile, or its patch's name)
    long selfRing = -1;
    if (self.k == "building" && self.p.empty()) {
      const std::vector<std::string> keys = bakedTiles(self);
      if (!keys.empty() && keys[0] == tile.key) selfRing = findBuilding(tile, self, true);
    }
    const size_t count = buildingCount(tile);
    for (size_t i = 0; i < count; i++) {
      if (static_cast<long>(i) == selfRing || std::find(gone.rings.begin(), gone.rings.end(), i) != gone.rings.end()) continue;
      if (std::any_of(remade.begin(), remade.end(), [&](const Remade& m) { return m.ring == i; })) continue;
      std::vector<double> r = buildingRing(tile, i);
      if (near(r)) out.push_back(std::move(r));
    }
    for (const Remade& m : remade) {
      if (!m.fresh() && (static_cast<long>(m.ring) == selfRing || std::find(gone.rings.begin(), gone.rings.end(), m.ring) != gone.rings.end())) continue;
      if (m.fresh() && !self.p.empty() && m.made == self.p) continue;
      if (near(m.spec.p)) out.push_back(m.spec.p);
    }
  }
  return out;
}

namespace {

void middleOfRing(const std::vector<double>& p, double& cx, double& cz) {
  cx = cz = 0;
  const size_t n = p.size() / 2;
  for (size_t i = 0; i < n; i++) {
    cx += p[i * 2] / static_cast<double>(n);
    cz += p[i * 2 + 1] / static_cast<double>(n);
  }
}

}  // namespace

Thing newBuildingThing(const LoadedTile& tile, const Remade& m, double y) {
  Thing t;
  t.kind = "building";
  middleOfRing(m.spec.p, t.x, t.z);
  t.y = y;
  t.tile = tile.key;
  t.ref.k = "building";
  t.ref.p = m.made;
  t.ref.tile = tile.key;
  t.ref.at = {r2(t.x), r2(t.z)};
  t.record = Json::makeObject();
  t.record.set("x", Json(r2(t.x)));
  t.record.set("z", Json(r2(t.z)));
  Json p = Json::makeArray();
  for (const double v : m.spec.p) p.push(Json(r2(v)));
  t.record.set("p", std::move(p));
  return t;
}

Thing remadeThing(const LoadedTile& tile, const Remade& m, double y) {
  if (m.fresh()) return newBuildingThing(tile, m, y);
  double cx = 0, cz = 0;
  middleOfRing(m.spec.p, cx, cz);
  return buildingThing(tile, m.ring, cx, y, cz);
}

namespace {

/** (B4) the triangles of buildings made anew that carry an imported picture: by the picture's asset, x, y, z per corner, u, v per corner */
struct Skin {
  std::vector<double> pos;
  std::vector<uint32_t> idx;
  std::vector<double> uv;
};
/** (B4) a building's run of corners and triangles in a tile's `bldg` and the pictures on it */
struct SkinRun {
  size_t i0 = 0, i1 = 0;
  std::string wt, rt;
  double tm = 3;
};

/** (B4) the pictures' meshes of a tile: each a layer "skin:<asset>" of the tile's overlays – those no building carries any more go */
void skinOverlays(TileManager& tiles, LoadedTile& tile, const std::map<std::string, Skin>& skins) {
  static const std::vector<double> none;
  static const std::vector<uint32_t> noIdx;
  std::vector<std::string> gone;
  for (const auto& [layer, mesh] : tile.overlays)
    if (layer.rfind("skin:", 0) == 0 && !skins.count(layer.substr(5))) gone.push_back(layer);
  for (const std::string& layer : gone) tiles.overlay(tile.key, layer, none, noIdx, none);
  for (const auto& [id, sk] : skins) tiles.overlay(tile.key, "skin:" + id, sk.pos, sk.idx, sk.uv);
}

/** (B4) the triangles of a run laid out with their pictures: a wall's in metres along it and up (its u, v), a roof's in metres east and south; pushed 2 cm out */
void addSkins(const gen::BldgTile& t, const SkinRun& run, std::map<std::string, Skin>& skins) {
  const gen::MeshAcc& b = t.bldg;
  for (size_t i = run.i0; i + 2 < run.i1; i += 3) {
    const uint32_t v[3] = {b.idx[i], b.idx[i + 1], b.idx[i + 2]};
    const int st = static_cast<int>(b.a8[v[0] * 4]);
    const bool roof = st >= 8 && st < 16;
    const std::string& id = roof ? run.rt : run.wt;
    if (id.empty()) continue;
    double p[3][3];
    for (int k = 0; k < 3; k++)
      for (int c = 0; c < 3; c++) p[k][c] = b.pos[v[k] * 3 + static_cast<size_t>(c)];
    const double ax = p[1][0] - p[0][0], ay = p[1][1] - p[0][1], az = p[1][2] - p[0][2], bx = p[2][0] - p[0][0], by = p[2][1] - p[0][1], bz = p[2][2] - p[0][2];
    double nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
    const double len = std::hypot(nx, ny, nz);
    if (len < 1e-9) continue;
    nx /= len;
    ny /= len;
    nz /= len;
    Skin& sk = skins[id];
    const uint32_t base = static_cast<uint32_t>(sk.pos.size() / 3);
    for (int k = 0; k < 3; k++) {
      sk.pos.insert(sk.pos.end(), {p[k][0] + nx * 0.02, p[k][1] + ny * 0.02, p[k][2] + nz * 0.02});
      if (roof) sk.uv.insert(sk.uv.end(), {p[k][0] / run.tm, p[k][2] / run.tm});
      else sk.uv.insert(sk.uv.end(), {b.a16[v[k] * 4] / run.tm, b.a16[v[k] * 4 + 1] / run.tm});
      sk.idx.push_back(base + static_cast<uint32_t>(k));
    }
  }
}

}  // namespace

void overlayRemade(TileManager& tiles, LoadedTile& tile, const std::vector<Remade>& remade, const std::function<double(double x, double z)>& ground, const patch::PatchSet* set) {
  static const std::vector<double> none;
  static const std::vector<uint32_t> noIdx;
  if (remade.empty()) {
    tiles.overlay(tile.key, "bldg", none, noIdx, none);
    tiles.overlay(tile.key, "fdet", none, noIdx, none);
    skinOverlays(tiles, tile, {});
    return;
  }
  std::vector<SkinRun> runs;
  const size_t bar = tile.key.find('_');
  const int ix = std::atoi(tile.key.substr(0, bar).c_str()), iz = std::atoi(tile.key.substr(bar + 1).c_str());
  // (all of them into this one tile, wherever their middles are now: the tile is where their names are)
  gen::BldgTileSet ts(gridStart(ix, TILE), gridStart(iz, TILE), gridStart(ix + 1, TILE), gridStart(iz + 1, TILE), TILE);
  const LoadedTile* self = &tile;
  const auto at = [&](double x, double z) {
    const double g = ground ? ground(x, z) : JS_NAN;
    return g == g ? g : tileGroundAt(*self, x, z);
  };
  for (const Remade& m : remade) {
    // (the buildings it stands against: its walls there are blank)
    std::vector<std::vector<double>> others;
    if (set && m.spec.p.size() >= 6) {
      double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
      for (size_t i = 0; i + 1 < m.spec.p.size(); i += 2) {
        x0 = std::min(x0, m.spec.p[i]);
        x1 = std::max(x1, m.spec.p[i]);
        z0 = std::min(z0, m.spec.p[i + 1]);
        z1 = std::max(z1, m.spec.p[i + 1]);
      }
      others = standingOutlines(tiles, *set, x0, z0, x1, z1, patch::Ref());
      std::erase_if(others, [&](const std::vector<double>& o) { return o == m.spec.p; });
    }
    const gen::BldgTile* before = ts.find(0, 0);
    const size_t i0 = before ? before->bldg.idx.size() : 0;
    makeBuilding(m.spec, at, ts, others);
    // (B4: the pictures on its walls and roof)
    if (const gen::BldgTile* after = ts.find(0, 0); after && (!m.spec.wt.empty() || !m.spec.rt.empty()))
      runs.push_back(SkinRun{i0, after->bldg.idx.size(), m.spec.wt, m.spec.rt, std::max(0.25, m.spec.tm)});
  }
  gen::BldgTile* t = ts.find(0, 0);
  {
    std::map<std::string, Skin> skins;
    if (t)
      for (const SkinRun& r : runs) addSkins(*t, r, skins);
    skinOverlays(tiles, tile, skins);
  }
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
  // (a new one: by the name its patch gives it)
  if (!ref.p.empty()) {
    for (const Remade& m : remadeBuildings(*ed.host().patches, *s.tile))
      if (m.made == ref.p) {
        s.spec = m.spec;
        s.remade = true;
        return s;
      }
    return std::nullopt;
  }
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

/** the other buildings that stand round an outline now (not the selected one) */
std::vector<std::vector<double>> neighbours(const Editor& ed, const std::vector<double>& p, const patch::Ref& self) {
  if (!ed.host().tiles || !ed.host().patches || p.size() < 6) return {};
  double x0 = 1e300, z0 = 1e300, x1 = -1e300, z1 = -1e300;
  for (size_t i = 0; i + 1 < p.size(); i += 2) {
    x0 = std::min(x0, p[i]);
    x1 = std::max(x1, p[i]);
    z0 = std::min(z0, p[i + 1]);
    z1 = std::max(z1, p[i + 1]);
  }
  return standingOutlines(*ed.host().tiles, *ed.host().patches, x0, z0, x1, z1, self);
}

bool setOutline(Editor& ed, std::vector<double> p, const std::string& label) {
  for (double& v : p) v = r2(v);
  if (p.size() < 6 || !simple(p) || std::abs(ringArea(p)) < 2) return false;
  // (it does not stand in its neighbours: cut back at their walls)
  if (ed.selected) {
    p = clipToNeighbours(p, neighbours(ed, p, ed.selected->ref));
    if (p.size() < 6) return false;
  }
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
  // (B4: a member the building had and has no more – a picture taken away – is written as none)
  for (const auto& entry : now.object) {
    const std::string key(entry.first);
    if (after.has(key) || entry.second.isNull()) continue;
    any = true;
    o.v.set(key, Json());
    o.was.set(key, entry.second);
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
  if (spec.roof == "flat" || spec.roof == "pyramid" || spec.r <= 0 || !roofFits(spec.p, spec.roof)) return -1;
  if (spec.roof == "pent" && spec.dir >= 0 && spec.dir <= 3) return spec.dir;
  if (spec.dir >= 0 && spec.dir <= 3) return spec.dir % 2;
  const std::vector<double>& r = spec.p;
  return std::hypot(r[2] - r[0], r[3] - r[1]) >= std::hypot(r[4] - r[2], r[5] - r[3]) ? 0 : 1;
}

bool setRoofForm(Editor& ed, const std::string& form) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s || !knownRoof(form) || !roofFits(s->p, form)) return false;
  Json m = Json::makeObject();
  m.set("roof", Json(form));
  if (form != "flat") {
    // (as high as the map's build makes a ridge of a footprint: 3.5 m, on a narrow house less – no higher than the form allows)
    const int axis = s->dir >= 0 ? s->dir % 2 : -1;
    const double most = roofLimit(s->p, form, axis);
    if (s->r < 0.5) m.set("r", Json(r2(std::min(3.5, most))));
    else if (s->r > most) m.set("r", Json(r2(most)));
    // (tiles on a roof that was flat)
    if (s->rs == BS_ROOF_FLAT || s->rs < 0) {
      const std::vector<double>& r = s->p;
      m.set("rs", Json(static_cast<int>(BS_ROOF_TILES)));
      const gen::RGB c = gen::paletteRoof("tile", gen::buildingSeed(r[0], r[1]));
      m.set("rc", Json(hexOf(c[0], c[1], c[2])));
    }
  }
  // (a pent roof's ways are four, the others' two)
  if (form != "pent" && s->dir >= 2) m.set("dir", Json(s->dir % 2));
  return changeBuilding(ed, m, "ed.step.roof");
}

bool turnRidge(Editor& ed) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s) return false;
  const int now = ridgeAxisOf(*s);
  if (now < 0) return false;
  Json m = Json::makeObject();
  m.set("dir", Json(s->roof == "pent" ? (now + 1) % 4 : 1 - now));
  return changeBuilding(ed, m, "ed.step.roof");
}

bool setOverhang(Editor& ed, double ov) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  if (!s) return false;
  Json m = Json::makeObject();
  const double v = r2(std::clamp(ov, 0.0, 1.5));
  if (std::abs(v - s->ov) < 1e-9) return false;
  m.set("ov", v > 0 ? Json(v) : Json());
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

bool placeShop(Editor& ed, double x, double z) {
  const std::optional<BuildingSpec> s = buildingNow(ed);
  size_t wall = 0;
  double u = 0;
  if (!s || !nearestWall(*s, x, z, wall, u)) return false;
  Json m = Json::makeObject();
  Json b = Json::makeArray();
  for (const double v : {static_cast<double>(wall), r2(u), s->shop ? s->shop->at(2) : 4.0, s->shop ? s->shop->at(3) : 2.6}) b.push(Json(v));
  m.set("shop", std::move(b));
  return changeBuilding(ed, m, "ed.step.facade");
}

// --- a new house ---

std::array<double, 2> snapCorner(const std::vector<double>& taps, double x, double z) {
  const size_t n = taps.size() / 2;
  if (n < 2) return {x, z};
  const double ax = taps[(n - 2) * 2], az = taps[(n - 2) * 2 + 1], bx = taps[(n - 1) * 2], bz = taps[(n - 1) * 2 + 1];
  const double lx = bx - ax, lz = bz - az, l = std::hypot(lx, lz);
  const double dx = x - bx, dz = z - bz, d = std::hypot(dx, dz);
  if (l < 0.3 || d < 0.3) return {x, z};
  // (how far from a right angle the new side is: its share along the last one)
  const double along = (dx * lx + dz * lz) / (l * d);
  if (std::abs(along) > std::sin(10 * 3.141592653589793 / 180)) return {x, z};
  // the new side at the right angle, as long as it is across the last
  const double ux = -lz / l, uz = lx / l, across = dx * ux + dz * uz;
  return {bx + ux * across, bz + uz * across};
}

std::vector<double> houseOutline(const std::vector<double>& taps) {
  std::vector<double> p;
  for (size_t i = 0; i + 1 < taps.size(); i += 2) {
    const std::array<double, 2> c = snapCorner(p, taps[i], taps[i + 1]);
    p.insert(p.end(), {c[0], c[1]});
  }
  if (p.size() < 6) return {};
  // three corners with a right angle between them: a rectangle
  if (p.size() == 6) {
    const double ax = p[0], az = p[1], bx = p[2], bz = p[3], cx = p[4], cz = p[5];
    const double ux = ax - bx, uz = az - bz, vx = cx - bx, vz = cz - bz;
    const double lu = std::hypot(ux, uz), lv = std::hypot(vx, vz);
    if (lu > 0.3 && lv > 0.3 && std::abs((ux * vx + uz * vz) / (lu * lv)) < std::sin(10 * 3.141592653589793 / 180)) p.insert(p.end(), {ax + vx, az + vz});
  }
  // the last corner's angle and the first's: at the right angle where they are near it (the outline closes)
  if (p.size() >= 8) {
    const size_t n = p.size() / 2;
    std::vector<double> head(p.begin(), p.end() - 2);
    const std::array<double, 2> c = snapCorner(head, p[(n - 1) * 2], p[(n - 1) * 2 + 1]);
    // (only if it then stands at the right angle to the first side too, or near enough as it was)
    const double fx = p[2] - p[0], fz = p[3] - p[1], gx = p[0] - c[0], gz = p[1] - c[1];
    const double lf = std::hypot(fx, fz), lg = std::hypot(gx, gz);
    if (lf > 0.3 && lg > 0.3 && std::abs((fx * gx + fz * gz) / (lf * lg)) < std::sin(10 * 3.141592653589793 / 180)) {
      p[(n - 1) * 2] = c[0];
      p[(n - 1) * 2 + 1] = c[1];
    }
  }
  for (double& v : p) v = r2(v);
  p = plainRing(p);
  if (p.size() < 6 || !simple(p) || std::abs(ringArea(p)) < 4) return {};
  return p;
}

bool addBuilding(Editor& ed, const std::vector<double>& outline, int storeys, const std::string& roof) {
  if (!ed.host().tiles || !ed.host().patches) return false;
  std::vector<double> p = houseOutline(outline);
  if (p.size() < 6) return false;
  // (not in other buildings: cut back at their walls)
  p = clipToNeighbours(p, neighbours(ed, p, patch::Ref()));
  if (p.size() < 6) return false;
  double cx = 0, cz = 0;
  middleOf(p, cx, cz);
  const std::string key = tileKey(gridIndex(cx, TILE), gridIndex(cz, TILE));
  if (!ed.host().tiles->tiles.count(key)) return false;
  BuildingSpec s;
  s.p = p;
  s.h = storeysHeight(std::clamp(storeys, 1, 40));
  // (a house's walls and roof in the colours the map's build gives a house there)
  const double seed = gen::buildingSeed(cx, cz);
  const gen::RGB wc = gen::paletteWall(BS_WALL_HOUSE, seed);
  s.wc = hexOf(wc[0], wc[1], wc[2]);
  s.st = BS_WALL_HOUSE;
  const bool pitched = roof != "flat" && knownRoof(roof) && roofFits(p, roof);
  s.roof = pitched ? roof : "flat";
  if (pitched) {
    s.r = r2(std::min(3.5, roofLimit(p, roof, -1)));
    s.rs = BS_ROOF_TILES;
    const gen::RGB rc = gen::paletteRoof("tile", seed + 7);
    s.rc = hexOf(rc[0], rc[1], rc[2]);
  } else {
    s.r = 0;
    s.rs = BS_ROOF_FLAT;
    const gen::RGB rc = gen::paletteRoof("flat", seed + 7);
    s.rc = hexOf(rc[0], rc[1], rc[2]);
  }
  patch::Op o;
  o.op = "add";
  o.id = ed.session.newThingId();
  o.k = "building";
  o.v = specRecord(s);
  o.v.set("tile", Json(key));
  Step step;
  step.label = "ed.step.add";
  step.what = "building";
  step.ops = {o};
  patch::Ref made = ed.session.madeRef("building", o.id);
  made.tile = key;
  made.at = {r2(cx), r2(cz)};
  return ed.apply(std::move(step), made);
}

double storeysHeight(int storeys) { return std::max(1, storeys) * 2.9 + 0.4; }
int storeysOf(double h) { return std::max(1, static_cast<int>(std::lround((h - 0.4) / 2.9))); }

}  // namespace fs::ed
