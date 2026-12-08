// SPDX-License-Identifier: AGPL-3.0-only
// Rails, stops and lines changed by patches (docs/EDITOR.md 5.8 "Rails, stops, lines"; N3, N4 – 2.4, lane t).
// (New in 2.4: there is no file of the original that this translates.)
#include "patch/transit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <unordered_map>
#include <utility>

namespace fs::patch {

namespace {

constexpr double INF = std::numeric_limits<double>::infinity();
constexpr double NaN = std::numeric_limits<double>::quiet_NaN();
/** the straightest a switch lets a vehicle turn (sim/rail.cpp MAX_TURN_COS) */
constexpr double TURN_COS = 0.74;
/** ends closer than this are joined */
constexpr double JOIN = 0.6;
/** a call finds its track within this many metres, a stop of the track within this many of where it lands */
constexpr double CALL_REACH = 8;
constexpr double MARK_SNAP = 4;

size_t count(const RailJson& r) { return r.p.size() / 3; }
double px(const RailJson& r, size_t i) { return r.p[i * 3]; }
double pz(const RailJson& r, size_t i) { return r.p[i * 3 + 2]; }

std::vector<double> cumOf(const RailJson& r) {
  const size_t n = count(r);
  std::vector<double> c(n, 0);
  for (size_t i = 1; i < n; i++) c[i] = c[i - 1] + std::hypot(px(r, i) - px(r, i - 1), pz(r, i) - pz(r, i - 1));
  return c;
}
double lenOf(const RailJson& r) {
  const std::vector<double> c = cumOf(r);
  return c.empty() ? 0 : c.back();
}

/** x, y, z at `s` metres along a piece */
std::array<double, 3> at(const RailJson& r, const std::vector<double>& cum, double s) {
  const size_t n = count(r);
  if (n == 0) return {0, 0, 0};
  if (n == 1 || s <= 0) return {r.p[0], r.p[1], r.p[2]};
  for (size_t i = 1; i < n; i++) {
    if (cum[i] >= s || i == n - 1) {
      const double l = cum[i] - cum[i - 1];
      const double t = l > 0 ? std::clamp((s - cum[i - 1]) / l, 0.0, 1.0) : 0;
      return {r.p[i * 3 - 3] + (r.p[i * 3] - r.p[i * 3 - 3]) * t, r.p[i * 3 - 2] + (r.p[i * 3 + 1] - r.p[i * 3 - 2]) * t, r.p[i * 3 - 1] + (r.p[i * 3 + 2] - r.p[i * 3 - 1]) * t};
    }
  }
  return {r.p[(n - 1) * 3], r.p[(n - 1) * 3 + 1], r.p[(n - 1) * 3 + 2]};
}

/** the nearest place on a piece: metres along it, distance, offset (positive: left of the way it was drawn) */
struct Near {
  double s = 0;
  double d = INF;
  double off = 0;
};
Near nearestOn(const RailJson& r, const std::vector<double>& cum, double x, double z) {
  Near best;
  const size_t n = count(r);
  for (size_t i = 1; i < n; i++) {
    const double ax = px(r, i - 1), az = pz(r, i - 1), dx = px(r, i) - ax, dz = pz(r, i) - az;
    const double l2 = dx * dx + dz * dz;
    const double u = l2 > 1e-9 ? std::clamp(((x - ax) * dx + (z - az) * dz) / l2, 0.0, 1.0) : 0;
    const double qx = ax + dx * u - x, qz = az + dz * u - z;
    const double d = std::hypot(qx, qz);
    if (d < best.d) {
      best.d = d;
      best.s = cum[i - 1] + std::sqrt(l2) * u;
      // (x east, z south: the point lies left of the direction when the cross product is positive – geom.h's `off`)
      const double l = std::sqrt(l2);
      best.off = l > 0 ? ((x - ax) * dz - (z - az) * dx) / l : 0;
    }
  }
  return best;
}

/** the unit direction of a piece at an end, pointing along the way it is left / entered */
std::array<double, 2> endDir(const RailJson& r, bool atEnd, bool outward) {
  const size_t n = count(r);
  if (n < 2) return {1, 0};
  const size_t e = atEnd ? n - 1 : 0, f = atEnd ? n - 2 : 1;
  double dx = px(r, e) - px(r, f), dz = pz(r, e) - pz(r, f);
  const double l = std::hypot(dx, dz);
  if (l > 0) dx /= l, dz /= l;
  // (dx, dz) points out of the piece at that end
  return outward ? std::array<double, 2>{dx, dz} : std::array<double, 2>{-dx, -dz};
}

/** a piece of the work: what it was and what became of it */
struct WPiece {
  std::string id;
  RailJson r;
  /** its number in the map's file (-1: a patch made it) and where it begins along that piece */
  int base = -1;
  double baseFrom = 0;
  /** which end of a piece of the map's file each of its ends is (base * 2 + end; -1: none – its joints are found anew) */
  std::array<int, 2> baseEnd{-1, -1};
  bool gone = false;
  /** its line is not the map's (the tiles show it elsewhere or not at all) */
  bool redrawn = false;
  std::vector<RailDeck> decks;
  /** the piece it is the second track of ('' none) */
  std::string twinOf;
};

struct WPlace {
  std::string id;
  bool gone = false;
};

struct WLine {
  std::string id;
  LineJson json;
  int base = -1;
  bool gone = false;
  /** a patch said where it calls (re-routed) */
  std::optional<std::vector<LineCall>> calls;
  std::optional<std::vector<Headway>> tt;
};

std::string patchOf(const PatchDoc& d, const std::string& opId) { return "p:" + d.id + ":" + opId; }

bool onBaseOf(const PatchSet& set, const PatchDoc& d) {
  if (set.generated.empty()) return true;
  if (d.base.empty()) return true;
  for (const Base& b : d.base)
    if (b.generated == set.generated) return true;
  return false;
}

std::vector<double> numbers(const Json& j) {
  std::vector<double> out;
  if (!j.isArray()) return out;
  for (const Json& v : j.array)
    if (v.isNumber()) out.push_back(v.number);
  return out;
}

std::vector<RailDeck> decksFrom(const Json& j) {
  std::vector<RailDeck> out;
  const std::vector<double> v = numbers(j);
  for (size_t i = 0; i + 1 < v.size(); i += 2)
    if (v[i + 1] > v[i]) out.push_back({v[i], v[i + 1]});
  return out;
}

int appendName(TimetableJson& tj, const std::string& name) {
  for (size_t i = 0; i < tj.stops.size(); i++)
    if (tj.stops[i] == name) return static_cast<int>(i);
  tj.stops.push_back(name);
  if (tj.stopPlaces) tj.stopPlaces->push_back({});
  return static_cast<int>(tj.stops.size()) - 1;
}

}  // namespace

bool transitKind(const std::string& k) { return k == "rail" || k == "stop" || k == "line"; }

// ------------------------------------------------------------------ which way the tracks are run, and the ways over them

std::vector<int> railWays(const std::vector<RailJson>& rails) {
  std::vector<int> out(rails.size(), 0);
  // (the box round each piece, to look only at those near)
  std::vector<std::array<double, 4>> box(rails.size(), {INF, INF, -INF, -INF});
  for (size_t i = 0; i < rails.size(); i++)
    for (size_t k = 0; k < count(rails[i]); k++) {
      box[i][0] = std::min(box[i][0], px(rails[i], k));
      box[i][1] = std::min(box[i][1], pz(rails[i], k));
      box[i][2] = std::max(box[i][2], px(rails[i], k));
      box[i][3] = std::max(box[i][3], pz(rails[i], k));
    }
  for (size_t pi = 0; pi < rails.size(); pi++) {
    const RailJson& p = rails[pi];
    const size_t n = count(p);
    if (n < 2) continue;
    const size_t m = n >> 1;
    const size_t a = m >= 1 ? m - 1 : 0;
    const double mx = (px(p, a) + px(p, m)) / 2, mz = (pz(p, a) + pz(p, m)) / 2;
    double tx = px(p, m) - px(p, a), tz = pz(p, m) - pz(p, a);
    double tl = std::hypot(tx, tz);
    if (tl == 0) tl = 1;
    tx /= tl;
    tz /= tl;
    double best = 9;
    int side = 0;
    for (size_t qi = 0; qi < rails.size(); qi++) {
      if (qi == pi || box[qi][0] > mx + 9 || box[qi][2] < mx - 9 || box[qi][1] > mz + 9 || box[qi][3] < mz - 9) continue;
      const RailJson& q = rails[qi];
      for (size_t j = 1; j < count(q); j++) {
        const double x0 = px(q, j - 1), z0 = pz(q, j - 1), dx = px(q, j) - x0, dz = pz(q, j) - z0;
        const double l2 = dx * dx + dz * dz;
        if (l2 < 1e-6) continue;
        const double u = std::clamp(((mx - x0) * dx + (mz - z0) * dz) / l2, 0.0, 1.0);
        const double ox = x0 + dx * u - mx, oz = z0 + dz * u - mz;
        const double d = std::hypot(ox, oz);
        if (d < 2 || d >= best || std::abs(dx * tx + dz * tz) / std::sqrt(l2) < 0.9) continue;
        best = d;
        side = tx * oz - tz * ox < 0 ? 1 : -1;
      }
    }
    out[pi] = side;
  }
  return out;
}

namespace {

std::optional<RailWay> wayOver(const std::vector<RailJson>& rails, const std::vector<std::vector<double>>& cums, const std::vector<int>& ways, int fromPiece, double fromS, int fromDir, int toPiece,
                               double toS, double reach) {
  const int n = static_cast<int>(rails.size());
  if (fromPiece < 0 || fromPiece >= n || toPiece < 0 || toPiece >= n) return std::nullopt;
  const auto len = [&](int p) { return cums[static_cast<size_t>(p)].empty() ? 0.0 : cums[static_cast<size_t>(p)].back(); };
  if (fromPiece == toPiece && (fromDir > 0 ? toS >= fromS - 0.01 : toS <= fromS + 0.01)) return RailWay{{{fromPiece, fromDir}}, std::abs(toS - fromS)};
  // Dijkstra over (piece, the way it is run) as entered; a state n*2 … is the arrival at the target
  const auto key = [](int p, int d) { return p * 2 + (d > 0 ? 0 : 1); };
  std::vector<double> dist(static_cast<size_t>(n) * 2, INF);
  std::vector<int> prev(static_cast<size_t>(n) * 2, -2);
  using Item = std::pair<double, int>;
  std::priority_queue<Item, std::vector<Item>, std::greater<Item>> q;
  // (-1: the arrival)
  double doneCost = INF;
  int doneFrom = -1;
  const auto leave = [&](int p, int d, double cost, int fromKey) {
    const RailJson& r = rails[static_cast<size_t>(p)];
    const std::array<double, 2> h = endDir(r, d > 0, true);
    for (int link : d > 0 ? r.b : r.a) {
      const int qi = link >> 1;
      if (qi < 0 || qi >= n || count(rails[static_cast<size_t>(qi)]) < 2) continue;
      const int qd = (link & 1) == 0 ? 1 : -1;
      const std::array<double, 2> e = endDir(rails[static_cast<size_t>(qi)], qd < 0, false);
      if (e[0] * h[0] + e[1] * h[1] < TURN_COS) continue;
      if (ways[static_cast<size_t>(qi)] != 0 && ways[static_cast<size_t>(qi)] != qd) continue;
      const int k = key(qi, qd);
      if (cost < dist[static_cast<size_t>(k)] && cost <= reach) {
        dist[static_cast<size_t>(k)] = cost;
        prev[static_cast<size_t>(k)] = fromKey;
        q.push({cost, k});
      }
    }
  };
  leave(fromPiece, fromDir, fromDir > 0 ? len(fromPiece) - fromS : fromS, -1);
  while (!q.empty()) {
    const auto [c, k] = q.top();
    q.pop();
    if (c > dist[static_cast<size_t>(k)] || c >= doneCost) continue;
    const int p = k >> 1, d = (k & 1) == 0 ? 1 : -1;
    if (p == toPiece) {
      const double total = c + (d > 0 ? toS : len(p) - toS);
      if (total < doneCost) {
        doneCost = total;
        doneFrom = k;
      }
      continue;
    }
    leave(p, d, c + len(p), k);
  }
  if (doneFrom < 0) return std::nullopt;
  RailWay w;
  w.metres = doneCost;
  for (int k = doneFrom; k >= 0; k = prev[static_cast<size_t>(k)]) w.seq.insert(w.seq.begin(), {k >> 1, (k & 1) == 0 ? 1 : -1});
  w.seq.insert(w.seq.begin(), {fromPiece, fromDir});
  return w;
}

}  // namespace

std::optional<RailWay> railWay(const std::vector<RailJson>& rails, int fromPiece, double fromS, int fromDir, int toPiece, double toS, double reach) {
  std::vector<std::vector<double>> cums;
  for (const RailJson& r : rails) cums.push_back(cumOf(r));
  return wayOver(rails, cums, railWays(rails), fromPiece, fromS, fromDir, toPiece, toS, reach);
}

// ------------------------------------------------------------------ headway timetables

std::vector<double> headwayTimes(const std::vector<double>& metres) {
  std::vector<double> out;
  for (size_t i = 0; i < metres.size(); i++) out.push_back(i == 0 ? 0 : std::round(out.back() + std::max(0.0, metres[i] - metres[i - 1]) / 5.5 + 20));
  return out;
}

std::vector<double> headwayDepartures(const Headway& h) {
  std::vector<double> out;
  if (!(h.every > 0) || !(h.to >= h.from)) return out;
  for (double t = h.from; t <= h.to + 0.5 && out.size() < 400; t += h.every * 60) out.push_back(std::round(t));
  return out;
}

Json callsJson(const std::vector<LineCall>& calls) {
  Json out = Json::makeArray();
  for (const LineCall& c : calls) {
    Json one = Json::makeArray();
    one.push(Json(std::round(c.x * 100) / 100));
    one.push(Json(std::round(c.z * 100) / 100));
    one.push(Json(c.name));
    out.push(std::move(one));
  }
  return out;
}

std::vector<LineCall> callsFrom(const Json& j) {
  std::vector<LineCall> out;
  if (!j.isArray()) return out;
  for (const Json& c : j.array)
    if (c.isArray() && c.array.size() >= 2 && c.array[0].isNumber() && c.array[1].isNumber())
      out.push_back(LineCall{c.array[0].number, c.array[1].number, c.array.size() > 2 ? c.array[2].asStr() : ""});
  return out;
}

Json headwayJson(const std::vector<Headway>& h) {
  Json out = Json::makeArray();
  for (const Headway& d : h) {
    Json one = Json::makeArray();
    one.push(Json(d.from));
    one.push(Json(d.to));
    one.push(Json(d.every));
    out.push(std::move(one));
  }
  return out;
}

std::vector<Headway> headwayFrom(const Json& j) {
  std::vector<Headway> out;
  if (!j.isArray()) return out;
  for (const Json& d : j.array)
    if (d.isArray() && d.array.size() >= 3) out.push_back(Headway{d.array[0].asNum(), d.array[1].asNum(), d.array[2].asNum()});
  while (out.size() < 3 && !out.empty()) out.push_back(out.back());
  if (out.size() > 3) out.resize(3);
  return out;
}

// ------------------------------------------------------------------ refs

Ref railRef(const TransitResult& r, int piece) {
  Ref ref;
  ref.k = "rail";
  if (!r.rails || piece < 0 || piece >= static_cast<int>(r.rails->size())) return ref;
  const std::string& id = r.railIds[static_cast<size_t>(piece)];
  if (id.rfind("n:", 0) == 0) ref.n = std::atoi(id.c_str() + 2);
  else if (id.rfind("p:", 0) == 0) ref.p = id.substr(2);
  const RailJson& rj = (*r.rails)[static_cast<size_t>(piece)];
  const size_t n = count(rj);
  if (n >= 1) {
    const std::vector<double> cum = cumOf(rj);
    const std::array<double, 3> m = at(rj, cum, cum.back() / 2);
    ref.at = {std::round(px(rj, 0) * 100) / 100, std::round(pz(rj, 0) * 100) / 100, std::round(m[0] * 100) / 100, std::round(m[2] * 100) / 100, std::round(px(rj, n - 1) * 100) / 100,
              std::round(pz(rj, n - 1) * 100) / 100};
    ref.len = std::round(cum.back() * 10) / 10;
  }
  ref.cls = rj.k;
  return ref;
}

Ref stopRef(const TransitResult& r, int place) {
  Ref ref;
  ref.k = "stop";
  if (!r.stops || place < 0 || place >= static_cast<int>(r.stops->places.size())) return ref;
  const std::string& id = r.placeIds[static_cast<size_t>(place)];
  if (id.rfind("n:", 0) == 0) ref.n = std::atoi(id.c_str() + 2);
  else if (id.rfind("p:", 0) == 0) ref.p = id.substr(2);
  const auto& pl = r.stops->places[static_cast<size_t>(place)];
  ref.name = std::get<0>(pl);
  ref.at = {std::round(std::get<3>(pl) * 100) / 100, std::round(std::get<4>(pl) * 100) / 100};
  return ref;
}

Ref lineRef(const TransitResult& r, int line) {
  Ref ref;
  ref.k = "line";
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size())) return ref;
  const std::string& id = r.lineIds[static_cast<size_t>(line)];
  if (id.rfind("n:", 0) == 0) ref.n = std::atoi(id.c_str() + 2);
  else if (id.rfind("p:", 0) == 0) ref.p = id.substr(2);
  ref.name = r.lines->lines[static_cast<size_t>(line)].ref;
  ref.code = r.lines->lines[static_cast<size_t>(line)].to;
  return ref;
}

