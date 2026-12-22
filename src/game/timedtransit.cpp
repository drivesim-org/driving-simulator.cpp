// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/timedtransit.ts @ v1.7.7
#include "game/timedtransit.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <unordered_map>

#include "core/geom.h"
#include "core/js.h"
#include "world/lanes.h"

namespace fs {

namespace {

constexpr double INF = std::numeric_limits<double>::infinity();
/** the world's clock ran on this much more than between two looks for trips (ms): the vehicles are put anew */
constexpr double JUMP_MS = 30000;

/** a tram's: where on the tracks its stops are (piece → [mark, place in the pattern]) – null where one of them is not known */
using Marks = std::optional<std::unordered_map<int, std::vector<std::pair<double, int>>>>;

/** A trip as the vehicle running it knows it: its pattern, when it leaves its first stop, and the midnight that counts from. */
struct TripEntry {
  const TimetablePattern* pattern = nullptr;
  double t0 = 0;
  /** ms since 1970 of the midnight (local time in Kassel) its times count from */
  double day = 0;
  /** the stop of the pattern it stood at last (−1: none yet) – until its vehicle is under way (`bound`), the one the clock had it leave last (`from`) */
  int last = -1;
  int from = 0;
  bool bound = false;
  /** its vehicle has come to the end of it: it is not put on again */
  bool done = false;
  Marks marks;
  /** [2.2.3 issue #6 item 1] how late its vehicle left the stop it stood at last (s, 0: on time) */
  double late = 0;
  /** [2.2.3 issue #6 item 1] the vehicle the boards saw run it last (−1: none yet) – and `fresh`: another one runs it now that has not come to a stop yet (the boards then go by the clock) */
  int vehicle = -1;
  bool fresh = false;
};

/** Seconds after the midnight a trip counts from, at the moment `ms`. */
double since(const TripEntry& e, double ms) { return (ms - e.day) / 1000; }

/** The vehicle of a trip is under way: from here on the stops it stood at count, not the clock. */
void bind(TripEntry& e) {
  if (e.bound) return;
  e.bound = true;
  e.last = e.from;
}

/**
 * Of the stops `ks` of a trip, the one it is at or runs to: the next after
 * the one it stood at last, if that is among them – else the one whose
 * departure lies nearest to the moment (a line that loops passes a place twice).
 */
int nearestCall(const TripEntry& e, const std::vector<int>& ks, double now) {
  if (e.bound && std::find(ks.begin(), ks.end(), e.last + 1) != ks.end()) return e.last + 1;
  int best = -1;
  double bd = INF;
  for (int k : ks) {
    const double d = std::abs(e.t0 + e.pattern->dep[static_cast<size_t>(k)] - now);
    if (d < bd) {
      bd = d;
      best = k;
    }
  }
  return best;
}

/** When a vehicle is to be at stop k of its trip: at its arrival, ARRIVE_EARLY before it leaves at the latest – at the end of its trip, at its arrival. */
double arriveBy(const TripEntry& e, int k) {
  const TimetablePattern& p = *e.pattern;
  const auto K = static_cast<size_t>(k);
  const bool end = k == static_cast<int>(p.stops.size()) - 1 && !p.post;
  return e.t0 + (end ? p.arr[K] : std::min(p.arr[K], p.dep[K] - ARRIVE_EARLY));
}

// [2.2.3 issue #6 item 1] what the departure boards show of a trip under way
/** How late a vehicle came to stand at stop k of its trip (s: after the departure there by the timetable – 0 when in time). */
void noteLate(TripEntry& e, int k, double now) {
  const TimetablePattern& p = *e.pattern;
  const auto K = static_cast<size_t>(k);
  const bool end = k == static_cast<int>(p.stops.size()) - 1 && !p.post;
  e.late = std::max(0.0, now - (e.t0 + (end ? p.arr[K] : p.dep[K])));
  e.fresh = false;
}

/**
 * [2.2.3 issue #6 item 1] The boards see a trip run by vehicle `id`: another than before (the one before was taken
 * out and the trip put in again where the clock has it) – what the one before did counts no longer.
 */
void seenBy(TripEntry& e, int id, double ms) {
  if (e.vehicle == id) return;
  // (what the schedule keeps of the trip is left as it is: only what the boards see starts afresh)
  if (e.vehicle >= 0) {
    e.fresh = true;
    e.late = 0;
  }
  e.vehicle = id;
}

/** A trip under way as the boards see it (null: its vehicle is at its end); `standing`: the vehicle stands at a stop with its doors open. */
std::optional<LiveTrip> liveOf(const TripEntry& e, bool standing, double ms) {
  if (e.done) return std::nullopt;
  const TimetablePattern& p = *e.pattern;
  const double now = since(e, ms);
  LiveTrip lt;
  lt.pattern = &p;
  // (counted from the midnight of the moment, as the boards ask)
  lt.t0 = e.t0 + (e.day - (ms - serviceTime(ms).s * 1000)) / 1000;
  if (e.bound && !e.fresh) {
    lt.standing = standing && e.last >= 0;
    lt.next = lt.standing ? e.last : e.last + 1;
  } else {
    // (not yet come to a stop: put where the clock has it – standing at `from` until its departure there)
    int from = std::max(0, e.from);
    if (e.fresh) {
      from = 0;
      while (from + 1 < static_cast<int>(p.stops.size()) && e.t0 + p.dep[static_cast<size_t>(from) + 1] <= now) from++;
    }
    lt.standing = now < e.t0 + p.dep[static_cast<size_t>(std::min(from, static_cast<int>(p.dep.size()) - 1))];
    lt.next = lt.standing ? from : from + 1;
  }
  if (lt.next < 0 || lt.next >= static_cast<int>(p.stops.size())) return std::nullopt;
  lt.late = e.bound && !e.fresh ? e.late : 0;
  // (not there yet, and its time there has passed: at least that late)
  if (!lt.standing) lt.late = std::max(lt.late, now - (e.t0 + p.dep[static_cast<size_t>(lt.next)]));
  lt.late = std::max(0.0, lt.late);
  return lt;
}

/** The index of a pattern in its line's patterns (indexOf). */
int patternIndex(const TimetablePattern& p) {
  const std::vector<TimetablePattern>& list = p.line->patterns;
  for (size_t i = 0; i < list.size(); i++)
    if (&list[i] == &p) return static_cast<int>(i);
  return -1;
}

/** The trips the vehicles run, by their names (shared by the trams and the buses: the names differ). */
class TripBook {
 public:
  explicit TripBook(std::function<const Timetable*()> tt) : tt_(std::move(tt)) {}

