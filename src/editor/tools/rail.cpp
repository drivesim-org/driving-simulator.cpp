// SPDX-License-Identifier: AGPL-3.0-only
// Rails, stops and lines in the editor (docs/EDITOR.md 5.8; N3, N4 – 2.4, lane t).  Level crossings and their signs as
// tools/mapgen/control.ts (CrossingJson, w 6) and tools/mapgen/signs.ts crossingSigns (201-50 at 4.5 m, 151 at 140 m)
// make them; the rails' tops as tools/mapgen/rails.ts railY.
#include "editor/tools/rail.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <limits>
#include <set>
#include <cstdio>
#include <cstdlib>

#include "core/geom.h"
#include "editor/tools/footpath.h"  // (2.5.0, lane z: strokeOutline)
#include "world/cover.h"
#include "render/tiles.h"
#include "world/loader.h"
#include "world/world.h"

namespace fs::ed {

namespace {

constexpr double INF_M = std::numeric_limits<double>::infinity();
/** the distance between the middles of the two tracks of a double track, and how long the second takes to come in */
constexpr double TRACK_GAP = 3.6;
constexpr double TAPER = 30;
/** ends of a new track this near a track join it */
constexpr double JOIN_REACH = 4;

double r2(double v) { return std::round(v * 100) / 100; }

/** (FS_RAIL_TRACE=1: the steps said on stdout – for the real-map test in CI) */
void trace(const char* what) {
  static const bool on = std::getenv("FS_RAIL_TRACE") != nullptr;
  if (on) std::printf("[rail] %s\n", what);
}

std::vector<double> cumOf(const std::vector<double>& p) {
  const size_t n = p.size() / 3;
  std::vector<double> c(n, 0);
  for (size_t i = 1; i < n; i++) c[i] = c[i - 1] + std::hypot(p[i * 3] - p[i * 3 - 3], p[i * 3 + 2] - p[i * 3 - 1]);
  return c;
}

struct OnTrack {
  double s = 0;
  double d = INF_M;
  double off = 0;
  double x = 0, y = 0, z = 0;
  double tx = 1, tz = 0;
};

OnTrack nearestOn(const std::vector<double>& p, const std::vector<double>& cum, double x, double z) {
  OnTrack best;
  const size_t n = p.size() / 3;
  for (size_t i = 1; i < n; i++) {
    const double ax = p[i * 3 - 3], az = p[i * 3 - 1], dx = p[i * 3] - ax, dz = p[i * 3 + 2] - az;
    const double l2 = dx * dx + dz * dz;
    if (l2 < 1e-9) continue;
    const double u = std::clamp(((x - ax) * dx + (z - az) * dz) / l2, 0.0, 1.0);
    const double qx = ax + dx * u, qz = az + dz * u;
    const double d = std::hypot(qx - x, qz - z);
    if (d < best.d) {
      const double l = std::sqrt(l2);
      best.d = d;
      best.s = cum[i - 1] + l * u;
      best.x = qx;
      best.z = qz;
      best.y = p[i * 3 - 2] + (p[i * 3 + 1] - p[i * 3 - 2]) * u;
      best.tx = dx / l;
      best.tz = dz / l;
      best.off = ((x - ax) * dz - (z - az) * dx) / l;
    }
  }
  return best;
}

std::array<double, 3> pointAt(const std::vector<double>& p, const std::vector<double>& cum, double s) {
  const size_t n = p.size() / 3;
  if (n == 0) return {0, 0, 0};
  for (size_t i = 1; i < n; i++)
    if (cum[i] >= s || i == n - 1) {
      const double l = cum[i] - cum[i - 1];
      const double t = l > 0 ? std::clamp((s - cum[i - 1]) / l, 0.0, 1.0) : 0;
      return {p[i * 3 - 3] + (p[i * 3] - p[i * 3 - 3]) * t, p[i * 3 - 2] + (p[i * 3 + 1] - p[i * 3 - 2]) * t, p[i * 3 - 1] + (p[i * 3 + 2] - p[i * 3 - 1]) * t};
    }
  return {p[0], p[1], p[2]};
}

/** a flat line (x, z, …) smoothed (Chaikin, the ends kept) and laid a point every `step` metres */
std::vector<double> smoothLine(std::vector<double> xz, double step) {
  for (int round = 0; round < 3 && xz.size() >= 6; round++) {
    std::vector<double> out{xz[0], xz[1]};
    for (size_t i = 0; i + 3 < xz.size(); i += 2) {
      const double ax = xz[i], az = xz[i + 1], bx = xz[i + 2], bz = xz[i + 3];
      if (i > 0) out.insert(out.end(), {ax * 0.75 + bx * 0.25, az * 0.75 + bz * 0.25});
      if (i + 4 < xz.size()) out.insert(out.end(), {ax * 0.25 + bx * 0.75, az * 0.25 + bz * 0.75});
    }
    out.insert(out.end(), {xz[xz.size() - 2], xz[xz.size() - 1]});
    xz = std::move(out);
  }
  // resampled
  std::vector<double> cum(xz.size() / 2, 0);
  for (size_t i = 1; i < cum.size(); i++) cum[i] = cum[i - 1] + std::hypot(xz[i * 2] - xz[i * 2 - 2], xz[i * 2 + 1] - xz[i * 2 - 1]);
  const double len = cum.empty() ? 0 : cum.back();
  std::vector<double> out;
  const int n = std::max(1, static_cast<int>(std::ceil(len / step)));
  size_t seg = 1;
  for (int k = 0; k <= n; k++) {
    const double s = len * k / n;
    while (seg + 1 < cum.size() && cum[seg] < s) seg++;
    if (cum.size() < 2) break;
    const double l = cum[seg] - cum[seg - 1];
    const double t = l > 0 ? std::clamp((s - cum[seg - 1]) / l, 0.0, 1.0) : 0;
    out.insert(out.end(), {xz[seg * 2 - 2] + (xz[seg * 2] - xz[seg * 2 - 2]) * t, xz[seg * 2 - 1] + (xz[seg * 2 + 1] - xz[seg * 2 - 1]) * t});
  }
  return out;
}

Json obj(std::initializer_list<std::pair<const char*, Json>> members) {
  Json o = Json::makeObject();
  for (const auto& [k, v] : members) o.set(k, v);
  return o;
}

Json numbersJson(const std::vector<double>& v) {
  Json a = Json::makeArray();
  for (double x : v) a.push(Json(x));
  return a;
}

Json decksJson(const std::vector<patch::RailDeck>& d) {
  Json a = Json::makeArray();
  for (const patch::RailDeck& k : d) {
    a.push(Json(r2(k.s0)));
    a.push(Json(r2(k.s1)));
  }
  return a;
}

Json edgeCrossing(const CrossingJson& c) {
  Json j = Json::makeObject();
  j.set("s", Json(c.s));
  j.set("k", Json(c.k));
  j.set("w", Json(c.w));
  if (c.isl) j.set("isl", Json(1));
  if (c.sc) j.set("sc", Json(*c.sc));
  if (c.g) j.set("g", Json(*c.g));
  return j;
}

}  // namespace

const std::vector<std::pair<int, std::string>>& stopLooks() {
  static const auto* looks = new std::vector<std::pair<int, std::string>>{
      {STOP_FLAG_SHELTER, "shelter"}, {STOP_FLAG_BENCH, "bench"}, {STOP_FLAG_BIN, "bin"}, {STOP_FLAG_BOARD, "board"}, {STOP_FLAG_TACTILE, "tactile"}, {STOP_FLAG_LIT, "lit"},
  };
  return *looks;
}

RailEditor::RailEditor(Editor& editor, patch::TransitEdits& edits) : ed_(editor), te_(edits) {}

const patch::TransitResult& RailEditor::now() {
  if (ed_.host().patches) te_.sync(*ed_.host().patches);
  return te_.result;
}

// ------------------------------------------------------------------ what is where

int RailEditor::railNear(double x, double z, double reach, double* s) {
  const patch::TransitResult& r = now();
  if (!r.rails) return -1;
  int best = -1;
  double bd = reach;
  for (size_t i = 0; i < r.rails->size(); i++) {
    const std::vector<double>& p = (*r.rails)[i].p;
    if (p.size() < 6) continue;
    const OnTrack o = nearestOn(p, cumOf(p), x, z);
    if (o.d <= bd) {
      bd = o.d;
      best = static_cast<int>(i);
      if (s) *s = o.s;
    }
  }
  return best;
}

int RailEditor::stopNear(double x, double z, double reach) {
  const patch::TransitResult& r = now();
  if (!r.stops) return -1;
  int best = -1;
  double bd = reach;
  for (size_t i = 0; i < r.stops->places.size(); i++) {
    const auto& pl = r.stops->places[i];
    if (std::get<2>(pl) == 0) continue;
    double d = std::hypot(std::get<3>(pl) - x, std::get<4>(pl) - z);
    for (const auto& pole : r.stops->poles)
      if (std::get<0>(pole) == static_cast<int>(i)) d = std::min(d, std::hypot(std::get<1>(pole) - x, std::get<2>(pole) - z));
    if (d <= bd) {
      bd = d;
      best = static_cast<int>(i);
    }
  }
  return best;
}

std::optional<Thing> RailEditor::railThing(int piece, double x, double y, double z) {
  const patch::TransitResult& r = now();
  if (!r.rails || piece < 0 || piece >= static_cast<int>(r.rails->size())) return std::nullopt;
  const RailJson& rj = (*r.rails)[static_cast<size_t>(piece)];
  Thing t;
  t.kind = "rail";
  t.ref = patch::railRef(r, piece);
  const OnTrack o = nearestOn(rj.p, cumOf(rj.p), x, z);
  t.x = o.d < INF_M ? o.x : x;
  t.y = o.d < INF_M ? o.y : y;
  t.z = o.d < INF_M ? o.z : z;
  t.record = obj({{"k", Json(rj.k)}, {"e", Json(rj.e ? *rj.e : -1)}, {"s", Json(r2(o.s))}});
  std::string refs;
  for (int l : linesOn(piece)) {
    const std::string& ref = r.lines->lines[static_cast<size_t>(l)].ref;
    if (refs.find(ref) != std::string::npos) continue;
    refs += (refs.empty() ? "" : " · ") + ref;
  }
  t.label = refs;
  return t;
}

std::optional<Thing> RailEditor::stopThing(int place) {
  const patch::TransitResult& r = now();
  if (!r.stops || place < 0 || place >= static_cast<int>(r.stops->places.size())) return std::nullopt;
  const auto& pl = r.stops->places[static_cast<size_t>(place)];
  if (std::get<2>(pl) == 0) return std::nullopt;
  Thing t;
  t.kind = "stop";
  t.ref = patch::stopRef(r, place);
  t.x = std::get<3>(pl);
  t.z = std::get<4>(pl);
  const double y = ed_.standAt(t.x, t.z);
  t.y = y == y ? y : 0;
  int look = 0;
  for (const auto& pole : r.stops->poles)
    if (std::get<0>(pole) == place) look |= std::get<3>(pole);
  t.record = obj({{"name", Json(std::get<0>(pl))}, {"kind", Json(std::get<2>(pl))}, {"look", Json(look)}});
  t.label = std::get<0>(pl);
  return t;
}

std::optional<Thing> RailEditor::lineThing(int line) {
  const patch::TransitResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size())) return std::nullopt;
  const LineJson& l = r.lines->lines[static_cast<size_t>(line)];
  Thing t;
  t.kind = "line";
  t.ref = patch::lineRef(r, line);
  const std::vector<patch::LineCall>& calls = r.calls[static_cast<size_t>(line)];
  if (!calls.empty()) {
    t.x = calls[0].x;
    t.z = calls[0].z;
    const double y = ed_.standAt(t.x, t.z);
    t.y = y == y ? y : 0;
  }
  t.record = obj({{"ref", Json(l.ref)}, {"colour", Json(l.colour)}, {"to", Json(l.to)}});
  t.label = l.ref + (l.to.empty() ? "" : " → " + l.to);
  return t;
}