namespace {

int byId(const std::vector<std::string>& ids, const Ref& ref) {
  std::string want;
  if (!ref.p.empty()) want = "p:" + ref.p;
  else if (ref.n >= 0) want = "n:" + std::to_string(ref.n);
  else return -1;
  for (size_t i = 0; i < ids.size(); i++)
    if (ids[i] == want) return static_cast<int>(i);
  return -1;
}

}  // namespace

int findRail(const TransitResult& r, const Ref& ref) { return ref.k == "rail" ? byId(r.railIds, ref) : -1; }
int findStop(const TransitResult& r, const Ref& ref) { return ref.k == "stop" ? byId(r.placeIds, ref) : -1; }
int findLine(const TransitResult& r, const Ref& ref) { return ref.k == "line" ? byId(r.lineIds, ref) : -1; }

// ------------------------------------------------------------------ the applier

namespace {

/** The work of one call of applyTransit. */
class Work {
 public:
  Work(PatchSet& set, const TransitBase& base) : set_(set), base_(base) {}

  TransitResult run();

 private:
  PatchSet& set_;
  const TransitBase& base_;
  std::vector<WPiece> pieces_;
  /** for each piece of the map's file: the pieces it is now, in the order they run along it */
  std::vector<std::vector<std::string>> chain_;
  StopsJson stops_;
  std::vector<WPlace> places_;
  std::vector<WLine> lines_;
  /** where stops went: x, z, name – the tracks' stops of that name near them go with them */
  std::vector<LineCall> stopsGone_;
  bool edited_ = false;