  /** The name for a trip under way (the one it already has, if it has one), and its entry. */
  std::string name(const std::string& kind, int line, const TripState& trip, double day, const std::function<Marks()>& marks) {
    const TimetablePattern& p = *trip.pattern;
    const std::string abs = kind + ":" + std::to_string(line) + ":" + std::to_string(patternIndex(p)) + ":" + jsStr(jsRound(day / 1000 + trip.t0));
    std::string nm;
    auto it = names_.find(abs);
    if (it != names_.end() && !it->second.empty()) nm = it->second;
    else {
      nm = tripName(kind, line, p, trip.t0);
      names_[abs] = nm;
    }
    auto e = trips_.find(nm);
    if (e == trips_.end()) {
      TripEntry n;
      n.pattern = &p;
      n.t0 = trip.t0;
      n.day = day;
      n.last = -1;
      n.from = trip.from;
      n.bound = false;
      n.marks = marks();
      trips_.emplace(nm, std::move(n));
    } else if (!e->second.bound) e->second.from = trip.from;
    return nm;
  }

  /** The entry of a trip by its name – one named elsewhere (src/game/spectate.ts puts a vehicle there itself) is read from the name. */
  TripEntry* get(const std::string& name, double ms, const std::function<Marks(const TimetablePattern& p)>& marks) {
    if (name.empty()) return nullptr;
    auto have = trips_.find(name);
    if (have != trips_.end()) return &have->second;
    const Timetable* tt = tt_();
    // ^(b:)?(\d+):(\d+):(-?\d+(?:\.\d+)?)$
    if (!tt) return nullptr;
    std::string rest = name;
    const bool bus = startsWith(rest, "b:");
    if (bus) rest = rest.substr(2);
    const std::vector<std::string> parts = split(rest, ":");
    if (parts.size() != 3) return nullptr;
    const auto digits = [](const std::string& s) {
      if (s.empty()) return false;
      for (char c : s)
        if (c < '0' || c > '9') return false;
      return true;
    };
    const std::string& t = parts[2];
    {
      std::string u = t;
      if (!u.empty() && u[0] == '-') u = u.substr(1);
      const size_t dot = u.find('.');
      if (!digits(parts[0]) || !digits(parts[1]) || !digits(dot == std::string::npos ? u : u.substr(0, dot)) || (dot != std::string::npos && !digits(u.substr(dot + 1)))) return nullptr;
    }
    const TimetableLine* line = bus ? tt->bus(static_cast<int>(jsNumber(parts[0]))) : tt->tram(static_cast<int>(jsNumber(parts[0])));
    const int pi = static_cast<int>(jsNumber(parts[1]));
    const TimetablePattern* p = line && pi >= 0 && pi < static_cast<int>(line->patterns.size()) ? &line->patterns[static_cast<size_t>(pi)] : nullptr;
    if (!p) return nullptr;
    const ServiceTime now = serviceTime(ms);
    const double t0 = jsNumber(t);
    // (the stop it left last by the clock)
    int from = 0;
    while (from + 1 < static_cast<int>(p->stops.size()) && t0 + p->dep[static_cast<size_t>(from) + 1] <= now.s) from++;
    TripEntry e;
    e.pattern = p;
    e.t0 = t0;
    e.day = ms - now.s * 1000;
    e.last = -1;
    e.from = from;
    e.bound = false;
    e.marks = marks(*p);
    return &trips_.emplace(name, std::move(e)).first->second;
  }

  /** Has the vehicle of a trip come to its end? */
  bool done(const std::string& name) const {
    auto it = trips_.find(name);
    return it != trips_.end() && it->second.done;
  }

  /** Forget the trips that ended more than an hour ago (now and then). */
  void prune(double ms) {
    if (trips_.size() < 3000) return;
    for (auto it = trips_.begin(); it != trips_.end();) {
      const TripEntry& e = it->second;
      if (e.t0 + e.pattern->arr[e.pattern->stops.size() - 1] + 3600 < since(e, ms)) it = trips_.erase(it);
      else ++it;
    }
    if (names_.size() > 6000) names_.clear();
  }

 private:
  std::unordered_map<std::string, TripEntry> trips_;
  /** a trip by when it really leaves (line, pattern, ms): the name it was first given (past midnight its t0 is counted from another day) */
  std::unordered_map<std::string, std::string> names_;
  std::function<const Timetable*()> tt_;
};

// ---------------------------------------------------------------- the trams

class TramSchedule : public RailSchedule {
 public:
  explicit TramSchedule(TramScheduleHost h) : h_(std::move(h)), book_([t = h_.timetable] { return t(); }) {}

