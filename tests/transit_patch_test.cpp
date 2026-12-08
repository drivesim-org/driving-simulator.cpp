// SPDX-License-Identifier: AGPL-3.0-only
// LINK: patch world core platform geo
/**
 * Rails, stops and lines changed by patches (src/patch/transit.h; docs/EDITOR.md 7.3 N3, N4 – 2.4, lane t), on a
 * small network of track: two pieces end to end (a line runs them with three stops and a timetable), a third far
 * away.  Nothing changed: the files as they are.  A branch cut into the first piece (a switch: three pieces join),
 * the second made a double track (the line's trams run its twin the other way), a piece taken away (the line routed
 * over its twin), the ways between places (railWay), a new stop and a new line with a headway timetable, a stop
 * taken away (the line calls there no more, the timetable without it), a stop added to the map's line (its time
 * between its neighbours), a line deleted, refs found again, undo = the list without the step.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

#include "patch/apply.h"
#include "patch/transit.h"

using namespace fs;
using namespace fs::patch;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

const char* const BUILD = "2026-11-12T10:00:00.000Z";

/** a straight piece from (x0, z0) to (x1, z1), a point every 5 m */
RailJson straight(double x0, double z0, double x1, double z1) {
  RailJson r;
  r.k = RAIL_TRAM;
  r.e = 1;
  const double len = std::hypot(x1 - x0, z1 - z0);
  const int n = static_cast<int>(std::ceil(len / 5));
  for (int i = 0; i <= n; i++) r.p.insert(r.p.end(), {x0 + (x1 - x0) * i / n, 0.125, z0 + (z1 - z0) * i / n});
  return r;
}

TransitBase base() {
  auto rails = std::make_shared<std::vector<RailJson>>();
  rails->push_back(straight(0, 0, 200, 0));
  rails->push_back(straight(200, 0, 400, 0));
  rails->push_back(straight(1000, 1000, 1100, 1000));
  (*rails)[0].b = {2};  // (piece 1's start)
  (*rails)[1].a = {1};  // (piece 0's end)
  (*rails)[0].st = {50};
  (*rails)[0].sn = {"Rathaus"};
  (*rails)[0].ss = {1};
  (*rails)[1].st = {100, 190};
  (*rails)[1].sn = {"Markt", "Bahnhof"};
  (*rails)[1].ss = {1, 1};
  auto lines = std::make_shared<LinesJson>();
  LineJson l;
  l.ref = "5";
  l.from = "Rathaus";
  l.to = "Bahnhof";
  l.paths = {{0, 1}, {1, 1}};
  l.stops = {{0, 50}, {1, 100}, {1, 190}};
  lines->lines.push_back(l);
  auto stops = std::make_shared<StopsJson>();
  stops->towns = {"Kassel"};
  stops->places = {{"Rathaus", 0, STOP_FLAG_TRAM, 50, 4}, {"Markt", 0, STOP_FLAG_TRAM, 300, 4}, {"Bahnhof", 0, STOP_FLAG_TRAM, 390, 4}};
  stops->poles = {{0, 50, 4, STOP_FLAG_TRAM | STOP_FLAG_SHELTER}, {1, 300, 4, STOP_FLAG_TRAM}, {2, 390, 4, STOP_FLAG_TRAM}};
  auto tt = std::make_shared<TimetableJson>();
  tt->version = 2;
  tt->stops = {"Rathaus", "Markt", "Bahnhof"};
  TimetableLineJson tl;
  tl.line = 0;
  tl.ref = "5";
  TimetablePatternJson pat;
  pat.s = {0, 1, 2};
  pat.j = {0, 1, 2};
  pat.d = {0, 60, 120};
  pat.to = "Bahnhof";
  pat.t[0] = {21600, 22200};
  tl.patterns.push_back(pat);
  tt->lines.push_back(tl);
  return TransitBase{rails, stops, lines, tt};
}

