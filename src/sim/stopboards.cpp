// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/sim/stopboards.ts @ v1.7.7
#include "sim/stopboards.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "world/types.h"

namespace fs {

namespace {

bool callMatchesPlace(const Timetable& tt, const StopCall& c, const BoardPlace& place) {
  if (!c.pattern || c.k < 0 || c.k >= static_cast<int>(c.pattern->places.size())) return false;
  const int pl = c.pattern->places[static_cast<size_t>(c.k)];
  if (pl < 0) {
    // No place id on this call: accept only when the stop itself has no metadata to disambiguate.
    if (place.id >= 0 && (place.hasCoord || !place.town.empty() || !tt.placeInfo.empty())) return false;
    if (!c.pattern->stops.empty() && static_cast<size_t>(c.k) < c.pattern->stops.size() && !place.name.empty() &&
        c.pattern->stops[static_cast<size_t>(c.k)] != place.name)
      return false;
    return true;
  }
  if (place.id >= 0 && pl == place.id) return true;
  return sameStopPlace(tt, pl, place.id, place.name, place.town, place.x, place.z, place.hasCoord);
}

std::vector<StopCall> filteredNameCalls(const Timetable& tt, const BoardPlace& place) {
  std::vector<StopCall> out;
  auto it = tt.calls.find(place.name);
  if (it == tt.calls.end()) return out;
  for (const StopCall& c : it->second)
    if (callMatchesPlace(tt, c, place)) out.push_back(c);
  return out;
}

std::vector<Departure> boardDepartures(const Timetable& tt, const BoardPlace& place, const ServiceTime& at, int n, double horizon) {
  if (!tt.placeCalls.empty()) {
    if (place.id >= 0 && tt.placeCalls.count(place.id)) return departures(tt, StopKey(place.id), at, n, horizon);
    if (place.hasCoord || !place.town.empty()) return departuresAt(tt, place.id, place.name, place.town, place.x, place.z, place.hasCoord, at, n, horizon);
    return departures(tt, StopKey(place.id), at, n, horizon);
  }
  return departures(tt, StopKey(place.name), at, n, horizon);
}

}  // namespace

bool servedAt(const Timetable& tt, const BoardPlace& place) {
  if (!tt.placeCalls.empty()) {
    if (place.id >= 0) {
      if (tt.placeCalls.count(place.id) > 0) return true;
      if (place.hasCoord || !place.town.empty()) return !filteredNameCalls(tt, place).empty();
      return false;
    }
    if (place.hasCoord || !place.town.empty()) return !filteredNameCalls(tt, place).empty();
    return false;
  }
  return tt.calls.count(place.name) > 0;
}

std::optional<std::vector<BoardRow>> boardRows(const Timetable& tt, const BoardPlace& place, const ServiceTime& at, int n, double horizon) {
  if (!servedAt(tt, place)) return std::nullopt;
  const std::vector<Departure> list = boardDepartures(tt, place, at, n, horizon);
  std::vector<BoardRow> out;
  for (const Departure& d : list) {
    const int m = static_cast<int>(std::floor(d.wait / 60));
    BoardRow r;
    r.line = d.ref;
    r.destination = d.to;
    if (m < 60) r.minutes = std::max(0, m);
    else r.at = clockText(d.time);
    r.kind = d.kind;
    r.colour = d.colour;
    out.push_back(std::move(r));
  }
  return out;
}

// [2.2.3 issue #6 item 1] the vehicles of the game on the displays
std::optional<std::vector<BoardRow>> liveBoardRows(const Timetable& tt, const BoardPlace& place, const ServiceTime& at, const std::vector<LiveTrip>& live, int n, double horizon) {
  if (!servedAt(tt, place)) return std::nullopt;
  const bool byPlace = !tt.placeCalls.empty();
  std::vector<StopCall> selected;
  const std::vector<StopCall>* calls = nullptr;
  if (byPlace) {
    auto it = tt.placeCalls.find(place.id);
    if (it != tt.placeCalls.end()) calls = &it->second;
    else if (place.hasCoord || !place.town.empty()) {
      selected = filteredNameCalls(tt, place);
      if (!selected.empty()) calls = &selected;
    }
  } else {
    auto it = tt.calls.find(place.name);
    if (it != tt.calls.end()) calls = &it->second;
  }
  struct Row {
    double time;
    BoardRow row;
  };
  std::vector<Row> rows;
  const auto rowOf = [&](const TimetablePattern& p, int k, double time) {
    const TimetableLine& l = *p.line;
    BoardRow r;
    r.line = l.ref;
    r.destination = static_cast<size_t>(k) < p.dests.size() ? p.dests[static_cast<size_t>(k)] : p.to;
    const int m = static_cast<int>(std::floor((time - at.s) / 60));
    if (m < 60) r.minutes = std::max(0, m);
    else r.at = clockText(time);
    r.kind = l.kind;
    r.colour = l.colour;
    return r;
  };
  // the trips the vehicles of the game run: when they really leave here (the next call of each, from the stop it has not left yet)
  if (calls)
    for (const LiveTrip& lt : live) {
      if (!lt.pattern) continue;
      const TimetablePattern& p = *lt.pattern;
      int k = -1;
      for (const StopCall& c : *calls)
        if (c.pattern == lt.pattern && c.k >= lt.next && (k < 0 || c.k < k)) k = c.k;
      // (where its trip ends nobody gets on)
      if (k < 0 || (k == static_cast<int>(p.stops.size()) - 1 && !p.post)) continue;
      const double due = lt.t0 + p.dep[static_cast<size_t>(k)];
      const double time = std::max(at.s, lt.standing && k == lt.next ? due : due + lt.late);
      if (time - at.s > horizon) continue;
      BoardRow r = rowOf(p, k, time);
      r.live = true;
      r.late = static_cast<int>(std::floor(std::max(0.0, time - due) / 60));
      rows.push_back(Row{time, std::move(r)});
    }
  // the timetable's other trips (those of the vehicles above not again: they are where they are, not where the timetable has them)
  const std::vector<Departure> list = boardDepartures(tt, place, at, n + static_cast<int>(live.size()), horizon);
  for (const Departure& d : list) {
    bool run = false;
    for (const LiveTrip& lt : live)
      if (lt.pattern == d.trip.pattern && std::abs(lt.t0 - d.trip.t0) < 1) run = true;
    if (run) continue;
    rows.push_back(Row{d.time, rowOf(*d.trip.pattern, d.k, d.time)});
  }
  std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.time < b.time; });
  std::vector<BoardRow> out;
  for (Row& r : rows) {
    if (static_cast<int>(out.size()) >= n) break;
    out.push_back(std::move(r.row));
  }
  return out;
}

std::string clockText(double s) {
  const int64_t m = static_cast<int64_t>(std::floor(s / 60));
  const int64_t hm = static_cast<int64_t>(std::floor(static_cast<double>(m) / 60));
  const std::string h = padStart(std::to_string(((hm % 24) + 24) % 24), 2, '0');
  return h + ":" + padStart(std::to_string(((m % 60) + 60) % 60), 2, '0');
}

DisplaySize displayAt(int poleFlags, int placeKind, bool served) {
  if (poleFlags & STOP_FLAG_BOARD) return "board";
  if (!served) return "";
  if ((poleFlags & STOP_FLAG_SHELTER) || (placeKind & (STOP_FLAG_TRAM | STOP_FLAG_RAIL))) return "board";
  return "small";
}

}  // namespace fs