  std::vector<RailDue> due(double x, double z, double r0, double r1, bool all) override {
    const Timetable* tt = h_.timetable();
    const LinesJson* lines = h_.lines();
    RailTraffic& rail = h_.rail();
    std::vector<RailDue> out;
    const double ms = h_.nowMs();
    const NvvLiveFeed* nvv = (h_.realClock && h_.realClock() && h_.nvvLive) ? h_.nvvLive() : nullptr;
    const bool useLive = nvv && nvv->fresh(ms);
    if (useLive != liveMode_) {
      liveMode_ = useLive;
      rail.resync();
      return out;
    }
    const bool jumped = lastMs_ > 0 && std::abs(ms - lastMs_) > JUMP_MS;
    lastMs_ = ms;
    if (jumped) {
      // (they come again at once where their trips are now)
      rail.resync();
      return out;
    }
    if (useLive) {
      for (const NvvLiveVehicle& lv : nvv->vehiclesAt(ms)) {
        if (lv.kind != "tram") continue;
        if (std::hypot(lv.x - x, lv.z - z) > r1 + 150.0) continue;
        const std::optional<NvvTramMatch> m = matchNvvTramToRail(lv, rail, 120.0);
        if (!m) continue;
        const double d = std::hypot(m->x - x, m->z - z);
        if (d > r1 || (!all && !lv.standing && d < r0)) continue;
        RailDue due;
        due.trip = "nvv:" + lv.jid;
        due.line = m->line;
        due.path = m->path;
        due.s = m->s;
        due.dir = m->dir;
        due.k = m->k;
        due.speed = lv.standing ? 0.0 : 9.0;
        due.dest = !lv.dest.empty() ? lv.dest : (m->line >= 0 && static_cast<size_t>(m->line) < rail.lines.size() ? rail.lines[static_cast<size_t>(m->line)].to : "");
        if (lv.standing) due.dwell = 10.0;
        out.push_back(std::move(due));
      }
      return out;
    }
    if (!tt || !lines) return out;
    book_.prune(ms);
    const ServiceTime now = serviceTime(ms);
    const double day = ms - now.s * 1000;
    for (const auto& line : tt->lines) {
      if (!line || line->index < 0 || line->index >= static_cast<int>(lines->lines.size())) continue;
      const std::vector<std::pair<int, double>>& stops = lines->lines[static_cast<size_t>(line->index)].stops;
      for (const TripState& trip : tripsAt(*tt, line->index, now, LEAD)) {
        const TimetablePattern& p = *trip.pattern;
        // Skip trips already finished at their final terminus (they should not freshly spawn just to sit retired).
        if (trip.standing && trip.from == static_cast<int>(p.stops.size()) - 1 && !p.post) continue;
        const auto stopAt = [&](int k) -> const std::pair<int, double>* {
          const int j = k >= 0 && k < static_cast<int>(p.lineStops.size()) ? p.lineStops[static_cast<size_t>(k)] : -1;
          return j >= 0 && j < static_cast<int>(stops.size()) ? &stops[static_cast<size_t>(j)] : nullptr;
        };
        const std::pair<int, double>* a = stopAt(trip.from);
        const std::pair<int, double>* b = stopAt(trip.to);
        if (!a || !b) continue;
        const std::optional<LineSpot> spot = rail.lineSpot(line->index, PathMark{a->first, a->second}, PathMark{b->first, b->second}, trip.standing ? 0 : trip.frac);
        if (!spot) continue;
        rail.net.sample(spot->path, spot->s, smp_);
        const double d = std::hypot(smp_.x - x, smp_.z - z);
        // (one standing at its first stop until it leaves may appear close by: it has come in to start its trip there)
        const bool starting = trip.standing && trip.from == 0;
        if (d > r1 || (!all && !starting && d < r0)) continue;
        const std::string name = book_.name("tram", line->index, trip, day, [&] { return marksOf(p); });
        if (book_.done(name)) continue;
        RailDue due;
        due.trip = name;
        due.line = line->index;
        due.path = spot->path;
        due.s = spot->s;
        due.dir = spot->dir;
        due.k = spot->k;
        due.speed = trip.standing ? 0 : 9;
        due.dest = static_cast<size_t>(trip.from) < p.dests.size() && !p.dests[static_cast<size_t>(trip.from)].empty() ? p.dests[static_cast<size_t>(trip.from)] : p.to;
        if (trip.standing) due.dwell = trip.until - now.s;
        out.push_back(std::move(due));
      }
    }
    return out;
  }

  double wait(const RailVehicle& v, int path, double mark) override {
    if (startsWith(v.trip, "nvv:")) {
      const NvvLiveFeed* nvv = (h_.realClock && h_.realClock() && h_.nvvLive) ? h_.nvvLive() : nullptr;
      if (nvv && nvv->fresh(h_.nowMs())) {
        if (const std::optional<NvvLiveVehicle> lv = nvv->findAt(v.trip.substr(4), h_.nowMs())) {
          return lv->standing ? 10.0 : 0.0;
        }
      }
      return 0.0;
    }
    TripEntry* e = entry(v);
    if (!e) return 0;
    seenBy(*e, v.id, h_.nowMs());   // [2.2.3 issue #6 item 1]
    bind(*e);
    const std::optional<std::vector<int>> ks = callsAt(*e, path, mark);
    const TimetablePattern& p = *e->pattern;
    // (where its stops are not known: no more than the doors take)
    const double now = since(*e, h_.nowMs());
    const int k = ks ? nearestCall(*e, *ks, now) : -1;
    if (k < 0) return 0;
    e->last = k;
    noteLate(*e, k, now);   // [2.2.3 issue #6 item 1]
    if (k == static_cast<int>(p.stops.size()) - 1 && !p.post) return 0;
    return e->t0 + p.dep[static_cast<size_t>(k)] - now;
  }

  bool hasService() const override {
    if (h_.realClock && h_.realClock() && h_.nvvLive && h_.nvvLive() && h_.nvvLive()->fresh(h_.nowMs())) return true;
    const Timetable* tt = h_.timetable();
    if (!tt) return false;
    for (const auto& line : tt->lines)
      if (line && !line->patterns.empty()) return true;
    return false;
  }

