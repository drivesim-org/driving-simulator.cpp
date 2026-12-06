// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2.3, issue #6 item 1: the departure displays show the trams and buses of the game as they really run – a trip
 * whose vehicle is under way leaves when that vehicle does (late ones after their time by the timetable has passed,
 * with how late), the timetable's other trips as it has them, and a board where no vehicle of the game calls keeps
 * the timetable (src/sim/stopboards liveBoardRows, src/game/timedtransit liveTrips).
 *
 * 1.7.7 had the same fault: its boards read the timetable alone (game.ts:790, render/transit.ts:485).
 */
// LINK: game ui reality i18n sim audio world geo core platform
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "core/date.h"
#include "core/js.h"
#include "game/timedtransit.h"
#include "platform/json.h"
#include "sim/rail.h"
#include "sim/stopboards.h"
#include "sim/timetable.h"
#include "world/worldjson.h"

using namespace fs;

namespace {

double hms(double h, double m, double s = 0) { return h * 3600 + m * 60 + s; }

/** A Wednesday morning in Kassel, 08:00 (07:00 UTC in winter time). */
const double START = utcMs(2026, 10, 18, 7, 0, 0);

TimetableJson read(const char* path) {
  std::ifstream f(path);
  assert(f && "the fixture is there");
  std::stringstream ss;
  ss << f.rdbuf();
  TimetableJson json;
  const bool ok = jsonParse(ss.str(), json);
  assert(ok);
  return json;
}

TimetableJson baseJson(int version) {
  TimetableJson json;
  json.version = version;
  json.valid = {"2026-01-01", "2026-12-31"};
  json.week = {"2026-11-16", "2026-11-22"};
  json.days = {"2026-11-18", "2026-11-21", "2026-11-22"};
  return json;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  // ---- the rows: a live trip where its vehicle really is, the timetable's others where the timetable has them
  {
    const std::unique_ptr<Timetable> tt = parseTimetable(read("tests/fixtures/timetable-combined.json"));
    const BoardPlace rathaus{0, "Rathaus"};
    // (the bus 52 due away from the Rathaus at 07:00, and its next at 07:30)
    const std::vector<Departure> d = departures(*tt, StopKey(0), weekTime(3, hms(6, 50)), 4);
    assert(d.size() >= 2 && d[0].ref == "52" && d[0].time == hms(7, 0));
    const TimetablePattern* p = d[0].trip.pattern;
    const double t0 = d[0].trip.t0;
    const int k = d[0].k;
    // no vehicle under way: the timetable alone, as boardRows
    {
      const std::optional<std::vector<BoardRow>> a = boardRows(*tt, rathaus, weekTime(3, hms(6, 58)));
      const std::optional<std::vector<BoardRow>> b = liveBoardRows(*tt, rathaus, weekTime(3, hms(6, 58)), {});
      assert(a && b && a->size() == b->size());
      for (size_t i = 0; i < a->size(); i++) assert((*a)[i].minutes == (*b)[i].minutes && (*a)[i].at == (*b)[i].at && !(*b)[i].live);
      assert(!liveBoardRows(*tt, BoardPlace{5, "Nowhere"}, weekTime(3, hms(7, 0)), {}));
    }
    // three minutes late, two minutes before its time: in five, "+3"
    {
      const std::optional<std::vector<BoardRow>> r = liveBoardRows(*tt, rathaus, weekTime(3, hms(6, 58)), {LiveTrip{p, t0, k, false, 180}});
      assert(r && r->size() == 2);
      assert((*r)[0].line == "52" && (*r)[0].live && (*r)[0].minutes == 5 && (*r)[0].late == 3);
      assert(!(*r)[1].live && (*r)[1].minutes == 32 && (*r)[1].late == 0);
    }
    // its time has passed, it has not come yet: the timetable has forgotten it, the board has not
    {
      const std::optional<std::vector<BoardRow>> plain = boardRows(*tt, rathaus, weekTime(3, hms(7, 1)));
      assert(plain && plain->size() == 1 && (*plain)[0].minutes == 29);
      const std::optional<std::vector<BoardRow>> r = liveBoardRows(*tt, rathaus, weekTime(3, hms(7, 1)), {LiveTrip{p, t0, k, false, 180}});
      assert(r && r->size() == 2 && (*r)[0].live && (*r)[0].minutes == 2 && (*r)[0].late == 3 && (*r)[1].minutes == 29);
    }
    // standing at the stop, its doors open, before its time: it leaves at its time
    {
      const std::optional<std::vector<BoardRow>> r = liveBoardRows(*tt, rathaus, weekTime(3, hms(6, 57)), {LiveTrip{p, t0, k, true, 0}});
      assert(r && (*r)[0].live && (*r)[0].minutes == 3 && (*r)[0].late == 0);
    }
    // standing there late: now
    {
      const std::optional<std::vector<BoardRow>> r = liveBoardRows(*tt, rathaus, weekTime(3, hms(7, 2)), {LiveTrip{p, t0, k, true, 120}});
      assert(r && (*r)[0].live && (*r)[0].minutes == 0 && (*r)[0].late == 2);
    }
    // gone from there already (a bus that left a little early by the clock): neither it nor its timetable row
    {
      const std::optional<std::vector<BoardRow>> r = liveBoardRows(*tt, rathaus, weekTime(3, hms(6, 59, 50)), {LiveTrip{p, t0, k + 1, false, 0}});
      assert(r && r->size() == 1 && (*r)[0].minutes == 30 && !(*r)[0].live);
    }
    // more rows than fit: the soonest, live or not
    {
      const std::optional<std::vector<BoardRow>> r = liveBoardRows(*tt, rathaus, weekTime(3, hms(6, 58)), {LiveTrip{p, t0, k, false, 40 * 60}}, 1);
      assert(r && r->size() == 1 && !(*r)[0].live && (*r)[0].minutes == 32);
    }
  }

  // ---- the trams of the game: one held up on its way is shown late at the stops ahead, and comes when the board says
  {
    // a straight track east, 3 km; stops at 300 (A), 1500 (B), 2400 (C)
    RailJson r;
    r.k = RAIL_TRAM;
    for (int x = 0; x <= 3000; x += 10) r.p.insert(r.p.end(), {static_cast<double>(x), 100, 0});
    r.st = {300, 1500, 2400};
    r.sn = {"A", "B", "C"};
    LinesJson lines;
    lines.v = 1;
    LineJson lj;
    lj.ref = "1";
    lj.name = "1";
    lj.from = "A";
    lj.to = "C";
    lj.paths = {{0, 1}};
    lj.stops = {{0, 300}, {0, 1500}, {0, 2400}};
    lines.lines.push_back(lj);
    // trips every 10 minutes from 08:02 on: A → B in 4 minutes, B → C in 3
    std::vector<double> starts;
    for (int i = 0; i < 6; i++) starts.push_back(8 * 3600 + 120 + i * 600);
    TimetableJson json = baseJson(2);
    json.stops = {"A", "B", "C"};
    TimetableLineJson tl;
    tl.line = 0;
    tl.ref = "1";
    TimetablePatternJson pj;
    pj.s = {0, 1, 2};
    pj.j = {0, 1, 2};
    pj.d = {0, 240, 420};
    pj.to = "C";
    pj.t = {starts, {}, {}};
    tl.patterns.push_back(pj);
    json.lines.push_back(tl);
    const std::unique_ptr<Timetable> tt = parseTimetable(json, &lines);
    RailTraffic rail({r}, [] { return 0.5; });
    rail.setLines({RailLine{"1", "A", "C", "", 0, {PathDir{0, 1}}}});
    double clock = START;
    TramScheduleHost h;
    h.timetable = [&] { return tt.get(); };
    h.lines = [&] { return &lines; };
    h.rail = [&]() -> RailTraffic& { return rail; };
    h.nowMs = [&] { return clock; };
    const std::unique_ptr<RailSchedule> sch = tramSchedule(h);
    rail.schedule = sch.get();
    // (the player watches between the two: a tram held up in sight is not put where its trip is by the clock)
    const RailPlayer player{1200, 100, 40, 0, 4, 2};
    const BoardPlace B{-1, "B"};
    // something on the track at 1000 m until 08:08: the 08:02 from A (due away from B at 08:06) is held up behind it
    const std::vector<RailObstacle> block{RailObstacle{1000, 0, 2}};
    const double t1 = 8 * 3600 + 120;   // the trip held up
    double boardSaid = -1;
    double came = -1;
    for (double t = 0; t < 900 && came < 0; t += 0.2) {
      const double now = 8 * 3600 + t;
      rail.update(0.2, player, now < hms(8, 8) ? block : std::vector<RailObstacle>{});
      clock += 200;
      if (std::abs(now - hms(8, 8)) < 0.1) {
        const std::vector<LiveTrip> live = liveTrips(sch.get(), &rail, nullptr, nullptr);
        const LiveTrip* lt = nullptr;
        for (const LiveTrip& l : live)
          if (std::abs(l.t0 - t1) < 1) lt = &l;
        assert(lt && "the held-up trip is under way");
        assert(lt->next == 1 && !lt->standing && lt->late >= 110);
        const std::optional<std::vector<BoardRow>> plain = boardRows(*tt, B, serviceTime(clock));
        // the timetable alone: the 08:06 has gone, the next is the 08:16
        assert(plain && !plain->empty() && !(*plain)[0].live && (*plain)[0].minutes >= 7 && (*plain)[0].minutes <= 8);
        const std::optional<std::vector<BoardRow>> rows = liveBoardRows(*tt, B, serviceTime(clock), live);
        assert(rows && !rows->empty() && (*rows)[0].live && (*rows)[0].late >= 2 && (*rows)[0].minutes <= 1);
        std::printf("08:08 at B: line %s in %d min, +%d\n", (*rows)[0].line.c_str(), (*rows)[0].minutes, (*rows)[0].late);
        boardSaid = now + (*rows)[0].minutes * 60;
      }
      // (when it comes to stand at B)
      if (boardSaid > 0)
        for (const auto& v : rail.vehicles)
          if (v->speed == 0 && v->dwell > 0 && std::abs(v->s - 1500) < 4 && v->trip == "0:0:" + jsStr(t1)) came = now;
    }
    std::printf("the held-up tram came to B at +%.0f s after the board's minute\n", came - boardSaid);
    assert(came > 0 && came - boardSaid < 120);
    // once it stands there, the stops ahead (C) count from its lateness
    const std::vector<LiveTrip> live = liveTrips(sch.get(), &rail, nullptr, nullptr);
    bool seen = false;
    for (const LiveTrip& l : live)
      if (std::abs(l.t0 - t1) < 1) {
        seen = true;
        assert(l.standing && l.next == 1 && l.late > 60);
      }
    assert(seen);
  }

  std::printf("livedepartures: all checks passed\n");
  return 0;
}