std::optional<Thing> RailEditor::find(const patch::Ref& ref) {
  const patch::TransitResult& r = now();
  if (ref.k == "rail") {
    const int i = patch::findRail(r, ref);
    if (i < 0) return std::nullopt;
    const std::vector<double>& p = (*r.rails)[static_cast<size_t>(i)].p;
    const std::vector<double> cum = cumOf(p);
    const std::array<double, 3> m = pointAt(p, cum, cum.empty() ? 0 : cum.back() / 2);
    return railThing(i, m[0], m[1], m[2]);
  }
  if (ref.k == "stop") return stopThing(patch::findStop(r, ref));
  if (ref.k == "line") return lineThing(patch::findLine(r, ref));
  return std::nullopt;
}

std::vector<int> RailEditor::linesOn(int piece) {
  const patch::TransitResult& r = now();
  std::vector<int> out;
  if (!r.lines) return out;
  for (size_t i = 0; i < r.lines->lines.size(); i++)
    for (const auto& [p, d] : r.lines->lines[i].paths)
      if (p == piece) {
        out.push_back(static_cast<int>(i));
        break;
      }
  return out;
}

std::vector<int> RailEditor::linesAt(int place) {
  const patch::TransitResult& r = now();
  std::vector<int> out;
  if (!r.stops || place < 0 || place >= static_cast<int>(r.stops->places.size())) return out;
  const auto& pl = r.stops->places[static_cast<size_t>(place)];
  for (size_t i = 0; i < r.calls.size(); i++)
    for (const patch::LineCall& c : r.calls[i])
      if (c.name == std::get<0>(pl) && std::hypot(c.x - std::get<3>(pl), c.z - std::get<4>(pl)) < 60) {
        out.push_back(static_cast<int>(i));
        break;
      }
  return out;
}