  void mark(size_t pi, size_t oi, OpState s, const std::string& why = "") {
    if (pi < set_.patches.size() && oi < set_.patches[pi].report.size()) set_.patches[pi].report[oi] = OpReport{s, why};
    if (s == OpState::Applied || s == OpState::Conflict) edited_ = true;
  }

  int piece(const PatchDoc& d, const Ref& ref);
  int place(const PatchDoc& d, const Ref& ref);
  int line(const PatchDoc& d, const Ref& ref);
  void railOp(size_t pi, size_t oi, const PatchDoc& d, const Op& o);
  void stopOp(size_t pi, size_t oi, const PatchDoc& d, const Op& o);
  void lineOp(size_t pi, size_t oi, const PatchDoc& d, const Op& o);
  void split(WPiece& w, double s, const std::string& restId);
};

int Work::piece(const PatchDoc& d, const Ref& ref) {
  std::string want;
  if (!ref.p.empty()) want = "p:" + ref.p;
  else if (ref.n >= 0 && onBaseOf(set_, d)) want = "n:" + std::to_string(ref.n);
  if (!want.empty()) {
    for (size_t i = 0; i < pieces_.size(); i++)
      if (pieces_[i].id == want) return pieces_[i].gone ? -1 : static_cast<int>(i);
    if (!ref.p.empty()) return -1;
  }
  // by its ends and middle
  if (ref.at.size() < 6) return -1;
  int found = -1;
  for (size_t i = 0; i < pieces_.size(); i++) {
    const WPiece& w = pieces_[i];
    if (w.gone || count(w.r) < 2) continue;
    const size_t n = count(w.r);
    const std::vector<double> cum = cumOf(w.r);
    const std::array<double, 3> m = at(w.r, cum, cum.back() / 2);
    const auto near = [](double ax, double az, double bx, double bz, double r) { return std::hypot(ax - bx, az - bz) <= r; };
    const bool fwd = near(px(w.r, 0), pz(w.r, 0), ref.at[0], ref.at[1], 3) && near(px(w.r, n - 1), pz(w.r, n - 1), ref.at[4], ref.at[5], 3);
    const bool back = near(px(w.r, 0), pz(w.r, 0), ref.at[4], ref.at[5], 3) && near(px(w.r, n - 1), pz(w.r, n - 1), ref.at[0], ref.at[1], 3);
    if ((fwd || back) && near(m[0], m[2], ref.at[2], ref.at[3], 2)) {
      if (found >= 0) return -1;  // (two equally good: none)
      found = static_cast<int>(i);
    }
  }
  return found;
}

int Work::place(const PatchDoc& d, const Ref& ref) {
  std::string want;
  if (!ref.p.empty()) want = "p:" + ref.p;
  else if (ref.n >= 0 && onBaseOf(set_, d)) want = "n:" + std::to_string(ref.n);
  if (!want.empty()) {
    for (size_t i = 0; i < places_.size(); i++)
      if (places_[i].id == want) return places_[i].gone ? -1 : static_cast<int>(i);
    if (!ref.p.empty()) return -1;
  }
  if (ref.at.size() < 2 || ref.name.empty()) return -1;
  int found = -1;
  double best = 60;
  for (size_t i = 0; i < stops_.places.size(); i++) {
    if (places_[i].gone || std::get<0>(stops_.places[i]) != ref.name) continue;
    const double dd = std::hypot(std::get<3>(stops_.places[i]) - ref.at[0], std::get<4>(stops_.places[i]) - ref.at[1]);
    if (dd <= best) {
      best = dd;
      found = static_cast<int>(i);
    }
  }
  return found;
}

int Work::line(const PatchDoc& d, const Ref& ref) {
  std::string want;
  if (!ref.p.empty()) want = "p:" + ref.p;
  else if (ref.n >= 0 && onBaseOf(set_, d)) want = "n:" + std::to_string(ref.n);
  if (!want.empty()) {
    for (size_t i = 0; i < lines_.size(); i++)
      if (lines_[i].id == want) return lines_[i].gone ? -1 : static_cast<int>(i);
    if (!ref.p.empty()) return -1;
  }
  int found = -1;
  for (size_t i = 0; i < lines_.size(); i++) {
    if (lines_[i].gone || lines_[i].json.ref != ref.name || (!ref.code.empty() && lines_[i].json.to != ref.code)) continue;
    if (found >= 0) return -1;
    found = static_cast<int>(i);
  }
  return found;
}

void Work::split(WPiece& w, double s, const std::string& restId) {
  const std::vector<double> cum = cumOf(w.r);
  const size_t n = count(w.r);
  WPiece rest;
  rest.id = restId;
  rest.base = w.base;
  rest.baseFrom = w.baseFrom + s;
  rest.redrawn = w.redrawn;
  rest.twinOf = w.twinOf;
  rest.r.k = w.r.k;
  rest.r.e = w.r.e;
  std::vector<double> first;
  const std::array<double, 3> cut = at(w.r, cum, s);
  for (size_t i = 0; i < n; i++) {
    if (cum[i] < s - 0.05) first.insert(first.end(), {px(w.r, i), w.r.p[i * 3 + 1], pz(w.r, i)});
  }
  first.insert(first.end(), {cut[0], cut[1], cut[2]});
  rest.r.p = {cut[0], cut[1], cut[2]};
  for (size_t i = 0; i < n; i++)
    if (cum[i] > s + 0.05) rest.r.p.insert(rest.r.p.end(), {px(w.r, i), w.r.p[i * 3 + 1], pz(w.r, i)});
  w.r.p = std::move(first);
  // the stops beyond the cut go with the rest
  RailJson keep = w.r;
  keep.st.clear();
  keep.sn.clear();
  keep.ss.clear();
  for (size_t i = 0; i < w.r.st.size(); i++) {
    const std::string name = i < w.r.sn.size() ? w.r.sn[i] : "";
    const int side = i < w.r.ss.size() ? w.r.ss[i] : 0;
    if (w.r.st[i] <= s) {
      keep.st.push_back(w.r.st[i]);
      keep.sn.push_back(name);
      keep.ss.push_back(side);
    } else {
      rest.r.st.push_back(w.r.st[i] - s);
      rest.r.sn.push_back(name);
      rest.r.ss.push_back(side);
    }
  }
  w.r.st = std::move(keep.st);
  w.r.sn = std::move(keep.sn);
  w.r.ss = std::move(keep.ss);
  // the bridge stretches likewise
  std::vector<RailDeck> before, after;
  for (const RailDeck& dk : w.decks) {
    if (dk.s0 < s) before.push_back({dk.s0, std::min(dk.s1, s)});
    if (dk.s1 > s) after.push_back({std::max(0.0, dk.s0 - s), dk.s1 - s});
  }
  w.decks = std::move(before);
  rest.decks = std::move(after);
  // its end b is the rest's now; where they meet both are found anew
  rest.baseEnd = {-1, w.baseEnd[1]};
  w.baseEnd[1] = -1;
  // (in the chain of the map's piece: the rest right after it)
  if (w.base >= 0 && w.base < static_cast<int>(chain_.size())) {
    std::vector<std::string>& c = chain_[static_cast<size_t>(w.base)];
    const auto it = std::find(c.begin(), c.end(), w.id);
    c.insert(it == c.end() ? c.end() : it + 1, rest.id);
  }
  pieces_.push_back(std::move(rest));
}

void Work::railOp(size_t pi, size_t oi, const PatchDoc& d, const Op& o) {
  if (o.op == "add") {
    // (a `geom` made after it in the same patch is folded into its `p` – patch/format.h compact)
    const std::vector<double> p = !o.p.empty() ? o.p : numbers(o.v.at("p"));
    if (p.size() < 6 || o.id.empty()) {
      mark(pi, oi, OpState::Unsupported, "a track needs two places and an id");
      return;
    }
    WPiece w;
    w.id = patchOf(d, o.id);
    w.r.k = std::clamp(static_cast<int>(o.v.at("k").asNum() == o.v.at("k").asNum() ? o.v.at("k").asNum() : 0), 0, 2);
    if (o.v.at("e").isNumber()) w.r.e = o.v.at("e").number != 0 ? 1 : 0;
    w.r.p.assign(p.begin(), p.begin() + static_cast<long>(p.size() / 3 * 3));
    w.redrawn = true;
    w.decks = decksFrom(o.v.at("deck"));
    if (o.v.at("twin").isObject()) {
      const int t = piece(d, refFromJson(o.v.at("twin")));
      if (t >= 0) w.twinOf = pieces_[static_cast<size_t>(t)].id;
    }
    pieces_.push_back(std::move(w));
    mark(pi, oi, OpState::Applied);
    return;
  }
  const int i = piece(d, o.t);
  if (i < 0) {
    mark(pi, oi, OpState::Orphaned, "no such track");
    return;
  }
  WPiece& w = pieces_[static_cast<size_t>(i)];
  if (o.op == "del") {
    w.gone = true;
    mark(pi, oi, OpState::Applied);
  } else if (o.op == "geom") {
    const std::vector<double> p = !o.p.empty() ? o.p : numbers(o.v.at("p"));
    if (p.size() < 6) {
      mark(pi, oi, OpState::Unsupported, "a track needs two places");
      return;
    }
    const size_t n0 = count(w.r);
    const double ax = px(w.r, 0), az = pz(w.r, 0), bx = px(w.r, n0 - 1), bz = pz(w.r, n0 - 1);
    w.r.p.assign(p.begin(), p.begin() + static_cast<long>(p.size() / 3 * 3));
    const size_t n = count(w.r);
    // (an end that moved is joined anew)
    if (std::hypot(px(w.r, 0) - ax, pz(w.r, 0) - az) > 0.3) w.baseEnd[0] = -1;
    if (std::hypot(px(w.r, n - 1) - bx, pz(w.r, n - 1) - bz) > 0.3) w.baseEnd[1] = -1;
    const double len = lenOf(w.r);
    for (double& s : w.r.st) s = std::min(s, std::floor(len));
    if (o.v.has("deck")) w.decks = decksFrom(o.v.at("deck"));
    w.redrawn = true;
    mark(pi, oi, OpState::Applied);
  } else if (o.op == "set") {
    if (o.v.at("k").isNumber()) w.r.k = std::clamp(static_cast<int>(o.v.at("k").number), 0, 2);
    if (o.v.at("e").isNumber()) w.r.e = o.v.at("e").number != 0 ? 1 : 0;
    if (o.v.has("deck")) {
      w.decks = decksFrom(o.v.at("deck"));
      w.redrawn = true;
    }
    mark(pi, oi, OpState::Applied);
  } else if (o.op == "split") {
    const double s = o.v.at("s").asNum();
    const double len = lenOf(w.r);
    if (!(s > 0.5 && s < len - 0.5) || o.id.empty()) {
      mark(pi, oi, OpState::Unsupported, "a cut must lie on the track");
      return;
    }
    split(w, s, patchOf(d, o.id));
    mark(pi, oi, OpState::Applied);
  } else {
    mark(pi, oi, OpState::Unsupported, "this game cannot apply '" + o.op + "' to a track");
  }
}

void Work::stopOp(size_t pi, size_t oi, const PatchDoc& d, const Op& o) {
  const auto putPoles = [&](int place, const Json& poles) {
    stops_.poles.erase(std::remove_if(stops_.poles.begin(), stops_.poles.end(), [&](const auto& p) { return std::get<0>(p) == place; }), stops_.poles.end());
    if (!poles.isArray()) return;
    for (const Json& p : poles.array)
      if (p.isArray() && p.array.size() >= 3) stops_.poles.emplace_back(place, p.array[0].asNum(), p.array[1].asNum(), static_cast<int>(p.array[2].asNum()));
  };
  if (o.op == "add") {
    const double x = o.v.at("x").asNum(), z = o.v.at("z").asNum();
    if (!(x == x && z == z) || o.id.empty()) {
      mark(pi, oi, OpState::Unsupported, "a stop needs a place and an id");
      return;
    }
    // (in the town of the nearest stop – within 3 km)
    int town = 0;
    double best = 3000;
    for (const auto& p : stops_.places) {
      const double dd = std::hypot(std::get<3>(p) - x, std::get<4>(p) - z);
      if (dd < best) {
        best = dd;
        town = std::get<1>(p);
      }
    }
    if (stops_.towns.empty()) stops_.towns.push_back("");
    const int kind = o.v.at("kind").isNumber() ? static_cast<int>(o.v.at("kind").number) : STOP_FLAG_TRAM;
    stops_.places.emplace_back(o.v.at("name").asStr(), town, kind, x, z);
    places_.push_back(WPlace{patchOf(d, o.id), false});
    putPoles(static_cast<int>(stops_.places.size()) - 1, o.v.at("poles"));
  }
  const int i = o.op == "add" ? static_cast<int>(stops_.places.size()) - 1 : place(d, o.t);
  if (i < 0) {
    mark(pi, oi, OpState::Orphaned, "no such stop");
    return;
  }
  auto& pl = stops_.places[static_cast<size_t>(i)];
  if (o.op == "del") {
    stopsGone_.push_back(LineCall{std::get<3>(pl), std::get<4>(pl), std::get<0>(pl)});
    places_[static_cast<size_t>(i)].gone = true;
    std::get<2>(pl) = 0;
    putPoles(i, Json());
    stops_.platforms.erase(std::remove_if(stops_.platforms.begin(), stops_.platforms.end(), [&](const auto& p) { return std::get<0>(p) == i; }), stops_.platforms.end());
    mark(pi, oi, OpState::Applied);
  } else if (o.op == "set" || o.op == "add") {
    // (an `add` with the members a `set` after it in the same patch put into it – patch/format.h compact)
    if (o.v.at("name").isString() && o.op == "set") {
      const std::string was = std::get<0>(pl);
      std::get<0>(pl) = o.v.at("name").str;
      // (the tracks' stops of the old name near it are called so too)
      for (WPiece& w : pieces_)
        for (size_t k = 0; k < w.r.st.size() && k < w.r.sn.size(); k++)
          if (w.r.sn[k] == was) {
            const std::vector<double> cum = cumOf(w.r);
            const std::array<double, 3> a = at(w.r, cum, w.r.st[k]);
            if (std::hypot(a[0] - std::get<3>(pl), a[2] - std::get<4>(pl)) < 60) w.r.sn[k] = std::get<0>(pl);
          }
    }
    if (o.v.at("kind").isNumber()) std::get<2>(pl) = static_cast<int>(o.v.at("kind").number);
    if (o.v.at("x").isNumber() && o.v.at("z").isNumber()) {
      std::get<3>(pl) = o.v.at("x").number;
      std::get<4>(pl) = o.v.at("z").number;
    }
    if (o.v.has("poles")) putPoles(i, o.v.at("poles"));
    if (o.v.at("look").isNumber()) {
      const int look = static_cast<int>(o.v.at("look").number);
      constexpr int LOOK = STOP_FLAG_SHELTER | STOP_FLAG_BENCH | STOP_FLAG_BIN | STOP_FLAG_BOARD | STOP_FLAG_TACTILE | STOP_FLAG_LIT;
      for (auto& p : stops_.poles)
        if (std::get<0>(p) == i) std::get<3>(p) = (std::get<3>(p) & ~LOOK) | (look & LOOK);
    }
    mark(pi, oi, OpState::Applied);
  } else {
    mark(pi, oi, OpState::Unsupported, "this game cannot apply '" + o.op + "' to a stop");
  }
}

void Work::lineOp(size_t pi, size_t oi, const PatchDoc& d, const Op& o) {
  const auto members = [&](WLine& l, const Json& v) {
    if (v.at("ref").isString()) l.json.ref = v.at("ref").str;
    if (v.at("name").isString()) l.json.name = v.at("name").str;
    if (v.at("colour").isString()) l.json.colour = v.at("colour").str;
    if (v.at("kind").isNumber()) l.json.kind = v.at("kind").number != 0 ? 1 : 0;
    if (v.has("calls")) l.calls = callsFrom(v.at("calls"));
    if (v.has("tt")) l.tt = headwayFrom(v.at("tt"));
  };
  if (o.op == "add") {
    if (o.id.empty() || callsFrom(o.v.at("calls")).size() < 2) {
      mark(pi, oi, OpState::Unsupported, "a line needs two stops and an id");
      return;
    }
    WLine l;
    l.id = patchOf(d, o.id);
    members(l, o.v);
    lines_.push_back(std::move(l));
    mark(pi, oi, OpState::Applied);
    return;
  }
  const int i = line(d, o.t);
  if (i < 0) {
    mark(pi, oi, OpState::Orphaned, "no such line");
    return;
  }
  WLine& l = lines_[static_cast<size_t>(i)];
  if (o.op == "del") {
    l.gone = true;
    mark(pi, oi, OpState::Applied);
  } else if (o.op == "set") {
    members(l, o.v);
    mark(pi, oi, OpState::Applied);
  } else {
    mark(pi, oi, OpState::Unsupported, "this game cannot apply '" + o.op + "' to a line");
  }
}

TransitResult Work::run() {
  // the map's own, as they are
  if (base_.rails)
    for (size_t i = 0; i < base_.rails->size(); i++) {
      WPiece w;
      w.id = "n:" + std::to_string(i);
      w.r = (*base_.rails)[i];
      w.base = static_cast<int>(i);
      w.baseEnd = {static_cast<int>(i) * 2, static_cast<int>(i) * 2 + 1};
      pieces_.push_back(std::move(w));
      chain_.push_back({"n:" + std::to_string(i)});
    }
  if (base_.stops) stops_ = *base_.stops;
  for (size_t i = 0; i < stops_.places.size(); i++) places_.push_back(WPlace{"n:" + std::to_string(i), false});
  if (base_.lines)
    for (size_t i = 0; i < base_.lines->lines.size(); i++) {
      WLine l;
      l.id = "n:" + std::to_string(i);
      l.json = base_.lines->lines[i];
      l.base = static_cast<int>(i);
      lines_.push_back(std::move(l));
    }
  // every operation in its order
  for (size_t pi = 0; pi < set_.patches.size(); pi++) {
    const PatchDoc& d = *set_.patches[pi].doc;
    for (size_t oi = 0; oi < d.ops.size(); oi++) {
      const Op& o = d.ops[oi];
      const std::string& kind = !o.t.empty() ? o.t.k : o.k;
      if (!transitKind(kind) || o.op == "hide") continue;
      if (kind == "rail") railOp(pi, oi, d, o);
      else if (kind == "stop") stopOp(pi, oi, d, o);
      else lineOp(pi, oi, d, o);
    }
  }
  TransitResult out;
  out.edited = edited_;

  // ---- the tracks: those left, their joints
  std::vector<int> index(pieces_.size(), -1);
  auto rails = std::make_shared<std::vector<RailJson>>();
  for (size_t i = 0; i < pieces_.size(); i++) {
    if (pieces_[i].gone) continue;
    index[i] = static_cast<int>(rails->size());
    rails->push_back(pieces_[i].r);
    out.railIds.push_back(pieces_[i].id);
  }
  // (the ends of the map's file: which end of which piece each is now)
  std::unordered_map<int, int> endNow;
  for (size_t i = 0; i < pieces_.size(); i++)
    for (int e = 0; e < 2; e++)
      if (index[i] >= 0 && pieces_[i].baseEnd[static_cast<size_t>(e)] >= 0) endNow[pieces_[i].baseEnd[static_cast<size_t>(e)]] = index[i] * 2 + e;
  std::vector<std::array<std::vector<int>, 2>> joins(rails->size());
  const auto addJoin = [&](int from, int to) {
    std::vector<int>& l = joins[static_cast<size_t>(from >> 1)][static_cast<size_t>(from & 1)];
    if (from != to && std::find(l.begin(), l.end(), to) == l.end()) l.push_back(to);
  };
  for (size_t i = 0; i < pieces_.size(); i++) {
    if (index[i] < 0) continue;
    for (int e = 0; e < 2; e++) {
      const int be = pieces_[i].baseEnd[static_cast<size_t>(e)];
      if (be < 0 || !base_.rails) continue;
      const RailJson& b = (*base_.rails)[static_cast<size_t>(be >> 1)];
      for (int j : (be & 1) == 0 ? b.a : b.b) {
        const auto it = endNow.find(j);
        if (it != endNow.end()) addJoin(index[i] * 2 + e, it->second);
      }
    }
  }
  // (the ends found anew: every end within reach, both ways)
  for (size_t i = 0; i < pieces_.size(); i++) {
    if (index[i] < 0) continue;
    const RailJson& r = (*rails)[static_cast<size_t>(index[i])];
    if (count(r) < 2) continue;
    for (int e = 0; e < 2; e++) {
      if (pieces_[i].baseEnd[static_cast<size_t>(e)] >= 0) continue;
      const size_t k = e == 0 ? 0 : count(r) - 1;
      const double x = px(r, k), z = pz(r, k);
      for (size_t j = 0; j < rails->size(); j++) {
        const RailJson& q = (*rails)[j];
        if (count(q) < 2) continue;
        for (int f = 0; f < 2; f++) {
          if (static_cast<int>(j) == index[i] && f == e) continue;
          const size_t m = f == 0 ? 0 : count(q) - 1;
          if (std::hypot(px(q, m) - x, pz(q, m) - z) > JOIN) continue;
          addJoin(index[i] * 2 + e, static_cast<int>(j) * 2 + f);
          addJoin(static_cast<int>(j) * 2 + f, index[i] * 2 + e);
        }
      }
    }
  }
  for (size_t i = 0; i < rails->size(); i++) {
    (*rails)[i].a = joins[i][0];
    (*rails)[i].b = joins[i][1];
  }
  // the pictures: what of the tiles' is taken away (a piece of the map's file of which some part went or moved – the
  // parts of it that stay are drawn anew), what is drawn anew
  std::set<int> hiddenBase;
  if (base_.rails)
    for (size_t b = 0; b < base_.rails->size(); b++) {
      bool keep = true;
      for (const std::string& id : chain_[b])
        for (const WPiece& w : pieces_)
          if (w.id == id && (w.gone || w.redrawn)) keep = false;
      if (!keep) {
        out.hidden.push_back((*base_.rails)[b].p);
        hiddenBase.insert(static_cast<int>(b));
      }
    }
  for (size_t i = 0; i < pieces_.size(); i++) {
    const WPiece& w = pieces_[i];
    if (index[i] >= 0 && (w.base < 0 || w.redrawn || hiddenBase.count(w.base))) {
      out.drawn.push_back(index[i]);
      out.decks.push_back(w.decks);
    }
  }
  // ---- the tracks' stops of stops that went
  for (const LineCall& g : stopsGone_)
    for (RailJson& r : *rails) {
      if (r.st.empty()) continue;
      const std::vector<double> cum = cumOf(r);
      RailJson keep = r;
      keep.st.clear();
      keep.sn.clear();
      keep.ss.clear();
      for (size_t k = 0; k < r.st.size(); k++) {
        const std::string name = k < r.sn.size() ? r.sn[k] : "";
        const std::array<double, 3> a = at(r, cum, r.st[k]);
        if (name == g.name && std::hypot(a[0] - g.x, a[2] - g.z) < 60) continue;
        keep.st.push_back(r.st[k]);
        keep.sn.push_back(name);
        keep.ss.push_back(k < r.ss.size() ? r.ss[k] : 0);
      }
      r.st = std::move(keep.st);
      r.sn = std::move(keep.sn);
      r.ss = std::move(keep.ss);
    }
  std::vector<std::vector<double>> cums;
  for (const RailJson& r : *rails) cums.push_back(cumOf(r));
  const std::vector<int> ways = railWays(*rails);
  const auto nowOf = [&](const std::string& id) {
    for (size_t i = 0; i < pieces_.size(); i++)
      if (pieces_[i].id == id) return index[i];
    return -1;
  };
  /** a stop of a track: the mark there is (within MARK_SNAP), else one made */
  const auto markAt = [&](int p, double s, const std::string& name, double off) {
    RailJson& r = (*rails)[static_cast<size_t>(p)];
    int best = -1;
    double bd = MARK_SNAP;
    for (size_t k = 0; k < r.st.size(); k++)
      if (std::abs(r.st[k] - s) <= bd) {
        bd = std::abs(r.st[k] - s);
        best = static_cast<int>(k);
      }
    if (best >= 0) return r.st[static_cast<size_t>(best)];
    const double len = cums[static_cast<size_t>(p)].back();
    const double m = std::clamp(std::round(s), 0.0, std::floor(len));
    r.st.push_back(m);
    r.sn.resize(r.st.size() - 1);
    r.sn.push_back(name);
    r.ss.resize(r.st.size() - 1);
    // (the platform on the side the place of the call lies – right of the way it was drawn: 1)
    r.ss.push_back(off > 0.3 ? -1 : off < -0.3 ? 1 : 0);
    return m;
  };
  // ---- the lines
  auto lines = std::make_shared<LinesJson>();
  if (base_.lines) lines->v = base_.lines->v;
  /** for each line: the old stop each of its stops is (−1: a new one) – the timetables follow with it */
  std::vector<std::vector<int>> stopWas(lines_.size());
  /** … and the metres along the line to each */
  std::vector<std::vector<double>> stopMetres(lines_.size());
  const auto sampleCall = [&](int p, double s) {
    const std::array<double, 3> a = at((*rails)[static_cast<size_t>(p)], cums[static_cast<size_t>(p)], s);
    return a;
  };
  const auto nameAt = [&](int p, double s) -> std::string {
    const RailJson& r = (*rails)[static_cast<size_t>(p)];
    for (size_t k = 0; k < r.st.size(); k++)
      if (std::abs(r.st[k] - s) < 0.5) return k < r.sn.size() ? r.sn[k] : "";
    return "";
  };
  /** route a line over its calls: the pieces, its stops, the metres to each – false: no way */
  const auto route = [&](const std::vector<LineCall>& calls, LineJson& lj, std::vector<double>& metres) {
    struct Cand {
      int p;
      double s;
      int dir;
      double off;
    };
    std::vector<std::vector<Cand>> cands;
    for (const LineCall& c : calls) {
      std::vector<Cand> list;
      for (size_t p = 0; p < rails->size(); p++) {
        const Near nr = nearestOn((*rails)[p], cums[p], c.x, c.z);
        if (nr.d > CALL_REACH) continue;
        for (int dir : {1, -1})
          if (ways[p] == 0 || ways[p] == dir) list.push_back({static_cast<int>(p), nr.s, dir, nr.off});
      }
      if (list.empty()) return false;
      cands.push_back(std::move(list));
    }
    // shortest way through one candidate of each call, in order
    std::vector<std::vector<double>> cost(cands.size());
    std::vector<std::vector<int>> from(cands.size());
    std::vector<std::vector<std::optional<RailWay>>> leg(cands.size());
    cost[0].assign(cands[0].size(), 0);
    from[0].assign(cands[0].size(), -1);
    leg[0].assign(cands[0].size(), std::nullopt);
    for (size_t k = 1; k < cands.size(); k++) {
      cost[k].assign(cands[k].size(), INF);
      from[k].assign(cands[k].size(), -1);
      leg[k].assign(cands[k].size(), std::nullopt);
      for (size_t a = 0; a < cands[k - 1].size(); a++) {
        if (!(cost[k - 1][a] < INF)) continue;
        const Cand& ca = cands[k - 1][a];
        for (size_t b = 0; b < cands[k].size(); b++) {
          const Cand& cb = cands[k][b];
          std::optional<RailWay> w = wayOver(*rails, cums, ways, ca.p, ca.s, ca.dir, cb.p, cb.s, 9000);
          if (!w || w->seq.back().second != cb.dir) continue;
          const double c = cost[k - 1][a] + w->metres;
          if (c < cost[k][b]) {
            cost[k][b] = c;
            from[k][b] = static_cast<int>(a);
            leg[k][b] = std::move(w);
          }
        }
      }
    }
    const size_t last = cands.size() - 1;
    int pick = -1;
    for (size_t b = 0; b < cands[last].size(); b++)
      if (cost[last][b] < INF && (pick < 0 || cost[last][b] < cost[last][static_cast<size_t>(pick)])) pick = static_cast<int>(b);
    if (pick < 0) return false;
    std::vector<int> chosen(cands.size());
    chosen[last] = pick;
    for (size_t k = last; k > 0; k--) chosen[k - 1] = from[k][static_cast<size_t>(chosen[k])];
    lj.paths.clear();
    lj.stops.clear();
    metres.clear();
    double along = 0;
    for (size_t k = 0; k < cands.size(); k++) {
      const Cand& c = cands[k][static_cast<size_t>(chosen[k])];
      if (k == 0) lj.paths.push_back({c.p, c.dir});
      else {
        const RailWay& w = *leg[k][static_cast<size_t>(chosen[k])];
        along += w.metres;
        for (size_t j = 0; j < w.seq.size(); j++) {
          if (j == 0 && !lj.paths.empty() && lj.paths.back() == w.seq[0]) continue;
          lj.paths.push_back(w.seq[j]);
        }
      }
      lj.stops.push_back({c.p, markAt(c.p, c.s, calls[k].name, c.off)});
      metres.push_back(along);
    }
    return true;
  };
  /** the calls of a line as the map has it: the places of its stops */
  const auto callsOf = [&](const LineJson& lj, const std::vector<RailJson>& on) {
    std::vector<LineCall> calls;
    for (const auto& [p, mark] : lj.stops) {
      if (p < 0 || p >= static_cast<int>(on.size())) continue;
      const RailJson& r = on[static_cast<size_t>(p)];
      const std::vector<double> cum = cumOf(r);
      const std::array<double, 3> a = at(r, cum, mark);
      std::string name;
      for (size_t k = 0; k < r.st.size(); k++)
        if (std::abs(r.st[k] - mark) < 0.5 && k < r.sn.size()) name = r.sn[k];
      calls.push_back(LineCall{a[0], a[2], name});
    }
    return calls;
  };
  /** the pieces now along one of the map's pieces run in direction `dir` */
  const auto chainOf = [&](int b, int dir) {
    std::vector<int> seq;
    if (b < 0 || b >= static_cast<int>(chain_.size())) return seq;
    for (const std::string& id : chain_[static_cast<size_t>(b)]) seq.push_back(nowOf(id));
    if (dir < 0) std::reverse(seq.begin(), seq.end());
    return seq;
  };
  /** a piece left alive alongside a gone one – its ends at its ends (within 1 m): the second track that takes over */
  const auto partnerOf = [&](const WPiece& g) -> int {
    for (size_t i = 0; i < pieces_.size(); i++) {
      const WPiece& w = pieces_[i];
      if (index[i] < 0) continue;
      const bool twin = w.twinOf == g.id || g.twinOf == w.id;
      const size_t n = count(w.r), m = count(g.r);
      if (n < 2 || m < 2) continue;
      const bool ends = std::hypot(px(w.r, 0) - px(g.r, 0), pz(w.r, 0) - pz(g.r, 0)) < 1 && std::hypot(px(w.r, n - 1) - px(g.r, m - 1), pz(w.r, n - 1) - pz(g.r, m - 1)) < 1;
      if (twin || ends) return static_cast<int>(i);
    }
    return -1;
  };
  for (size_t li = 0; li < lines_.size(); li++) {
    WLine& l = lines_[li];
    out.lineIds.push_back(l.id);
    LineJson lj = l.json;
    std::vector<LineCall> calls;
    if (l.gone) {
      lj.paths.clear();
      lj.stops.clear();
      lines->lines.push_back(std::move(lj));
      out.calls.push_back({});
      out.headways.push_back({});
      continue;
    }
    const std::vector<LineCall> before = l.base >= 0 && base_.rails ? callsOf(l.json, *base_.rails) : std::vector<LineCall>{};
    bool ok = false;
    std::vector<double> metres;
    // (a line of the map whose pieces and stops nothing changed: as it is, its pieces by their numbers now)
    bool untouched = l.base >= 0 && !l.calls && base_.rails;
    for (const auto& [b, dir] : l.json.paths) {
      if (!untouched) break;
      if (b < 0 || b >= static_cast<int>(chain_.size()) || chain_[static_cast<size_t>(b)].size() != 1 || index[static_cast<size_t>(b)] < 0) untouched = false;
      for (const WPiece& w : pieces_)
        if (index[static_cast<size_t>(b)] >= 0 && w.twinOf == pieces_[static_cast<size_t>(b)].id) untouched = false;
    }
    for (const LineCall& c : before)
      for (const LineCall& g : stopsGone_) untouched = untouched && !(c.name == g.name && std::hypot(c.x - g.x, c.z - g.z) < 60);
    if (untouched) {
      for (auto& [b, dir] : lj.paths) b = index[static_cast<size_t>(b)];
      for (auto& [b, mark] : lj.stops) b = b >= 0 && b < static_cast<int>(index.size()) ? index[static_cast<size_t>(b)] : b;
      calls = before;
      std::vector<int> same;
      for (size_t k = 0; k < lj.stops.size(); k++) same.push_back(static_cast<int>(k));
      stopWas[li] = std::move(same);
      stopMetres[li].assign(lj.stops.size(), 0);
      out.calls.push_back(calls);
      out.headways.push_back(l.tt ? *l.tt : std::vector<Headway>{});
      lines->lines.push_back(std::move(lj));
      continue;
    }
    // (the calls at stops that went are left out)
    const auto withoutGone = [&](const std::vector<LineCall>& list) {
      std::vector<LineCall> kept;
      for (const LineCall& c : list) {
        bool gone = false;
        for (const LineCall& g : stopsGone_) gone = gone || (c.name == g.name && std::hypot(c.x - g.x, c.z - g.z) < 60);
        if (!gone) kept.push_back(c);
      }
      return kept;
    };
    // (what it is to call at: as a patch says – a stop taken out, one put in –, else the stops it has)
    const std::vector<LineCall> callsIn = withoutGone(l.calls ? *l.calls : before);
    if (l.base < 0) {
      calls = callsIn;
      ok = calls.size() >= 2 && route(calls, lj, metres);
    } else {
      // (first over the pieces it runs now – a stop taken out leaves the way as it is; else routed anew)
      // the map's line over the pieces it is now: each of its pieces by the pieces that took its place
      bool whole = true;
      std::vector<std::pair<int, int>> seq;
      for (const auto& [b, dir] : l.json.paths) {
        const int d = dir > 0 ? 1 : -1;
        if (b < 0 || b >= static_cast<int>(chain_.size())) {
          whole = false;
          continue;
        }
        for (const std::string& id : chain_[static_cast<size_t>(b)]) {
          const auto it = std::find_if(pieces_.begin(), pieces_.end(), [&](const WPiece& w) { return w.id == id; });
          if (it == pieces_.end() || !it->gone) continue;
          // (gone: its second track, run the same way, takes over)
          const int pt = partnerOf(*it);
          if (pt < 0) whole = false;
        }
        std::vector<int> c = chainOf(b, d);
        for (size_t k = 0; k < c.size(); k++) {
          int now = c[k];
          int nd = d;
          if (now < 0) {
            const std::string& id = chain_[static_cast<size_t>(b)][d > 0 ? k : c.size() - 1 - k];
            const auto it = std::find_if(pieces_.begin(), pieces_.end(), [&](const WPiece& w) { return w.id == id; });
            const int pt = it == pieces_.end() ? -1 : partnerOf(*it);
            if (pt < 0) continue;
            now = index[static_cast<size_t>(pt)];
            const WPiece& w = pieces_[static_cast<size_t>(pt)];
            // (drawn the other way round: run against it)
            if (std::hypot(px(w.r, 0) - px(it->r, 0), pz(w.r, 0) - pz(it->r, 0)) > 1) nd = -d;
          }
          if (now >= 0) seq.emplace_back(now, nd);
        }
      }
      // (a second track made beside one of its pieces: who runs that piece against the way it keeps now runs the second one)
      for (auto& [p, d] : seq) {
        if (ways[static_cast<size_t>(p)] == 0 || ways[static_cast<size_t>(p)] == d) continue;
        for (size_t i = 0; i < pieces_.size(); i++)
          if (index[i] >= 0 && !pieces_[i].twinOf.empty() && pieces_[i].twinOf == out.railIds[static_cast<size_t>(p)] && ways[static_cast<size_t>(index[i])] == d) {
            p = index[i];
            break;
          }
      }
      if (whole) {
        lj.paths = seq;
        // its stops: where they lie now along the pieces it runs
        lj.stops.clear();
        metres.clear();
        double along = 0;
        size_t at0 = 0;
        for (const LineCall& c : callsIn) {
          int bestK = -1;
          Near bestN;
          for (size_t k = at0; k < seq.size(); k++) {
            const Near nr = nearestOn((*rails)[static_cast<size_t>(seq[k].first)], cums[static_cast<size_t>(seq[k].first)], c.x, c.z);
            if (nr.d < 3 && nr.d < bestN.d) {
              bestN = nr;
              bestK = static_cast<int>(k);
              break;
            }
          }
          if (bestK < 0) {
            lj.stops.clear();
            whole = false;
            break;
          }
          for (size_t k = at0; k < static_cast<size_t>(bestK); k++) along += cums[static_cast<size_t>(seq[k].first)].back();
          at0 = static_cast<size_t>(bestK);
          const int p = seq[at0].first;
          const double m = markAt(p, bestN.s, c.name, bestN.off);
          lj.stops.push_back({p, m});
          calls.push_back(c);
          metres.push_back(along + (seq[at0].second > 0 ? m : cums[static_cast<size_t>(p)].back() - m));
        }
        ok = whole && lj.stops.size() >= 2;
      }
      if (!ok) {
        // routed anew over its stops
        calls = callsIn;
        ok = calls.size() >= 2 && route(calls, lj, metres);
      }
    }
    if (!ok) {
      lj.paths.clear();
      lj.stops.clear();
      metres.clear();
      calls = l.calls ? *l.calls : before;
      out.broken.push_back(static_cast<int>(li));
    }
    // which of the old stops each is (by name and place, in order)
    std::vector<int> was;
    size_t from = 0;
    for (size_t k = 0; k < lj.stops.size(); k++) {
      const std::array<double, 3> a = sampleCall(lj.stops[k].first, lj.stops[k].second);
      const std::string name = nameAt(lj.stops[k].first, lj.stops[k].second);
      int w = -1;
      for (size_t j = from; j < before.size(); j++)
        if (before[j].name == name && std::hypot(before[j].x - a[0], before[j].z - a[2]) < 25) {
          w = static_cast<int>(j);
          from = j + 1;
          break;
        }
      was.push_back(w);
    }
    stopWas[li] = std::move(was);
    stopMetres[li] = metres;
    if (!lj.stops.empty()) {
      lj.from = nameAt(lj.stops.front().first, lj.stops.front().second);
      lj.to = nameAt(lj.stops.back().first, lj.stops.back().second);
      if (lj.from.empty() && !calls.empty()) lj.from = calls.front().name;
      if (lj.to.empty() && !calls.empty()) lj.to = calls.back().name;
    }
    out.calls.push_back(calls);
    out.headways.push_back(l.tt ? *l.tt : std::vector<Headway>{});
    lines->lines.push_back(std::move(lj));
  }

  // ---- the timetables
  std::shared_ptr<TimetableJson> tj;
  if (base_.timetable) tj = std::make_shared<TimetableJson>(*base_.timetable);
  bool ttChanged = false;
  for (size_t li = 0; li < lines_.size(); li++) {
    const WLine& l = lines_[li];
    const LineJson& lj = lines->lines[li];
    const LineJson* was = l.base >= 0 && base_.lines ? &base_.lines->lines[static_cast<size_t>(l.base)] : nullptr;
    bool same = !l.gone && !l.tt && was && stopWas[li].size() == was->stops.size() && lj.ref == was->ref;
    for (size_t k = 0; same && k < stopWas[li].size(); k++) same = stopWas[li][k] == static_cast<int>(k);
    if (same) continue;
    if (!tj) {
      tj = std::make_shared<TimetableJson>();
      tj->version = 2;
    }
    ttChanged = true;
    // the entries of this line
    std::vector<TimetableLineJson> mine;
    for (auto it = tj->lines.begin(); it != tj->lines.end();) {
      if (it->line == static_cast<int>(li)) {
        mine.push_back(std::move(*it));
        it = tj->lines.erase(it);
      } else ++it;
    }
    if (l.gone || lj.stops.size() < 2) continue;
    TimetableLineJson nl;
    nl.line = static_cast<int>(li);
    nl.ref = lj.ref;
    if (!lj.colour.empty()) nl.colour = lj.colour;
    else if (!mine.empty()) nl.colour = mine[0].colour;
    const std::vector<double>& metres = stopMetres[li];
    std::vector<int> names;
    for (const auto& [p, m] : lj.stops) names.push_back(appendName(*tj, nameAt(p, m)));
    if (l.tt) {
      // a headway timetable: one way, every n minutes
      TimetablePatternJson pat;
      for (size_t k = 0; k < lj.stops.size(); k++) {
        pat.s.push_back(names[k]);
        pat.j.push_back(static_cast<int>(k));
      }
      pat.d = headwayTimes(metres);
      pat.to = lj.to;
      for (size_t day = 0; day < 3 && day < l.tt->size(); day++) pat.t[day] = headwayDepartures((*l.tt)[day]);
      nl.patterns.push_back(std::move(pat));
    } else {
      // the map's timetable over the stops it has now: a stop gone is left out, a new one gets its time between its neighbours
      for (const TimetableLineJson& old : mine)
        for (const TimetablePatternJson& op : old.patterns) {
          TimetablePatternJson pat;
          pat.to = op.to;
          pat.pre = op.pre;
          pat.post = op.post;
          pat.t = op.t;
          // (old stop of the line → the time of the pattern there)
          std::unordered_map<int, size_t> at;
          for (size_t k = 0; k < op.j.size(); k++) at[op.j[k]] = k;
          std::vector<double> d(lj.stops.size(), NaN);
          std::vector<double> a(lj.stops.size(), NaN);
          std::vector<bool> has(lj.stops.size(), false);
          for (size_t k = 0; k < lj.stops.size(); k++) {
            const int w = stopWas[li][k];
            const auto it = w >= 0 ? at.find(w) : at.end();
            if (it == at.end()) continue;
            has[k] = true;
            d[k] = op.d[it->second];
            a[k] = op.a && it->second < op.a->size() ? (*op.a)[it->second] : d[k];
          }
          // (new ones between two it calls at: by the metres between them)
          for (size_t k = 0; k < lj.stops.size(); k++) {
            if (has[k] || stopWas[li][k] >= 0) continue;
            int lo = -1, hi = -1;
            for (int q = static_cast<int>(k) - 1; q >= 0 && lo < 0; q--)
              if (has[static_cast<size_t>(q)]) lo = q;
            for (size_t q = k + 1; q < lj.stops.size() && hi < 0; q++)
              if (has[q]) hi = static_cast<int>(q);
            if (lo < 0 || hi < 0 || metres.size() != lj.stops.size()) continue;
            const double span = metres[static_cast<size_t>(hi)] - metres[static_cast<size_t>(lo)];
            const double f = span > 0 ? (metres[k] - metres[static_cast<size_t>(lo)]) / span : 0.5;
            d[k] = std::round(d[static_cast<size_t>(lo)] + (a[static_cast<size_t>(hi)] - d[static_cast<size_t>(lo)]) * f);
            a[k] = d[k];
          }
          for (size_t k = 0; k < lj.stops.size(); k++)
            if (d[k] == d[k]) {
              pat.s.push_back(names[k]);
              pat.j.push_back(static_cast<int>(k));
              pat.d.push_back(d[k]);
            }
          if (pat.j.size() < 2) continue;
          // (times from its first stop now)
          const double t0 = pat.d[0];
          if (t0 != 0) {
            for (double& v : pat.d) v -= t0;
            for (auto& day : pat.t)
              for (double& v : day) v += t0;
          }
          bool arrivals = false;
          std::vector<double> arr;
          for (size_t k = 0; k < lj.stops.size(); k++)
            if (d[k] == d[k]) {
              arr.push_back(a[k] - t0);
              arrivals = arrivals || a[k] != d[k];
            }
          if (arrivals) pat.a = arr;
          nl.patterns.push_back(std::move(pat));
        }
    }
    if (!nl.patterns.empty()) tj->lines.push_back(std::move(nl));
  }
  if (ttChanged && tj) std::stable_sort(tj->lines.begin(), tj->lines.end(), [](const TimetableLineJson& a, const TimetableLineJson& b) { return a.line < b.line; });

  // ---- the stops
  auto stops = std::make_shared<StopsJson>(stops_);
  for (size_t i = 0; i < places_.size(); i++) {
    out.placeIds.push_back(places_[i].id);
    if (places_[i].gone) out.placesGone.push_back(static_cast<int>(i));
  }
  out.rails = rails;
  out.stops = base_.stops || stops->places.size() > 0 ? stops : nullptr;
  out.lines = base_.lines || !lines->lines.empty() ? lines : nullptr;
  out.timetable = ttChanged ? tj : base_.timetable;
  return out;
}

}  // namespace