  bool hasCalls() const override { return true; }
  bool calls(const RailVehicle& v, int path, double mark) override {
    TripEntry* e = entry(v);
    const std::optional<std::vector<int>> ks = e ? callsAt(*e, path, mark) : std::nullopt;
    return !ks || !ks->empty();
  }

  bool hasPace() const override { return true; }
  double pace(const RailVehicle& v, int path, double mark, double dist) override {
    if (startsWith(v.trip, "nvv:")) {
      const NvvLiveFeed* nvv = (h_.realClock && h_.realClock() && h_.nvvLive) ? h_.nvvLive() : nullptr;
      if (nvv && nvv->fresh(h_.nowMs()) && !v.cars.empty()) {
        if (const std::optional<NvvLiveVehicle> lv = nvv->findAt(v.trip.substr(4), h_.nowMs())) {
          const RailCar& f = v.cars[0];
          const double fx = -std::sin(f.yaw);
          const double fz = -std::cos(f.yaw);
          const double ahead = (lv->x - f.x) * fx + (lv->z - f.z) * fz;
          // If simulated tram ran ahead of real NVV GPS position, gently pace down to stay in sync.
          if (ahead < -60.0) return 0.5;
          if (ahead < -20.0) return std::clamp(6.0 + ahead * 0.08, 1.2, 6.0);
          return INF;
        }
      }
      return INF;
    }
    TripEntry* e = entry(v);
    const std::optional<std::vector<int>> ks = e ? callsAt(*e, path, mark) : std::nullopt;
    if (!e || !ks || ks->empty()) return INF;
    const double now = since(*e, h_.nowMs());
    const int k = nearestCall(*e, *ks, now);
    return paceFor(dist, arriveBy(*e, k) - now);
  }

  bool hasToward() const override { return true; }
  std::optional<PathMark> toward(const RailVehicle& v) override {
    TripEntry* e = entry(v);
    const LinesJson* lines = h_.lines();
    const LineJson* line = e && lines && e->pattern->line->index >= 0 && e->pattern->line->index < static_cast<int>(lines->lines.size()) ? &lines->lines[static_cast<size_t>(e->pattern->line->index)] : nullptr;
    if (e && line) {
      bind(*e);
      for (int k = e->last + 1; k < static_cast<int>(e->pattern->stops.size()); k++) {
        const int j = e->pattern->lineStops[static_cast<size_t>(k)];
        if (j >= 0 && j < static_cast<int>(line->stops.size()))
          return PathMark{line->stops[static_cast<size_t>(j)].first, line->stops[static_cast<size_t>(j)].second, e->pattern->line->index};
      }
      return std::nullopt;
    }
    // no timetable for the line here: its own stop list still says where the next stop is
    if (!lines || !v.line || v.line->index < 0 || v.line->index >= static_cast<int>(lines->lines.size())) return std::nullopt;
    const LineJson& l = lines->lines[static_cast<size_t>(v.line->index)];
    const int from = std::max(0, v.line->k);
    for (const auto& [p, mark] : l.stops) {
      int at = -1;
      for (int j = from; j < static_cast<int>(l.paths.size()); j++)
        if (l.paths[static_cast<size_t>(j)].first == p) {
          at = j;
          break;
        }
      if (at < 0) continue;
      if (at > from || (v.dir > 0 ? mark > v.s + 1 : mark < v.s - 1)) return PathMark{p, mark, v.line->index};
    }
    return std::nullopt;
  }

  /** [2.2.3 issue #6 item 1] the trip a tram runs, as the boards see it */
  std::optional<LiveTrip> live(const RailVehicle& v) {
    if (v.trip.empty() || v.retire) return std::nullopt;
    TripEntry* e = entry(v);
    if (!e) return std::nullopt;
    seenBy(*e, v.id, h_.nowMs());
    return liveOf(*e, v.dwell > 0 && v.speed < 0.5, h_.nowMs());
  }

  bool hasEnds() const override { return true; }
  bool ends(const RailVehicle& v) override {
    if (startsWith(v.trip, "nvv:")) return false;
    TripEntry* e = entry(v);
    if (!e || e->last != static_cast<int>(e->pattern->stops.size()) - 1 || e->pattern->post) return false;
    e->done = true;
    return true;
  }

 private:
  TramScheduleHost h_;
  TripBook book_;
  RailSample smp_;
  /** the world's moment at the last look for trips: when the clock ran on while the world stood still (a pause, the big map open), the trams are put anew */
  double lastMs_ = 0;
  bool liveMode_ = false;

  Marks marksOf(const TimetablePattern& p) const {
    const LinesJson* lines = h_.lines();
    const int li = p.line->index;
    if (!lines || li < 0 || li >= static_cast<int>(lines->lines.size())) return std::nullopt;
    const std::vector<std::pair<int, double>>& stops = lines->lines[static_cast<size_t>(li)].stops;
    std::unordered_map<int, std::vector<std::pair<double, int>>> out;
    for (size_t k = 0; k < p.lineStops.size(); k++) {
      const int j = p.lineStops[k];
      if (j < 0 || j >= static_cast<int>(stops.size())) continue;
      const std::pair<int, double>& st = stops[static_cast<size_t>(j)];
      out[st.first].emplace_back(st.second, static_cast<int>(k));
    }
    if (out.empty()) return std::nullopt;
    return out;
  }

  TripEntry* entry(const RailVehicle& v) {
    return book_.get(v.trip, h_.nowMs(), [this](const TimetablePattern& p) { return marksOf(p); });
  }