int RailEditor::twinOf(int piece) {
  const patch::TransitResult& r = now();
  if (!r.rails || piece < 0 || piece >= static_cast<int>(r.rails->size())) return -1;
  const std::vector<double>& p = (*r.rails)[static_cast<size_t>(piece)].p;
  const size_t n = p.size() / 3;
  if (n < 2) return -1;
  const std::vector<double> cum = cumOf(p);
  const std::array<double, 3> m = pointAt(p, cum, cum.back() / 2);
  for (size_t i = 0; i < r.rails->size(); i++) {
    if (static_cast<int>(i) == piece) continue;
    const std::vector<double>& q = (*r.rails)[i].p;
    const size_t k = q.size() / 3;
    if (k < 2) continue;
    const bool fwd = std::hypot(q[0] - p[0], q[2] - p[2]) < 1 && std::hypot(q[(k - 1) * 3] - p[(n - 1) * 3], q[(k - 1) * 3 + 2] - p[(n - 1) * 3 + 2]) < 1;
    const bool back = std::hypot(q[0] - p[(n - 1) * 3], q[2] - p[(n - 1) * 3 + 2]) < 1 && std::hypot(q[(k - 1) * 3] - p[0], q[(k - 1) * 3 + 2] - p[2]) < 1;
    if (!fwd && !back) continue;
    const OnTrack o = nearestOn(q, cumOf(q), m[0], m[2]);
    if (o.d >= 2 && o.d <= 9) return static_cast<int>(i);
  }
  return -1;
}

double RailEditor::railTop(double x, double z) {
  double g = ed_.host().tiles ? ed_.host().tiles->heightAt(x, z) : JS_NAN;
  if (!(g == g)) g = ed_.standAt(x, z);
  if (!(g == g)) g = 0;
  double foot = g;
  if (ed_.host().map) {
    SurfaceHit hit;
    if (ed_.host().map->world.surfaceAt(x, z, g + 1.5, hit) && hit.zone == 0) foot = std::max(g, hit.y - 0.11);
  }
  return foot + 0.125;
}

bool RailEditor::step(const std::string& label, const std::string& what, std::vector<patch::Op> ops, const patch::Ref& select) {
  if (ops.empty()) return false;
  Step s;
  s.label = label;
  s.what = what;
  s.ops = std::move(ops);
  return ed_.apply(std::move(s), select);
}

// ------------------------------------------------------------------ level crossings

void RailEditor::crossings(const std::vector<double>& line, int kind, bool remove, std::vector<patch::Op>& ops) {
  if (!ed_.host().map || line.size() < 6) return;
  World& w = ed_.host().map->world;
  // (the roads crossed, and where on them)
  struct Hit {
    Edge* e;
    double s;
    double x, z;
  };
  std::vector<Hit> hits;
  const size_t n = line.size() / 3;
  for (size_t i = 1; i < n; i++) {
    const double ax = line[i * 3 - 3], az = line[i * 3 - 1], bx = line[i * 3], bz = line[i * 3 + 2];
    w.segmentsInBox(std::min(ax, bx) - 1, std::min(az, bz) - 1, std::max(ax, bx) + 1, std::max(az, bz) + 1, [&](Edge& e, int seg) {
      const Polyline3& pl = e.pl;
      if (seg < 0 || static_cast<size_t>(seg + 1) >= pl.cum.size()) return;
      const double cx = pl.pts[static_cast<size_t>(seg) * 3], cz = pl.pts[static_cast<size_t>(seg) * 3 + 2], dx = pl.pts[static_cast<size_t>(seg) * 3 + 3], dz = pl.pts[static_cast<size_t>(seg) * 3 + 5];
      const LineHit h = segSeg(ax, az, bx, bz, cx, cz, dx, dz);
      if (!h) return;
      const double s = pl.cum[static_cast<size_t>(seg)] + (pl.cum[static_cast<size_t>(seg) + 1] - pl.cum[static_cast<size_t>(seg)]) * h.u;
      const double x = ax + (bx - ax) * h.t, z = az + (bz - az) * h.t;
      for (const Hit& o : hits)
        if (o.e == &e && std::abs(o.s - s) < 0.5) return;
      hits.push_back(Hit{&e, s, x, z});
    });
  }
  std::vector<double> cum = cumOf(line);
  std::set<int> done;
  for (const Hit& h : hits) {
    Edge& e = *h.e;
    if (done.count(e.id)) continue;
    if (e.lanesF + e.lanesB == 0 || (e.flags & (EF_BRIDGE | EF_TUNNEL)) || e.layer != 0) continue;
    // (on the level: the rails' foot by the road's surface – a track on a bridge over it, or a road over it, is none)
    const OnTrack on = nearestOn(line, cum, h.x, h.z);
    const double road = w.edgeY(e, h.s, h.x, h.z);
    if (std::abs(on.y - 0.125 - (road - 0.11)) > 1.2) continue;
    // (the crossings of this road and this track: one each)
    std::vector<std::pair<double, double>> here;  // s on the edge of each crossing of this track
    for (const Hit& k : hits)
      if (k.e == &e) here.push_back({k.s, 0});
    done.insert(e.id);
    Json was = Json::makeArray();
    for (const CrossingJson& c : e.xings) was.push(edgeCrossing(c));
    Json now = Json::makeArray();
    bool changed = false;
    std::vector<double> added;
    if (remove) {
      for (const CrossingJson& c : e.xings) {
        bool ours = false;
        if (c.k == XING_RAIL || c.k == XING_TRAM)
          for (const auto& [s, unused] : here) ours = ours || std::abs(c.s - s) < 2.5;
        if (ours) changed = true;
        else now.push(edgeCrossing(c));
      }
    } else {
      std::vector<CrossingJson> list(e.xings.begin(), e.xings.end());
      for (const auto& [s, unused] : here) {
        bool there = false;
        for (const CrossingJson& c : list) there = there || ((c.k == XING_RAIL || c.k == XING_TRAM) && std::abs(c.s - s) < 2.5);
        if (there) continue;
        CrossingJson c;
        c.e = e.id;
        c.s = std::round(s * 10) / 10;
        c.k = kind == RAIL_TRAIN ? XING_RAIL : XING_TRAM;
        c.w = 6;
        list.push_back(c);
        added.push_back(c.s);
        changed = true;
      }
      std::stable_sort(list.begin(), list.end(), [](const CrossingJson& a, const CrossingJson& b) { return a.s < b.s; });
      for (const CrossingJson& c : list) now.push(edgeCrossing(c));
    }
    if (!changed) continue;
    patch::Op o;
    o.op = "set";
    o.t = ed_.roadRef(e);
    o.v = obj({{"x", now}});
    o.was = obj({{"x", was}});
    ops.push_back(std::move(o));
    // the St Andrew's crosses before it, each way that is driven – and before a railway on a bigger road the warning (signs.ts crossingSigns)
    if (e.tier < 1) continue;
    for (const double s : added) {
      for (const int dir : {1, -1}) {
        if ((dir > 0 ? e.lanesF : e.lanesB) <= 0) continue;
        std::vector<std::pair<double, std::string>> posts{{s - dir * 4.5, "201-50"}};
        if (kind == RAIL_TRAIN && e.tier >= 2 && (dir > 0 ? s > 150 : e.len - s > 150)) posts.push_back({s - dir * 140, "151"});
        for (const auto& [at, code] : posts) {
          if (at < 1 || at > e.len - 1) continue;
          PolySample ps;
          samplePolyline(e.pl, at, ps);
          const double nx = ps.tz, nz = -ps.tx;
          const double side = e.width / 2 + (dir > 0 ? e.swR : e.swL) * 0.5 + 0.6;
          const double x = r2(ps.x - dir * nx * side), z = r2(ps.z - dir * nz * side);
          patch::Op sign;
          sign.op = "add";
          sign.k = "sign";
          sign.id = ed_.session.newThingId();
          sign.v = Json::makeObject();
          sign.v.set("x", Json(x));
          sign.v.set("z", Json(z));
          const double y = ed_.standAt(x, z, ps.y);
          if (y == y) sign.v.set("y", Json(r2(y)));
          sign.v.set("yaw", Json(std::round(std::atan2(dir * ps.tx, dir * ps.tz) * 10000) / 10000));
          sign.v.set("h", Json(2.2));
          Json plates = Json::makeArray();
          plates.push(Json(code));
          sign.v.set("s", std::move(plates));
          ops.push_back(std::move(sign));
        }
      }
    }
  }
}

