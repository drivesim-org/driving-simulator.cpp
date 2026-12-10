// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's side of game content (docs/EDITOR.md 5.8; lane C, S7 – patch/content.h): the prices
 * of the fuels at a station, set routes, road-works sites at an exact place.  Each is one `content`
 * operation; one that is changed is written anew – the old one deleted, by whichever patch – as a
 * note or an area is, which folds away inside one patch.
 */
#include "editor/editor.h"
#include "editor/tools/content26.h"  // (2.6 lane x)

#include <algorithm>
#include <cmath>

#include "world/world.h"

namespace fs::ed {

namespace {

/** a text of a route as it is kept: one line, no control characters, at most `max` bytes (whole characters) */
std::string cleanWords(const std::string& text, size_t max) {
  std::string out;
  for (char c : text) out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
  while (!out.empty() && out.back() == ' ') out.pop_back();
  size_t from = 0;
  while (from < out.size() && out[from] == ' ') from++;
  out = out.substr(from);
  if (out.size() > max) {
    out.resize(max);
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
    if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80) != 0) out.pop_back();
  }
  return out;
}

/** an id for a new route: "r-" and ten letters and digits (not from the game's seeded stream – as a patch's id) */
std::string newRouteId() {
  const std::string id = patch::newPatchId();
  std::string out = "r-";
  for (size_t i = 2; i < id.size() && out.size() < 12; i++) out += id[i];
  return out;
}

}  // namespace

const patch::Content& Editor::content() const {
  if (host_.patches) content_.sync(*host_.patches);
  return content_;
}

void Editor::queueRoadAt(double x, double z) {
  if (!host_.map) return;
  const World& world = host_.map->world;
  int best = -1;
  double bestD = 15;
  world.segmentsInBox(x - 15, z - 15, x + 15, z + 15, [&](Edge& e, int seg) {
    const std::vector<double>& p = e.pl.pts;
    const size_t i = static_cast<size_t>(seg) * 3;
    if (i + 5 >= p.size()) return;
    const double ax = p[i], az = p[i + 2], dx = p[i + 3] - ax, dz = p[i + 5] - az;
    const double l2 = dx * dx + dz * dz;
    const double t = l2 > 0 ? std::max(0.0, std::min(1.0, ((x - ax) * dx + (z - az) * dz) / l2)) : 0;
    const double d = std::hypot(x - (ax + dx * t), z - (az + dz * t));
    if (d < bestD) {
      bestD = d;
      best = e.id;
    }
  });
  if (best < 0) return;
  patch::Ref r;
  r.k = "edge";
  r.n = best;
  netQueue_.push_back(std::move(r));
}

bool Editor::setFuelPrice(const std::string& osm, double x, double z, const std::string& fuel, std::optional<double> price) {
  if (fuel.empty() || !(x == x) || !(z == z)) return false;
  if (price && !(*price > 0 && *price < 100)) return false;
  const patch::FuelPriceRule* now = content().station(osm, x, z);
  patch::FuelPriceRule next;
  if (now) next = *now;
  next.osm = osm;
  next.x = x;
  next.z = z;
  const auto had = next.prices.find(fuel);
  if (price) {
    const double p = std::round(*price * 1000) / 1000;
    if (had != next.prices.end() && std::abs(had->second - p) < 1e-9) return false;
    next.prices[fuel] = p;
  } else {
    if (had == next.prices.end()) return false;
    next.prices.erase(had);
  }
  Step s;
  s.label = "ed.step.set";
  s.what = "price";
  if (now && !now->p.empty()) s.ops.push_back(patch::contentGone("price", now->p, now->x, now->z));
  // (a station none of whose fuels has a set price any more has no entry – 2.6 lane x: unless an offset or what it sells is said)
  if (!next.prices.empty() || !next.off.empty() || !next.sells.empty() || next.sign /* 2.6.x lane editor */) s.ops.push_back(patch::priceOp(session.newThingId(), next));
  if (s.ops.empty()) return false;
  commit(std::move(s));
  changed();
  return true;
}

bool Editor::putRoute(patch::RouteRule route) {
  route.name = cleanWords(route.name, 120);
  route.desc = cleanWords(route.desc, 400);
  // (2.6 lane x: its words in other languages – a language with neither is left out)
  for (auto it = route.words.begin(); it != route.words.end();) {
    it->second.first = cleanWords(it->second.first, 120);
    it->second.second = cleanWords(it->second.second, 400);
    if (it->second.first.empty() && it->second.second.empty()) it = route.words.erase(it);
    else ++it;
  }
  if (route.kind != "exam" && route.kind != "tour") route.kind.clear();
  if (!route.off && route.points.size() < 2) return false;
  if (route.off && route.replaces.empty()) return false;
  if (route.points.size() > 40) route.points.resize(40);
  const patch::RouteRule* old = nullptr;
  for (const patch::RouteRule& r : content().routes)
    if (!route.p.empty() && r.p == route.p) old = &r;
  if (!route.p.empty() && !old) return false;
  if (route.id.empty()) route.id = old ? old->id : !route.replaces.empty() ? route.replaces : newRouteId();
  if (!patch::validRouteId(route.id)) return false;
  Step s;
  s.label = old ? "ed.step.set" : "ed.step.add";
  s.what = "route";
  if (old) s.ops.push_back(patch::contentGone("route", old->p, JS_NAN, JS_NAN));
  s.ops.push_back(patch::routeOp(session.newThingId(), route));
  commit(std::move(s));
  changed();
  return true;
}

