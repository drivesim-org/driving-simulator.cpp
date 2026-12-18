// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/sim/timetable.ts @ v1.7.7
#include "sim/timetable.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_set>

#include "core/date.h"
#include "sim/rail.h"

namespace fs {

namespace {

constexpr double INF = std::numeric_limits<double>::infinity();

std::vector<double> sorted(const std::vector<double>& list) {
  std::vector<double> out = list;
  std::stable_sort(out.begin(), out.end());
  return out;
}

/** A list kept as steps (the first as it is) counted up again – its first `n` (all, without n). */
template <class T>
std::vector<T> counted(const std::vector<T>& steps, int n = -1) {
  if (n < 0) n = static_cast<int>(steps.size());
  std::vector<T> out;
  T v = 0;
  for (int k = 0; k < n; k++) {
    const T step = k < static_cast<int>(steps.size()) ? steps[static_cast<size_t>(k)] : 0;
    v = k == 0 ? step : v + step;
    out.push_back(v);
  }
  return out;
}

/** Where a bus pattern goes as shown at each of its `n` stops, from the file's [k, index into dests] pairs. */
std::vector<std::string> destinations(const std::vector<int>& to, const std::vector<std::string>& dests, int n) {
  std::vector<std::string> out;
  std::string cur;
  size_t i = 0;
  for (int k = 0; k < n; k++) {
    while (i + 1 < to.size() && to[i] <= k) {
      const int d = to[i + 1];
      if (d >= 0 && d < static_cast<int>(dests.size())) cur = dests[static_cast<size_t>(d)];
      i += 2;
    }
    out.push_back(cur);
  }
  return out;
}

/** The first place in a sorted list whose value is not below v. */
size_t lowerBound(const std::vector<double>& list, double v) {
  size_t lo = 0;
  size_t hi = list.size();
  while (lo < hi) {
    const size_t mid = (lo + hi) >> 1;
    if (list[mid] < v) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

/** The three service days a moment touches: how far each one's midnight lies from today's, and its day type. */
std::array<std::pair<double, DayType>, 3> serviceDays(const ServiceTime& at) {
  return {{{-DAY_SECONDS, at.prev}, {0, at.day}, {DAY_SECONDS, at.next}}};
}

/** Where a trip is `e` seconds after it left its first stop. */
TripState position(const TimetablePattern& p, double t0, double e) {
  const int last = static_cast<int>(p.stops.size()) - 1;
  TripState t;
  t.pattern = &p;
  t.t0 = t0;
  const auto L = static_cast<size_t>(last);
  if (e < p.arr[0] || last == 0) {
    t.from = 0;
    t.to = std::min(1, last);
    t.frac = 0;
    t.standing = true;
    t.until = t0 + (e < p.dep[0] ? p.dep[0] : p.arr[L]);
    return t;
  }
  // the last stop it has arrived at
  int lo = 0;
  int hi = last;
  while (lo < hi) {
    const int mid = (lo + hi + 1) >> 1;
    if (p.arr[static_cast<size_t>(mid)] <= e) lo = mid;
    else hi = mid - 1;
  }
  const int i = lo;
  const auto I = static_cast<size_t>(i);
  if (i == last) {
    t.from = last;
    t.to = last;
    t.frac = 0;
    t.standing = true;
    t.until = t0 + p.arr[L];
    return t;
  }
  if (e < p.dep[I]) {
    t.from = i;
    t.to = i + 1;
    t.frac = 0;
    t.standing = true;
    t.until = t0 + p.dep[I];
    return t;
  }
  const double run = p.arr[I + 1] - p.dep[I];
  t.from = i;
  t.to = i + 1;
  t.frac = run > 0 ? std::min(1.0, std::max(0.0, (e - p.dep[I]) / run)) : 1;
  t.standing = false;
  t.until = t0 + p.arr[I + 1];
  return t;
}

/** The trips of a line under way at a moment (see tripsAt). */
std::vector<TripState>& lineTrips(const TimetableLine* tl, const ServiceTime& at, double lead, std::vector<TripState>& out) {
  if (!tl) return out;
  for (const TimetablePattern& p : tl->patterns) {
    const size_t last = p.stops.size() - 1;
    for (const auto& [off, day] : serviceDays(at)) {
      const std::vector<double>& starts = p.starts[static_cast<size_t>(day)];
      // under way: t0 + arr[0] − lead ≤ s ≤ t0 + arr[last]
      const double lo = at.s - off - p.arr[last];
      const double hi = at.s - off - p.arr[0] + lead;
      for (size_t i = lowerBound(starts, lo); i < starts.size() && starts[i] <= hi; i++) {
        const double t0 = starts[i] + off;
        out.push_back(position(p, t0, at.s - t0));
      }
    }
  }
  return out;
}

/** The scheduled call of a line's trips at the stops `here` picks nearest to the moment (see scheduledAt). */
template <class Here>
std::optional<ScheduledStop> scheduledOn(const TimetableLine* tl, const Here& here, const ServiceTime& at, double window) {
  std::optional<ScheduledStop> best;
  double bestCost = INF;
  if (!tl) return best;
  for (const TimetablePattern& p : tl->patterns) {
    const int last = static_cast<int>(p.stops.size()) - 1;
    for (int k = 0; k <= last; k++) {
      if (!here(p, k)) continue;
      // (at the end of its way it does not leave again: its arrival counts)
      const double tk = k == last && !p.post ? p.arr[static_cast<size_t>(k)] : p.dep[static_cast<size_t>(k)];
      for (const auto& [off, day] : serviceDays(at)) {
        const std::vector<double>& starts = p.starts[static_cast<size_t>(day)];
        const double lo = at.s - off - tk - window;
        for (size_t i = lowerBound(starts, lo); i < starts.size() && starts[i] <= lo + 2 * window; i++) {
          const double t0 = starts[i] + off;
          const double late = at.s - (t0 + tk);
          const double cost = late >= 0 ? late : -late * 1.5;
          if (cost < bestCost) {
            bestCost = cost;
            ScheduledStop s;
            s.pattern = &p;
            s.t0 = t0;
            s.k = k;
            s.time = t0 + tk;
            s.late = late;
            best = s;
          }
        }
      }
    }
  }
  return best;
}

/** The day of the month of the last Sunday of a month (0–11) in a year. */
int lastSunday(int y, int month) {
  const DateFields end = utcFields(utcMs(y, month + 1, 0));
  return end.date - end.day;
}

/** The public holidays of Hesse in a year, as month * 100 + day. */
const std::set<int>& holidays(int y) {
  static auto* cache = new std::map<int, std::set<int>>();
  auto it = cache->find(y);
  if (it != cache->end()) return it->second;
  const std::array<int, 2> e = easter(y);
  const double sunday = utcMs(y, e[0] - 1, e[1]);
  const auto after = [&](int days) {
    const DateFields t = utcFields(sunday + days * DAY_SECONDS * 1000);
    return (t.month + 1) * 100 + t.date;
  };
  // New Year, Good Friday, Easter Monday, Labour Day, Ascension, Whit Monday, Corpus Christi, German Unity, Christmas
  return cache->emplace(y, std::set<int>{101, after(-2), after(1), 501, after(39), after(50), after(60), 1003, 1225, 1226}).first->second;
}

}  // namespace

namespace {

constexpr double CORRIDOR_MIN_X = -800.0;
constexpr double CORRIDOR_MAX_X = 1800.0;
constexpr double CORRIDOR_MIN_Z = -1300.0;
constexpr double CORRIDOR_MAX_Z = 180.0;

bool inCorridorBox(double x, double z) { return x >= CORRIDOR_MIN_X && x <= CORRIDOR_MAX_X && z >= CORRIDOR_MIN_Z && z <= CORRIDOR_MAX_Z; }

double railLenJson(const RailJson& r) {
  double len = 0;
  const size_t n = r.p.size() / 3;
  for (size_t i = 1; i < n; i++) len += std::hypot(r.p[i * 3] - r.p[i * 3 - 3], r.p[i * 3 + 2] - r.p[i * 3 - 1]);
  return len;
}

void sampleRailJson(const RailJson& r, double s, double& x, double& y, double& z) {
  const size_t n = r.p.size() / 3;
  if (n == 0) {
    x = y = z = 0;
    return;
  }
  if (n == 1) {
    x = r.p[0];
    y = r.p[1];
    z = r.p[2];
    return;
  }
  double acc = 0;
  for (size_t i = 1; i < n; i++) {
    const double dx = r.p[i * 3] - r.p[i * 3 - 3];
    const double dy = r.p[i * 3 + 1] - r.p[i * 3 - 2];
    const double dz = r.p[i * 3 + 2] - r.p[i * 3 - 1];
    const double l = std::hypot(dx, dz);
    if (acc + l >= s || i + 1 == n) {
      const double t = l > 1e-9 ? std::clamp((s - acc) / l, 0.0, 1.0) : 0.0;
      x = r.p[i * 3 - 3] + dx * t;
      y = r.p[i * 3 - 2] + dy * t;
      z = r.p[i * 3 - 1] + dz * t;
      return;
    }
    acc += l;
  }
}

bool closestOnRailJson(const RailJson& r, double px, double pz, double& outS, double& outDist, double& ox, double& oz, double& oy) {
  const size_t n = r.p.size() / 3;
  if (n < 2) return false;
  double best = 1e18;
  double acc = 0;
  bool found = false;
  for (size_t i = 1; i < n; i++) {
    const double ax = r.p[i * 3 - 3], ay = r.p[i * 3 - 2], az = r.p[i * 3 - 1];
    const double bx = r.p[i * 3], by = r.p[i * 3 + 1], bz = r.p[i * 3 + 2];
    const double dx = bx - ax, dz = bz - az;
    const double l2 = dx * dx + dz * dz;
    const double l = std::sqrt(l2);
    const double t = l2 > 1e-12 ? std::clamp(((px - ax) * dx + (pz - az) * dz) / l2, 0.0, 1.0) : 0.0;
    const double cx = ax + dx * t, cy = ay + (by - ay) * t, cz = az + dz * t;
    const double d = std::hypot(cx - px, cz - pz);
    if (d < best) {
      best = d;
      outS = acc + l * t;
      outDist = d;
      ox = cx;
      oy = cy;
      oz = cz;
      found = true;
    }
    acc += l;
  }
  return found;
}

struct CorridorWayState {
  int path = -1;
  int dir = 1;
  bool operator==(const CorridorWayState& o) const { return path == o.path && dir == o.dir; }
};

/** Shortest connected way over wired rails from (start) to (target), bridge included; states in travel order (empty: none). */
std::vector<CorridorWayState> corridorWay(const std::vector<RailJson>& rails, CorridorWayState start, CorridorWayState target) {
  if (start.path < 0 || start.path >= static_cast<int>(rails.size()) || target.path < 0 || target.path >= static_cast<int>(rails.size())) return {};
  if (start == target) return {start};
  const int n = static_cast<int>(rails.size());
  std::vector<double> len(static_cast<size_t>(n), 0);
  for (int i = 0; i < n; i++) len[static_cast<size_t>(i)] = railLenJson(rails[static_cast<size_t>(i)]);
  const auto stateId = [](int path, int dir) { return path * 2 + (dir > 0 ? 1 : 0); };
  const auto fromId = [](int id) { return CorridorWayState{id >> 1, (id & 1) == 1 ? 1 : -1}; };
  const int s0 = stateId(start.path, start.dir);
  const int t0 = stateId(target.path, target.dir);
  std::vector<double> dist(static_cast<size_t>(n) * 2, std::numeric_limits<double>::infinity());
  std::vector<int> prev(static_cast<size_t>(n) * 2, -1);
  std::priority_queue<std::pair<double, int>, std::vector<std::pair<double, int>>, std::greater<std::pair<double, int>>> pq;
  dist[static_cast<size_t>(s0)] = 0;
  pq.emplace(0.0, s0);
  while (!pq.empty()) {
    const auto [curCostCur, curState] = pq.top();
    pq.pop();
    if (curCostCur > dist[static_cast<size_t>(curState)]) continue;
    if (curState == t0) break;
    const CorridorWayState st = fromId(curState);
    const RailJson& r = rails[static_cast<size_t>(st.path)];
    const bool leaveEnd = st.dir > 0;
    const std::vector<int>& links = leaveEnd ? r.b : r.a;
    for (int link : links) {
      const int qi = link >> 1;
      if (qi < 0 || qi >= n) continue;
      const RailJson& q = rails[static_cast<size_t>(qi)];
      if (!q.e || *q.e != 1) continue;
      const int qd = (link & 1) == 0 ? 1 : -1;
      const int ns = stateId(qi, qd);
      const double nc = curCostCur + len[static_cast<size_t>(qi)];
      if (nc < dist[static_cast<size_t>(ns)]) {
        dist[static_cast<size_t>(ns)] = nc;
        prev[static_cast<size_t>(ns)] = curState;
        pq.emplace(nc, ns);
      }
    }
  }
  if (!std::isfinite(dist[static_cast<size_t>(t0)])) return {};
  std::vector<CorridorWayState> out;
  for (int s = t0; s >= 0; s = prev[static_cast<size_t>(s)]) {
    out.push_back(fromId(s));
    if (s == s0) break;
  }
  std::reverse(out.begin(), out.end());
  if (out.empty() || !(out.front() == start)) return {};
  return out;
}

bool pairMatches(const std::pair<int, double>& a, const std::pair<int, double>& b) { return a.first == b.first && std::abs(a.second - b.second) <= 1.0; }

}  // namespace

static void enrichBaunatalCorridor(Timetable& tt, const TimetableJson& json, const LinesJson* lines, const std::vector<StopPlaceInfo>* stopInfo,
                                   const RealCorridorStops* corridor);

std::unique_ptr<Timetable> parseTimetable(const TimetableJson& json, const LinesJson* lines, const BusLinesRef* buslines, const std::vector<StopPlaceInfo>* stopInfo,
                                          const RealCorridorStops* corridor) {
  if (json.version < 1 || json.version > TIMETABLE_VERSION) throw std::runtime_error("timetable.json: version " + std::to_string(json.version) + " is not known");
  auto tt = std::make_unique<Timetable>();
  tt->attribution = json.attribution;
  tt->valid = json.valid;
  tt->week = json.week;
  // (lines dropped because another of the same place came later: kept, as the calls still point into them)
  std::vector<std::unique_ptr<TimetableLine>> dropped;
  const auto place = [](std::vector<std::unique_ptr<TimetableLine>>& list, int i, std::unique_ptr<TimetableLine> line, std::vector<std::unique_ptr<TimetableLine>>& old) {
    if (i < 0) return;
    if (static_cast<int>(list.size()) <= i) list.resize(static_cast<size_t>(i) + 1);
    if (list[static_cast<size_t>(i)]) old.push_back(std::move(list[static_cast<size_t>(i)]));
    list[static_cast<size_t>(i)] = std::move(line);
  };
  // the stop places of the trams' stops, by name (a file of version 1 has none)
  std::unordered_map<std::string, std::vector<int>> tramPlaces;
  for (size_t i = 0; i < json.stops.size(); i++) {
    if (!json.stopPlaces || i >= json.stopPlaces->size()) continue;
    const std::vector<int>& places = (*json.stopPlaces)[i];
    if (!places.empty()) {
      std::vector<int>& list = tramPlaces[json.stops[i]];
      list.insert(list.end(), places.begin(), places.end());
    }
  }
  const auto stopPlace = [&](int i) {
    if (!json.stopPlaces || i < 0 || i >= static_cast<int>(json.stopPlaces->size())) return -1;
    const std::vector<int>& list = (*json.stopPlaces)[static_cast<size_t>(i)];
    return list.empty() ? -1 : list[0];
  };

  for (const TimetableLineJson& l : json.lines) {
    if (lines && (l.line < 0 || l.line >= static_cast<int>(lines->lines.size()) || lines->lines[static_cast<size_t>(l.line)].ref != l.ref)) continue;
    // The real Baunatal corridor augmentation inserts 5 stops after the first stop of inbound lines 2/5:
    // shift the original pattern stop indices accordingly (indices into the augmented lines stops array).
    int jShift = 0;
    if (lines && corridor && corridor->ok && (l.ref == "2" || l.ref == "5") && l.line >= 0 && l.line < static_cast<int>(lines->lines.size())) {
      const LineJson& lj = lines->lines[static_cast<size_t>(l.line)];
      if (lj.stops.size() >= 2 && pairMatches(lj.stops[1], corridor->huenstein)) jShift = 5;
    }
    auto line = std::make_unique<TimetableLine>();
    line->kind = "tram";
    line->index = l.line;
    line->ref = l.ref;
    line->colour = l.colour.value_or("");
    line->patterns.reserve(l.patterns.size());
    for (const TimetablePatternJson& p : l.patterns) {
      const size_t n = std::min(p.s.size(), p.d.size());
      if (n == 0) continue;
      TimetablePattern pattern;
      pattern.line = line.get();
      for (size_t k = 0; k < n; k++) {
        const int i = p.s[k];
        pattern.stops.push_back(i >= 0 && i < static_cast<int>(json.stops.size()) ? json.stops[static_cast<size_t>(i)] : "");
        int jIdx = k < p.j.size() ? p.j[k] : -1;
        if (jShift > 0 && jIdx > 0) jIdx += jShift;
        pattern.lineStops.push_back(jIdx);
        pattern.places.push_back(stopPlace(i));
      }
      pattern.dep.assign(p.d.begin(), p.d.begin() + static_cast<long>(n));
      const std::vector<double>& a = p.a ? *p.a : p.d;
      pattern.arr.assign(a.begin(), a.begin() + static_cast<long>(std::min(n, a.size())));
      pattern.to = p.to;
      pattern.dests.assign(n, p.to);
      pattern.pre = p.pre == 1;
      pattern.post = p.post == 1;
      pattern.starts = {sorted(p.t[0]), sorted(p.t[1]), sorted(p.t[2])};
      line->patterns.push_back(std::move(pattern));
      const TimetablePattern* pp = &line->patterns.back();
      for (size_t k = 0; k < pp->stops.size(); k++) {
        const std::string& name = pp->stops[k];
        tt->calls[name].push_back(StopCall{pp, static_cast<int>(k)});
        auto own = tramPlaces.find(name);
        if (own != tramPlaces.end())
          for (int pl : own->second) tt->placeCalls[pl].push_back(StopCall{pp, static_cast<int>(k)});
      }
    }
    if (!line->patterns.empty()) place(tt->lines, l.line, std::move(line), dropped);
  }

  const TimetableBusJson* bus = json.version >= 2 && json.bus ? &*json.bus : nullptr;
  if (bus) {
    tt->busMap = bus->map;
    tt->busPlaces = bus->places;
    std::unordered_map<int, std::string> names;
    for (const auto& [num, name] : bus->stops) names[num] = name;
    for (const TimetableBusLineJson& l : bus->lines) {
      if (buslines) {
        const BusLinesRef::Line* known = l.line >= 0 && l.line < static_cast<int>(buslines->lines.size()) ? &buslines->lines[static_cast<size_t>(l.line)] : nullptr;
        if (!known || known->ref != l.ref || (known->osm && *known->osm != l.osm)) continue;
      }
      auto line = std::make_unique<TimetableLine>();
      line->kind = "bus";
      line->index = l.line;
      line->ref = l.ref;
      line->colour = l.colour.value_or("");
      line->patterns.reserve(l.patterns.size());
      for (const TimetableBusPatternJson& p : l.patterns) {
        const int n = static_cast<int>(std::min(p.j.size(), p.d.size()));
        if (n == 0) continue;
        TimetablePattern pattern;
        pattern.line = line.get();
        pattern.lineStops = counted(p.j, n);
        for (int j : pattern.lineStops) pattern.places.push_back(j >= 0 && j < static_cast<int>(l.s.size()) ? l.s[static_cast<size_t>(j)] : -1);
        pattern.dep = counted(p.d, n);
        const std::vector<std::string> dests = destinations(p.to, bus->dests, n);
        for (int pl : pattern.places) {
          auto it = names.find(pl);
          pattern.stops.push_back(it != names.end() ? it->second : "");
        }
        for (size_t k = 0; k < pattern.dep.size(); k++) pattern.arr.push_back(pattern.dep[k] - (p.w && k < p.w->size() ? (*p.w)[k] : 0));
        pattern.to = dests[0];
        pattern.dests = dests;
        pattern.pre = p.pre == 1;
        pattern.post = p.post == 1;
        pattern.starts = {sorted(counted(p.t[0])), sorted(counted(p.t[1])), sorted(counted(p.t[2]))};
        line->patterns.push_back(std::move(pattern));
        const TimetablePattern* pp = &line->patterns.back();
        for (size_t k = 0; k < pp->places.size(); k++) {
          const int pl = pp->places[k];
          if (pl < 0) continue;
          tt->placeCalls[pl].push_back(StopCall{pp, static_cast<int>(k)});
          // (by its name only where that is the trams' stop of the name, or the name is no tram stop's)
          const std::string& name = pp->stops[k];
          auto own = tramPlaces.find(name);
          if (!name.empty() && (own == tramPlaces.end() || std::find(own->second.begin(), own->second.end(), pl) != own->second.end())) tt->calls[name].push_back(StopCall{pp, static_cast<int>(k)});
        }
      }
      if (!line->patterns.empty()) place(tt->buses, l.line, std::move(line), dropped);
    }
  }
  // (the dropped ones live on: calls may point into them)
  for (auto& d : dropped) tt->retired.push_back(std::move(d));
  tt->fileTramPlaces = std::move(tramPlaces);
  if (lines) {
    tt->lineStopCounts.resize(lines->lines.size());
    for (size_t i = 0; i < lines->lines.size(); i++) tt->lineStopCounts[i] = static_cast<int>(lines->lines[i].stops.size());
  }
  enrichBaunatalCorridor(*tt, json, lines, stopInfo, corridor);
  return tt;
}

void attachStopInfo(Timetable& tt, const std::vector<StopPlaceInfo>& places) {
  for (const StopPlaceInfo& p : places)
    if (p.id >= 0) tt.placeInfo[p.id] = p;
  // If the corridor was added before stop metadata was known (e.g. synthetic fixtures or callers that
  // attach stop info afterwards), remap its Baunatal corridor place ids by name/town/coordinates.
  if (tt.corridorDone && !places.empty()) {
    const auto isCorridorLine = [](const std::string& ref) { return ref == "2" || ref == "5"; };
    bool changed = false;
    auto baunatalId = [&](const std::string& name, double ex, double ez) {
      int best = -1;
      double bestD = 1e18;
      for (const StopPlaceInfo& p : places) {
        if (p.id < 0 || p.town != "Baunatal" || p.name != name) continue;
        const double d = std::hypot(p.x - ex, p.z - ez);
        if (best < 0 || d < bestD) {
          best = p.id;
          bestD = d;
        }
      }
      return best;
    };
    for (auto& up : tt.lines) {
      if (!up || !isCorridorLine(up->ref)) continue;
      for (TimetablePattern& p : up->patterns) {
        for (size_t k = 0; k < p.stops.size() && k < p.places.size(); k++) {
          const std::string& nm = p.stops[k];
          int want = -1;
          if (nm == "Kleingartenverein") want = baunatalId(nm, 1327.4, -243.8);
          else if (nm == "Stadtmitte") want = baunatalId(nm, 690.4, -17.5);
          else if (nm == "Albert-Einstein-Straße") want = baunatalId(nm, 127.1, 120.0);
          else if (nm == "Hünstein") want = baunatalId(nm, -318.2, 107.8);
          else if (nm == "Großenritte Bahnhof") want = baunatalId(nm, -701.3, 89.2);
          else if (nm == "VW-Werk") want = baunatalId(nm, 1724.3, -1044.5);
          else if (nm == "Baunsberg") want = baunatalId(nm, 1685.3, -1265.1);
          if (want >= 0 && p.places[k] != want) {
            p.places[k] = want;
            changed = true;
          }
        }
      }
    }
    if (changed) {
      // Rebuild call indices without re-adding corridor patterns.
      const bool done = tt.corridorDone;
      tt.corridorDone = false;
      // local index rebuild (same as rebuildCalls)
      tt.calls.clear();
      tt.placeCalls.clear();
      for (auto& l : tt.lines) {
        if (!l) continue;
        for (TimetablePattern& p : l->patterns)
          for (size_t k = 0; k < p.stops.size(); k++) {
            const int kk = static_cast<int>(k);
            const std::string& name = p.stops[k];
            const int pl = k < p.places.size() ? p.places[k] : -1;
            tt.calls[name].push_back(StopCall{&p, kk});
            const auto own = tt.fileTramPlaces.find(name);
            if (pl >= 0 && own != tt.fileTramPlaces.end() && std::find(own->second.begin(), own->second.end(), pl) != own->second.end()) {
              for (int q : own->second) tt.placeCalls[q].push_back(StopCall{&p, kk});
            } else if (pl >= 0) tt.placeCalls[pl].push_back(StopCall{&p, kk});
          }
      }
      for (auto& bp : tt.buses) {
        if (!bp) continue;
        for (TimetablePattern& p : bp->patterns)
          for (size_t k = 0; k < p.places.size(); k++) {
            const int pl = p.places[k];
            if (pl < 0) continue;
            const int kk = static_cast<int>(k);
            tt.placeCalls[pl].push_back(StopCall{&p, kk});
            const std::string& name = k < p.stops.size() ? p.stops[k] : "";
            if (name.empty()) continue;
            const auto own = tt.fileTramPlaces.find(name);
            if (own == tt.fileTramPlaces.end() || std::find(own->second.begin(), own->second.end(), pl) != own->second.end()) tt.calls[name].push_back(StopCall{&p, kk});
          }
      }
      tt.corridorDone = done;
    }
  }
}

const StopPlaceInfo* stopPlaceInfoOf(const Timetable& tt, int placeId) {
  auto it = tt.placeInfo.find(placeId);
  return it != tt.placeInfo.end() ? &it->second : nullptr;
}

bool sameStopPlace(const Timetable& tt, int id, int queryId, const std::string& queryName, const std::string& queryTown, double queryX, double queryZ, bool hasCoord, double maxDist) {
  if (id < 0) return true;
  if (queryId >= 0 && id == queryId) return true;
  const StopPlaceInfo* info = stopPlaceInfoOf(tt, id);
  if (info) {
    if (hasCoord) {
      if (info->x != 0 || info->z != 0 || queryX != 0 || queryZ != 0) return std::hypot(info->x - queryX, info->z - queryZ) <= maxDist;
      return true;
    }
    if (!queryTown.empty() && !info->town.empty()) return (!queryName.empty() && !info->name.empty() ? info->name == queryName : true) && info->town == queryTown;
    if (!queryName.empty() && !info->name.empty() && info->name != queryName) return false;
    return true;
  }
  // no metadata attached: a different explicit id is trusted unless coordinates prove otherwise
  return queryId < 0 || queryId == id;
}

namespace {

bool hasStopName(const Timetable& tt, const std::string& name) {
  for (const auto& l : tt.lines)
    if (l)
      for (const TimetablePattern& p : l->patterns)
        for (const std::string& s : p.stops)
          if (s == name) return true;
  return false;
}

bool isCorridorRef(const std::string& ref) { return ref == "2" || ref == "5"; }

void addPatternStop(TimetablePattern& p, const std::vector<int>& places, int placeId, const std::string& name, double depTime, double arrTime, const std::string& dest) {
  p.stops.push_back(name);
  p.lineStops.push_back(-1);
  p.places.push_back(placeId);
  p.dep.push_back(depTime);
  p.arr.push_back(arrTime);
  p.dests.push_back(dest);
  (void)places;
}

/** Resolves a real Baunatal stop place by name, town and coordinates (never an arbitrary same-name place of another town). */
int resolveBaunatalPlace(const std::vector<StopPlaceInfo>& info, const std::string& name, int fallback) {
  int best = -1;
  double bestD = 1e18;
  // Expected real Baunatal corridor coordinates (used only to pick the closest among same-name Baunatal places).
  static const std::pair<const char*, std::pair<double, double>> EXPECTED[] = {
      {"Kleingartenverein", {1327.4, -243.8}}, {"Stadtmitte", {690.4, -17.5}}, {"Albert-Einstein-Straße", {127.1, 120.0}}, {"Hünstein", {-318.2, 107.8}},
      {"Großenritte Bahnhof", {-701.3, 89.2}}, {"VW-Werk", {1724.3, -1044.5}}, {"Baunsberg", {1685.3, -1265.1}},
  };
  double ex = 0, ez = 0;
  bool hasExpected = false;
  for (const auto& [n, c] : EXPECTED)
    if (name == n) {
      ex = c.first;
      ez = c.second;
      hasExpected = true;
    }
  for (const StopPlaceInfo& p : info) {
    if (p.id < 0 || p.name != name) continue;
    if (p.town != "Baunatal") continue;
    const double d = hasExpected ? std::hypot(p.x - ex, p.z - ez) : 0.0;
    if (best < 0 || d < bestD) {
      best = p.id;
      bestD = d;
    }
  }
  if (best >= 0) return best;
  // Metadata known but this stop has no Baunatal entry: do not use an arbitrary same-name Vellmar "Stadtmitte".
  if (!info.empty() && name == "Stadtmitte") return fallback >= 0 ? fallback : -1;
  return fallback;
}

void rebuildCalls(Timetable& tt) {
  tt.calls.clear();
  tt.placeCalls.clear();
  const std::unordered_map<std::string, std::vector<int>>& tramPlaces = tt.fileTramPlaces;
  for (auto& up : tt.lines) {
    if (!up) continue;
    TimetableLine* tl = up.get();
    for (TimetablePattern& p : tl->patterns) {
      for (size_t k = 0; k < p.stops.size(); k++) {
        const int kk = static_cast<int>(k);
        const std::string& name = p.stops[k];
        const int pl = k < p.places.size() ? p.places[k] : -1;
        tt.calls[name].push_back(StopCall{&p, kk});
        auto own = tramPlaces.find(name);
        if (pl >= 0 && own != tramPlaces.end() && std::find(own->second.begin(), own->second.end(), pl) != own->second.end()) {
          for (int q : own->second) tt.placeCalls[q].push_back(StopCall{&p, kk});
        } else if (pl >= 0) {
          tt.placeCalls[pl].push_back(StopCall{&p, kk});
        }
      }
    }
  }
  for (auto& bp : tt.buses) {
    if (!bp) continue;
    for (TimetablePattern& p : bp->patterns) {
      for (size_t k = 0; k < p.places.size(); k++) {
        const int pl = p.places[k];
        if (pl < 0) continue;
        const int kk = static_cast<int>(k);
        tt.placeCalls[pl].push_back(StopCall{&p, kk});
        const std::string& name = k < p.stops.size() ? p.stops[k] : "";
        if (name.empty()) continue;
        auto own = tramPlaces.find(name);
        if (own == tramPlaces.end() || std::find(own->second.begin(), own->second.end(), pl) != own->second.end()) tt.calls[name].push_back(StopCall{&p, kk});
      }
    }
  }
}

int findLineStopIndex(const LinesJson* lines, int lineIdx, const std::pair<int, double>& mark, int fallback) {
  if (!mark.first || mark.first < 0) return fallback;
  if (!lines || lineIdx < 0 || lineIdx >= static_cast<int>(lines->lines.size())) return fallback;
  const std::vector<std::pair<int, double>>& stops = lines->lines[static_cast<size_t>(lineIdx)].stops;
  for (size_t j = 0; j < stops.size(); j++)
    if (stops[j].first == mark.first && std::abs(stops[j].second - mark.second) <= 1.0) return static_cast<int>(j);
  return fallback;
}

}  // namespace

void enrichBaunatalCorridor(Timetable& tt, const TimetableJson& json, const LinesJson* lines, const std::vector<StopPlaceInfo>* stopInfo,
                            const RealCorridorStops* corridor) {
  // The map's GTFS-derived timetable ends tram lines 2 and 5 at VW-Werk / Baunsberg (post=1 towards
  // Großenritte Bahnhof) and omits the Baunatal Stadtmitte corridor stops.
  // Real KVG lines 2 and 5 run the whole corridor Großenritte Bahnhof - Hünstein (1 min) -
  // Albert-Einstein-Straße (2 min) - Stadtmitte (3 min) - Kleingartenverein (4 min) - VW-Werk (6 min) -
  // Baunsberg (7 min).  Inbound (from Großenritte) and outbound (towards Großenritte) timings follow
  // the GTFS feed (KVG M, week 2026-11-09..15); the intermediate real stops are added to the existing
  // patterns so they also get real lineStops and scheduled vehicles stop there.
  if (!hasStopName(tt, "VW-Werk") || !hasStopName(tt, "Großenritte Bahnhof")) return;
  if (tt.corridorDone) return;
  const bool realCorridor = corridor && corridor->ok && lines;
  if (!realCorridor) {
    // Fallback without the augmented tracks (synthetic fixtures and callers without the rail/line
    // corridor): append separate continuation/approach patterns, leaving the map-file patterns (the
    // tram schedule's paths) untouched.
    struct ExtraStop {
      int id;
      const char* name;
      double seconds;
    };
    bool any = false;
    for (int li = 0; li < static_cast<int>(tt.lines.size()); li++) {
      TimetableLine* tl = tt.lines[static_cast<size_t>(li)].get();
      if (!tl || !isCorridorRef(tl->ref)) continue;
      std::vector<TimetablePattern> added;
      for (const TimetablePattern& p : tl->patterns) {
        if (p.stops.empty()) continue;
        const std::string& first = p.stops.front();
        const std::string& last = p.stops.back();
        if (p.post && last == "VW-Werk") {
          const double atVwWerk = p.dep.back();
          TimetablePattern q;
          q.line = tl;
          q.to = p.to;
          q.pre = true;
          q.post = false;
          static const std::vector<ExtraStop> outboundOffsets = {
              {595, "Kleingartenverein", 0}, {622, "Stadtmitte", 80}, {544, "Albert-Einstein-Straße", 150}, {585, "Hünstein", 210}, {579, "Großenritte Bahnhof", 260}};
          for (const ExtraStop& es : outboundOffsets) addPatternStop(q, q.places, es.id, es.name, es.seconds, es.seconds, p.to);
          for (int day = 0; day < 3; day++)
            for (double t : p.starts[static_cast<size_t>(day)]) q.starts[static_cast<size_t>(day)].push_back(t + atVwWerk + 90);
          added.push_back(std::move(q));
          any = true;
        }
        if (first == "Großenritte Bahnhof") {
          TimetablePattern q;
          q.line = tl;
          q.to = p.to;
          q.pre = false;
          q.post = false;
          static const std::vector<ExtraStop> inboundOffsets = {
              {585, "Hünstein", 0}, {544, "Albert-Einstein-Straße", 53}, {622, "Stadtmitte", 113}, {595, "Kleingartenverein", 183}, {630, "VW-Werk", 273}};
          for (const ExtraStop& es : inboundOffsets) addPatternStop(q, q.places, es.id, es.name, es.seconds, es.seconds, p.to);
          for (int day = 0; day < 3; day++)
            for (double t : p.starts[static_cast<size_t>(day)]) q.starts[static_cast<size_t>(day)].push_back(t + 47);
          added.push_back(std::move(q));
          any = true;
        }
      }
      for (TimetablePattern& q : added) tl->patterns.push_back(std::move(q));
    }
    if (!any) return;
    rebuildCalls(tt);
    tt.corridorDone = true;
    return;
  }
  const std::vector<StopPlaceInfo> emptyInfo;
  const std::vector<StopPlaceInfo>& info = stopInfo ? *stopInfo : emptyInfo;
  // Fixed numbers are only a fallback for synthetic fixtures without stop metadata (real maps resolve by
  // Baunatal name + coordinates, never by the file's tram place list which maps "Stadtmitte" to Vellmar).
  const auto placeOf = [&](const char* name, int hardFallback) {
    if (stopInfo && !info.empty()) return resolveBaunatalPlace(info, name, hardFallback);
    return hardFallback;
  };
  const int pKlein = placeOf("Kleingartenverein", 595);
  const int pStadt = placeOf("Stadtmitte", 622);
  const int pAlbe = placeOf("Albert-Einstein-Straße", 544);
  const int pHuen = placeOf("Hünstein", 585);
  const int pGros = placeOf("Großenritte Bahnhof", 579);
  const int pVw = placeOf("VW-Werk", 630);
  const RealCorridorStops dummy;
  const RealCorridorStops& cs = corridor && corridor->ok ? *corridor : dummy;
  bool changed = false;
  for (int li = 0; li < static_cast<int>(tt.lines.size()); li++) {
    TimetableLine* tl = tt.lines[static_cast<size_t>(li)].get();
    if (!tl || !isCorridorRef(tl->ref)) continue;
    for (TimetablePattern& p : tl->patterns) {
      if (p.stops.size() < 2) continue;
      const std::string& first = p.stops.front();
      const std::string& last = p.stops.back();
      if (p.post && last == "VW-Werk") {
        // Outbound continuation beyond VW-Werk towards Großenritte Bahnhof (GTFS: VW-Werk +0,
        // Kleingartenverein +120 s, Stadtmitte +240 s (dep +300 s), Albert-Einstein-Straße +360 s,
        // Hünstein +420 s, Großenritte Bahnhof +480 s).
        const double atVw = p.dep.back();
        struct Add { const char* name; int place; std::pair<int, double> mark; double arr; double dep; };
        const std::vector<Add> adds = {
            {"Kleingartenverein", pKlein, cs.kleingarten, 120, 120},
            {"Stadtmitte", pStadt, cs.stadtmitte, 240, 300},
            {"Albert-Einstein-Straße", pAlbe, cs.albertEinstein, 360, 360},
            {"Hünstein", pHuen, cs.huenstein, 420, 420},
            {"Großenritte Bahnhof", pGros, cs.groessenritte, 480, 480},
        };
        for (const Add& a : adds) {
          p.stops.push_back(a.name);
          p.lineStops.push_back(findLineStopIndex(lines, li, a.mark, -1));
          p.places.push_back(a.place);
          p.dep.push_back(atVw + a.dep);
          p.arr.push_back(atVw + a.arr);
          p.dests.push_back("Baunatal Großenritte");
        }
        p.post = false;
        p.to = "Baunatal Großenritte";
        for (std::string& d : p.dests) d = "Baunatal Großenritte";
        changed = true;
      } else if (first == "Großenritte Bahnhof" && p.stops.size() >= 2 && p.stops[1] == "Baunsberg") {
        // Inbound: insert the real corridor stops between Großenritte (0 s) and Baunsberg (420 s):
        // Hünstein +60 s, Albert-Einstein-Straße +120 s, Stadtmitte +180 s, Kleingartenverein +240 s,
        // VW-Werk +360 s.  Existing Baunsberg time (may be a padded 480/540/600 s in the file) is
        // normalised to the real 420 s, shifting the remaining stops with it.
        const double oldBauns = p.dep[1];
        const double shift = 420.0 - oldBauns;
        struct Add { const char* name; int place; std::pair<int, double> mark; double arr; double dep; };
        const std::vector<Add> adds = {
            {"Hünstein", pHuen, cs.huenstein, 60, 60},
            {"Albert-Einstein-Straße", pAlbe, cs.albertEinstein, 120, 120},
            {"Stadtmitte", pStadt, cs.stadtmitte, 180, 180},
            {"Kleingartenverein", pKlein, cs.kleingarten, 240, 240},
            {"VW-Werk", pVw, cs.vwWerk, 360, 360},
        };
        for (size_t k = 1; k < p.dep.size(); k++) p.dep[k] += shift;
        for (size_t k = 1; k < p.arr.size(); k++) p.arr[k] += shift;
        p.stops.insert(p.stops.begin() + 1, adds.size(), std::string());
        p.lineStops.insert(p.lineStops.begin() + 1, adds.size(), -1);
        p.places.insert(p.places.begin() + 1, adds.size(), -1);
        p.dep.insert(p.dep.begin() + 1, adds.size(), 0);
        p.arr.insert(p.arr.begin() + 1, adds.size(), 0);
        p.dests.insert(p.dests.begin() + 1, adds.size(), std::string());
        for (size_t j = 0; j < adds.size(); j++) {
          const size_t k = 1 + j;
          const Add& a = adds[j];
          p.stops[k] = a.name;
          p.lineStops[k] = findLineStopIndex(lines, li, a.mark, -1);
          p.places[k] = a.place;
          p.dep[k] = a.dep;
          p.arr[k] = a.arr;
          p.dests[k] = !p.dests.empty() && !p.to.empty() ? p.to : "Holländische Straße";
        }
        p.pre = false;
        p.post = false;
        changed = true;
      }
    }
  }
  tt.corridorDone = true;
  if (changed) rebuildCalls(tt);
}

std::vector<Departure> departuresAt(const Timetable& tt, int placeId, const std::string& name, const std::string& town, double x, double z, bool hasCoord, const ServiceTime& at, int n, double horizon) {
  if (placeId >= 0) {
    auto it = tt.placeCalls.find(placeId);
    if (it != tt.placeCalls.end()) return departures(tt, StopKey(placeId), at, n, horizon);
  }
  if (name.empty()) return {};
  auto it = tt.calls.find(name);
  if (it == tt.calls.end()) return {};
  // Name-only calls: keep only calls that belong to this stop place (coordinate/town disambiguated).
  std::vector<Departure> out;
  for (const StopCall& c : it->second) {
    const TimetablePattern& p = *c.pattern;
    const int k = c.k;
    if (k < 0 || k >= static_cast<int>(p.stops.size())) continue;
    if (k == static_cast<int>(p.stops.size()) - 1 && !p.post) continue;
    const int pl = k < static_cast<int>(p.places.size()) ? p.places[k] : -1;
    if (pl >= 0 && !sameStopPlace(tt, pl, placeId, name, town, x, z, hasCoord)) continue;
    if (pl < 0 && hasCoord && !tt.placeInfo.empty()) {
      bool near = false;
      for (const auto& [id, info] : tt.placeInfo)
        if (info.name == name && std::hypot(info.x - x, info.z - z) <= SAME_STOP_METRES) { near = true; break; }
      if (!near) continue;
    }
    for (const auto& [off, day] : serviceDays(at)) {
      const std::vector<double>& starts = p.starts[static_cast<size_t>(day)];
      const double lo = at.s - off - p.dep[static_cast<size_t>(k)];
      int found = 0;
      for (size_t i = lowerBound(starts, lo); i < starts.size() && starts[i] <= lo + horizon && found < n; i++, found++) {
        const double t0 = starts[i] + off;
        const double time = t0 + p.dep[static_cast<size_t>(k)];
        const TimetableLine& l = *p.line;
        Departure d;
        d.kind = l.kind;
        d.line = l.index;
        d.ref = l.ref;
        d.colour = l.colour;
        d.to = static_cast<size_t>(k) < p.dests.size() ? p.dests[static_cast<size_t>(k)] : p.to;
        d.wait = time - at.s;
        d.time = time;
        d.trip = TripRef{&p, t0};
        d.k = k;
        d.place = pl;
        out.push_back(std::move(d));
      }
    }
  }
  std::stable_sort(out.begin(), out.end(), [](const Departure& a, const Departure& b) {
    if (a.time != b.time) return a.time < b.time;
    if (a.ref != b.ref) return a.ref < b.ref;
    if (a.kind == b.kind) return false;
    return a.kind == "tram";
  });
  if (static_cast<int>(out.size()) > n) out.resize(static_cast<size_t>(std::max(0, n)));
  return out;
}

std::vector<Departure> departures(const Timetable& tt, const StopKey& stop, const ServiceTime& at, int n, double horizon) {
  std::vector<Departure> out;
  const std::vector<StopCall>* calls = nullptr;
  if (const int* place = std::get_if<int>(&stop)) {
    auto it = tt.placeCalls.find(*place);
    if (it != tt.placeCalls.end()) calls = &it->second;
  } else {
    auto it = tt.calls.find(std::get<std::string>(stop));
    if (it != tt.calls.end()) calls = &it->second;
  }
  if (calls) {
    for (const StopCall& c : *calls) {
      const TimetablePattern& p = *c.pattern;
      const int k = c.k;
      // (where its trips end nobody gets on)
      if (k == static_cast<int>(p.stops.size()) - 1 && !p.post) continue;
      for (const auto& [off, day] : serviceDays(at)) {
        const std::vector<double>& starts = p.starts[static_cast<size_t>(day)];
        const double lo = at.s - off - p.dep[static_cast<size_t>(k)];
        int found = 0;
        for (size_t i = lowerBound(starts, lo); i < starts.size() && starts[i] <= lo + horizon && found < n; i++, found++) {
          const double t0 = starts[i] + off;
          const double time = t0 + p.dep[static_cast<size_t>(k)];
          const TimetableLine& l = *p.line;
          Departure d;
          d.kind = l.kind;
          d.line = l.index;
          d.ref = l.ref;
          d.colour = l.colour;
          d.to = static_cast<size_t>(k) < p.dests.size() ? p.dests[static_cast<size_t>(k)] : p.to;
          d.wait = time - at.s;
          d.time = time;
          d.trip = TripRef{&p, t0};
          d.k = k;
          d.place = static_cast<size_t>(k) < p.places.size() ? p.places[static_cast<size_t>(k)] : -1;
          out.push_back(std::move(d));
        }
      }
    }
  }
  std::stable_sort(out.begin(), out.end(), [](const Departure& a, const Departure& b) {
    if (a.time != b.time) return a.time < b.time;
    if (a.ref != b.ref) return a.ref < b.ref;
    if (a.kind == b.kind) return false;
    return a.kind == "tram";
  });
  if (static_cast<int>(out.size()) > n) out.resize(static_cast<size_t>(std::max(0, n)));
  return out;
}

std::vector<TripState> tripsAt(const Timetable& tt, int line, const ServiceTime& at, double lead) {
  std::vector<TripState> out;
  return lineTrips(tt.tram(line), at, lead, out);
}

std::vector<TripState> busTripsAt(const Timetable& tt, int line, const ServiceTime& at, double lead) {
  std::vector<TripState> out;
  return lineTrips(tt.bus(line), at, lead, out);
}

std::vector<Running> runningAt(const Timetable& tt, const ServiceTime& at, double lead) {
  std::vector<Running> out;
  std::vector<TripState> trips;
  for (const auto* list : {&tt.lines, &tt.buses}) {
    for (const auto& tl : *list) {
      if (!tl) continue;
      trips.clear();
      for (const TripState& t : lineTrips(tl.get(), at, lead, trips)) {
        const TimetablePattern& p = *t.pattern;
        Running r;
        static_cast<TripState&>(r) = t;
        r.kind = tl->kind;
        r.line = tl->index;
        r.ref = tl->ref;
        r.colour = tl->colour;
        const auto F = static_cast<size_t>(t.from);
        const auto T = static_cast<size_t>(t.to);
        r.dest = F < p.dests.size() ? p.dests[F] : p.to;
        r.fromStop = F < p.lineStops.size() ? p.lineStops[F] : -1;
        r.toStop = T < p.lineStops.size() ? p.lineStops[T] : -1;
        r.fromName = F < p.stops.size() ? p.stops[F] : "";
        r.toName = T < p.stops.size() ? p.stops[T] : "";
        r.fromPlace = F < p.places.size() ? p.places[F] : -1;
        r.toPlace = T < p.places.size() ? p.places[T] : -1;
        out.push_back(std::move(r));
      }
    }
  }
  return out;
}

std::optional<ScheduledStop> scheduledAt(const Timetable& tt, int line, const std::string& stop, const ServiceTime& at, double window) {
  return scheduledOn(tt.tram(line), [&](const TimetablePattern& p, int k) { return p.stops[static_cast<size_t>(k)] == stop; }, at, window);
}

std::optional<ScheduledStop> scheduledAtPlace(const Timetable& tt, int line, const std::string& stop, double x, double z, bool hasCoord, const ServiceTime& at, double window) {
  return scheduledOn(tt.tram(line), [&](const TimetablePattern& p, int k) {
    if (p.stops[static_cast<size_t>(k)] != stop) return false;
    if (!hasCoord) return true;
    const int pl = k < static_cast<int>(p.places.size()) ? p.places[k] : -1;
    if (pl < 0) return true;
    if (const StopPlaceInfo* info = stopPlaceInfoOf(tt, pl)) {
      if (info->name == stop && (info->x != 0 || info->z != 0 || x != 0 || z != 0)) return std::hypot(info->x - x, info->z - z) <= SAME_STOP_METRES;
    }
    return true;
  }, at, window);
}

std::optional<ScheduledStop> busScheduledAt(const Timetable& tt, int line, int place, const ServiceTime& at, double window) {
  return scheduledOn(tt.bus(line), [&](const TimetablePattern& p, int k) { return static_cast<size_t>(k) < p.places.size() && p.places[static_cast<size_t>(k)] == place; }, at, window);
}


// ---- real-world NVV / KVG transit data grounding ----

namespace {

struct PlacePoint {
  int id = -1;
  double x = 0;
  double z = 0;
};

std::unordered_map<std::string, PlacePoint> baunatalPlaces(const StopsJson* stops) {
  std::unordered_map<std::string, PlacePoint> out;
  if (!stops) return out;
  for (size_t i = 0; i < stops->places.size(); i++) {
    const auto& [name, townIdx, kind, x, z] = stops->places[i];
    (void)kind;
    const std::string town = townIdx >= 0 && townIdx < static_cast<int>(stops->towns.size()) ? stops->towns[static_cast<size_t>(townIdx)] : "";
    if (town != "Baunatal") continue;
    auto it = out.find(name);
    if (it == out.end()) out[name] = PlacePoint{static_cast<int>(i), x, z};
  }
  return out;
}

bool haveRealBaunatalStops(const StopsJson* stops) {
  const auto bp = baunatalPlaces(stops);
  for (const char* n : {"Großenritte Bahnhof", "Stadtmitte", "Albert-Einstein-Straße", "Hünstein", "Kleingartenverein", "VW-Werk", "Baunsberg"})
    if (!bp.count(n)) return false;
  return true;
}

std::pair<int, double> closestStopMarkOnRails(const std::vector<RailJson>& rails, const std::string& name, const PlacePoint* near, double maxDist, double x0, double z0, double x1, double z1) {
  std::pair<int, double> best{-1, 0};
  double bestD = maxDist > 0 ? maxDist : 1e18;
  for (size_t i = 0; i < rails.size(); i++) {
    const RailJson& r = rails[i];
    if (!r.e || *r.e != 1) continue;
    for (size_t j = 0; j < r.sn.size() && j < r.st.size(); j++) {
      if (r.sn[j] != name) continue;
      double sx = 0, sy = 0, sz = 0;
      sampleRailJson(r, r.st[j], sx, sy, sz);
      if (sx < x0 || sx > x1 || sz < z0 || sz > z1) continue;
      double d = near ? std::hypot(sx - near->x, sz - near->z) : 0.0;
      if (d < bestD) {
        bestD = d;
        best = {static_cast<int>(i), r.st[j]};
      }
    }
  }
  return best;
}

/** Finds the corridor rail path nearest to a point, restricted to the wired component of the Hünstein track. */
std::pair<int, double> closestCorridorMark(const std::vector<RailJson>& rails, int seedPath, const PlacePoint& place) {
  const int n = static_cast<int>(rails.size());
  if (seedPath < 0 || seedPath >= n) return {-1, 0};
  std::vector<bool> seen(static_cast<size_t>(n), false);
  std::vector<int> todo{seedPath};
  seen[static_cast<size_t>(seedPath)] = true;
  while (!todo.empty()) {
    const int i = todo.back();
    todo.pop_back();
    const RailJson& r = rails[static_cast<size_t>(i)];
    for (int link : (r.a)) {
      const int qi = link >> 1;
      if (qi < 0 || qi >= n || seen[static_cast<size_t>(qi)]) continue;
      const RailJson& q = rails[static_cast<size_t>(qi)];
      if (!q.e || *q.e != 1) continue;
      const size_t nq = q.p.size() / 3;
      if (nq < 2) continue;
      const double qx = q.p[0], qz = q.p[2];
      if (!inCorridorBox(qx, qz)) continue;
      seen[static_cast<size_t>(qi)] = true;
      todo.push_back(qi);
    }
    for (int link : (r.b)) {
      const int qi = link >> 1;
      if (qi < 0 || qi >= n || seen[static_cast<size_t>(qi)]) continue;
      const RailJson& q = rails[static_cast<size_t>(qi)];
      if (!q.e || *q.e != 1) continue;
      const size_t nq = q.p.size() / 3;
      if (nq < 2) continue;
      const double qx = q.p[(nq - 1) * 3], qz = q.p[(nq - 1) * 3 + 2];
      if (!inCorridorBox(qx, qz)) continue;
      seen[static_cast<size_t>(qi)] = true;
      todo.push_back(qi);
    }
  }
  std::pair<int, double> best{-1, 0};
  double bestD = 1e18;
  for (int i = 0; i < n; i++) {
    if (!seen[static_cast<size_t>(i)]) continue;
    const RailJson& r = rails[static_cast<size_t>(i)];
    double s = 0, d = 1e18, cx = 0, cz = 0, cy = 0;
    if (!closestOnRailJson(r, place.x, place.z, s, d, cx, cz, cy)) continue;
    if (cx < CORRIDOR_MIN_X || cx > CORRIDOR_MAX_X || cz < CORRIDOR_MIN_Z || cz > CORRIDOR_MAX_Z) continue;
    // prefer rails that run roughly along the corridor (not the western heritage branch)
    if (cx < -740 && cz < 100) continue;
    if (d < bestD) {
      bestD = d;
      best = {i, s};
    }
  }
  return best;
}


}  // namespace

RealCorridorStops findRealCorridorStops(const std::vector<RailJson>& rails, const StopsJson* stops) {
  RealCorridorStops out;
  if (!haveRealBaunatalStops(stops)) return out;
  const auto bp = baunatalPlaces(stops);
  const auto& bpKlein = bp.at("Kleingartenverein");
  const auto& bpStadt = bp.at("Stadtmitte");
  const auto& bpAlbe = bp.at("Albert-Einstein-Straße");
  const auto& bpHuen = bp.at("Hünstein");
  const auto& bpGros = bp.at("Großenritte Bahnhof");
  const auto& bpVw = bp.at("VW-Werk");
  const auto& bpBauns = bp.at("Baunsberg");
  out.kleingarten = closestStopMarkOnRails(rails, "Kleingartenverein", &bpKlein, 250, CORRIDOR_MIN_X, CORRIDOR_MIN_Z, CORRIDOR_MAX_X, CORRIDOR_MAX_Z);
  out.albertEinstein = closestStopMarkOnRails(rails, "Albert-Einstein-Straße", &bpAlbe, 250, CORRIDOR_MIN_X, CORRIDOR_MIN_Z, CORRIDOR_MAX_X, CORRIDOR_MAX_Z);
  out.huenstein = closestStopMarkOnRails(rails, "Hünstein", &bpHuen, 250, CORRIDOR_MIN_X, CORRIDOR_MIN_Z, CORRIDOR_MAX_X, CORRIDOR_MAX_Z);
  out.groessenritte = closestStopMarkOnRails(rails, "Großenritte Bahnhof", &bpGros, 250, CORRIDOR_MIN_X, CORRIDOR_MIN_Z, CORRIDOR_MAX_X, CORRIDOR_MAX_Z);
  out.vwWerk = closestStopMarkOnRails(rails, "VW-Werk", &bpVw, 250, CORRIDOR_MIN_X, CORRIDOR_MIN_Z, CORRIDOR_MAX_X, CORRIDOR_MAX_Z);
  // Baunsberg has two directional track stops; pick the nearest to the place and remember the other for inbound.
  {
    double bestD = 1e18;
    for (size_t i = 0; i < rails.size(); i++) {
      const RailJson& r = rails[i];
      if (!r.e || *r.e != 1) continue;
      for (size_t j = 0; j < r.sn.size() && j < r.st.size(); j++) {
        if (r.sn[j] != "Baunsberg") continue;
        double sx, sy, sz;
        sampleRailJson(r, r.st[j], sx, sy, sz);
        const double d = std::hypot(sx - bpBauns.x, sz - bpBauns.z);
        if (!out.baunsberg.first || d < bestD) {
          if (out.baunsberg.first) out.baunsbergIn = out.baunsberg;
          bestD = d;
          out.baunsberg = {static_cast<int>(i), r.st[j]};
        } else if (!out.baunsbergIn.first) {
          out.baunsbergIn = {static_cast<int>(i), r.st[j]};
        }
      }
    }
  }
  // Stadtmitte: the raw map has no tram stop mark at Baunatal Stadtmitte (only at Vellmar).  Project it
  // onto the corridor track nearest to the real Baunatal Stadtmitte place.
  out.stadtmitte = closestStopMarkOnRails(rails, "Stadtmitte", &bpStadt, 150, CORRIDOR_MIN_X, CORRIDOR_MIN_Z, CORRIDOR_MAX_X, CORRIDOR_MAX_Z);
  if (out.stadtmitte.first < 0) {
    const int seed = out.huenstein.first >= 0 ? out.huenstein.first : out.albertEinstein.first;
    out.stadtmitte = closestCorridorMark(rails, seed, bpStadt);
  }
  out.ok = out.kleingarten.first >= 0 && out.stadtmitte.first >= 0 && out.albertEinstein.first >= 0 && out.huenstein.first >= 0 && out.groessenritte.first >= 0 &&
           out.vwWerk.first >= 0 && out.baunsberg.first >= 0;
  return out;
}

int augmentRealRails(std::vector<RailJson>& rails) {
  // Only the real Kassel/Baunatal map has the KVG corridor stop names on its tracks.
  bool hasGros = false, hasHuen = false, hasKlein = false, hasVw = false;
  for (const RailJson& r : rails)
    for (const std::string& s : r.sn) {
      if (s == "Großenritte Bahnhof") hasGros = true;
      if (s == "Hünstein") hasHuen = true;
      if (s == "Kleingartenverein") hasKlein = true;
      if (s == "VW-Werk") hasVw = true;
    }
  if (!hasGros || !hasHuen || !hasKlein || !hasVw) return -1;
  const int n = static_cast<int>(rails.size());
  int seed = -1;
  for (int i = 0; i < n; i++)
    if (std::find(rails[static_cast<size_t>(i)].sn.begin(), rails[static_cast<size_t>(i)].sn.end(), "Hünstein") != rails[static_cast<size_t>(i)].sn.end()) {
      seed = i;
      break;
    }
  if (seed < 0) return -1;
  // Mark the wired corridor component (tagged k=2 railway by the mapgen) as tram tracks so low-floor tram
  // consists can run and spawn along it; leave the far western heritage spur untouched.
  std::vector<bool> seen(static_cast<size_t>(n), false);
  std::vector<int> todo{seed};
  seen[static_cast<size_t>(seed)] = true;
  while (!todo.empty()) {
    const int i = todo.back();
    todo.pop_back();
    RailJson& r = rails[static_cast<size_t>(i)];
    const double mx = r.p.size() >= 6 ? (r.p.front() + r.p[r.p.size() - 3]) * 0.5 : 0.0;
    if (r.k == RAIL_TRAIN && (!r.e || *r.e == 1) && mx < 1600.0 && mx > -740.0) r.k = RAIL_TRAM;
    auto visit = [&](int link) {
      const int qi = link >> 1;
      if (qi < 0 || qi >= n || seen[static_cast<size_t>(qi)]) return;
      const RailJson& q = rails[static_cast<size_t>(qi)];
      if (!q.e || *q.e != 1 || q.p.size() < 6) return;
      if (q.p.front() > CORRIDOR_MAX_X || q.p.front() < CORRIDOR_MIN_X) return;
      seen[static_cast<size_t>(qi)] = true;
      todo.push_back(qi);
    };
    for (int link : r.a) visit(link);
    for (int link : r.b) visit(link);
  }
  // Also mark the remaining wired corridor pieces (the dead-end piece east of the 73 m gap is not yet linked
  // into the Hünstein component above) as tram tracks so tram consists can cross the bridge.
  for (RailJson& r : rails) {
    if (r.e && *r.e == 1 && r.k == RAIL_TRAIN && r.p.size() >= 6) {
      const double mx = (r.p.front() + r.p[r.p.size() - 3]) * 0.5;
      const double mz = (r.p[2] + r.p[r.p.size() - 1]) * 0.5;
      if (mx > -740.0 && mx < 1600.0 && inCorridorBox(mx, mz)) r.k = RAIL_TRAM;
    }
  }
  // Bridge: two aligned dead ends of wired corridor rails in the Baunatal box that are 30..120 m apart.
  struct End {
    int path;
    int end;
    double x, z;
    double ox, oz;
  };
  std::vector<End> ends;
  for (int i = 0; i < n; i++) {
    const RailJson& r = rails[static_cast<size_t>(i)];
    if (!r.e || *r.e != 1) continue;
    const size_t m = r.p.size() / 3;
    if (m < 2) continue;
    for (int end = 0; end < 2; end++) {
      if (end == 0 ? !r.a.empty() : !r.b.empty()) continue;
      const size_t j = end == 0 ? 0 : (m - 1) * 3;
      const double x = r.p[j], z = r.p[j + 2];
      if (!inCorridorBox(x, z)) continue;
      double dx, dz;
      if (end == 1) {
        dx = r.p[j] - r.p[j - 3];
        dz = r.p[j + 2] - r.p[j - 1];
      } else {
        dx = r.p[0] - r.p[3];
        dz = r.p[2] - r.p[5];
      }
      const double l = std::hypot(dx, dz);
      if (l < 1e-6) continue;
      ends.push_back(End{i, end, x, z, dx / l, dz / l});
    }
  }
  int bestU = -1, bestV = -1;
  double bestGap = 1e18;
  for (size_t a = 0; a < ends.size(); a++) {
    for (size_t b = a + 1; b < ends.size(); b++) {
      if (ends[a].path == ends[b].path) continue;
      const double dx = ends[b].x - ends[a].x;
      const double dz = ends[b].z - ends[a].z;
      const double gap = std::hypot(dx, dz);
      if (gap < 30.0 || gap > 120.0) continue;
      const double gx = dx / gap, gz = dz / gap;
      const double d1 = ends[a].ox * gx + ends[a].oz * gz;
      const double d2 = -(ends[b].ox * gx + ends[b].oz * gz);
      if (d1 < 0.85 || d2 < 0.85) continue;
      if (gap < bestGap) {
        bestGap = gap;
        bestU = static_cast<int>(a);
        bestV = static_cast<int>(b);
      }
    }
  }
  if (bestU < 0 || bestV < 0) return -1;
  const End& v = ends[static_cast<size_t>(bestV)];
  const End& u = ends[static_cast<size_t>(bestU)];
  RailJson b;
  b.k = RAIL_TRAM;
  b.e = 1;
  const auto& pv = rails[static_cast<size_t>(v.path)].p;
  const auto& pu = rails[static_cast<size_t>(u.path)].p;
  const size_t jv = v.end == 0 ? 0 : (pv.size() - 3);
  const size_t ju = u.end == 0 ? 0 : (pu.size() - 3);
  const double y0 = pv[jv + 1], y1 = pu[ju + 1];
  const int steps = std::max(4, static_cast<int>(std::round(bestGap / 8.0)));
  for (int i = 0; i <= steps; i++) {
    const double t = static_cast<double>(i) / steps;
    b.p.insert(b.p.end(), {v.x + (u.x - v.x) * t, y0 + (y1 - y0) * t, v.z + (u.z - v.z) * t});
  }
  const int bridge = static_cast<int>(rails.size());
  b.a = {v.path * 2 + v.end};
  b.b = {u.path * 2 + u.end};
  ((v.end == 0) ? rails[static_cast<size_t>(v.path)].a : rails[static_cast<size_t>(v.path)].b).push_back(bridge * 2 + 0);
  ((u.end == 0) ? rails[static_cast<size_t>(u.path)].a : rails[static_cast<size_t>(u.path)].b).push_back(bridge * 2 + 1);
  rails.push_back(std::move(b));
  return bridge;
}

std::shared_ptr<const LinesJson> augmentRealTramLines(std::shared_ptr<const LinesJson> base, const StopsJson* stops, const std::vector<RailJson>* rails) {
  if (!base || !stops || !rails) return base;
  const RealCorridorStops cs = findRealCorridorStops(*rails, stops);
  if (!cs.ok) return base;
  auto out = std::make_shared<LinesJson>(*base);
  bool changed = false;
  const auto addUniqueStop = [](std::vector<std::pair<int, double>>& list, const std::pair<int, double>& m) {
    if (m.first < 0) return;
    for (const auto& e : list)
      if (pairMatches(e, m)) return;
    list.push_back(m);
  };
  for (LineJson& l : out->lines) {
    if (!isCorridorRef(l.ref) || l.paths.size() < 3) continue;
    const bool hasBaunatal = l.from.find("Baunatal") != std::string::npos || l.to.find("Baunatal") != std::string::npos ||
                             l.from.find("Großenritte") != std::string::npos || l.to.find("Großenritte") != std::string::npos;
    if (!hasBaunatal) continue;
    // Already augmented?
    bool haveKlein = false;
    for (const auto& st : l.stops)
      if (pairMatches(st, cs.kleingarten)) haveKlein = true;
    if (haveKlein) continue;
    const bool outbound = l.to.find("Baunatal") != std::string::npos || (l.from.find("Baunatal") == std::string::npos && l.to.find("Großenritte") != std::string::npos) ||
                          (l.stops.size() >= 2 && pairMatches(l.stops.back(), cs.vwWerk));
    if (outbound) {
      const std::pair<int, double> lastPath = l.paths.back();
      const std::vector<CorridorWayState> chain = corridorWay(*rails, CorridorWayState{lastPath.first, lastPath.second > 0 ? 1 : -1}, CorridorWayState{cs.groessenritte.first, -1});
      if (chain.size() >= 2) {
        for (size_t k = 1; k < chain.size(); k++)
          if (std::find(l.paths.begin(), l.paths.end(), std::make_pair(chain[k].path, chain[k].dir)) == l.paths.end()) l.paths.emplace_back(chain[k].path, chain[k].dir);
        addUniqueStop(l.stops, cs.kleingarten);
        addUniqueStop(l.stops, cs.stadtmitte);
        addUniqueStop(l.stops, cs.albertEinstein);
        addUniqueStop(l.stops, cs.huenstein);
        addUniqueStop(l.stops, cs.groessenritte);
        l.to = "Baunatal Großenritte";
        changed = true;
      }
    } else {
      // Inbound: existing [1557, 376, 1553, 1520, 85, ...]; replace the 1553->1520 gap with the real corridor chain.
      int p1553Idx = -1;
      for (int k = static_cast<int>(l.paths.size()) - 1; k >= 0; k--) {
        const int p = l.paths[static_cast<size_t>(k)].first;
        if (p < 0 || p >= static_cast<int>(rails->size())) continue;
        const RailJson& r = (*rails)[static_cast<size_t>(p)];
        double sx, sy, sz;
        sampleRailJson(r, 0, sx, sy, sz);
        if (std::hypot(sx + 630.8, sz - 85.6) < 8.0 && l.paths[static_cast<size_t>(k)].second == -1) {
          p1553Idx = k;
          break;
        }
      }
      // Target: the track of the line's existing Baunsberg stop (the second stop after Großenritte Bahnhof).
      int pBauns = -1;
      int baunsDir = 1;
      if (l.stops.size() >= 2) {
        pBauns = l.stops[1].first;
        for (const auto& pd : l.paths)
          if (pd.first == pBauns) {
            baunsDir = pd.second;
            break;
          }
      }
      if (pBauns < 0) {
        pBauns = cs.baunsbergIn.first >= 0 ? cs.baunsbergIn.first : cs.baunsberg.first;
        for (const auto& pd : l.paths)
          if (pd.first == pBauns) {
            baunsDir = pd.second;
            break;
          }
      }
      int pBaunsIdx = -1;
      for (size_t k = 0; k < l.paths.size(); k++)
        if (l.paths[k].first == pBauns && l.paths[k].second == baunsDir) {
          pBaunsIdx = static_cast<int>(k);
          break;
        }
      if (p1553Idx >= 0 && pBaunsIdx > p1553Idx) {
        const std::vector<CorridorWayState> chain =
            corridorWay(*rails, CorridorWayState{l.paths[static_cast<size_t>(p1553Idx)].first, -1}, CorridorWayState{pBauns, baunsDir});
        if (chain.size() >= 2) {
          std::vector<std::pair<int, int>> newPaths;
          for (int k = 0; k <= p1553Idx; k++) newPaths.push_back(l.paths[static_cast<size_t>(k)]);
          for (size_t k = 1; k < chain.size(); k++) newPaths.emplace_back(chain[k].path, chain[k].dir);
          for (size_t k = static_cast<size_t>(pBaunsIdx) + 1; k < l.paths.size(); k++) newPaths.push_back(l.paths[k]);
          l.paths = std::move(newPaths);
          // Insert the corridor stops after Großenritte Bahnhof (the first stop of the inbound line).
          std::vector<std::pair<int, double>> newStops;
          if (!l.stops.empty()) newStops.push_back(l.stops.front());
          addUniqueStop(newStops, cs.huenstein);
          addUniqueStop(newStops, cs.albertEinstein);
          addUniqueStop(newStops, cs.stadtmitte);
          addUniqueStop(newStops, cs.kleingarten);
          addUniqueStop(newStops, cs.vwWerk);
          for (size_t k = l.stops.empty() ? 0 : 1; k < l.stops.size(); k++) newStops.push_back(l.stops[k]);
          l.stops = std::move(newStops);
          l.from = "Baunatal Großenritte";
          changed = true;
        }
      }
    }
  }
  return changed ? std::static_pointer_cast<const LinesJson>(out) : base;
}

bool patchRealRailStops(RailNetwork& net, const std::vector<StopPlaceInfo>& places) {
  const StopPlaceInfo* stadt = nullptr;
  for (const StopPlaceInfo& p : places)
    if (p.name == "Stadtmitte" && p.town == "Baunatal" && p.id >= 0) {
      stadt = &p;
      break;
    }
  if (!stadt) return false;
  const int n = static_cast<int>(net.paths.size());
  if (n == 0) return false;
  for (int i = 0; i < n; i++) {
    const RailPath& p = net.paths[static_cast<size_t>(i)];
    if (p.wire == 0) continue;
    for (size_t j = 0; j < p.stops.size() && j < p.stopNames.size(); j++) {
      if (p.stopNames[j] != "Stadtmitte") continue;
      RailSample smp;
      net.sample(i, p.stops[j], smp);
      if (std::hypot(smp.x - stadt->x, smp.z - stadt->z) < 150.0) return false;
    }
  }
  // Find the corridor track (wired component of Hünstein) nearest to Baunatal Stadtmitte.
  int seed = -1;
  for (int i = 0; i < n; i++) {
    const RailPath& p = net.paths[static_cast<size_t>(i)];
    for (size_t j = 0; j < p.stopNames.size(); j++)
      if (p.stopNames[j] == "Hünstein") {
        RailSample smp;
        net.sample(i, p.stops[std::min(j, p.stops.size() - 1)], smp);
        if (inCorridorBox(smp.x, smp.z)) {
          seed = i;
          break;
        }
      }
    if (seed >= 0) break;
  }
  if (seed < 0) return false;
  std::vector<bool> seen(static_cast<size_t>(n), false);
  std::vector<int> todo{seed};
  seen[static_cast<size_t>(seed)] = true;
  while (!todo.empty()) {
    const int i = todo.back();
    todo.pop_back();
    const RailPath& p = net.paths[static_cast<size_t>(i)];
    auto visit = [&](int link) {
      const int qi = link >> 1;
      if (qi < 0 || qi >= n || seen[static_cast<size_t>(qi)]) return;
      const RailPath& q = net.paths[static_cast<size_t>(qi)];
      if (q.wire == 0 || q.pts.size() < 6) return;
      if (!inCorridorBox(q.pts.front(), q.pts[2]) && !inCorridorBox(q.pts[q.pts.size() - 3], q.pts[q.pts.size() - 1])) return;
      seen[static_cast<size_t>(qi)] = true;
      todo.push_back(qi);
    };
    for (int link : p.a) visit(link);
    for (int link : p.b) visit(link);
  }
  int bestPath = -1;
  double bestMark = 0;
  double bestD = 1e18;
  for (int i = 0; i < n; i++) {
    if (!seen[static_cast<size_t>(i)]) continue;
    const RailPath& p = net.paths[static_cast<size_t>(i)];
    if (p.len < 2) continue;
    // sample along path to find closest point to place
    const double step = 1.0;
    for (double s = 0; s <= p.len; s += step) {
      RailSample smp;
      net.sample(i, s, smp);
      if (smp.x < CORRIDOR_MIN_X || smp.x > CORRIDOR_MAX_X || smp.z < CORRIDOR_MIN_Z || smp.z > CORRIDOR_MAX_Z) continue;
      if (smp.x < -740 && smp.z < 100) continue;
      const double d = std::hypot(smp.x - stadt->x, smp.z - stadt->z);
      if (d < bestD) {
        bestD = d;
        bestPath = i;
        bestMark = s;
      }
    }
  }
  if (bestPath < 0 || bestD > 120.0) return false;
  RailPath& p = net.paths[static_cast<size_t>(bestPath)];
  // Do not add right on top of another stop mark.
  for (double existing : p.stops)
    if (std::abs(existing - bestMark) < 5.0) return false;
  size_t pos = 0;
  while (pos < p.stops.size() && p.stops[pos] < bestMark) pos++;
  p.stops.insert(p.stops.begin() + static_cast<long>(pos), bestMark);
  p.stopNames.insert(p.stopNames.begin() + static_cast<long>(pos), "Stadtmitte");
  p.stopSides.insert(p.stopSides.begin() + static_cast<long>(pos), 1);
  return true;
}

// ---- the clock in Kassel ----

double berlinOffset(double ms) {
  const int y = utcFields(ms).year;
  const double start = utcMs(y, 2, lastSunday(y, 2), 1);
  const double end = utcMs(y, 9, lastSunday(y, 9), 1);
  return ms >= start && ms < end ? 7200 : 3600;
}

BerlinClock berlinClock(double ms) {
  const DateFields local = utcFields(ms + berlinOffset(ms) * 1000);
  const double s = local.hours * 3600 + local.minutes * 60 + local.seconds + local.milliseconds / 1000.0;
  return BerlinClock{local.year, local.month + 1, local.date, local.day, s};
}

std::array<int, 2> easter(int y) {
  const int a = y % 19;
  const int b = y / 100;
  const int c = y % 100;
  const int d = b / 4;
  const int e = b % 4;
  const int f = (b + 8) / 25;
  const int g = (b - f + 1) / 3;
  const int h = (19 * a + b - d - g + 15) % 30;
  const int i = c / 4;
  const int k = c % 4;
  const int l = (32 + 2 * e + 2 * i - h - k) % 7;
  const int m = (a + 11 * h + 22 * l) / 451;
  const int n = h + l - 7 * m + 114;
  return {n / 31, (n % 31) + 1};
}

bool isHoliday(int y, int m, int d) { return holidays(y).count(m * 100 + d) > 0; }

DayType dayTypeOf(int y, int m, int d) {
  const int weekday = utcFields(utcMs(y, m - 1, d)).day;
  if (weekday == 0 || isHoliday(y, m, d)) return DAY_SUNDAY;
  if (weekday == 6 || (m == 12 && (d == 24 || d == 31))) return DAY_SATURDAY;
  return DAY_WEEKDAY;
}

ServiceTime serviceTime(double ms) {
  const BerlinClock c = berlinClock(ms);
  const double at = utcMs(c.y, c.m - 1, c.d);
  const auto typeAt = [&](int days) {
    const DateFields t = utcFields(at + days * DAY_SECONDS * 1000);
    return dayTypeOf(t.year, t.month + 1, t.date);
  };
  return ServiceTime{c.s, typeAt(0), typeAt(-1), typeAt(1)};
}

ServiceTime weekTime(int weekday, double s) {
  const auto type = [](int w) {
    const int k = ((w % 7) + 7) % 7;
    return k == 0 ? DAY_SUNDAY : k == 6 ? DAY_SATURDAY : DAY_WEEKDAY;
  };
  return ServiceTime{s, type(weekday), type(weekday - 1), type(weekday + 1)};
}

}  // namespace fs