// ------------------------------------------------------------------ N3: the tracks

std::vector<double> RailEditor::trackLine(const std::vector<double>& taps) {
  if (taps.size() < 4) return {};
  const patch::TransitResult& r = now();
  std::vector<double> xz = taps;
  // an end near a track: on it – and the first metres along it, so that it leaves the track as a switch does
  const auto snap = [&](bool atEnd) {
    const size_t i = atEnd ? xz.size() - 2 : 0;
    const size_t j = atEnd ? xz.size() - 4 : 2;
    double s = 0;
    const int p = railNear(xz[i], xz[i + 1], JOIN_REACH, &s);
    if (p < 0) return;
    const std::vector<double>& pts = (*r.rails)[static_cast<size_t>(p)].p;
    const std::vector<double> cum = cumOf(pts);
    const double len = cum.back();
    if (s < JOIN_REACH) s = 0;
    else if (s > len - JOIN_REACH) s = len;
    const OnTrack o = nearestOn(pts, cum, xz[i], xz[i + 1]);
    const std::array<double, 3> a = pointAt(pts, cum, s);
    xz[i] = a[0];
    xz[i + 1] = a[2];
    // (along the track, towards the next place: a guide point 10 m on)
    const double toward = (xz[j] - a[0]) * o.tx + (xz[j + 1] - a[2]) * o.tz;
    const double sign = toward >= 0 ? 1 : -1;
    if (std::hypot(xz[j] - a[0], xz[j + 1] - a[2]) < 18) return;
    const std::array<double, 2> guide{a[0] + o.tx * sign * 10, a[2] + o.tz * sign * 10};
    xz.insert(xz.begin() + static_cast<long>(atEnd ? xz.size() - 2 : 2), guide.begin(), guide.end());
  };
  snap(false);
  snap(true);
  const std::vector<double> flat = smoothLine(xz, 5);
  std::vector<double> out;
  for (size_t i = 0; i + 1 < flat.size(); i += 2) out.insert(out.end(), {r2(flat[i]), r2(railTop(flat[i], flat[i + 1])), r2(flat[i + 1])});
  return out;
}

bool RailEditor::addTrack(const std::vector<double>& taps, int kind, bool wire, std::string* whyOut) {
  why.clear();
  trace("addTrack: its line");
  const std::vector<double> line = trackLine(taps);
  trace("addTrack: laid");
  const std::vector<double> cum = cumOf(line);
  if (line.size() < 6 || cum.back() < 10) {
    why = "short";
    if (whyOut) *whyOut = why;
    return false;
  }
  const patch::TransitResult& r = now();
  std::vector<patch::Op> ops;
  // the ends on the middle of a track: that track is cut there (two ends on one piece: the second cut on the part it lies on)
  struct Cut {
    int piece;
    double s;
  };
  std::vector<Cut> cuts;
  for (const bool atEnd : {false, true}) {
    const size_t i = atEnd ? line.size() - 3 : 0;
    double s = 0;
    const int p = railNear(line[i], line[i + 2], 0.3, &s);
    if (p < 0) continue;
    const double len = cumOf((*r.rails)[static_cast<size_t>(p)].p).back();
    if (s > 0.5 && s < len - 0.5) cuts.push_back({p, s});
  }
  std::string firstCut;
  double firstS = 0;
  int firstPiece = -1;
  for (const Cut& c : cuts) {
    patch::Op o;
    o.op = "split";
    o.id = ed_.session.newThingId();
    o.v = obj({{"s", Json(r2(c.s))}});
    if (c.piece == firstPiece && c.s > firstS) {
      o.t = ed_.session.madeRef("rail", firstCut);
      o.v = obj({{"s", Json(r2(c.s - firstS))}});
    } else o.t = patch::railRef(r, c.piece);
    if (firstPiece < 0) {
      firstPiece = c.piece;
      firstS = c.s;
      firstCut = o.id;
    }
    ops.push_back(std::move(o));
  }
  patch::Op add;
  add.op = "add";
  add.k = "rail";
  add.id = ed_.session.newThingId();
  add.v = obj({{"k", Json(std::clamp(kind, 0, 2))}, {"e", Json(wire ? 1 : 0)}, {"p", numbersJson(line)}});
  ops.push_back(add);
  trace("addTrack: crossings");
  crossings(line, kind, false, ops);
  trace("addTrack: the step");
  const bool ok = step("ed.step.rail", "", std::move(ops), ed_.session.madeRef("rail", add.id));
  trace("addTrack: done");
  return ok;
}