bool Editor::removeRoute(const std::string& p) {
  for (const patch::RouteRule& r : content().routes) {
    if (r.p != p || p.empty()) continue;
    Step s;
    s.label = "ed.step.delete";
    s.what = "route";
    s.ops = {patch::contentGone("route", p, JS_NAN, JS_NAN)};
    commit(std::move(s));
    changed();
    return true;
  }
  return false;
}

bool Editor::addWorks(double x, double z, double len) {
  if (!(x == x) || !(z == z)) return false;
  patch::WorksSite site;
  site.x = x;
  site.z = z;
  site.len = std::max(10.0, std::min(400.0, len));
  Step s;
  s.label = "ed.step.add";
  s.what = "works";
  // (one site at a place: another one within a metre is this one, changed)
  if (const patch::WorksSite* there = content().worksNear(x, z, 1); there && !there->p.empty()) s.ops.push_back(patch::contentGone("works", there->p, there->x, there->z));
  s.ops.push_back(patch::worksOp(session.newThingId(), site));
  commit(std::move(s));
  changed();
  return true;
}

bool Editor::setWorks(const std::string& p, double x, double z, double len) {
  for (const patch::WorksSite& w : content().works) {
    if (w.p != p || p.empty()) continue;
    patch::WorksSite site;
    site.x = x;
    site.z = z;
    site.len = std::max(10.0, std::min(400.0, len));
    if (std::hypot(w.x - site.x, w.z - site.z) < 0.01 && std::abs(w.len - site.len) < 0.01) return false;
    Step s;
    s.label = "ed.step.set";
    s.what = "works";
    s.ops = {patch::contentGone("works", p, w.x, w.z), patch::worksOp(session.newThingId(), site)};
    commit(std::move(s));
    changed();
    return true;
  }
  return false;
}

bool Editor::removeWorks(const std::string& p) {
  for (const patch::WorksSite& w : content().works) {
    if (w.p != p || p.empty()) continue;
    Step s;
    s.label = "ed.step.delete";
    s.what = "works";
    s.ops = {patch::contentGone("works", p, w.x, w.z)};
    commit(std::move(s));
    changed();
    return true;
  }
  return false;
}

// --- 2.6 lane x: an offset from the price a station would have; what it sells (editor/tools/content26.h) ---

namespace {

bool putStation(Editor& ed, const patch::FuelPriceRule* now, const patch::FuelPriceRule& next) {
  Step s;
  s.label = "ed.step.set";
  s.what = "price";
  if (now && !now->p.empty()) s.ops.push_back(patch::contentGone("price", now->p, now->x, now->z));
  if (!next.prices.empty() || !next.off.empty() || !next.sells.empty() || next.sign /* 2.6.x lane editor */) s.ops.push_back(patch::priceOp(ed.session.newThingId(), next));
  if (s.ops.empty()) return false;
  return ed.apply(std::move(s));
}

}  // namespace

bool setFuelOffset(Editor& ed, const std::string& osm, double x, double z, const std::string& fuel, double euros) {
  if (fuel.empty() || !(x == x) || !(z == z) || !(euros == euros)) return false;
  euros = std::round(std::clamp(euros, -2.0, 2.0) * 1000) / 1000;
  const patch::FuelPriceRule* now = ed.content().station(osm, x, z);
  patch::FuelPriceRule next;
  if (now) next = *now;
  next.osm = osm;
  next.x = x;
  next.z = z;
  const auto had = next.off.find(fuel);
  const double was = had == next.off.end() ? 0 : had->second;
  if (std::abs(was - euros) < 1e-9) return false;
  if (std::abs(euros) < 1e-9) next.off.erase(fuel);
  else next.off[fuel] = euros;
  return putStation(ed, now, next);
}

bool setStationSells(Editor& ed, const std::string& osm, double x, double z, const std::vector<std::string>& fuels) {
  if (!(x == x) || !(z == z)) return false;
  const patch::FuelPriceRule* now = ed.content().station(osm, x, z);
  patch::FuelPriceRule next;
  if (now) next = *now;
  next.osm = osm;
  next.x = x;
  next.z = z;
  if (next.sells == fuels) return false;
  next.sells = fuels;
  return putStation(ed, now, next);
}

// --- 2.6 lane x: end ---

// --- 2.6.x lane editor: the price sign moved ---
bool setStationSign(Editor& ed, const std::string& osm, double x, double z, std::optional<std::array<double, 3>> sign) {
  if (!(x == x) || !(z == z)) return false;
  if (sign) {
    auto& [sx, sz, yaw] = *sign;
    if (!(sx == sx) || !(sz == sz) || !(yaw == yaw) || std::hypot(sx - x, sz - z) >= 150) return false;
    sx = std::round(sx * 100) / 100;
    sz = std::round(sz * 100) / 100;
    yaw = std::remainder(yaw, 2 * 3.14159265358979323846);
    yaw = std::round(yaw * 1000) / 1000;
  }
  const patch::FuelPriceRule* now = ed.content().station(osm, x, z);
  patch::FuelPriceRule next;
  if (now) next = *now;
  next.osm = osm;
  next.x = x;
  next.z = z;
  if (next.sign == sign) return false;
  next.sign = sign;
  return putStation(ed, now, next);
}
// --- 2.6.x lane editor: end ---

}  // namespace fs::ed
