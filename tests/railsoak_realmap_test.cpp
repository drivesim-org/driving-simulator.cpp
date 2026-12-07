// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Issue #3 item 10 (2.2.0): the trams of the timetable on the real map, round many stops, for a long while –
 * none of them stands still for good between its stops.  (Without the map the case is left out.)
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>

#include "core/date.h"
#include "game/timedtransit.h"
#include "sim/rail.h"
#include "sim/stopboards.h"
#include "sim/timetable.h"
#include "tests/game_realmap.h"
#include "world/stops.h"

using namespace fs;

namespace {

uint32_t seed = 4711;
double seeded() {
  seed = seed * 1103515245u + 12345u;
  return static_cast<double>((seed >> 8) & 0xffffff) / 16777216.0;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string dir = realMapDir();
  if (dir.empty()) {
    std::printf("(no map: left out)\n");
    return 0;
  }
  std::shared_ptr<MapLoader> map = plat::native::wait(MapLoader::open(diskFiles(dir)));
  const auto rails = plat::native::wait(map->rails());
  const auto linesJson = plat::native::wait(map->lines());
  const auto ttJson = plat::native::wait(map->timetable());
  const auto stopsJson = plat::native::wait(map->stops());
  if (!rails || !linesJson || !ttJson || !stopsJson) {
    std::printf("(map without tracks, lines, timetable or stops: left out)\n");
    return 0;
  }
  int failures = 0;
  const auto ok = [&](bool c, const std::string& what) {
    std::printf("  %s %s\n", c ? "ok  " : "FAIL", what.c_str());
    if (!c) failures++;
  };
  std::unique_ptr<Timetable> tt = parseTimetable(*ttJson, linesJson.get());
  Stops stops(*stopsJson);
  RailTraffic t(*rails, seeded);
  {
    std::vector<RailLine> list;
    for (const LineJson& l : linesJson->lines) {
      RailLine r{l.ref, l.from, l.to, l.colour, l.kind, {}};
      for (const auto& [p, d] : l.paths) r.seq.push_back(PathDir{p, d > 0 ? 1 : -1});
      list.push_back(std::move(r));
    }
    t.setLines(std::move(list));
  }
  // a morning of a day the timetable has trips for (07:30 in Kassel)
  double nowMs = 1795588200000.0;
  {
    int y = 0, m = 0, d = 0;
    if (std::sscanf(ttJson->days[0].c_str(), "%d-%d-%d", &y, &m, &d) == 3 && y > 1970) nowMs = utcMs(y, m - 1, d, 6, 30);
  }
  TramScheduleHost h;
  h.timetable = [&] { return tt.get(); };
  h.lines = [&] { return linesJson.get(); };
  h.rail = [&]() -> RailTraffic& { return t; };
  h.nowMs = [&] { return nowMs; };
  std::unique_ptr<RailSchedule> sch = tramSchedule(std::move(h));
  t.schedule = sch.get();
  t.target = 8;

  const double minutes = argc > 1 ? std::atof(argv[1]) : 20;
  const double DT = 0.1;
  std::vector<const StopPlace*> where;
  {
    std::vector<StopPlace*> tram = stops.tramPlaces();
    for (size_t i = 0; i < tram.size(); i += 12) where.push_back(tram[i]);
    // (RAILSOAK_AT=<part of a name>: only the stop places of that name – to look at one closely)
    if (const char* at = std::getenv("RAILSOAK_AT")) std::erase_if(where, [&](const StopPlace* p) { return p->name.find(at) == std::string::npos; });
  }
  const char* traceEnv = std::getenv("RAILSOAK_TRACE");
  const int trace = traceEnv ? std::atoi(traceEnv) : -1;
  double longest = 0;
  std::string worstText;
  int stuck = 0;
  long scheduled = 0;
  // [2.2.3 issue #6 item 1] the boards at the next stop of each tram of the timetable show it as it runs
  int liveSeen = 0, boardsAsked = 0, boardsLive = 0;
  long offLine = 0;
  double offLongest = 0;
  std::map<int, double> offFor;
  for (const StopPlace* p : where) {
    t.clear();
    std::map<int, double> standing;
    // (the player – a point, without a car – beside the stop, off the tracks: it is an obstacle for the trams)
    const auto offTrack = [&](double x, double z) {
      for (const RailPath& rp : t.net.paths)
        for (size_t k = 0; k < rp.pts.size(); k += 3)
          if (std::hypot(rp.pts[k] - x, rp.pts[k + 2] - z) < 12) return false;
      return true;
    };
    double px = p->x, pz = p->z;
    for (int k = 0; k < 16 && !offTrack(px, pz); k++) {
      px = p->x + std::cos(k * 0.785) * (20 + k * 4);
      pz = p->z + std::sin(k * 0.785) * (20 + k * 4);
    }
    const RailPlayer player{px, 0, pz, 0, 0, 0};
    double here = 0;
    for (int i = 0; i < static_cast<int>(minutes * 60 / DT); i++) {
      nowMs += DT * 1000;
      t.update(DT, player);
      // (a tram of the timetable keeps to the line the timetable puts it on)
      for (const auto& v : t.vehicles) {
        if (v->trip.empty() || !v->line || v->line->index < 0 || v->line->index >= static_cast<int>(t.lines.size())) continue;
        scheduled++;
        const std::vector<PathDir>& seq = t.lines[static_cast<size_t>(v->line->index)].seq;
        bool on = false;
        for (const PathDir& p : seq)
          if (p.path == v->path && p.dir == v->dir) {
            on = true;
            break;
          }
        if (!on) {
          offLine++;
          double& off = offFor[v->id];
          if (trace == -2 && (off == 0 || std::fmod(off, 30) < DT / 2))
            std::printf("    t %5.0f tram %d trip %s off line %d:%d piece %d %.1f dir %d v %.1f dwell %.0f blocked %d route %zu off %.0f\n", i * DT, v->id, v->trip.c_str(),
                        v->line->index, v->line->k, v->path, v->s, v->dir, v->speed, v->dwell, v->blocked, v->route ? v->route->size() : 0, off);
          off += DT;
          if (off > offLongest) offLongest = off;
        } else {
          offFor[v->id] = 0;
        }
      }
      for (const auto& v : t.vehicles) {
        if (v->id == trace && i % 10 == 0) {
          std::string r;
          if (v->route)
            for (const PathDir& q : *v->route) r += " " + std::to_string(q.path) + (q.dir > 0 ? "+" : "-");
          const std::optional<PathMark> tg = sch->toward(*v);
          std::printf("    route [%s] plan %zu toward %d@%.0f/%d\n", r.c_str(), v->plan.size(), tg ? tg->path : -1, tg ? tg->mark : -1.0, tg ? tg->line : -1);
        }
        if (v->id == trace && i % 10 == 0)
          std::printf("    t %5.0f tram %d trip %s line %d:%d piece %d %.1f dir %d v %.1f dwell %.0f blocked %d headOn %.0f route %zu singles %zu\n", i * DT, v->id, v->trip.c_str(),
                      v->line ? v->line->index : -1, v->line ? v->line->k : -1, v->path, v->s, v->dir, v->speed, v->dwell, v->blocked, v->headOnT,
                      v->route ? v->route->size() : 0, v->singlesAhead.size());
        double& s = standing[v->id];
        s = v->speed < 0.05 && v->dwell <= 0 ? s + DT : 0;
        if (s > here) here = s;
        if (s > longest) {
          longest = s;
          char buf[400];
          std::snprintf(buf, sizeof buf, "tram %d (trip %s) at %s: piece %d at %.1f dir %d, blocked %d, retire %d, crossings asked %zu, front %.1f, %.1f", v->id, v->trip.c_str(),
                        p->name.c_str(), v->path, v->s, v->dir, v->blocked, v->retire, v->crossingsAhead.size(), v->cars[0].x, v->cars[0].z);
          worstText = buf;
        }
      }
    }
    {
      const std::vector<LiveTrip> live = liveTrips(sch.get(), &t, nullptr, nullptr);
      const ServiceTime at = serviceTime(nowMs);
      liveSeen += static_cast<int>(live.size());
      for (const LiveTrip& lt : live) {
        const TimetablePattern& tp = *lt.pattern;
        for (int k = lt.next; k + 1 < static_cast<int>(tp.stops.size()); k++) {
          const BoardPlace place{k < static_cast<int>(tp.places.size()) ? tp.places[static_cast<size_t>(k)] : -1, tp.stops[static_cast<size_t>(k)]};
          const std::optional<std::vector<BoardRow>> rows = liveBoardRows(*tt, place, at, live, 40, 4 * 3600);
          if (!rows) continue;
          boardsAsked++;
          if (std::any_of(rows->begin(), rows->end(), [&](const BoardRow& r) { return r.live && r.line == tp.line->ref; })) boardsLive++;
          break;
        }
      }
    }
    if (here > 180) stuck++;
    std::printf("  %-34s longest stand between stops %.0f s\n", p->name.c_str(), here);
  }
  std::printf("  worst: %.0f s – %s\n", longest, worstText.c_str());
  char what[200];
  std::snprintf(what, sizeof what, "round %zu stops, %.0f min each: no tram stood still between stops for good (%d places with one standing > 180 s)", where.size(), minutes, stuck);
  ok(stuck == 0, what);
  if (!tt->lines.empty()) {
    char liveWhat[200];
    std::snprintf(liveWhat, sizeof liveWhat, "the boards at the next stop of each tram show it live (%d of %d boards, %d trips seen)", boardsLive, boardsAsked, liveSeen);
    ok(liveSeen > 0 && boardsAsked > 0 && boardsLive * 10 >= boardsAsked * 9, liveWhat);
    char lineWhat[240];
    std::snprintf(lineWhat, sizeof lineWhat, "every tram of the timetable came back to its line (off it for at most %.0f s; %ld of %ld looks)",
                  offLongest, offLine, scheduled);
    ok(scheduled > 0 && offLongest < 180, lineWhat);
  }
  return failures ? 1 : 0;
}