bool RailEditor::deleteTrack(int piece) {
  const patch::TransitResult& r = now();
  if (!r.rails || piece < 0 || piece >= static_cast<int>(r.rails->size())) return false;
  std::vector<patch::Op> ops;
  patch::Op o;
  o.op = "del";
  o.t = patch::railRef(r, piece);
  ops.push_back(std::move(o));
  crossings((*r.rails)[static_cast<size_t>(piece)].p, (*r.rails)[static_cast<size_t>(piece)].k, true, ops);
  // (2.5.0, lane z: a piece of the map's: its ballast is a colour of the ground's cover (COVER_RAILWAY) – painted over
  //  with the cover beside it, in the same step: an area with the rule `cover` along its line, 4 m wide)
  if (r.railIds[static_cast<size_t>(piece)].rfind("n:", 0) == 0) {
    if (std::optional<patch::Op> cover = ballastCover((*r.rails)[static_cast<size_t>(piece)].p)) ops.push_back(std::move(*cover));
  }
  ed_.select(std::nullopt);
  return step("ed.step.railGone", "", std::move(ops), patch::Ref());
}

std::optional<patch::Op> RailEditor::ballastCover(const std::vector<double>& p) {
  TileManager* tiles = ed_.host().tiles;
  const std::function<int(double, double)> cover = coverAt ? coverAt : tiles ? std::function<int(double, double)>([tiles](double x, double z) { return tiles->coverAt(x, z); }) : nullptr;
  if (!cover || p.size() < 6) return std::nullopt;
  // what lies under the track (ballast?) and beside it (the cover it gets: the most common beside, ballast and
  // roads' asphalt not counted)
  int ballast = 0, seen = 0;
  std::array<int, 18> beside{};
  const size_t n = p.size() / 3;
  for (size_t i = 0; i + 1 < n; i++) {
    const double dx = p[i * 3 + 3] - p[i * 3], dz = p[i * 3 + 5] - p[i * 3 + 2], l = std::hypot(dx, dz);
    if (l < 1e-6) continue;
    const double mx = (p[i * 3] + p[i * 3 + 3]) / 2, mz = (p[i * 3 + 2] + p[i * 3 + 5]) / 2;
    const int here = cover(mx, mz);
    if (here < 0) continue;
    seen++;
    ballast += here == COVER_RAILWAY ? 1 : 0;
    for (const double off : {-7.0, 7.0}) {
      const int c = cover(mx + dz / l * off, mz - dx / l * off);
      if (c >= 0 && c < 18 && c != COVER_RAILWAY && c != COVER_ASPHALT) beside[static_cast<size_t>(c)]++;
    }
  }
  if (seen == 0 || ballast * 2 < seen) return std::nullopt;
  const int cls = static_cast<int>(std::max_element(beside.begin(), beside.end()) - beside.begin());
  std::vector<double> stroke;
  for (size_t i = 0; i < n; i++) stroke.insert(stroke.end(), {p[i * 3], p[i * 3 + 2]});
  const std::vector<double> outline = strokeOutline(stroke, 4);
  if (outline.size() < 6) return std::nullopt;
  patch::Op o;
  o.op = "area";
  o.id = ed_.session.newThingId();
  for (double v : outline) o.p.push_back(std::round(v * 100) / 100);
  o.rule = Json::makeObject();
  o.rule.set("cover", Json(std::string(beside[static_cast<size_t>(cls)] > 0 ? COVER_NAMES[cls] : "meadow")));
  return o;
}

int RailEditor::pointNear(int piece, double x, double z, double reach) {
  const patch::TransitResult& r = now();
  if (!r.rails || piece < 0 || piece >= static_cast<int>(r.rails->size())) return -1;
  const std::vector<double>& p = (*r.rails)[static_cast<size_t>(piece)].p;
  const size_t n = p.size() / 3;
  int best = -1;
  double bd = reach;
  for (size_t i = 1; i + 1 < n; i++) {
    const double d = std::hypot(p[i * 3] - x, p[i * 3 + 2] - z);
    if (d < bd) {
      bd = d;
      best = static_cast<int>(i);
    }
  }
  return best;
}

bool RailEditor::movePoint(int piece, int k, double x, double z) {
  const patch::TransitResult& r = now();
  if (!r.rails || piece < 0 || piece >= static_cast<int>(r.rails->size())) return false;
  std::vector<double> line = (*r.rails)[static_cast<size_t>(piece)].p;
  const size_t n = line.size() / 3;
  if (k <= 0 || k + 1 >= static_cast<int>(n)) return false;
  const std::vector<double> cum = cumOf(line);
  const double len = cum.back(), at = cum[static_cast<size_t>(k)];
  const double dx = x - line[static_cast<size_t>(k) * 3], dz = z - line[static_cast<size_t>(k) * 3 + 2];
  if (std::hypot(dx, dz) < 0.05) return false;
  // (the points beside it follow, the less the further – softly, a cosine; its ends never)
  for (size_t i = 1; i + 1 < n; i++) {
    const double d = std::abs(cum[i] - at);
    if (d >= PULL_REACH) continue;
    const double wgt = 0.5 * (1 + std::cos(PI * d / PULL_REACH)) * std::clamp(std::min(cum[i], len - cum[i]) / 8, 0.0, 1.0);
    line[i * 3] = std::round((line[i * 3] + dx * wgt) * 100) / 100;
    line[i * 3 + 2] = std::round((line[i * 3 + 2] + dz * wgt) * 100) / 100;
    // (the rails' tops on the ground or in the road where they are now – where the ground there is known)
    const double g = ed_.host().tiles ? ed_.host().tiles->heightAt(line[i * 3], line[i * 3 + 2]) : JS_NAN;
    if (g == g) line[i * 3 + 1] = std::round(railTop(line[i * 3], line[i * 3 + 2]) * 100) / 100;
  }
  patch::Op o;
  o.op = "geom";
  o.t = patch::railRef(r, piece);
  o.p = line;
  return step("ed.step.railMoved", "", {std::move(o)}, patch::railRef(r, piece));
}

bool RailEditor::setTrack(int piece, const std::string& key, int value) {
  const patch::TransitResult& r = now();
  if (!r.rails || piece < 0 || piece >= static_cast<int>(r.rails->size()) || (key != "k" && key != "e")) return false;
  const RailJson& rj = (*r.rails)[static_cast<size_t>(piece)];
  const int was = key == "k" ? rj.k : rj.e ? *rj.e : -1;
  if (was == value) return false;
  patch::Op o;
  o.op = "set";
  o.t = patch::railRef(r, piece);
  o.v = obj({{key.c_str(), Json(value)}});
  o.was = obj({{key.c_str(), Json(was)}});
  return step("ed.step.rail", "", {std::move(o)}, patch::railRef(r, piece));
}