  /** the stops of the trip at the mark `mark` of piece `path` (null: not known where its stops are) */
  static std::optional<std::vector<int>> callsAt(const TripEntry& e, int path, double mark) {
    if (!e.marks) return std::nullopt;
    std::vector<int> out;
    auto it = e.marks->find(path);
    if (it != e.marks->end())
      for (const auto& [m, k] : it->second)
        if (std::abs(m - mark) < 1.5) out.push_back(k);
    return out;
  }
};

// ---------------------------------------------------------------- the buses

/** how many buses of the timetables may be about the player at once */
constexpr int BUS_CAP = 18;
/** the least a bus of the timetable stands at a stop (s) */
constexpr double BUS_DWELL = 8;
/** a bus this far from where its trip is by the timetable (m) is put there anew, out of the player's sight */
constexpr double BUS_MISPLACED = 300;
/** acceleration/braking time ramp for city buses in paceFor (s per m/s) */
constexpr double BUS_PACE_RAMP = 0.5 / 1.4 + 0.5 / 1.8;

class TimedBuses : public BusSchedule {
 public:
  explicit TimedBuses(BusScheduleHost h) : h_(std::move(h)), book_([t = h_.timetable] { return t(); }) {}

  bool timed(int line) override {
    const Timetable* tt = h_.timetable();
    return tt && tt->bus(line);
  }

  void reset() override {
    fresh_ = true;
    timer_ = 0;
  }