TransitResult applyTransit(PatchSet& set, const TransitBase& base) {
  Work w(set, base);
  return w.run();
}

// ------------------------------------------------------------------ following a set

std::string TransitEdits::fingerprint(const PatchSet& set) {
  std::string out = set.generated;
  for (const Loaded& l : set.patches) {
    // (only the patches that have any of them: another patch's step changes nothing here)
    std::string mine;
    for (const Op& o : l.doc->ops) {
      const std::string& kind = !o.t.empty() ? o.t.k : o.k;
      if (transitKind(kind)) mine += opToJson(o).stringify();
    }
    if (!mine.empty()) out += "|" + l.doc->id + ":" + mine;
  }
  return out;
}

bool TransitEdits::sync(PatchSet& set) {
  std::string fp = fingerprint(set);
  if (made_ && fp == seen_ && base == seenBase_) return false;
  seen_ = std::move(fp);
  seenBase_ = base;
  made_ = true;
  static const bool trace = std::getenv("FS_RAIL_TRACE") != nullptr;
  if (trace) std::printf("[rail] applyTransit\n");
  result = applyTransit(set, base);
  if (trace) std::printf("[rail] applyTransit done: %zu pieces, edited %d\n", result.rails ? result.rails->size() : 0, result.edited ? 1 : 0);
  version++;
  return true;
}

}  // namespace fs::patch