bool RailEditor::secondTrack(int piece, std::string* whyOut) {
  why.clear();
  const patch::TransitResult& r = now();
  if (!r.rails || piece < 0 || piece >= static_cast<int>(r.rails->size())) return false;
  if (twinOf(piece) >= 0) why = "twin";
  const RailJson& rj = (*r.rails)[static_cast<size_t>(piece)];
  const std::vector<double> cum = cumOf(rj.p);
  const double len = cum.empty() ? 0 : cum.back();
  if (why.empty() && len < 80) why = "short";
  if (!why.empty()) {
    if (whyOut) *whyOut = why;
    return false;
  }
  // beside it, to its left, drawn the same way; in to its ends over TAPER metres (smoothly)
  std::vector<double> line;
  const int n = std::max(2, static_cast<int>(std::ceil(len / 5)));
  for (int k = 0; k <= n; k++) {
    const double s = len * k / n;
    const double a = std::max(0.0, s - 0.5), b = std::min(len, s + 0.5);
    const std::array<double, 3> pa = pointAt(rj.p, cum, a), pb = pointAt(rj.p, cum, b), at = pointAt(rj.p, cum, s);
    double tx = pb[0] - pa[0], tz = pb[2] - pa[2];
    const double tl = std::hypot(tx, tz);
    if (tl > 0) tx /= tl, tz /= tl;
    const double t = std::clamp(std::min(s, len - s) / TAPER, 0.0, 1.0);
    const double off = TRACK_GAP * t * t * (3 - 2 * t);
    // (left of the way it runs: x east, z south – (tz, −tx))
    const double x = at[0] + tz * off, z = at[2] - tx * off;
    // (its rails' height as the piece's beside it – on a deck or on the ground as that one is)
    line.insert(line.end(), {r2(x), r2(off > 0.5 ? std::max(at[1], railTop(x, z) - (railTop(at[0], at[2]) - at[1])) : at[1]), r2(z)});
  }
  std::vector<patch::Op> ops;
  patch::Op add;
  add.op = "add";
  add.k = "rail";
  add.id = ed_.session.newThingId();
  add.v = obj({{"k", Json(rj.k)}, {"e", Json(rj.e ? *rj.e : 0)}, {"p", numbersJson(line)}, {"twin", patch::refToJson(patch::railRef(r, piece))}});
  const std::vector<patch::RailDeck> dk = decks(piece);
  if (!dk.empty()) add.v.set("deck", decksJson(dk));
  ops.push_back(add);
  crossings(line, rj.k, false, ops);
  return step("ed.step.railTwin", "", std::move(ops), patch::railRef(r, piece));
}

bool RailEditor::singleTrack(int piece) {
  const int t = twinOf(piece);
  if (t < 0) return false;
  const patch::TransitResult& r = now();
  std::vector<patch::Op> ops;
  patch::Op o;
  o.op = "del";
  o.t = patch::railRef(r, t);
  ops.push_back(std::move(o));
  crossings((*r.rails)[static_cast<size_t>(t)].p, (*r.rails)[static_cast<size_t>(t)].k, true, ops);
  return step("ed.step.railSingle", "", std::move(ops), patch::railRef(r, piece));
}

std::vector<patch::RailDeck> RailEditor::decks(int piece) {
  const patch::TransitResult& r = now();
  for (size_t i = 0; i < r.drawn.size(); i++)
    if (r.drawn[i] == piece) return r.decks[i];
  return {};
}

bool RailEditor::layHeights(int piece) {
  const patch::TransitResult& r = now();
  if (!r.rails || piece < 0 || piece >= static_cast<int>(r.rails->size()) || !ed_.host().map) return false;
  const RailJson& rj = (*r.rails)[static_cast<size_t>(piece)];
  World& w = ed_.host().map->world;
  const std::vector<double> cum = cumOf(rj.p);
  const std::vector<patch::RailDeck> dk = decks(piece);
  std::vector<double> line = rj.p;
  const size_t n = line.size() / 3;
  double prev = JS_NAN;
  bool changed = false;
  for (size_t i = 0; i < n; i++) {
    bool onDeck = false;
    for (const patch::RailDeck& d : dk) onDeck = onDeck || (cum[i] > d.s0 && cum[i] < d.s1);
    if (onDeck) continue;
    const double x = line[i * 3], z = line[i * 3 + 2];
    double g = ed_.host().tiles ? ed_.host().tiles->heightAt(x, z) : JS_NAN;
    if (!(g == g)) continue;
    // (the deck nearest the rail before it – a road's bridge of any height –, else the road on the ground, else the ground)
    double foot = g;
    SurfaceHit hit;
    const double ref = prev == prev ? prev + 1.5 : std::max(g, rj.p[i * 3 + 1] - 0.125) + 1.5;
    if (w.surfaceAt(x, z, ref, hit) && hit.zone == 0 && hit.y > g - 0.5) foot = std::max(g, hit.y - 0.11);
    prev = foot;
    const double top = r2(foot + 0.125);
    if (std::abs(top - line[i * 3 + 1]) > 0.04) changed = true;
    line[i * 3 + 1] = top;
  }
  if (!changed) return false;
  patch::Op o;
  o.op = "geom";
  o.t = patch::railRef(r, piece);
  o.p = line;
  return step("ed.step.railHeights", "", {std::move(o)}, patch::railRef(r, piece));
}

bool RailEditor::bridge(int piece, double s0, double s1) {
  const patch::TransitResult& r = now();
  if (!r.rails || piece < 0 || piece >= static_cast<int>(r.rails->size())) return false;
  const RailJson& rj = (*r.rails)[static_cast<size_t>(piece)];
  const std::vector<double> cum = cumOf(rj.p);
  const double len = cum.empty() ? 0 : cum.back();
  s0 = std::clamp(s0, 0.0, len);
  s1 = std::clamp(s1, 0.0, len);
  std::vector<double> line = rj.p;
  std::vector<patch::RailDeck> dk;
  if (s1 > s0 + 5) {
    dk.push_back({s0, s1});
    // a straight deck between the heights at its ends (as the rails lie on the ground there)
    const double y0 = pointAt(rj.p, cum, s0)[1], y1 = pointAt(rj.p, cum, s1)[1];
    for (size_t i = 0; i < cum.size(); i++)
      if (cum[i] > s0 && cum[i] < s1) line[i * 3 + 1] = r2(y0 + (y1 - y0) * (cum[i] - s0) / (s1 - s0));
  } else {
    // no bridge: the rails on what is under them again
    for (size_t i = 0; i < cum.size(); i++) line[i * 3 + 1] = r2(railTop(line[i * 3], line[i * 3 + 2]));
  }
  patch::Op o;
  o.op = "geom";
  o.t = patch::railRef(r, piece);
  o.p = line;
  // (the bridge's stretches as a `set` of their own: a `geom` after an `add` gives it only its line – patch/format.h compact)
  patch::Op deck;
  deck.op = "set";
  deck.t = o.t;
  deck.v = obj({{"deck", decksJson(dk)}});
  deck.was = obj({{"deck", decksJson(decks(piece))}});
  return step("ed.step.railBridge", "", {std::move(o), std::move(deck)}, patch::railRef(r, piece));
}