  void step(double dt, const PlayerState& player) override {
    timer_ -= dt;
    if (timer_ > 0) return;
    timer_ = 2;
    const Timetable* tt = h_.timetable();
    TransitSource* src = h_.source();
    BusLines* lines = src ? src->busLines() : nullptr;
    Traffic& traffic = h_.traffic();
    if (!src || !lines || traffic.targetCount <= 0) return;
    const double ms = h_.nowMs();
    const NvvLiveFeed* nvv = (h_.realClock && h_.realClock() && h_.nvvLive) ? h_.nvvLive() : nullptr;
    const bool useLive = nvv && nvv->fresh(ms);
    if (useLive != liveMode_) {
      liveMode_ = useLive;
      resyncBuses(traffic);
      return;
    }
    // (the clock ran on while the world stood still – a pause, the big map open: the buses are put anew where their trips are now)
    if (lastMs_ > 0 && std::abs(ms - lastMs_) > JUMP_MS) resyncBuses(traffic);
    lastMs_ = ms;
    const bool all = fresh_;
    fresh_ = false;
    const double r0 = 170;
    const double r1 = traffic.spawnRadius;

    if (useLive) {
      struct LiveBusFound {
        std::string name;
        double d;
        int line;
        int k;
        double x, z;
        bool standing;
        std::string ref;
        std::string dest;
      };
      std::vector<LiveBusFound> liveFound;
      for (const NvvLiveVehicle& lv : nvv->vehiclesAt(ms)) {
        if (lv.kind != "bus") continue;
        if (std::hypot(lv.x - player.x, lv.z - player.z) > r1 + 150.0) continue;
        const std::optional<NvvBusMatch> m = matchNvvBusToLine(lv, *lines, [src](int w) { return src->wayCourse(w); }, 120.0);
        if (!m) continue;
        const double d = std::hypot(m->x - player.x, m->z - player.z);
        if (d > r1 || (!all && !lv.standing && d < r0)) continue;
        liveFound.push_back(LiveBusFound{"nvv:" + lv.jid, d, m->line, m->k, m->x, m->z, lv.standing, lv.ref, lv.dest});
      }
      std::stable_sort(liveFound.begin(), liveFound.end(), [](const LiveBusFound& a, const LiveBusFound& b) { return a.d < b.d; });
      int n = 0;
      for (const TrafficCar* c : traffic.cars)
        if (c->bus && !c->bus->trip.empty()) n++;
      for (const LiveBusFound& f : liveFound) {
        TrafficCar* had = nullptr;
        for (TrafficCar* c : traffic.cars)
          if (c->bus && c->bus->trip == f.name) {
            had = c;
            break;
          }
        if (had) {
          const double safeR = 140.0;
          if ((traffic.keepId != 0 && had->id == traffic.keepId) || (had->bus && had->bus->dwell > 0) ||
              std::hypot(had->x - f.x, had->z - f.z) < 130.0 || std::hypot(had->x - player.x, had->z - player.z) < safeR || f.d < safeR)
            continue;
          traffic.removeCar(had);
          n--;
        }
        if (n >= BUS_CAP) break;
        const BusLine& line = *lines->lines[static_cast<size_t>(f.line)];
        const std::string to = !f.dest.empty() ? f.dest : line.to;
        Lane* lane = nullptr;
        double along = 6.0;
        int spawnK = f.k;
        const int nWays = static_cast<int>(line.ways.size());
        for (int off : {0, -1, 1, -2, 2}) {
          const int ck = f.k + off;
          if (ck < 0 || ck >= nWays) continue;
          const int w = line.ways[static_cast<size_t>(ck)];
          if (w < 0) continue;
          const int eid = w >> 1;
          if (eid < 0) continue;
          const LaneGraph::EdgeLanes* el = traffic.graph.edgeLanes[eid];
          const std::vector<Lane*>* laneList = el ? ((w & 1) == 0 ? &el->fwd : &el->back) : nullptr;
          Lane* cand = nullptr;
          if (laneList && !laneList->empty()) {
            cand = (*laneList)[0];
            for (Lane* l : *laneList)
              if (l->idx == 0) {
                cand = l;
                break;
              }
            if (cand && laneList->size() > 1) cand = traffic.busLaneFor(*cand, BusOnLine{f.ref, to, f.line, ck, 0});
          }
          if (!cand || cand->len < 12.5) continue;
          double candAlong = 6.0;
          if (off == 0) {
            projectOnPolyline(cand->edge->pl, f.x, f.z, proj_);
            const double projAlong = cand->dir > 0 ? proj_.s - cand->s0 : cand->s0 - proj_.s;
            candAlong = std::clamp(projAlong, 6.0, std::max(6.0, cand->len - 6.0));
          } else if (off < 0) candAlong = std::max(6.0, cand->len - 6.5);
          else candAlong = std::min(cand->len - 6.0, 6.5);
          bool full = false;
          if (const std::vector<TrafficCar*>* on = traffic.carsOn(*cand))
            for (const TrafficCar* o : *on)
              if (std::abs(o->s - candAlong) < 20.0) full = true;
          if (full) continue;
          lane = cand;
          along = candAlong;
          spawnK = ck;
          break;
        }
        if (!lane) continue;
        TrafficCar* car = traffic.addCar(*lane, along, true, BusOnLine{f.ref, to, f.line, spawnK, 0});
        if (!car || !car->bus) continue;
        car->bus->trip = f.name;
        if (f.standing) {
          car->v = 0;
          car->bus->dwell = BUS_DWELL;
        }
        n++;
      }
      return;
    }

    if (!tt) return;
    book_.prune(ms);
    const ServiceTime now = serviceTime(ms);
    const double day = ms - now.s * 1000;
    Stops* stops = src->stops();
    struct Found {
      std::string name;
      double d;
      int line;
      TripState trip;
      double x, z;
      int k;
    };
    std::vector<Found> found;
    for (size_t li = 0; li < tt->buses.size(); li++) {
      const TimetableLine* tl = tt->buses[li].get();
      const BusLine* line = li < lines->lines.size() ? lines->lines[li] : nullptr;
      if (!tl || !line) continue;
      for (const TripState& trip : busTripsAt(*tt, static_cast<int>(li), now, LEAD)) {
        const TimetablePattern& p = *trip.pattern;
        // Skip trips already at their final stop (nobody boards there).
        if (trip.standing && trip.from == static_cast<int>(p.stops.size()) - 1 && !p.post) continue;
        const auto at = [](const std::vector<int>& v, int k) { return k >= 0 && k < static_cast<int>(v.size()) ? v[static_cast<size_t>(k)] : -1; };
        // (far off by its stops: not worked out further)
        const int pf = at(p.places, trip.from);
        const StopPlace* pa = stops && pf >= 0 && pf < static_cast<int>(stops->places.size()) ? &stops->places[static_cast<size_t>(pf)] : nullptr;
        if (pa && std::hypot(pa->x - player.x, pa->z - player.z) > r1 + 1500) continue;
        const std::optional<Spot> spot = spotOf(*src, TripSpot{"bus", static_cast<int>(li), at(p.lineStops, trip.from), at(p.lineStops, trip.to), at(p.places, trip.from), at(p.places, trip.to), trip.standing, trip.frac});
        if (!spot || !spot->k) continue;
        const double d = std::hypot(spot->x - player.x, spot->z - player.z);
        // (one standing at its first stop until it leaves may appear close by: it has come in to start its trip there)
        if (d > r1 || (!all && d < r0 && !(trip.standing && trip.from == 0))) continue;
        const std::string name = book_.name("bus", static_cast<int>(li), trip, day, [] { return Marks(); });
        if (!book_.done(name)) found.push_back(Found{name, d, static_cast<int>(li), trip, spot->x, spot->z, *spot->k});
      }
    }
    std::stable_sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.d < b.d; });
    int n = 0;
    for (const TrafficCar* c : traffic.cars)
      if (c->bus && !c->bus->trip.empty()) n++;
    for (const Found& f : found) {
      TrafficCar* had = nullptr;
      for (TrafficCar* c : traffic.cars)
        if (c->bus && c->bus->trip == f.name) {
          had = c;
          break;
        }
      if (had) {
        // far from where its trip is, and the player close to neither (and not watched / currently boarding): put there anew
        const double safeR = std::max(r0, 220.0);
        if ((traffic.keepId != 0 && had->id == traffic.keepId) || (had->bus && had->bus->dwell > 0) ||
            std::hypot(had->x - f.x, had->z - f.z) < BUS_MISPLACED || std::hypot(had->x - player.x, had->z - player.z) < safeR || f.d < safeR)
          continue;
        traffic.removeCar(had);
        n--;
      }
      if (n >= BUS_CAP) break;
      const BusLine& line = *lines->lines[static_cast<size_t>(f.line)];
      const TimetablePattern& p = *f.trip.pattern;
      const std::string to = static_cast<size_t>(f.trip.from) < p.dests.size() && !p.dests[static_cast<size_t>(f.trip.from)].empty() ? p.dests[static_cast<size_t>(f.trip.from)] : line.to;
      // Probe the exact timetable way first; if it is a short intersection link (< 12.5 m) or occupied, fall back to adjacent line ways.
      Lane* lane = nullptr;
      double along = 6.0;
      int spawnK = f.k;
      bool standAtStop = false;
      const int nWays = static_cast<int>(line.ways.size());
      for (int off : {0, -1, 1, -2, 2}) {
        const int ck = f.k + off;
        if (ck < 0 || ck >= nWays) continue;
        const int w = line.ways[static_cast<size_t>(ck)];
        if (w < 0) continue;
        const int eid = w >> 1;
        if (eid < 0) continue;
        const LaneGraph::EdgeLanes* el = traffic.graph.edgeLanes[eid];
        const std::vector<Lane*>* lanes = el ? ((w & 1) == 0 ? &el->fwd : &el->back) : nullptr;
        Lane* cand = nullptr;
        if (lanes && !lanes->empty()) {
          cand = (*lanes)[0];
          for (Lane* l : *lanes)
            if (l->idx == 0) {
              cand = l;
              break;
            }
          if (cand && lanes->size() > 1) cand = traffic.busLaneFor(*cand, BusOnLine{line.ref, to, f.line, ck, 0});
        }
        if (!cand || cand->len < 12.5) continue;
        double candAlong = 6.0;
        bool candStand = false;
        if (off == 0) {
          projectOnPolyline(cand->edge->pl, f.x, f.z, proj_);
          const double projAlong = cand->dir > 0 ? proj_.s - cand->s0 : cand->s0 - proj_.s;
          if (f.trip.standing && projAlong < 14.0) {
            // Short bay / stop right near lane start: spawning 10 m back would clamp past the pole and depart early.
            // Place the bus directly at the stop platform in standing dwell instead.
            const double stopFront = std::clamp(projAlong + 1.5, std::min(12.0, cand->len - 0.5), cand->len - 0.5);
            candAlong = std::clamp(stopFront - 6.0, 6.0, std::max(6.0, cand->len - 6.0));
            candStand = true;
          } else {
            // (its front a few metres short of where the timetable has it: one standing at its stop pulls up to the pole)
            candAlong = std::max(6.0, std::min(cand->len - 6.0, projAlong - 10.0));
          }
        } else if (off < 0) {
          candAlong = std::max(6.0, cand->len - 6.5);
        } else {
          candAlong = std::min(cand->len - 6.0, 6.5);
        }
        bool full = false;
        if (const std::vector<TrafficCar*>* on = traffic.carsOn(*cand))
          for (const TrafficCar* o : *on)
            if (std::abs(o->s - candAlong) < 20.0) full = true;
        if (full) continue;
        lane = cand;
        along = candAlong;
        spawnK = ck;
        standAtStop = candStand;
        break;
      }
      if (!lane) continue;
      TrafficCar* car = traffic.addCar(*lane, along, true, BusOnLine{line.ref, to, f.line, spawnK, 0});
      if (!car || !car->bus) continue;
      car->bus->trip = f.name;
      if (f.trip.standing && spawnK == f.k) {
        car->v = 0;
        if (standAtStop) {
          const int fromPlace = f.trip.from >= 0 && f.trip.from < static_cast<int>(p.places.size()) ? p.places[static_cast<size_t>(f.trip.from)] : -1;
          if (fromPlace >= 0) car->bus->served = fromPlace * 64 + 63;
          car->bus->doors = true;
          car->bus->dwell = std::clamp(f.trip.until - now.s, BUS_DWELL, 600.0);
          if (TripEntry* e = book_.get(f.name, ms, [](const TimetablePattern&) { return Marks(); })) {
            seenBy(*e, car->id, ms);
            bind(*e);
            e->last = f.trip.from;
          }
        }
      }
      n++;
    }
  }