std::shared_ptr<PatchDoc> doc(std::vector<Op> ops) {
  auto d = std::make_shared<PatchDoc>();
  d->id = "lanetTest0001";
  d->base.push_back(Base{"", BUILD, ""});
  d->ops = std::move(ops);
  return d;
}

Ref rail(int n) {
  Ref r;
  r.k = "rail";
  r.n = n;
  return r;
}

Json pts(std::initializer_list<double> v) {
  Json a = Json::makeArray();
  for (double x : v) a.push(Json(x));
  return a;
}

Op addRail(const std::string& id, Json p, Json twin = Json()) {
  Op o;
  o.op = "add";
  o.k = "rail";
  o.id = id;
  o.v = Json::makeObject();
  o.v.set("k", Json(0));
  o.v.set("e", Json(1));
  o.v.set("p", std::move(p));
  if (twin.isObject()) o.v.set("twin", std::move(twin));
  return o;
}

bool joined(const std::vector<RailJson>& r, int p, int end, int q, int qend) {
  const std::vector<int>& l = end == 0 ? r[static_cast<size_t>(p)].a : r[static_cast<size_t>(p)].b;
  for (int j : l)
    if (j == q * 2 + qend) return true;
  return false;
}

int pieceAt(const TransitResult& r, double x, double z) {
  for (size_t i = 0; i < r.rails->size(); i++) {
    const RailJson& p = (*r.rails)[i];
    for (size_t k = 0; k + 2 < p.p.size(); k += 3)
      if (std::hypot(p.p[k] - x, p.p[k + 2] - z) < 0.5) return static_cast<int>(i);
  }
  return -1;
}

}  // namespace