// ------------------------------------------------------------------ N4: stops and lines

bool RailEditor::addStop(double x, double z, const std::string& name, int kind, int look, std::string* whyOut) {
  why.clear();
  if (name.empty()) why = "name";
  if (why.empty() && !(kind & (STOP_FLAG_TRAM | STOP_FLAG_BUS | STOP_FLAG_RAIL))) why = "kind";
  if (!why.empty()) {
    if (whyOut) *whyOut = why;
    return false;
  }
  patch::Op o;
  o.op = "add";
  o.k = "stop";
  o.id = ed_.session.newThingId();
  Json poles = Json::makeArray();
  Json pole = Json::makeArray();
  for (double v : {r2(x), r2(z), static_cast<double>(kind | look)}) pole.push(Json(v));
  poles.push(std::move(pole));
  o.v = obj({{"name", Json(name)}, {"kind", Json(kind)}, {"x", Json(r2(x))}, {"z", Json(r2(z))}, {"poles", std::move(poles)}});
  const patch::Ref made = ed_.session.madeRef("stop", o.id);
  return step("ed.step.stop", name, {std::move(o)}, made);
}

bool RailEditor::renameStop(int place, const std::string& name) {
  const patch::TransitResult& r = now();
  if (!r.stops || place < 0 || place >= static_cast<int>(r.stops->places.size()) || name.empty()) return false;
  const std::string was = std::get<0>(r.stops->places[static_cast<size_t>(place)]);
  if (was == name) return false;
  patch::Op o;
  o.op = "set";
  o.t = patch::stopRef(r, place);
  o.v = obj({{"name", Json(name)}});
  o.was = obj({{"name", Json(was)}});
  patch::Ref after = o.t;
  after.name = name;
  return step("ed.step.stop", name, {std::move(o)}, after);
}

bool RailEditor::setLook(int place, int bit, bool on) {
  const patch::TransitResult& r = now();
  if (!r.stops || place < 0 || place >= static_cast<int>(r.stops->places.size())) return false;
  int look = 0;
  bool any = false;
  for (const auto& pole : r.stops->poles)
    if (std::get<0>(pole) == place) {
      look |= std::get<3>(pole);
      any = true;
    }
  const int now = on ? look | bit : look & ~bit;
  if (now == look) return false;
  patch::Op o;
  o.op = "set";
  o.t = patch::stopRef(r, place);
  o.v = obj({{"look", Json(now)}});
  o.was = obj({{"look", Json(look)}});
  // (a place without poles gets one at its middle)
  if (!any) {
    const auto& pl = r.stops->places[static_cast<size_t>(place)];
    Json poles = Json::makeArray();
    Json pole = Json::makeArray();
    for (double v : {r2(std::get<3>(pl)), r2(std::get<4>(pl)), static_cast<double>(std::get<2>(pl) | now)}) pole.push(Json(v));
    poles.push(std::move(pole));
    o.v.set("poles", std::move(poles));
  }
  trace("setLook: the step");
  const std::string name = std::get<0>(r.stops->places[static_cast<size_t>(place)]);
  const patch::Ref ref = patch::stopRef(r, place);
  const bool ok = step("ed.step.stop", name, {std::move(o)}, ref);
  trace("setLook: done");
  return ok;
}

bool RailEditor::deleteStop(int place) {
  const patch::TransitResult& r = now();
  if (!r.stops || place < 0 || place >= static_cast<int>(r.stops->places.size())) return false;
  patch::Op o;
  o.op = "del";
  o.t = patch::stopRef(r, place);
  ed_.select(std::nullopt);
  return step("ed.step.stopGone", std::get<0>(r.stops->places[static_cast<size_t>(place)]), {std::move(o)}, patch::Ref());
}

std::optional<patch::LineCall> RailEditor::callFor(int place) {
  const patch::TransitResult& r = now();
  if (!r.stops || !r.rails || place < 0 || place >= static_cast<int>(r.stops->places.size())) return std::nullopt;
  const auto& pl = r.stops->places[static_cast<size_t>(place)];
  std::vector<std::array<double, 2>> at;
  for (const auto& pole : r.stops->poles)
    if (std::get<0>(pole) == place) at.push_back({std::get<1>(pole), std::get<2>(pole)});
  at.push_back({std::get<3>(pl), std::get<4>(pl)});
  OnTrack best;
  for (const auto& a : at)
    for (const RailJson& rj : *r.rails) {
      if (rj.p.size() < 6) continue;
      const OnTrack o = nearestOn(rj.p, cumOf(rj.p), a[0], a[1]);
      if (o.d < best.d) best = o;
    }
  if (best.d > 25) return std::nullopt;
  return patch::LineCall{r2(best.x), r2(best.z), std::get<0>(pl)};
}

std::string RailEditor::freeRef() {
  const patch::TransitResult& r = now();
  for (int k = 1; k < 1000; k++) {
    const std::string ref = "E" + std::to_string(k);
    bool used = false;
    if (r.lines)
      for (const LineJson& l : r.lines->lines) used = used || l.ref == ref;
    if (!used) return ref;
  }
  return "E";
}

bool RailEditor::addLine(const std::vector<int>& places, const std::string& ref, const std::string& colour, const patch::Headway& every, bool back, std::string* whyOut) {
  why.clear();
  std::vector<patch::LineCall> calls;
  trace("addLine: its calls");
  for (int p : places)
    if (const std::optional<patch::LineCall> c = callFor(p)) calls.push_back(*c);
  if (calls.size() < 2 || calls.size() != places.size()) why = "stops";
  // (a trial: does it find its way over the tracks?)
  const auto op = [&](std::vector<patch::LineCall> cs) {
    patch::Op o;
    o.op = "add";
    o.k = "line";
    o.id = ed_.session.newThingId();
    const std::vector<patch::Headway> tt{every, every, every};
    o.v = obj({{"ref", Json(ref.empty() ? freeRef() : ref)}, {"colour", Json(colour)}, {"kind", Json(0)}, {"calls", patch::callsJson(cs)}, {"tt", patch::headwayJson(tt)}});
    return o;
  };
  std::vector<patch::Op> ops;
  if (why.empty()) {
    ops.push_back(op(calls));
    if (back) ops.push_back(op(std::vector<patch::LineCall>(calls.rbegin(), calls.rend())));
    if (ed_.host().patches) {
      trace("addLine: the trial");
      patch::PatchSet trial = *ed_.host().patches;
      trace("addLine: the set copied");
      auto doc = std::make_shared<patch::PatchDoc>();
      doc->id = "railTrial000";
      doc->ops = ops;
      trial.add(doc);
      const patch::TransitResult t = patch::applyTransit(trial, te_.base);
      const size_t lines = t.lines ? t.lines->lines.size() : 0;
      for (int b : t.broken)
        if (static_cast<size_t>(b) + ops.size() >= lines) why = "way";
    }
  }
  if (!why.empty()) {
    if (whyOut) *whyOut = why;
    return false;
  }
  trace("addLine: the step");
  // (taken out before the operations are handed over: the arguments are made in no fixed order)
  const patch::Ref made = ed_.session.madeRef("line", ops[0].id);
  const std::string named = ops[0].v.at("ref").asStr();
  return step("ed.step.line", named, std::move(ops), made);
}