  /** [2.2.3 issue #6 item 1] the trip a bus runs, as the boards see it */
  std::optional<LiveTrip> live(const TrafficCar& car) {
    if (!car.bus || car.bus->trip.empty() || car.bus->retired) return std::nullopt;
    TripEntry* e = book_.get(car.bus->trip, h_.nowMs(), [](const TimetablePattern&) { return Marks(); });
    if (!e) return std::nullopt;
    seenBy(*e, car.id, h_.nowMs());
    return liveOf(*e, car.bus->dwell > 0, h_.nowMs());
  }

  double dwell(TrafficCar& car, int pole, double least) override {
    TripEntry* e = car.bus ? book_.get(car.bus->trip, h_.nowMs(), [](const TimetablePattern&) { return Marks(); }) : nullptr;
    if (!car.bus || !e) return least;
    TrafficCar::Bus& bus = *car.bus;
    seenBy(*e, car.id, h_.nowMs());   // [2.2.3 issue #6 item 1]
    bind(*e);
    const TimetablePattern& p = *e->pattern;
    const int place = stopPlaceOf(pole);
    std::vector<int> ks;
    for (size_t k = 0; k < p.places.size(); k++)
      if (p.places[k] == place) ks.push_back(static_cast<int>(k));
    const double now = since(*e, h_.nowMs());
    const int k = nearestCall(*e, ks, now);
    if (k < 0) return std::min(least, BUS_DWELL * 1.5);
    e->last = k;
    noteLate(*e, k, now);   // [2.2.3 issue #6 item 1]
    // Update the bus headsign to match the timetable pattern's live destination at stop k (same as stop departure boards).
    if (bus.line && static_cast<size_t>(k) < p.dests.size() && !p.dests[static_cast<size_t>(k)].empty())
      bus.line->to = p.dests[static_cast<size_t>(k)];
    if (k == static_cast<int>(p.stops.size()) - 1 && !p.post) {
      // the end of its trip: everybody gets off, and it goes
      bus.retired = true;
      e->done = true;
      return BUS_DWELL * 1.5;
    }
    return std::max(BUS_DWELL, std::min(600.0, e->t0 + p.dep[static_cast<size_t>(k)] - now));
  }

  bool calls(const TrafficCar& car, int place) override {
    if (!car.bus || car.bus->trip.empty()) return true;
    TripEntry* e = book_.get(car.bus->trip, h_.nowMs(), [](const TimetablePattern&) { return Marks(); });
    if (!e || !e->pattern || e->pattern->places.empty()) return true;
    const TimetablePattern& p = *e->pattern;
    const int startK = e->bound ? std::max(0, e->last + 1) : std::max(0, e->from);
    for (int k = startK; k < static_cast<int>(p.places.size()); k++)
      if (p.places[static_cast<size_t>(k)] == place) return true;
    return false;
  }

