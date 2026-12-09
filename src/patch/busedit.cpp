// SPDX-License-Identifier: AGPL-3.0-only
// The city buses' lines changed by patches (patch/busedit.h – 2.5.0, lane z).
#include "patch/busedit.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "patch/format.h"
#include "world/buslines.h"

namespace fs::patch {

bool busKind(const std::string& k) { return k == "busline"; }

int busPlaceNear(const StopsJson& stops, double x, double z, double reach) {
  int best = -1;
  double bestD = reach;
  for (size_t i = 0; i < stops.places.size(); i++) {
    const auto& p = stops.places[i];
    if (!(std::get<2>(p) & STOP_FLAG_BUS)) continue;
    const double d = std::hypot(std::get<3>(p) - x, std::get<4>(p) - z);
    if (d <= bestD) {
      bestD = d;
      best = static_cast<int>(i);
    }
  }
  return best;
}

namespace {

std::string patchOfOp(const PatchDoc& d, const std::string& opId) { return "p:" + d.id + ":" + opId; }

bool onBase(const PatchSet& set, const PatchDoc& d) {
  if (set.generated.empty() || d.base.empty()) return true;
  for (const Base& b : d.base)
    if (b.generated == set.generated) return true;
  return false;
}

struct WBus {
  std::string id;
  BusLineJson json;
  bool gone = false;
  std::optional<std::vector<LineCall>> calls;
  std::optional<std::vector<Headway>> tt;
};

/** the ways of a line of the file, decoded */
std::vector<int32_t> waysOf(const BusLineJson& l) {
  std::vector<int32_t> out;
  int32_t w = 0;
  for (size_t i = 0; i < l.w.size(); i++) {
    w = i == 0 ? l.w[0] : w + l.w[i];
    out.push_back(w);
  }
  return out;
}

}  // namespace

BusResult applyBusLines(PatchSet& set, const BusBase& base, const BusRouter& route) {
  BusResult out;
  std::vector<WBus> lines;
  if (base.lines)
    for (size_t i = 0; i < base.lines->lines.size(); i++) lines.push_back(WBus{"n:" + std::to_string(i), base.lines->lines[i], false, std::nullopt, std::nullopt});
  bool edited = false;
  const auto mark = [&](size_t pi, size_t oi, OpState s, const std::string& why = "") {
    if (pi < set.patches.size() && oi < set.patches[pi].report.size()) set.patches[pi].report[oi] = OpReport{s, why};
    if (s == OpState::Applied) edited = true;
  };
  const auto find = [&](const PatchDoc& d, const Ref& ref) -> int {
    std::string want;
    if (!ref.p.empty()) want = "p:" + ref.p;
    else if (ref.n >= 0 && onBase(set, d)) want = "n:" + std::to_string(ref.n);
    if (!want.empty()) {
      for (size_t i = 0; i < lines.size(); i++)
        if (lines[i].id == want) return lines[i].gone ? -1 : static_cast<int>(i);
      if (!ref.p.empty()) return -1;
    }
    int found = -1;
    for (size_t i = 0; i < lines.size(); i++) {
      if (lines[i].gone || lines[i].json.ref != ref.name || (!ref.code.empty() && lines[i].json.to != ref.code)) continue;
      if (found >= 0) return -1;
      found = static_cast<int>(i);
    }
    return found;
  };
  const auto members = [](WBus& l, const Json& v) {
    if (v.at("ref").isString()) l.json.ref = v.at("ref").str;
    if (v.at("name").isString()) l.json.name = v.at("name").str;
    if (v.at("colour").isString()) l.json.colour = v.at("colour").str;
    if (v.has("calls")) l.calls = callsFrom(v.at("calls"));
    if (v.has("tt")) l.tt = headwayFrom(v.at("tt"));
  };
  for (size_t pi = 0; pi < set.patches.size(); pi++) {
    const PatchDoc& d = *set.patches[pi].doc;
    for (size_t oi = 0; oi < d.ops.size(); oi++) {
      const Op& o = d.ops[oi];
      const std::string& kind = !o.t.empty() ? o.t.k : o.k;
      if (!busKind(kind) || o.op == "hide") continue;
      if (o.op == "add") {
        if (o.id.empty() || callsFrom(o.v.at("calls")).size() < 2) {
          mark(pi, oi, OpState::Unsupported, "a bus line needs two stops and an id");
          continue;
        }
        WBus l;
        l.id = patchOfOp(d, o.id);
        members(l, o.v);
        lines.push_back(std::move(l));
        mark(pi, oi, OpState::Applied);
        continue;
      }
      const int i = find(d, o.t);
      if (i < 0) {
        mark(pi, oi, OpState::Orphaned, "no such bus line");
        continue;
      }
      WBus& l = lines[static_cast<size_t>(i)];
      if (o.op == "del") {
        l.gone = true;
        mark(pi, oi, OpState::Applied);
      } else if (o.op == "set") {
        if (o.v.has("calls") && callsFrom(o.v.at("calls")).size() < 2) {
          mark(pi, oi, OpState::Unsupported, "a bus line needs two stops");
          continue;
        }
        members(l, o.v);
        mark(pi, oi, OpState::Applied);
      } else {
        mark(pi, oi, OpState::Unsupported, "this game cannot apply '" + o.op + "' to a bus line");
      }
    }
  }
  out.edited = edited;
  auto file = std::make_shared<BusLinesJson>();
  if (base.lines) {
    file->v = base.lines->v;
    file->map = base.lines->map;
    file->places = base.lines->places;
  }
  for (size_t i = 0; i < lines.size(); i++) {
    WBus& l = lines[i];
    std::vector<LineCall> calls;
    std::vector<Headway> tt = l.tt.value_or(std::vector<Headway>{});
    std::vector<double> metres;
    std::vector<int> places;
    if (l.gone) {
      l.json.w.clear();
      l.json.st.clear();
      l.json.end = 0;
      l.json.back = std::nullopt;
      out.gone.push_back(static_cast<int>(i));
      tt.clear();
    } else if (l.calls) {
      // a patch said where it calls: routed over the roads anew
      calls = *l.calls;
      l.json.back = std::nullopt;
      l.json.end = std::nullopt;
      l.json.osm = 0;
      if (!calls.empty()) {
        l.json.from = calls.front().name;
        l.json.to = calls.back().name;
      }
      std::optional<BusRoute> way = route ? route(calls) : std::nullopt;
      l.json.w.clear();
      l.json.st.clear();
      if (!way || way->ways.empty() || way->k.size() != calls.size()) {
        out.broken.push_back(static_cast<int>(i));
      } else {
        l.json.w = encodeWays(way->ways);
        for (size_t c = 0; c < calls.size(); c++) {
          const int place = base.stops ? busPlaceNear(*base.stops, calls[c].x, calls[c].z) : -1;
          places.push_back(place);
          l.json.st.push_back(place);
          l.json.st.push_back(way->k[c]);
          l.json.st.push_back(std::round(way->m[c] * 10) / 10);
        }
        metres = way->metres;
      }
    } else if (base.stops) {
      // the map's line: its calls are its stops' places
      for (size_t s = 0; s + 2 < l.json.st.size(); s += 3) {
        const int place = static_cast<int>(l.json.st[s]);
        if (place < 0 || place >= static_cast<int>(base.stops->places.size())) continue;
        const auto& p = base.stops->places[static_cast<size_t>(place)];
        calls.push_back(LineCall{std::get<3>(p), std::get<4>(p), std::get<0>(p)});
      }
    }
    if (metres.empty()) tt.clear();
    out.ids.push_back(l.id);
    out.calls.push_back(std::move(calls));
    out.headways.push_back(std::move(tt));
    out.metres.push_back(std::move(metres));
    out.places.push_back(std::move(places));
    file->lines.push_back(std::move(l.json));
  }
  out.lines = std::move(file);
  return out;
}

// ------------------------------------------------------------------ the way over the roads

std::optional<BusRoute> routeOverWays(const RouteGraph& g, const std::vector<RoadSpotAt>& at) {
  if (at.size() < 2) return std::nullopt;
  struct Cand {
    int32_t way = -1;
    double m = 0;
    double cost = 1e300;
    int prev = -1;
    /** the ways after the previous one up to this one (this one last) */
    std::vector<int> path;
  };
  std::vector<std::vector<Cand>> c(at.size());
  for (size_t i = 0; i < at.size(); i++) {
    const RoadSpotAt& a = at[i];
    if (a.edge < 0) return std::nullopt;
    for (int dir = 0; dir < 2; dir++) {
      const int32_t w = a.edge * 2 + dir;
      if (w >= g.n || !(g.len[static_cast<size_t>(w)] > 0)) continue;
      Cand x;
      x.way = w;
      x.m = std::clamp(dir == 0 ? a.s : a.len - a.s, 0.0, a.len);
      if (i == 0) x.cost = 0;
      c[i].push_back(std::move(x));
    }
    if (c[i].empty()) return std::nullopt;
  }
  for (size_t i = 1; i < at.size(); i++)
    for (Cand& to : c[i])
      for (size_t p = 0; p < c[i - 1].size(); p++) {
        const Cand& from = c[i - 1][p];
        if (from.cost >= 1e299) continue;
        double d = 0;
        std::vector<int> path;
        if (from.way == to.way && to.m >= from.m) {
          d = to.m - from.m;
        } else {
          const std::optional<std::vector<int>> q = quickest(g, from.way, to.way);
          if (!q || q->empty() || q->back() != to.way) continue;
          d = static_cast<double>(g.len[static_cast<size_t>(from.way)]) - from.m + to.m;
          for (size_t k = 0; k + 1 < q->size(); k++) d += static_cast<double>(g.len[static_cast<size_t>((*q)[k])]);
          path = *q;
        }
        if (from.cost + d < to.cost) {
          to.cost = from.cost + d;
          to.prev = static_cast<int>(p);
          to.path = std::move(path);
        }
      }
  // the best end, and back from it
  int best = -1;
  for (size_t k = 0; k < c.back().size(); k++)
    if (c.back()[k].cost < 1e299 && (best < 0 || c.back()[k].cost < c.back()[static_cast<size_t>(best)].cost)) best = static_cast<int>(k);
  if (best < 0) return std::nullopt;
  std::vector<int> pick(at.size(), -1);
  pick.back() = best;
  for (size_t i = at.size() - 1; i > 0; i--) pick[i - 1] = c[i][static_cast<size_t>(pick[i])].prev;
  BusRoute r;
  const Cand& first = c[0][static_cast<size_t>(pick[0])];
  r.ways.push_back(first.way);
  r.k.push_back(0);
  r.m.push_back(first.m);
  r.metres.push_back(0);
  for (size_t i = 1; i < at.size(); i++) {
    const Cand& x = c[i][static_cast<size_t>(pick[i])];
    for (int w : x.path) r.ways.push_back(w);
    r.k.push_back(static_cast<int>(r.ways.size()) - 1);
    r.m.push_back(x.m);
    r.metres.push_back(x.cost);
  }
  return r;
}

// ------------------------------------------------------------------ following a set

std::string BusEdits::fingerprint(const PatchSet& set) {
  std::string out = set.generated;
  for (const Loaded& l : set.patches) {
    std::string mine;
    for (const Op& o : l.doc->ops) {
      const std::string& kind = !o.t.empty() ? o.t.k : o.k;
      if (busKind(kind)) mine += opToJson(o).stringify();
    }
    if (!mine.empty()) out += "|" + l.doc->id + ":" + mine;
  }
  return out;
}

bool BusEdits::sync(PatchSet& set) {
  std::string fp = fingerprint(set) + "#" + (routeKey ? routeKey() : std::string());
  if (made_ && fp == seen_ && base == seenBase_) return false;
  seen_ = std::move(fp);
  seenBase_ = base;
  made_ = true;
  result = applyBusLines(set, base, router);
  version++;
  return true;
}

// ------------------------------------------------------------------ refs

Ref busLineRef(const BusResult& r, int line) {
  Ref ref;
  ref.k = "busline";
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size())) return ref;
  const std::string& id = r.ids[static_cast<size_t>(line)];
  if (id.rfind("n:", 0) == 0) ref.n = std::atoi(id.c_str() + 2);
  else if (id.rfind("p:", 0) == 0) ref.p = id.substr(2);
  ref.name = r.lines->lines[static_cast<size_t>(line)].ref;
  ref.code = r.lines->lines[static_cast<size_t>(line)].to;
  return ref;
}