bool RailEditor::setCalls(int line, const std::vector<patch::LineCall>& calls) {
  const patch::TransitResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size()) || calls.size() < 2) return false;
  patch::Op o;
  o.op = "set";
  o.t = patch::lineRef(r, line);
  o.v = obj({{"calls", patch::callsJson(calls)}});
  o.was = obj({{"calls", patch::callsJson(r.calls[static_cast<size_t>(line)])}});
  return step("ed.step.line", r.lines->lines[static_cast<size_t>(line)].ref, {std::move(o)}, patch::lineRef(r, line));
}

bool RailEditor::removeCall(int line, int k, bool withStop) {
  const patch::TransitResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size())) return false;
  std::vector<patch::LineCall> calls = r.calls[static_cast<size_t>(line)];
  if (k < 0 || k >= static_cast<int>(calls.size()) || calls.size() < 3) return false;
  const patch::LineCall gone = calls[static_cast<size_t>(k)];
  calls.erase(calls.begin() + k);
  std::vector<patch::Op> ops;
  patch::Op o;
  o.op = "set";
  o.t = patch::lineRef(r, line);
  o.v = obj({{"calls", patch::callsJson(calls)}});
  o.was = obj({{"calls", patch::callsJson(r.calls[static_cast<size_t>(line)])}});
  ops.push_back(std::move(o));
  if (withStop && r.stops) {
    // (the stop place of that name nearest the call)
    int best = -1;
    double bd = 60;
    for (size_t i = 0; i < r.stops->places.size(); i++) {
      const auto& pl = r.stops->places[i];
      if (std::get<0>(pl) != gone.name || std::get<2>(pl) == 0) continue;
      const double d = std::hypot(std::get<3>(pl) - gone.x, std::get<4>(pl) - gone.z);
      if (d < bd) {
        bd = d;
        best = static_cast<int>(i);
      }
    }
    if (best >= 0) {
      patch::Op del;
      del.op = "del";
      del.t = patch::stopRef(r, best);
      ops.push_back(std::move(del));
    }
  }
  return step(withStop ? "ed.step.stopGone" : "ed.step.line", gone.name, std::move(ops), patch::lineRef(r, line));
}

bool RailEditor::addCall(int line, int place) {
  const patch::TransitResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size())) return false;
  const std::optional<patch::LineCall> c = callFor(place);
  if (!c) return false;
  std::vector<patch::LineCall> calls = r.calls[static_cast<size_t>(line)];
  for (const patch::LineCall& have : calls)
    if (have.name == c->name && std::hypot(have.x - c->x, have.z - c->z) < 30) return false;
  // where it lies along the line's way: after the last call before it
  const LineJson& l = r.lines->lines[static_cast<size_t>(line)];
  std::vector<double> way;
  for (const auto& [p, d] : l.paths) {
    if (p < 0 || p >= static_cast<int>(r.rails->size())) continue;
    const std::vector<double>& pts = (*r.rails)[static_cast<size_t>(p)].p;
    const size_t n = pts.size() / 3;
    for (size_t i = 0; i < n; i++) {
      const size_t k = d > 0 ? i : n - 1 - i;
      way.insert(way.end(), {pts[k * 3], pts[k * 3 + 1], pts[k * 3 + 2]});
    }
  }
  size_t at = calls.size();
  if (way.size() >= 6) {
    const std::vector<double> cum = cumOf(way);
    const OnTrack mine = nearestOn(way, cum, c->x, c->z);
    if (mine.d < 30) {
      at = 0;
      for (size_t k = 0; k < calls.size(); k++)
        if (nearestOn(way, cum, calls[k].x, calls[k].z).s <= mine.s) at = k + 1;
    } else if (!calls.empty() && std::hypot(calls.front().x - c->x, calls.front().z - c->z) < std::hypot(calls.back().x - c->x, calls.back().z - c->z))
      at = 0;
  }
  calls.insert(calls.begin() + static_cast<long>(at), *c);
  return setCalls(line, calls);
}

bool RailEditor::setHeadway(int line, const patch::Headway& every, int day) {
  const patch::TransitResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size())) return false;
  std::vector<patch::Headway> tt{every, every, every};
  const std::vector<patch::Headway>& had = r.headways[static_cast<size_t>(line)];
  // --- 2.6 lane n --- (one day type's timetable: the other two stay)
  if (day >= 0 && day < 3 && had.size() == 3) {
    tt = had;
    tt[static_cast<size_t>(day)] = every;
  }
  // --- lane n: end ---
  patch::Op o;
  o.op = "set";
  o.t = patch::lineRef(r, line);
  o.v = obj({{"tt", patch::headwayJson(tt)}});
  o.was = obj({{"tt", had.empty() ? Json() : patch::headwayJson(had)}});
  return step("ed.step.line", r.lines->lines[static_cast<size_t>(line)].ref, {std::move(o)}, patch::lineRef(r, line));
}

bool RailEditor::setLine(int line, const std::string& key, const std::string& value) {
  const patch::TransitResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size()) || (key != "ref" && key != "colour" && key != "name")) return false;
  const LineJson& l = r.lines->lines[static_cast<size_t>(line)];
  const std::string was = key == "ref" ? l.ref : key == "colour" ? l.colour : l.name;
  if (was == value || (key == "ref" && value.empty())) return false;
  patch::Op o;
  o.op = "set";
  o.t = patch::lineRef(r, line);
  o.v = obj({{key.c_str(), Json(value)}});
  o.was = obj({{key.c_str(), Json(was)}});
  patch::Ref after = o.t;
  if (key == "ref") after.name = value;
  return step("ed.step.line", key == "ref" ? value : l.ref, {std::move(o)}, after);
}

bool RailEditor::deleteLine(int line) {
  const patch::TransitResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size())) return false;
  patch::Op o;
  o.op = "del";
  o.t = patch::lineRef(r, line);
  ed_.select(std::nullopt);
  return step("ed.step.lineGone", r.lines->lines[static_cast<size_t>(line)].ref, {std::move(o)}, patch::Ref());
}

}  // namespace fs::ed
