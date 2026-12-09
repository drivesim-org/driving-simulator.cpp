// SPDX-License-Identifier: AGPL-3.0-only
// 2.6.0, lane c: riding a line – see lineride.h
#include "game/lineride.h"

#include <algorithm>
#include <cmath>

namespace fs {

namespace {

const TimetableLine* lineOf(const Timetable& tt, const TransitKind& kind, int index) { return kind == "tram" ? tt.tram(index) : tt.bus(index); }

bool runs(const TimetablePattern& p) {
  if (p.stops.size() < 2 || p.dep.size() < p.stops.size() || p.arr.size() < p.stops.size()) return false;
  for (const std::vector<double>& day : p.starts)
    if (!day.empty()) return true;
  return false;
}

}  // namespace

std::vector<const TimetablePattern*> ridePatterns(const Timetable& tt, const TransitKind& kind, const std::vector<int>& lines) {
  std::vector<const TimetablePattern*> out;
  for (const int index : lines)
    if (const TimetableLine* l = lineOf(tt, kind, index))
      for (const TimetablePattern& p : l->patterns)
        if (runs(p)) out.push_back(&p);
  std::stable_sort(out.begin(), out.end(), [](const TimetablePattern* a, const TimetablePattern* b) { return a->stops.size() > b->stops.size(); });
  return out;
}

int rideLineOf(const Timetable& tt, const TransitKind& kind, const std::vector<int>& lines, const TimetablePattern* pattern) {
  for (const int index : lines)
    if (const TimetableLine* l = lineOf(tt, kind, index))
      for (const TimetablePattern& p : l->patterns)
        if (&p == pattern) return index;
  return -1;
}

double RideLeg::momentAt(int k) const {
  if (!pattern || pattern->stops.empty()) return midnightMs;
  const size_t i = static_cast<size_t>(std::clamp(k, 0, static_cast<int>(pattern->stops.size()) - 1));
  // (standing there: between its arrival and its departure – a few seconds before it leaves; at the first stop,
  //  where a trip is only under way from its departure on, just after it)
  const double arr = pattern->arr[i], dep = pattern->dep[i];
  const double s = i == 0 ? dep + 0.5 : std::max(arr + 0.5, dep - 6);
  return midnightMs + (t0 + s) * 1000;
}

double RideLeg::endMs() const {
  if (!pattern || pattern->arr.empty()) return midnightMs;
  return midnightMs + (t0 + pattern->arr[pattern->stops.size() - 1]) * 1000;
}

std::optional<RideLeg> planRide(const Timetable& tt, const LineRideRequest& r, double nowMs) {
  const TimetablePattern* p = r.pattern;
  if (!p) {
    const std::vector<const TimetablePattern*> all = ridePatterns(tt, r.kind, {r.line});
    if (all.empty()) return std::nullopt;
    p = all.front();
  }
  if (!runs(*p) || r.from < 0 || r.from + 1 >= static_cast<int>(p->stops.size())) return std::nullopt;
  ServiceTime st = serviceTime(nowMs);
  double midnight = nowMs - st.s * 1000;
  // (a day without a trip of the course – a weekday's line on a Sunday: the world goes on to the next day that
  //  has some, from its morning on; the ride is of the line, not of the date)
  for (int day = 0; day < 8 && p->starts[static_cast<size_t>(st.day)].empty(); day++) {
    midnight += 86400000.0;
    st = serviceTime(midnight + 3600000.0 * 3);
    midnight = midnight + 3600000.0 * 3 - st.s * 1000;
    st.s = 0;
  }
  const std::vector<double>& starts = p->starts[static_cast<size_t>(st.day)];
  if (starts.empty()) return std::nullopt;
  const double leaves = p->dep[static_cast<size_t>(r.from)];
  double t0 = starts.front();
  for (const double s : starts)
    if (s + leaves >= st.s) {
      t0 = s;
      break;
    }
  RideLeg leg;
  leg.kind = r.kind;
  leg.line = r.line;
  leg.pattern = p;
  leg.t0 = t0;
  leg.midnightMs = midnight;
  leg.from = r.from;
  const std::string dest = static_cast<size_t>(r.from) < p->dests.size() && !p->dests[static_cast<size_t>(r.from)].empty() ? p->dests[static_cast<size_t>(r.from)] : !p->to.empty() ? p->to : p->stops.back();
  leg.watch = WatchRequest{r.kind, r.line, r.ref, r.colour, dest, p, t0, tripName(r.kind, r.line, *p, t0)};
  return leg;
}

RideAt rideAt(const RideLeg& leg, double nowMs) {
  RideAt a;
  const TimetablePattern* p = leg.pattern;
  if (!p || p->stops.size() < 2) {
    a.over = true;
    return a;
  }
  const double s = (nowMs - leg.midnightMs) / 1000 - leg.t0;
  const int n = static_cast<int>(p->stops.size());
  if (s >= p->arr[static_cast<size_t>(n - 1)]) {
    a.from = a.to = n - 1;
    a.standing = true;
    a.over = true;
    return a;
  }
  int k = 0;
  while (k + 1 < n && s >= p->arr[static_cast<size_t>(k + 1)]) k++;
  a.from = k;
  a.to = std::min(n - 1, k + 1);
  a.standing = s < p->dep[static_cast<size_t>(k)];
  a.until = a.standing ? p->dep[static_cast<size_t>(k)] - s : p->arr[static_cast<size_t>(a.to)] - s;
  return a;
}

const TimetablePattern* wayBack(const Timetable& tt, const TransitKind& kind, const std::vector<int>& lines, const TimetablePattern& pattern) {
  const TimetablePattern* best = nullptr;
  int bestScore = 0;
  for (const TimetablePattern* p : ridePatterns(tt, kind, lines)) {
    if (p == &pattern) continue;
    int score = 0;
    if (p->stops.front() == pattern.stops.back()) score += 2;
    if (p->stops.back() == pattern.stops.front()) score += 1;
    if (score > bestScore) {
      bestScore = score;
      best = p;
    }
  }
  return bestScore >= 2 ? best : nullptr;
}

}  // namespace fs