int findBusLine(const BusResult& r, const Ref& ref) {
  if (ref.k != "busline") return -1;
  std::string want;
  if (!ref.p.empty()) want = "p:" + ref.p;
  else if (ref.n >= 0) want = "n:" + std::to_string(ref.n);
  else return -1;
  for (size_t i = 0; i < r.ids.size(); i++)
    if (r.ids[i] == want) return static_cast<int>(i);
  return -1;
}

// ------------------------------------------------------------------ the timetables

void addBusHeadways(TimetableJson& tt, const BusResult& r) {
  if (!r.lines) return;
  bool any = false;
  for (const std::vector<Headway>& h : r.headways) any = any || !h.empty();
  // (lines a patch took away or re-routed lose the map's timetable: it named their old stops)
  std::vector<bool> drop(r.lines->lines.size(), false);
  for (int g : r.gone) drop[static_cast<size_t>(g)] = true;
  for (size_t i = 0; i < r.metres.size(); i++)
    if (!r.metres[i].empty() || std::find(r.broken.begin(), r.broken.end(), static_cast<int>(i)) != r.broken.end()) drop[i] = true;
  bool dropAny = false;
  for (bool d : drop) dropAny = dropAny || d;
  if (!any && !dropAny) return;
  if (!tt.bus) {
    TimetableBusJson b;
    b.map = r.lines->map;
    b.places = r.lines->places;
    tt.bus = std::move(b);
  }
  tt.version = std::max(tt.version, 2);
  TimetableBusJson& bus = *tt.bus;
  std::erase_if(bus.lines, [&](const TimetableBusLineJson& l) { return l.line >= 0 && l.line < static_cast<int>(drop.size()) && drop[static_cast<size_t>(l.line)]; });
  for (size_t i = 0; i < r.headways.size(); i++) {
    const std::vector<Headway>& h = r.headways[i];
    const std::vector<double>& metres = r.metres[i];
    if (h.empty() || metres.size() < 2) continue;
    const BusLineJson& lj = r.lines->lines[i];
    TimetableBusLineJson nl;
    nl.line = static_cast<int>(i);
    nl.ref = lj.ref;
    nl.osm = lj.osm;
    if (!lj.colour.empty()) nl.colour = lj.colour;
    nl.s = r.places[i];
    // (the names of its stops, where the timetable does not know them yet)
    for (size_t c = 0; c < nl.s.size() && c < r.calls[i].size(); c++) {
      const int pl = nl.s[c];
      if (pl < 0) continue;
      bool known = false;
      for (const auto& [num, name] : bus.stops) known = known || num == pl;
      if (!known) bus.stops.emplace_back(pl, r.calls[i][c].name);
    }
    TimetableBusPatternJson pat;
    const std::vector<double> times = headwayTimes(metres);
    for (size_t c = 0; c < times.size(); c++) {
      pat.j.push_back(c == 0 ? 0 : 1);
      pat.d.push_back(c == 0 ? 0 : times[c] - times[c - 1]);
    }
    // (where it goes, as its front says: the last stop)
    const std::string dest = lj.to.empty() ? lj.ref : lj.to;
    int di = -1;
    for (size_t k = 0; k < bus.dests.size(); k++)
      if (bus.dests[k] == dest) di = static_cast<int>(k);
    if (di < 0) {
      di = static_cast<int>(bus.dests.size());
      bus.dests.push_back(dest);
    }
    pat.to = {0, di};
    for (size_t day = 0; day < 3 && day < h.size(); day++) {
      const std::vector<double> deps = headwayDepartures(h[day]);
      for (size_t k = 0; k < deps.size(); k++) pat.t[day].push_back(k == 0 ? deps[0] : deps[k] - deps[k - 1]);
    }
    nl.patterns.push_back(std::move(pat));
    bus.lines.push_back(std::move(nl));
  }
}

}  // namespace fs::patch