  double pace(const TrafficCar& car) override {
    if (!car.bus || car.bus->trip.empty() || car.bus->retired) return INF;
    if (startsWith(car.bus->trip, "nvv:")) {
      const NvvLiveFeed* nvv = (h_.realClock && h_.realClock() && h_.nvvLive) ? h_.nvvLive() : nullptr;
      if (nvv && nvv->fresh(h_.nowMs())) {
        if (const std::optional<NvvLiveVehicle> lv = nvv->findAt(car.bus->trip.substr(4), h_.nowMs())) {
          const double fx = -std::sin(car.yaw);
          const double fz = -std::cos(car.yaw);
          const double ahead = (lv->x - car.x) * fx + (lv->z - car.z) * fz;
          if (ahead < -55.0) return 1.0;
          if (ahead < -20.0) return std::clamp(6.5 + ahead * 0.08, 1.5, 6.5);
          return INF;
        }
      }
      return INF;
    }
    TripEntry* e = book_.get(car.bus->trip, h_.nowMs(), [](const TimetablePattern&) { return Marks(); });
    if (!e || e->done || !e->pattern) return INF;
    const TimetablePattern& p = *e->pattern;
    const double now = since(*e, h_.nowMs());
    int nextK = -1;
    if (e->bound) {
      nextK = e->last + 1;
    } else if (e->from == 0 && !p.dep.empty() && now < e->t0 + p.dep[0]) {
      nextK = 0;
    } else {
      nextK = e->from + 1;
    }
    if (nextK < 0 || nextK >= static_cast<int>(p.stops.size())) return INF;
    const double timeLeft = arriveBy(*e, nextK) - now;
    if (timeLeft <= 1.0) return INF;
    TransitSource* src = h_.source();
    BusLines* lines = src ? src->busLines() : nullptr;
    Traffic& traffic = h_.traffic();
    double dist = -1.0;
    if (lines && car.bus->line && car.bus->line->off == 0 && car.bus->line->index >= 0 &&
        car.bus->line->index < static_cast<int>(lines->lines.size())) {
      const BusOnLine& on = *car.bus->line;
      const BusLine* bl = lines->lines[static_cast<size_t>(on.index)];
      const int lsIdx = nextK < static_cast<int>(p.lineStops.size()) ? p.lineStops[static_cast<size_t>(nextK)] : -1;
      if (bl && lsIdx >= 0 && lsIdx < static_cast<int>(bl->stops.size())) {
        const BusLineStop& st = bl->stops[static_cast<size_t>(lsIdx)];
        if (st.k == on.k && car.lane) {
          const double ePos = car.lane->s0 + car.lane->dir * (car.s + car.length / 2.0);
          const double alongOnWay = car.lane->dir > 0 ? ePos : car.lane->edge->len - ePos;
          dist = st.m - alongOnWay;
        } else if (st.k > on.k && st.k < static_cast<int>(bl->ways.size())) {
          double sum = 0.0;
          if (car.lane) sum += std::max(0.0, car.lane->len - (car.s + car.length / 2.0));
          else if (car.conn) sum += std::max(0.0, car.conn->len - car.s);
          for (int j = on.k + 1; j < st.k; j++) {
            const int eid = bl->ways[static_cast<size_t>(j)] >> 1;
            if (eid >= 0) {
              const LaneGraph::EdgeLanes* el = traffic.graph.edgeLanes[eid];
              if (el && !el->fwd.empty()) sum += el->fwd[0]->edge->len;
              else if (el && !el->back.empty()) sum += el->back[0]->edge->len;
            }
          }
          sum += st.m;
          dist = sum;
        }
      }
    }
    if (dist < 0.0) {
      Stops* stops = src ? src->stops() : nullptr;
      const int place = nextK < static_cast<int>(p.places.size()) ? p.places[static_cast<size_t>(nextK)] : -1;
      if (stops && place >= 0 && place < static_cast<int>(stops->places.size())) {
        const StopPlace& sp = stops->places[static_cast<size_t>(place)];
        dist = std::hypot(sp.x - car.x, sp.z - car.z) * 1.15;
      }
    }
    if (dist <= 15.0) return INF;
    return paceFor(dist, timeLeft, BUS_PACE_RAMP);
  }

 private:
  BusScheduleHost h_;
  TripBook book_;
  double timer_ = 0;
  bool fresh_ = true;
  double lastMs_ = 0;
  bool liveMode_ = false;
  PolyProjection proj_;
};

}  // namespace

double paceFor(double dist, double time, double ramp) {
  if (time <= 1 || dist <= 0) return INF;
  // dist / v + ramp · v = time
  const double disc = time * time - 4 * ramp * dist;
  if (disc < 0) return INF;
  return (time - std::sqrt(disc)) / (2 * ramp);
}

std::unique_ptr<RailSchedule> tramSchedule(TramScheduleHost h) { return std::make_unique<TramSchedule>(std::move(h)); }

void resyncBuses(Traffic& traffic) {
  for (size_t i = traffic.cars.size(); i-- > 0;) {
    TrafficCar* c = traffic.cars[i];
    if (traffic.keepId != 0 && c->id == traffic.keepId) continue;
    if (c->bus && (!c->bus->trip.empty() || !c->bus->line)) traffic.removeCar(c);
  }
  if (traffic.busSchedule) traffic.busSchedule->reset();
}

std::unique_ptr<BusSchedule> busSchedule(BusScheduleHost h) { return std::make_unique<TimedBuses>(std::move(h)); }

// [2.2.3 issue #6 item 1]
std::vector<LiveTrip> liveTrips(RailSchedule* trams, const RailTraffic* rail, BusSchedule* buses, const Traffic* traffic) {
  std::vector<LiveTrip> out;
  if (auto* ts = dynamic_cast<TramSchedule*>(trams); ts && rail)
    for (const auto& v : rail->vehicles)
      if (std::optional<LiveTrip> lt = ts->live(*v)) out.push_back(*lt);
  if (auto* bs = dynamic_cast<TimedBuses*>(buses); bs && traffic)
    for (const TrafficCar* c : traffic->cars)
      if (std::optional<LiveTrip> lt = bs->live(*c)) out.push_back(*lt);
  return out;
}

}  // namespace fs
