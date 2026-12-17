// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Transit and rail realism regression checks:
 *  1. Baunatal Stadtmitte/Rathaus stop collision: coordinate/town-aware matching keeps Vellmar Line 1 off
 *     Baunatal Stadtmitte (622) and exposes real KVG Line 2/5 and Baunatal bus departures.
 *  2. Smooth ZOB tram rail height transitions: seam delta < 5 mm and grade curvature damping at junctions.
 *  3. Public transit buses avoid GLB sidewalks: sanitized bus lines drop non-urban service/footpath cuts,
 *     stop offsets stay inside the carriageway, and stops lie on road asphalt or cleared bus bays.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "platform/native/native.h"
#include "render/transit.h"
#include "sim/rail.h"
#include "sim/stopboards.h"
#include "sim/timetable.h"
#include "ui/transitmap.h"
#include "world/buslines.h"
#include "world/lanes.h"
#include "world/loader.h"
#include "world/netfile.h"
#include "world/worldjson.h"
#include "world/stops.h"
#include "world/world.h"
#include "game_realmap.h"

using namespace fs;

static int failures = 0;
#define CHECK(cond, ...)                         \
  do {                                           \
    if (!(cond)) {                               \
      std::printf("FAIL %s: ", #cond);           \
      std::printf(__VA_ARGS__);                  \
      std::printf("\n");                         \
      failures++;                                \
    }                                            \
  } while (0)

namespace {

double hms(double h, double m, double s = 0) { return h * 3600 + m * 60 + s; }

RailJson makeRail(int kind, std::vector<double> pts, std::vector<int> a = {}, std::vector<int> b = {}) {
  RailJson r;
  r.k = kind;
  r.p = std::move(pts);
  r.a = std::move(a);
  r.b = std::move(b);
  return r;
}

void testRailSmoothingSynthetic() {
  // Two linked straight pieces with a vertical kink at the shared switch, plus a noisy profile and
  // an unlinked near-coincident endpoint pair 0.12 m apart vertically offset by 2 cm.
  std::vector<double> p0;
  for (int i = 0; i <= 12; i++) {
    const double x = i * 5.0;
    double y = 100.0 + 0.02 * i + ((i % 3 == 1) ? 0.35 : (i % 3 == 2 ? -0.25 : 0.0));
    if (i == 12) y = 100.24;
    p0.insert(p0.end(), {x, y, 0.0});
  }
  std::vector<double> p1;
  for (int i = 0; i <= 12; i++) {
    const double x = 60.0 + i * 5.0;
    double y = 100.24 + 0.03 * i + ((i % 4 == 1) ? -0.28 : (i % 4 == 3 ? 0.22 : 0.0));
    p1.insert(p1.end(), {x, y, 0.0});
  }
  // Third piece starts near p0 start but unlinked and 2 cm off in height.
  std::vector<double> p2;
  for (int i = 0; i <= 8; i++) p2.insert(p2.end(), {0.12 + i * 5.0, 100.02 + 0.01 * i, 0.5});
  RailJson r0 = makeRail(RAIL_TRAM, p0, {}, {1});
  RailJson r1 = makeRail(RAIL_TRAM, p1, {0}, {});
  RailJson r2 = makeRail(RAIL_TRAM, p2, {}, {});
  RailNetwork net({r0, r1, r2});
  const RailSeamStats before = railSeamStats(net);
  std::printf("rail synthetic before: linked=%.2f mm near=%.2f mm maxStep=%.1f mm gradeJump=%.3f\n", before.maxLinkedSeamDelta * 1000.0, before.maxNearSeamDelta * 1000.0,
              before.maxVertexStep * 1000.0, before.maxGradeJump);
  CHECK(before.maxSeamDelta > 0.005, "synthetic rails need smoothing (%.2f mm)", before.maxSeamDelta * 1000.0);
  smoothRailNetwork(net);
  const RailSeamStats after = railSeamStats(net);
  std::printf("rail synthetic after:  linked=%.4f mm near=%.4f mm maxStep=%.1f mm gradeJump=%.3f\n", after.maxLinkedSeamDelta * 1000.0, after.maxNearSeamDelta * 1000.0,
              after.maxVertexStep * 1000.0, after.maxGradeJump);
  CHECK(after.maxSeamDelta < 0.005, "seam delta after smoothing %.4f mm >= 5 mm", after.maxSeamDelta * 1000.0);
  CHECK(after.maxGradeJump < before.maxGradeJump, "grade jump not damped (%.3f -> %.3f)", before.maxGradeJump, after.maxGradeJump);
  // Sample continuity across the shared switch: end of path 0 meets start of path 1.
  RailSample e0, s1;
  net.sample(0, net.paths[0].len, e0);
  net.sample(1, 0.0, s1);
  const double seam = std::abs(e0.y - s1.y);
  std::printf("rail synthetic switch sample delta: %.4f mm\n", seam * 1000.0);
  CHECK(seam < 0.005, "switch sample seam %.4f mm >= 5 mm", seam * 1000.0);
}

void testBaunatalSynthetic() {
  TimetableJson json;
  json.version = 2;
  json.valid = {"2026-01-01", "2026-12-31"};
  json.week = {"2026-11-16", "2026-11-22"};
  json.days = {"2026-11-18", "2026-11-21", "2026-11-22"};
  // Line 1's Stadtmitte is Vellmar's stop place 3165, while parseTimetable also enriches the
  // Baunatal Line 2/5 corridor stops 595/622/544/585/579.
  json.stops = {"Am Stern", "Stadtmitte", "Vellmar Nord", "Großenritte Bahnhof", "VW-Werk", "Baunsberg"};
  json.stopPlaces = std::vector<std::vector<int>>{{-1}, {3165}, {-1}, {579}, {630}, {559}};
  {
    TimetableLineJson l;
    l.line = 0;
    l.ref = "1";
    l.colour = "#00954B";
    TimetablePatternJson p;
    p.s = {0, 1, 2};
    p.j = {0, 1, 2};
    p.d = {0, 300, 600};
    p.to = "Vellmar Nord";
    p.t = {std::vector<double>{hms(8, 0), hms(8, 30)}, {}, {}};
    l.patterns.push_back(p);
    json.lines.push_back(l);
  }
  {
    TimetableLineJson l;
    l.line = 1;
    l.ref = "5";
    l.colour = "#e3000f";
    TimetablePatternJson out;
    out.s = {5, 4};
    out.j = {0, 1};
    out.d = {0, 300};
    out.to = "Großenritte Bahnhof";
    out.post = 1;
    out.t = {std::vector<double>{hms(8, 0), hms(8, 15)}, {}, {}};
    TimetablePatternJson in;
    in.s = {3, 5};
    in.j = {0, 1};
    in.d = {0, 240};
    in.to = "Kassel";
    in.t = {std::vector<double>{hms(8, 0), hms(8, 20)}, {}, {}};
    l.patterns.push_back(out);
    l.patterns.push_back(in);
    json.lines.push_back(l);
  }
  TimetableBusJson bus;
  bus.map = "test";
  bus.places = 1000;
  bus.stops = {{622, "Stadtmitte"}, {611, "Rathaus"}};
  bus.dests = {"Baunatal Altenbauna"};
  TimetableBusLineJson bl;
  bl.line = 0;
  bl.ref = "51";
  bl.colour = "#0069b4";
  TimetableBusPatternJson bp;
  bp.j = {0, 1};
  bp.d = {0, 600};
  bp.to = {0, 0};
  // Counted lists: first absolute, then step between consecutive starts.
  bp.t = {std::vector<double>{hms(8, 0), 1800.0}, {}, {}};
  bl.s = {622, 611};
  bl.patterns.push_back(bp);
  bus.lines.push_back(bl);
  json.bus = bus;
  const std::unique_ptr<Timetable> tt = parseTimetable(json);
  std::vector<StopPlaceInfo> info = {
      {3165, "Stadtmitte", "Vellmar", 4671.7, -12095.5, STOP_FLAG_TRAM | STOP_FLAG_BUS},
      {622, "Stadtmitte", "Baunatal", 690.4, -17.5, STOP_FLAG_TRAM | STOP_FLAG_BUS},
      {544, "Albert-Einstein-Straße", "Baunatal", 127.1, 120.0, STOP_FLAG_TRAM | STOP_FLAG_BUS},
      {585, "Hünstein", "Baunatal", -318.2, 107.8, STOP_FLAG_TRAM},
      {595, "Kleingartenverein", "Baunatal", 1327.4, -243.8, STOP_FLAG_TRAM},
      {611, "Rathaus", "Baunatal", 955.9, -360.8, STOP_FLAG_BUS},
  };
  attachStopInfo(*tt, info);
  const ServiceTime at = weekTime(3, hms(8, 5));
  const BoardPlace baunatal{622, "Stadtmitte", "Baunatal", 690.4, -17.5, true};
  const BoardPlace vellmar{3165, "Stadtmitte", "Vellmar", 4671.7, -12095.5, true};
  const auto rows = boardRows(*tt, baunatal, at, 20);
  CHECK(rows && !rows->empty(), "Baunatal Stadtmitte must have departures");
  bool line1AtBaunatal = false, line5AtBaunatal = false, bus51AtBaunatal = false;
  if (rows)
    for (const BoardRow& r : *rows) {
      if (r.line == "1" && r.kind == "tram") line1AtBaunatal = true;
      if (r.line == "5" && r.kind == "tram") line5AtBaunatal = true;
      if (r.line == "51" && r.kind == "bus") bus51AtBaunatal = true;
    }
  CHECK(!line1AtBaunatal, "Vellmar Line 1 must not appear at Baunatal Stadtmitte 622");
  CHECK(line5AtBaunatal, "real Line 5 must appear at Baunatal Stadtmitte 622");
  CHECK(bus51AtBaunatal, "Baunatal bus 51 must appear at Baunatal Stadtmitte 622");
  const auto vrows = boardRows(*tt, vellmar, at, 20);
  bool line1AtVellmar = false;
  if (vrows)
    for (const BoardRow& r : *vrows)
      if (r.line == "1" && r.kind == "tram") line1AtVellmar = true;
  CHECK(line1AtVellmar, "Vellmar Stadtmitte 3165 keeps Line 1");
  for (int id : {544, 585, 595}) {
    const auto r = departuresAt(*tt, id, "", "", 0, 0, false, at, 10);
    bool hasTram = false;
    for (const Departure& d : r)
      if (d.kind == "tram") hasTram = true;
    CHECK(hasTram, "Baunatal corridor place %d has tram departures", id);
  }
}

void testRealMap() {
  const std::string dir = realMapDir();
  if (dir.empty()) {
    std::printf("  (no real map found: real-map transit checks skipped)\n");
    return;
  }
  const std::shared_ptr<MapLoader> map = plat::native::wait(MapLoader::open(diskFiles(dir)));
  if (!map) return;
  const std::shared_ptr<const TimetableJson> ttJson = plat::native::wait(map->timetable());
  const std::shared_ptr<const StopsJson> stopsJson = plat::native::wait(map->stops());
  const std::shared_ptr<const LinesJson> linesJson = plat::native::wait(map->lines());
  if (!ttJson || !stopsJson) {
    std::printf("  (map has no timetable/stops: real-map transit checks skipped)\n");
    return;
  }
  Stops stops(*stopsJson);
  const std::unique_ptr<Timetable> tt = parseTimetable(*ttJson, linesJson.get());
  std::vector<StopPlaceInfo> info;
  info.reserve(stops.places.size());
  for (const StopPlace& p : stops.places) info.push_back(StopPlaceInfo{p.id, p.name, p.town, p.x, p.z, p.kind});
  attachStopInfo(*tt, info);
  const ServiceTime at = weekTime(3, hms(8, 5));
  const StopPlace& stadtmitte = stops.places[622];
  const StopPlace& vellmar = stops.places[3165];
  CHECK(stadtmitte.town == "Baunatal" && vellmar.town == "Vellmar", "map towns: %s / %s", stadtmitte.town.c_str(), vellmar.town.c_str());
  const BoardPlace bp{622, stadtmitte.name, stadtmitte.town, stadtmitte.x, stadtmitte.z, true};
  CHECK(servedAt(*tt, bp), "Baunatal Stadtmitte 622 must be served");
  const auto rows = boardRows(*tt, bp, at, 12);
  CHECK(rows && !rows->empty(), "real Baunatal Stadtmitte board has rows");
  bool anyLine1Tram = false, anyLine5Tram = false, anyBus = false;
  std::printf("real Baunatal Stadtmitte 622 board (%zu rows):\n", rows ? rows->size() : 0);
  if (rows)
    for (const BoardRow& r : *rows) {
      std::printf("  %s %s -> %s (min %d)\n", r.kind.c_str(), r.line.c_str(), r.destination.c_str(), r.minutes);
      if (r.kind == "tram" && r.line == "1") anyLine1Tram = true;
      if (r.kind == "tram" && r.line == "5") anyLine5Tram = true;
      if (r.kind == "bus") anyBus = true;
    }
  CHECK(!anyLine1Tram, "Line 1 (Vellmar) must have 0 departures at Baunatal Stadtmitte 622");
  CHECK(anyLine5Tram, "Line 5 tram departures present at Baunatal Stadtmitte 622");
  bool anyLine2Tram = false;
  const ServiceTime atLine2 = weekTime(3, hms(6, 50));
  const auto all622 = departuresAt(*tt, 622, stadtmitte.name, stadtmitte.town, stadtmitte.x, stadtmitte.z, true, atLine2, 200, 3600);
  for (const Departure& d : all622)
    if (d.kind == "tram" && d.ref == "2") anyLine2Tram = true;
  CHECK(anyLine2Tram, "Line 2 tram departures present at Baunatal Stadtmitte 622");
  CHECK(anyBus, "Baunatal bus departures present at Baunatal Stadtmitte 622");
  // Transit map stopDepartures with Stops must agree (no Vellmar Line 1 at 622).
  const std::vector<Departure> mapRows = stopDepartures(*tt, stadtmitte, at, 8, &stops);
  bool mapLine1 = false;
  for (const Departure& d : mapRows)
    if (d.kind == "tram" && d.ref == "1") mapLine1 = true;
  CHECK(!mapLine1, "stopDepartures at Baunatal 622 must not include Line 1");
  // Vellmar keeps its Line 1.
  const BoardPlace vp{3165, vellmar.name, vellmar.town, vellmar.x, vellmar.z, true};
  const auto vrows = boardRows(*tt, vp, at, 12);
  bool vellmarLine1 = false;
  if (vrows)
    for (const BoardRow& r : *vrows)
      if (r.kind == "tram" && r.line == "1") vellmarLine1 = true;
  CHECK(vellmarLine1, "Vellmar Stadtmitte 3165 still shows Line 1");
  // Baunatal corridor stops 544/585/595 have real Line 2/5 calls.
  for (int id : {544, 585, 595}) {
    const StopPlace& sp = stops.places[static_cast<size_t>(id)];
    const auto r = departuresAt(*tt, id, sp.name, sp.town, sp.x, sp.z, true, at, 12);
    bool hasTram = false;
    for (const Departure& d : r)
      if (d.kind == "tram") hasTram = true;
    CHECK(hasTram, "Baunatal corridor stop %d (%s) has Line 2/5 departures", id, sp.name.c_str());
  }

  // ---- rail seam continuity on the real ZOB corridor
  const std::shared_ptr<const std::vector<RailJson>> rails = plat::native::wait(map->rails());
  CHECK(rails && !rails->empty(), "real map rails loaded");
  if (rails && !rails->empty()) {
    RailNetwork net(*rails);
    const RailSeamStats raw = railSeamStats(net);
    std::printf("rail real map raw: linked=%.2f mm near=%.2f mm maxSeam=%.2f mm maxStep=%.1f mm gradeJump=%.3f\n", raw.maxLinkedSeamDelta * 1000.0,
                raw.maxNearSeamDelta * 1000.0, raw.maxSeamDelta * 1000.0, raw.maxVertexStep * 1000.0, raw.maxGradeJump);
    // Measure the ZOB corridor pieces 1839, 1962, 1961, 1837, 1838 before and after smoothing.
    auto zobStep = [&](const RailNetwork& n) {
      double m = 0;
      for (int idx : {1839, 1962, 1961, 1837, 1838}) {
        if (idx >= static_cast<int>(n.paths.size())) continue;
        const RailPath& p = n.paths[static_cast<size_t>(idx)];
        for (size_t k = 3; k < p.pts.size(); k += 3) m = std::max(m, std::abs(p.pts[k + 1] - p.pts[k - 2]));
      }
      return m;
    };
    const double zobBefore = zobStep(net);
    smoothRailNetwork(net);
    const RailSeamStats after = railSeamStats(net);
    std::printf("rail real map smoothed: linked=%.4f mm near=%.4f mm maxSeam=%.4f mm maxStep=%.1f mm gradeJump=%.3f\n", after.maxLinkedSeamDelta * 1000.0,
                after.maxNearSeamDelta * 1000.0, after.maxSeamDelta * 1000.0, after.maxVertexStep * 1000.0, after.maxGradeJump);
    std::printf("ZOB corridor max vertex step: %.1f mm -> %.1f mm\n", zobBefore * 1000.0, zobStep(net) * 1000.0);
    CHECK(after.maxSeamDelta < 0.005, "real map max seam delta %.4f mm >= 5 mm", after.maxSeamDelta * 1000.0);
    CHECK(zobStep(net) < zobBefore, "ZOB rail steps must smooth (%.1f -> %.1f mm)", zobBefore * 1000.0, zobStep(net) * 1000.0);
    // Specifically the ZOB switch at (705.9, -14.1) (pieces 1962 -> 1961) must not hop.
    RailSample a, b;
    net.sample(1962, net.paths[1962].len, a);
    net.sample(1961, 0.0, b);
    std::printf("ZOB switch (1962->1961) seam delta: %.4f mm\n", std::abs(a.y - b.y) * 1000.0);
    CHECK(std::abs(a.y - b.y) < 0.005, "ZOB switch seam %.4f mm >= 5 mm", std::abs(a.y - b.y) * 1000.0);
  }

  // ---- bus sidewalk avoidance: sanitize real buslines and inspect ZOB stops
  const std::shared_ptr<const NetData> netData = plat::native::wait(map->net());
  CHECK(netData && !netData->edgeCls.empty(), "real map NetData loaded");
  if (netData) {
    std::optional<BusLinesJson> bl = plat::native::wait(map->json<BusLinesJson>("buslines.json.gz"));
    CHECK(bl.has_value(), "real buslines.json.gz loaded");
    if (bl) {
      const int removed = sanitizeBusLinesForSidewalks(*bl, netData.get(), &map->world);
      int remainingSidewalkWays = 0;
      for (const BusLineJson& line : bl->lines) {
        int w = 0;
        for (size_t i = 0; i < line.w.size(); i++) {
          w = i == 0 ? line.w[0] : w + line.w[i];
          const int eid = w >> 1;
          if (eid == 224131 || eid == 228341) remainingSidewalkWays++;
        }
      }
      std::printf("buslines sanitized for sidewalks: %d non-urban service/footpath ways removed; ZOB footpath ways remaining=%d\n", removed, remainingSidewalkWays);
      CHECK(removed > 0, "non-urban service/footpath ways removed from buslines");
      CHECK(remainingSidewalkWays == 0, "ZOB sidewalk footpath edges 224131/228341 removed from buslines");
      const BusLines built(*bl);
      CHECK(built.lines.size() == bl->lines.size(), "line count preserved after sanitization");
    }
  }
  // Surface classification around ZOB.
  plat::native::wait(map->loadAround(690.0, -17.0, 120.0));
  World& world = map->world;
  const bool poleOnSidewalk = busStopOnAsphalt(world, 656.9, -7.3, 210.0, nullptr);
  const bool carriageway = busStopOnAsphalt(world, 690.0, -27.5, 210.0, nullptr);
  const bool customSidewalkMasked = busStopOnAsphalt(world, 690.0, -27.5, 210.0, nullptr, [](double, double) { return true; });
  const bool clearedBay = busStopOnAsphalt(world, 656.9, -7.3, 210.0, [](double x, double z) { return x > 650 && x < 700 && z > -20 && z < -5; });
  std::printf("ZOB asphalt checks: poleOnSidewalk=%d carriageway=%d customMask=%d clearedBay=%d\n", poleOnSidewalk, carriageway, customSidewalkMasked, clearedBay);
  CHECK(!poleOnSidewalk, "GLB sidewalk pole point is not asphalt");
  CHECK(carriageway, "OSM carriageway point is asphalt");
  CHECK(!customSidewalkMasked, "custom GLB ground mask overrides OSM asphalt to avoid sidewalk cuts");
  CHECK(clearedBay, "explicit cleared bus bay predicate allows the bay");
  // Pull-in offset clamp stays strictly inside carriageway width.
  Edge sampleEdge;
  sampleEdge.width = 4.2;
  CHECK(clampBusStopOffset(sampleEdge, 50.0) <= 2.1 - 0.15 + 1e-9 && clampBusStopOffset(sampleEdge, -50.0) >= -(2.1 - 0.15) - 1e-9,
        "bus stop lateral offset clamped into carriageway");
}

void testBusLinesValidation() {
  BusLinesJson json;
  json.v = 1;
  json.map = "m";
  json.places = 4;
  BusLineJson l;
  l.ref = "9";
  l.to = "Ende";
  l.w = encodeWays({10, 12});
  // Invalid stop rows: negative way index, NaN distance, negative metres must all be dropped.
  l.st = {1, 0, 5.0, 2, -1, 10.0, 3, 0, -4.0, 4, 1, NAN, 5, 1, 20.0};
  json.lines.push_back(l);
  const BusLines lines(json);
  CHECK(lines.lines.size() == 1 && lines.lines[0]->stops.size() == 2, "invalid bus stop rows rejected (%zu kept)", lines.lines[0]->stops.size());
  CHECK(lines.lines[0]->stops[0].place == 1 && lines.lines[0]->stops[1].place == 5, "valid stops kept in order");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  testRailSmoothingSynthetic();
  testBaunatalSynthetic();
  testBusLinesValidation();
  testRealMap();
  if (failures) {
    std::printf("transit_rail_realism_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("transit_rail_realism_test: all checks passed\n");
  return 0;
}