int main() {
  const TransitBase b = base();

  // ---- nothing changed: the same files
  {
    PatchSet set;
    set.generated = BUILD;
    const TransitResult r = applyTransit(set, b);
    CHECK(!r.edited, "no operation: nothing edited");
    CHECK(r.rails->size() == 3 && (*r.rails)[0].b == std::vector<int>{2} && (*r.rails)[1].a == std::vector<int>{1}, "the pieces and their joints");
    CHECK(r.lines->lines[0].paths == b.lines->lines[0].paths && r.lines->lines[0].stops == b.lines->lines[0].stops, "the line as it is");
    CHECK(r.timetable == b.timetable, "the timetable is the map's own");
    CHECK(r.drawn.empty() && r.hidden.empty(), "nothing drawn anew");
    CHECK(r.calls.size() == 1 && r.calls[0].size() == 3 && r.calls[0][1].name == "Markt", "the line's calls: %zu", r.calls.empty() ? 0 : r.calls[0].size());
  }

  // ---- a branch from the middle of the first piece: cut there, a new piece from the cut
  {
    PatchSet set;
    set.generated = BUILD;
    Op cut;
    cut.op = "split";
    cut.id = "1";
    cut.t = rail(0);
    cut.v = Json::makeObject();
    cut.v.set("s", Json(120));
    // (from the cut, curving away gently)
    Op branch = addRail("2", pts({120, 0.125, 0, 140, 0.125, 1, 160, 0.125, 4, 200, 0.125, 14, 240, 0.125, 30}));
    set.add(doc({cut, branch}));
    const TransitResult r = applyTransit(set, b);
    CHECK(r.edited && r.rails->size() == 5, "a cut and a new piece: %zu pieces", r.rails->size());
    const int first = 0, rest = pieceAt(r, 180, 0), br = pieceAt(r, 240, 30);
    CHECK(rest >= 3 && br >= 3, "the rest of the cut and the branch are there");
    if (rest >= 0 && br >= 0) {
      CHECK(joined(*r.rails, first, 1, rest, 0) && joined(*r.rails, rest, 0, first, 1), "the two parts of the cut join");
      CHECK(joined(*r.rails, first, 1, br, 0) && joined(*r.rails, br, 0, first, 1), "the branch joins at the cut (a switch)");
      CHECK(joined(*r.rails, rest, 1, 1, 0) && joined(*r.rails, 1, 0, rest, 1), "the rest keeps the joint to the next piece");
      // the line runs both parts now
      const LineJson& l = r.lines->lines[0];
      CHECK(l.paths.size() == 3 && l.paths[0] == std::make_pair(first, 1) && l.paths[1] == std::make_pair(rest, 1) && l.paths[2] == std::make_pair(1, 1), "the line over the parts: %zu", l.paths.size());
      CHECK(l.stops.size() == 3 && l.stops[0].first == first && l.stops[0].second == 50, "its first stop stays");
      CHECK(r.timetable == b.timetable, "the timetable stays (the same stops)");
      // the drawing: only the branch (the cut piece is the map's picture)
      CHECK(r.drawn.size() == 1 && r.drawn[0] == br && r.hidden.empty(), "the branch drawn, nothing hidden");
      // a way from the line onto the branch
      const std::optional<RailWay> w = railWay(*r.rails, first, 10, 1, br, 100);
      CHECK(w && w->seq.size() == 2 && w->seq[1] == std::make_pair(br, 1), "a way from the line onto the branch");
      // the ref of the branch finds it again
      CHECK(findRail(r, railRef(r, br)) == br && railRef(r, br).p == "lanetTest0001:2", "the branch by its ref");
      CHECK(findRail(r, railRef(r, rest)) == rest && railRef(r, rest).p == "lanetTest0001:1", "the rest by the cut's ref");
    }
  }

  // ---- the second piece made a double track: the line's trams going one way run the twin
  {
    PatchSet set;
    set.generated = BUILD;
    // (beside it, 3.6 m to its left – north, −z – its ends at its ends)
    Json p = Json::makeArray();
    for (double x = 200; x <= 400.01; x += 10) {
      const double t = std::min({1.0, (x - 200) / 30, (400 - x) / 30});
      for (double v : {x, 0.125, -3.6 * t}) p.push(Json(v));
    }
    Json twin = refToJson(rail(1));
    set.add(doc({addRail("3", p, twin)}));
    const TransitResult r = applyTransit(set, b);
    const int tw = pieceAt(r, 300, -3.6);
    CHECK(tw == 3, "the twin is there");
    if (tw == 3) {
      const std::vector<int> ways = railWays(*r.rails);
      CHECK(ways[1] != 0 && ways[3] == -ways[1], "the two run opposite ways: %d %d", ways[1], ways[3]);
      CHECK(joined(*r.rails, 3, 0, 1, 0) && joined(*r.rails, 3, 0, 0, 1) && joined(*r.rails, 0, 1, 3, 0), "the twin joins where the piece begins (a switch)");
      // the line runs eastwards (+1 along the piece): on the track that keeps that way
      const LineJson& l = r.lines->lines[0];
      const int east = ways[1] == 1 ? 1 : 3;
      bool onEast = false;
      for (const auto& [p2, d] : l.paths) onEast = onEast || (p2 == east && d == 1);
      CHECK(onEast && !l.stops.empty(), "the line runs the track that keeps its way (%d)", east);
      // a ref of the twin
      CHECK(findRail(r, railRef(r, tw)) == tw, "the twin by its ref");
    }
  }

  // ---- a piece taken away: the line has no way (nothing beside it) – and with a twin, the twin takes over
  {
    PatchSet set;
    set.generated = BUILD;
    Op del;
    del.op = "del";
    del.t = rail(1);
    set.add(doc({del}));
    const TransitResult r = applyTransit(set, b);
    CHECK(r.rails->size() == 2 && (*r.rails)[0].b.empty(), "gone, and its joints with it");
    CHECK(r.broken.size() == 1 && r.lines->lines[0].paths.empty(), "the line has no way");
    CHECK(r.hidden.size() == 1 && r.hidden[0] == (*b.rails)[1].p, "its picture is taken away");
    CHECK(set.patches[0].report[0].state == OpState::Applied, "the del is applied");
  }

  // ---- a new stop and a new line with a headway timetable, both ways
  {
    PatchSet set;
    set.generated = BUILD;
    Op stop;
    stop.op = "add";
    stop.k = "stop";
    stop.id = "4";
    stop.v = Json::makeObject();
    stop.v.set("name", Json("Neue Mitte"));
    stop.v.set("kind", Json(STOP_FLAG_TRAM));
    stop.v.set("x", Json(150));
    stop.v.set("z", Json(4));
    Json poles = Json::makeArray();
    poles.push(pts({150, 4, STOP_FLAG_TRAM | STOP_FLAG_SHELTER | STOP_FLAG_BENCH}));
    stop.v.set("poles", poles);
    Op line;
    line.op = "add";
    line.k = "line";
    line.id = "5";
    line.v = Json::makeObject();
    line.v.set("ref", Json("9"));
    line.v.set("colour", Json("#e3000f"));
    line.v.set("calls", callsJson({{10, 0, "Anfang"}, {150, 0, "Neue Mitte"}, {390, 0, "Bahnhof"}}));
    line.v.set("tt", headwayJson({{21600, 25200, 10}, {28800, 28800, 0}, {0, 0, 0}}));
    set.add(doc({stop, line}));
    const TransitResult r = applyTransit(set, b);
    CHECK(r.stops->places.size() == 4 && std::get<0>(r.stops->places[3]) == "Neue Mitte", "the stop is there");
    CHECK(r.stops->poles.size() == 4 && std::get<3>(r.stops->poles[3]) == (STOP_FLAG_TRAM | STOP_FLAG_SHELTER | STOP_FLAG_BENCH), "its pole with what it has");
    CHECK(findStop(r, stopRef(r, 3)) == 3, "the stop by its ref");
    CHECK(r.lines->lines.size() == 2, "a second line");
    if (r.lines->lines.size() == 2) {
      const LineJson& l = r.lines->lines[1];
      CHECK(l.ref == "9" && l.colour == "#e3000f" && l.from == "Anfang" && l.to == "Bahnhof", "its members: %s → %s", l.from.c_str(), l.to.c_str());
      CHECK(l.paths.size() == 2 && l.paths[0] == std::make_pair(0, 1) && l.paths[1] == std::make_pair(1, 1), "routed over both pieces: %zu", l.paths.size());
      CHECK(l.stops.size() == 3 && l.stops[0] == std::make_pair(0, 10.0) && l.stops[1] == std::make_pair(0, 150.0) && l.stops[2] == std::make_pair(1, 190.0), "its stops: the track's own where there is one");
      const RailJson& p0 = (*r.rails)[0];
      CHECK(p0.st.size() == 3 && p0.sn.size() == 3, "stops made on the track where it had none: %zu", p0.st.size());
      // the timetable: one way, every ten minutes from 6 to 7 on working days, one trip on Saturdays
      const TimetableLineJson* tl = nullptr;
      for (const TimetableLineJson& x : r.timetable->lines)
        if (x.line == 1) tl = &x;
      CHECK(tl && tl->ref == "9" && tl->patterns.size() == 1, "a timetable for it");
      if (tl && !tl->patterns.empty()) {
        const TimetablePatternJson& pat = tl->patterns[0];
        CHECK(pat.t[0].size() == 7 && pat.t[0][0] == 21600 && pat.t[0][6] == 25200, "every ten minutes: %zu", pat.t[0].size());
        CHECK(pat.t[1].empty() && pat.t[2].empty(), "none at the weekend (every 0)");
        CHECK(pat.d.size() == 3 && pat.d[0] == 0 && pat.d[1] > 20 && pat.d[2] > pat.d[1], "times between the stops");
        CHECK(pat.j == (std::vector<int>{0, 1, 2}), "the line's stops in order");
        CHECK(r.timetable->stops.size() == 5, "the new names among the timetable's stops: %zu", r.timetable->stops.size());
      }
      CHECK(r.headways.size() == 2 && r.headways[1].size() == 3 && r.headways[1][0].every == 10, "the line's headway as said");
    }
  }

  // ---- a stop taken away: the map's line calls there no more, its timetable without it
  {
    PatchSet set;
    set.generated = BUILD;
    Op del;
    del.op = "del";
    del.t.k = "stop";
    del.t.n = 1;
    set.add(doc({del}));
    const TransitResult r = applyTransit(set, b);
    CHECK(r.placesGone == std::vector<int>{1} && std::get<2>(r.stops->places[1]) == 0, "the place is gone");
    CHECK(r.stops->poles.size() == 2, "its pole is gone");
    const LineJson& l = r.lines->lines[0];
    CHECK(l.stops.size() == 2 && l.stops[1] == std::make_pair(1, 190.0), "the line calls at the two others: %zu", l.stops.size());
    CHECK((*r.rails)[1].st == std::vector<double>{190}, "the track's stop of it is gone");
    const TimetablePatternJson& pat = r.timetable->lines[0].patterns[0];
    CHECK(pat.j == (std::vector<int>{0, 1}) && pat.d == (std::vector<double>{0, 120}), "the timetable without it");
  }

  // ---- a stop put into the map's line (re-routed over its calls): its time between its neighbours
  {
    PatchSet set;
    set.generated = BUILD;
    Op set1;
    set1.op = "set";
    set1.t.k = "line";
    set1.t.n = 0;
    set1.v = Json::makeObject();
    set1.v.set("calls", callsJson({{50, 0, "Rathaus"}, {200, 0, "Kreuzung"}, {300, 0, "Markt"}, {390, 0, "Bahnhof"}}));
    set.add(doc({set1}));
    const TransitResult r = applyTransit(set, b);
    const LineJson& l = r.lines->lines[0];
    CHECK(l.stops.size() == 4, "four stops: %zu", l.stops.size());
    const TimetablePatternJson& pat = r.timetable->lines[0].patterns[0];
    CHECK(pat.j == (std::vector<int>{0, 1, 2, 3}) && pat.d.size() == 4 && pat.d[1] > 0 && pat.d[1] < 60 && pat.d[2] == 60, "the new stop's time between: %zu", pat.d.size());
  }

  // ---- a line deleted; refs; undo
  {
    PatchSet set;
    set.generated = BUILD;
    Op del;
    del.op = "del";
    del.t.k = "line";
    del.t.n = 0;
    set.add(doc({del}));
    TransitEdits te;
    te.base = b;
    CHECK(te.sync(set), "made");
    CHECK(te.result.lines->lines[0].paths.empty() && te.result.timetable->lines.empty(), "the line runs no more, no timetable");
    CHECK(!te.sync(set), "the same again: nothing to do");
    set.remove("lanetTest0001");
    set.version++;
    CHECK(te.sync(set) && te.result.lines->lines[0].paths == b.lines->lines[0].paths, "without the step: as before");
    // a ref by place after a rebuild (another number)
    PatchSet other;
    other.generated = "2027-01-01T00:00:00.000Z";
    Ref byPlace = railRef(te.result, 1);
    byPlace.n = 7;
    Op del2;
    del2.op = "del";
    del2.t = byPlace;
    other.add(doc({del2}));
    const TransitResult r2 = applyTransit(other, b);
    CHECK(r2.rails->size() == 2 && pieceAt(r2, 300, 0) < 0, "the piece found by its ends and middle");
    Op bad;
    bad.op = "del";
    bad.t = rail(99);
    PatchSet third;
    third.generated = BUILD;
    third.add(doc({bad}));
    applyTransit(third, b);
    CHECK(third.patches[0].report[0].state == OpState::Orphaned, "no such piece: orphaned");
  }

  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("transit_patch_test: ok\n");
  return 0;
}
