// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Real-world public transit routes and DFI stop tables (LIVE-14):
 *  - KVG tram lines 2 and 5 in Baunatal run the real corridor Großenritte Bahnhof -
 *    Hünstein - Albert-Einstein-Straße - Stadtmitte - Kleingartenverein - VW-Werk -
 *    Baunsberg - Kassel; every stop's board lists only real lines serving that exact
 *    stop place (never Vellmar line 1 at Baunatal Stadtmitte, never invented lines).
 *  - The map line data and rail network carry the real corridor tracks/stops (including
 *    the missing Baunatal Stadtmitte tram stop and the 73 m rail link gap).
 *  - The printed stop timetable sign lists the real serving lines instead of made-up times.
 *  - Works on both the cache map dataset and the shifted-ID he43 dataset.
 */
// LINK: game ui render sim world platform i18n core geo engine audio input reality patch net editor worldgen
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <variant>
#include <vector>

#include "platform/native/native.h"
#include "render/stopmodels.h"
#include "render/transit.h"
#include "sim/rail.h"
#include "sim/stopboards.h"
#include "sim/timetable.h"
#include "ui/transitmap.h"
#include "world/buslines.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "world/loader.h"
#include "world/worldjson.h"
#include "world/mapfiles.h"
#include "world/stops.h"
#include "world/types.h"

using namespace fs;

static int failures = 0;
#define CHECK(cond, ...)                           \
  do {                                             \
    if (!(cond)) {                                 \
      std::printf("FAIL %s: ", #cond);             \
      std::printf(__VA_ARGS__);                    \
      std::printf("\n");                           \
      failures++;                                  \
    }                                              \
  } while (0)

namespace {

double hms(double h, double m, double s = 0) { return h * 3600 + m * 60 + s; }

int placeIdOf(const Stops& stops, const std::string& name, const std::string& town) {
  for (const StopPlace& p : stops.places)
    if (p.name == name && (town.empty() || p.town == town)) return p.id;
  return -1;
}

BusLinesRef busRefOf(const BusLinesJson* bl) {
  BusLinesRef out;
  if (!bl) return out;
  out.lines.reserve(bl->lines.size());
  for (const BusLineJson& l : bl->lines) {
    BusLinesRef::Line row;
    row.ref = l.ref;
    if (l.osm != 0) row.osm = l.osm;
    out.lines.push_back(std::move(row));
  }
  return out;
}

/** Every tram/bus ref calling at `place` within six hours; returns false if any ref is outside `allowed`. */
bool boardWithin(const Timetable& tt, const StopPlace& sp, const std::set<std::string>& allowed, const ServiceTime& at, std::set<std::string>& seen, bool& anyTram, bool& anyBus) {
  const std::vector<Departure> list = departuresAt(tt, sp.id, sp.name, sp.town, sp.x, sp.z, true, at, 500, 6 * 3600);
  bool ok = true;
  for (const Departure& d : list) {
    seen.insert(d.ref);
    if (d.kind == "tram") anyTram = true;
    else anyBus = true;
    if (!allowed.count(d.ref)) {
      std::printf("  unreal ref at %s/%s (place %d): %s %s -> %s\n", sp.town.c_str(), sp.name.c_str(), sp.id, d.kind.c_str(), d.ref.c_str(), d.to.c_str());
      ok = false;
    }
  }
  return ok;
}

int placeIdForName(const std::vector<StopPlaceInfo>& info, const std::string& name) {
  for (const StopPlaceInfo& p : info)
    if (p.town == "Baunatal" && p.name == name) return p.id;
  return -1;
}

template <class T>
std::shared_ptr<const T> loadJsonFile(const std::string& dir, const std::string& name) {
  std::ifstream f(dir + "/" + name, std::ios::binary);
  if (!f) return nullptr;
  std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  std::vector<uint8_t> plain;
  if (raw.size() > 1 && raw[0] == 0x1f && raw[1] == 0x8b) {
    plain = plat::gunzip(raw);
  } else {
    plain = std::move(raw);
  }
  T out{};
  if (!jsonParse(std::string_view(reinterpret_cast<const char*>(plain.data()), plain.size()), out)) return nullptr;
  return std::make_shared<const T>(std::move(out));
}

void checkRealDataset(const std::string& dir, const char* label, bool checkShiftedIds) {
  if (dir.empty() || !std::filesystem::exists(dir + "/stops.json.gz") || !std::filesystem::exists(dir + "/rails.json.gz") ||
      !std::filesystem::exists(dir + "/lines.json.gz") || !std::filesystem::exists(dir + "/timetable.json.gz")) {
    std::printf("  (%s: dataset not present, skipped)\n", label);
    return;
  }
  std::printf("-- real transit dataset: %s (%s)\n", label, dir.c_str());
  const std::shared_ptr<const TimetableJson> ttJson = loadJsonFile<TimetableJson>(dir, "timetable.json.gz");
  const std::shared_ptr<const StopsJson> stopsJson = loadJsonFile<StopsJson>(dir, "stops.json.gz");
  const std::shared_ptr<const LinesJson> linesJson = loadJsonFile<LinesJson>(dir, "lines.json.gz");
  const std::shared_ptr<const RailsFileJson> railsFile = loadJsonFile<RailsFileJson>(dir, "rails.json.gz");
  const std::shared_ptr<const BusLinesJson> blJson = loadJsonFile<BusLinesJson>(dir, "buslines.json.gz");
  if (!ttJson || !stopsJson || !linesJson || !railsFile || railsFile->rails.empty()) return;
  const std::shared_ptr<const std::vector<RailJson>> railsJson = std::make_shared<const std::vector<RailJson>>(railsFile->rails);
  Stops stops(*stopsJson);
  std::vector<StopPlaceInfo> info;
  info.reserve(stops.places.size());
  for (const StopPlace& p : stops.places) info.push_back(StopPlaceInfo{p.id, p.name, p.town, p.x, p.z, p.kind});
  const BusLinesRef busRef = busRefOf(blJson.get());

  // 1. Real rail augmentation: corridor pieces become tram tracks and the 73 m gap gets a bridge.
  std::vector<RailJson> augRails = *railsJson;
  const int bridge = augmentRealRails(augRails);
  CHECK(bridge >= 0, "%s: Baunatal corridor rail bridge must be added", label);
  CHECK(augRails.size() == railsJson->size() + (bridge >= 0 ? 1 : 0), "%s: bridge piece appended once", label);
  const RealCorridorStops cs = findRealCorridorStops(augRails, stopsJson.get());
  CHECK(cs.ok, "%s: real Baunatal corridor stop marks found", label);
  CHECK(cs.kleingarten.first >= 0 && cs.stadtmitte.first >= 0 && cs.albertEinstein.first >= 0 && cs.huenstein.first >= 0 && cs.groessenritte.first >= 0 &&
            cs.vwWerk.first >= 0 && cs.baunsberg.first >= 0,
        "%s: all real KVG corridor stops resolved", label);

  // 2. Real tram lines 2/5 carry the corridor tracks and stops.
  const std::shared_ptr<const LinesJson> augLines = augmentRealTramLines(linesJson, stopsJson.get(), &augRails);
  CHECK(augLines && augLines != linesJson, "%s: tram lines 2/5 must be augmented with the real corridor", label);
  if (!augLines) return;
  bool line2Out = false, line5Out = false, line3In = false, line9In = false;
  for (int li : {2, 3, 8, 9}) {
    const LineJson& l = augLines->lines[static_cast<size_t>(li)];
    CHECK(l.paths.size() >= 3, "%s: line %s has a full path", label, l.ref.c_str());
    // No unlinked geometric jumps > 15 m between consecutive pieces.
    auto travelEnd = [&](const std::pair<int, int>& pd) {
      const RailJson& r = augRails[static_cast<size_t>(pd.first)];
      const size_t n = r.p.size() / 3;
      const size_t j = pd.second > 0 ? (n - 1) * 3 : 0;
      return std::array<double, 2>{r.p[j], r.p[j + 2]};
    };
    auto travelStart = [&](const std::pair<int, int>& pd) {
      const RailJson& r = augRails[static_cast<size_t>(pd.first)];
      const size_t n = r.p.size() / 3;
      const size_t j = pd.second > 0 ? 0 : (n - 1) * 3;
      return std::array<double, 2>{r.p[j], r.p[j + 2]};
    };
    double maxJump = 0;
    for (size_t k = 0; k + 1 < l.paths.size(); k++) {
      const auto a = travelEnd(l.paths[k]);
      const auto b = travelStart(l.paths[k + 1]);
      maxJump = std::max(maxJump, std::hypot(a[0] - b[0], a[1] - b[1]));
    }
    CHECK(maxJump < 15.0, "%s: line %s path continuity max jump %.1f m", label, l.ref.c_str(), maxJump);
    bool hasKlein = false, hasStadt = false, hasAe = false, hasHuen = false, hasGros = false, hasVw = false;
    for (const auto& st : l.stops) {
      if (cs.kleingarten.first == st.first && std::abs(cs.kleingarten.second - st.second) <= 1.0) hasKlein = true;
      if (cs.stadtmitte.first == st.first && std::abs(cs.stadtmitte.second - st.second) <= 1.0) hasStadt = true;
      if (cs.albertEinstein.first == st.first && std::abs(cs.albertEinstein.second - st.second) <= 1.0) hasAe = true;
      if (cs.huenstein.first == st.first && std::abs(cs.huenstein.second - st.second) <= 1.0) hasHuen = true;
      if (cs.groessenritte.first == st.first && std::abs(cs.groessenritte.second - st.second) <= 1.0) hasGros = true;
      if (cs.vwWerk.first == st.first && std::abs(cs.vwWerk.second - st.second) <= 1.0) hasVw = true;
    }
    CHECK(hasKlein && hasStadt && hasAe && hasHuen && hasGros && hasVw, "%s: line %s (%s -> %s) has all corridor stops", label, l.ref.c_str(), l.from.c_str(),
          l.to.c_str());
    if (li == 2 && l.to == "Baunatal Großenritte") line2Out = true;
    if (li == 8 && l.to == "Baunatal Großenritte") line5Out = true;
    if (li == 3 && l.from == "Baunatal Großenritte") line3In = true;
    if (li == 9 && l.from == "Baunatal Großenritte") line9In = true;
  }
  CHECK(line2Out && line3In, "%s: line 2 has real destination Baunatal Großenritte both ways", label);
  CHECK(line5Out && line9In, "%s: line 5 has real destination Baunatal Großenritte both ways", label);

  // 3. Timetable parse with validated real bus lines and corridor stop marks: real lineStops, real timings.
  // Note: the he43 snapshot has bus timetables only (no tram GTFS feed in timetable.json.gz): there the
  // augmented lines/rails still carry the real corridor while the tram timetable is legitimately absent.
  const bool hasTramTimetable = !ttJson->lines.empty();
  const std::unique_ptr<Timetable> tt = parseTimetable(*ttJson, augLines.get(), busRef.lines.empty() ? nullptr : &busRef, &info, &cs);
  CHECK(tt != nullptr, "%s: timetable parsed", label);
  if (!tt) return;
  attachStopInfo(*tt, info);
  if (hasTramTimetable) {
    for (int li : {2, 3, 8, 9}) {
      const TimetableLine* tl = tt->tram(li);
      CHECK(tl && !tl->patterns.empty(), "%s: line %d timetable present", label, li);
      if (!tl) continue;
      for (const TimetablePattern& p : tl->patterns) {
        CHECK(p.stops.size() == p.dep.size() && p.arr.size() == p.dep.size() && p.places.size() == p.stops.size() && p.lineStops.size() == p.stops.size(),
              "%s: line %d pattern vectors same length", label, li);
        for (size_t k = 0; k < p.lineStops.size(); k++) {
          const int j = p.lineStops[k];
          CHECK(j >= 0 && j < static_cast<int>(augLines->lines[static_cast<size_t>(li)].stops.size()), "%s: line %d stop %zu (%s) has valid lineStops %d", label, li, k,
                k < p.stops.size() ? p.stops[k].c_str() : "?", j);
        }
      }
    }
    // Inbound line 5 corridor order and real GTFS timings (Großenritte 0, Hünstein 60, AE 120,
    // Stadtmitte 180, Kleingartenverein 240, VW-Werk 360, Baunsberg 420).
    if (const TimetableLine* l9 = tt->tram(9)) {
      bool checked = false;
      for (const TimetablePattern& p : l9->patterns) {
        if (p.stops.size() < 7 || p.stops[0] != "Großenritte Bahnhof" || p.stops[6] != "Baunsberg") continue;
        const std::vector<std::string> want = {"Großenritte Bahnhof", "Hünstein", "Albert-Einstein-Straße", "Stadtmitte", "Kleingartenverein", "VW-Werk", "Baunsberg"};
        bool orderOk = true;
        for (size_t k = 0; k < want.size(); k++) orderOk = orderOk && p.stops[k] == want[k];
        CHECK(orderOk, "%s: line 5 inbound first stops are the real corridor order", label);
        CHECK(p.dep[0] == 0 && p.dep[1] == 60 && p.dep[2] == 120 && p.dep[3] == 180 && p.dep[4] == 240 && p.dep[5] == 360 && p.dep[6] == 420,
              "%s: line 5 inbound corridor has GTFS timings (%g,%g,%g,%g,%g,%g,%g)", label, p.dep[0], p.dep[1], p.dep[2], p.dep[3], p.dep[4], p.dep[5], p.dep[6]);
        CHECK(p.dests[0] == p.to || !p.to.empty(), "%s: line 5 inbound destination kept", label);
        for (int k = 1; k <= 5; k++)
          CHECK(p.places[static_cast<size_t>(k)] == placeIdForName(info, want[static_cast<size_t>(k)]), "%s: line 5 inbound stop %s maps to Baunatal place", label,
                want[static_cast<size_t>(k)].c_str());
        checked = true;
        break;
      }
      CHECK(checked, "%s: line 5 inbound corridor pattern enriched", label);
    }
    if (const TimetableLine* l8 = tt->tram(8)) {
      bool checked = false;
      for (const TimetablePattern& p : l8->patterns) {
        if (p.stops.empty() || p.stops.back() != "Großenritte Bahnhof") continue;
        const size_t n = p.stops.size();
        const std::vector<std::string> tail = {"VW-Werk", "Kleingartenverein", "Stadtmitte", "Albert-Einstein-Straße", "Hünstein", "Großenritte Bahnhof"};
        bool orderOk = n >= tail.size();
        for (size_t k = 0; orderOk && k < tail.size(); k++) orderOk = p.stops[n - tail.size() + k] == tail[k];
        CHECK(orderOk, "%s: line 5 outbound ends with the real corridor to Großenritte", label);
        if (orderOk) {
          const double atVw = p.dep[n - 6];
          CHECK(p.dep[n - 5] == atVw + 120 && p.dep[n - 4] == atVw + 300 && p.dep[n - 3] == atVw + 360 && p.dep[n - 2] == atVw + 420 && p.dep[n - 1] == atVw + 480,
                "%s: line 5 outbound corridor has GTFS timings", label);
          CHECK(p.to == "Baunatal Großenritte" && p.dests.back() == "Baunatal Großenritte", "%s: line 5 outbound destination Baunatal Großenritte", label);
          checked = true;
          break;
        }
      }
      CHECK(checked, "%s: line 5 outbound corridor pattern enriched", label);
    }
  }

  // 4. Every Baunatal stop board shows only real serving lines, with real destinations.
  const ServiceTime at = weekTime(3, hms(8, 5));
  struct StopExpect {
    const char* name;
    std::set<std::string> allowed;
    bool needTram;
    bool needBus;
  };
  const std::vector<StopExpect> expects = {
      {"Stadtmitte", {"2", "5", "51", "54", "60", "61", "63", "64", "159"}, true, true},
      {"Rathaus", {"60", "63", "67"}, false, true},
      {"Großenritte Bahnhof", {"2", "5", "56", "61"}, true, true},
      {"Albert-Einstein-Straße", {"2", "5", "66"}, true, true},
      {"Hünstein", {"2", "5"}, true, false},
      {"Kleingartenverein", {"2", "5"}, true, false},
      {"VW-Werk", {"2", "5", "63"}, true, true},
      {"Baunsberg", {"2", "5", "63", "67"}, true, true},
  };
  for (const StopExpect& e : expects) {
    const int id = placeIdOf(stops, e.name, "Baunatal");
    CHECK(id >= 0, "%s: Baunatal stop %s exists", label, e.name);
    if (id < 0) continue;
    const StopPlace& sp = stops.places[static_cast<size_t>(id)];
    const BoardPlace bp{sp.id, sp.name, sp.town, sp.x, sp.z, true};
    // (the he43 snapshot has no tram timetables; pure tram stops there are legitimately not "served" by timetable rows)
    if (hasTramTimetable || e.needBus) CHECK(servedAt(*tt, bp), "%s: %s is served", label, e.name);
    std::set<std::string> seen;
    bool anyTram = false, anyBus = false;
    CHECK(boardWithin(*tt, sp, e.allowed, at, seen, anyTram, anyBus), "%s: %s board has only real serving lines", label, e.name);
    if (hasTramTimetable) {
      CHECK(!seen.empty(), "%s: %s board has departures", label, e.name);
      if (e.needTram) CHECK(anyTram, "%s: %s has tram departures", label, e.name);
    } else if (e.allowed.size() == 2 && e.allowed.count("2") && e.allowed.count("5")) {
      // pure tram stop (Hunstein, Kleingartenverein) has no bus lines; the he43 snapshot lacks tram timetables.
    } else {
      CHECK(!seen.empty(), "%s: %s board has departures", label, e.name);
    }
    if (e.needBus) CHECK(anyBus, "%s: %s has bus departures", label, e.name);
    if (std::string(e.name) == "Stadtmitte") {
      CHECK(!seen.count("1"), "%s: Vellmar line 1 must not appear at Baunatal Stadtmitte", label);
      if (hasTramTimetable) CHECK(seen.count("5") && seen.count("2"), "%s: Baunatal Stadtmitte has real KVG lines 2 and 5", label);
      CHECK(seen.count("51") && seen.count("60") && seen.count("63"), "%s: Baunatal Stadtmitte has real StadtBus lines 51/60/63", label);
    }
    if (std::string(e.name) == "Rathaus") CHECK(seen.count("60") || seen.count("63") || seen.count("67"), "%s: Baunatal Rathaus has real bus lines 60/63/67", label);
  }
  // Vellmar keeps its own Line 1 and does not get Baunatal lines 2/5.
  {
    const int vid = placeIdOf(stops, "Stadtmitte", "Vellmar");
    CHECK(vid >= 0, "%s: Vellmar Stadtmitte exists", label);
    if (vid >= 0) {
      const StopPlace& vp = stops.places[static_cast<size_t>(vid)];
      std::set<std::string> seen;
      bool anyTram = false, anyBus = false;
      const std::vector<Departure> list = departuresAt(*tt, vp.id, vp.name, vp.town, vp.x, vp.z, true, at, 500, 6 * 3600);
      bool has1 = false, has25 = false;
      for (const Departure& d : list) {
        seen.insert(d.ref);
        if (d.kind == "tram" && d.ref == "1") has1 = true;
        if (d.kind == "tram" && (d.ref == "2" || d.ref == "5")) has25 = true;
      }
      if (hasTramTimetable) CHECK(has1, "%s: Vellmar Stadtmitte keeps real line 1", label);
      CHECK(!has25, "%s: Baunatal lines 2/5 must not appear at Vellmar Stadtmitte", label);
      (void)anyTram;
      (void)anyBus;
    }
  }
  // No invented lines in the timetable (all tram refs are real KVG lines 1..8, RT1, RT4, RT5).
  {
    const std::set<std::string> realTram = {"1", "2", "3", "4", "5", "6", "7", "8", "RT1", "RT4", "RT5"};
    for (const auto& l : tt->lines)
      if (l) CHECK(realTram.count(l->ref) > 0, "%s: tram line ref %s is a real KVG line", label, l->ref.c_str());
  }
  // Shifted-ID he43 check: corridor places must follow the dataset's real place ids (710 etc.), not 622.
  if (checkShiftedIds) {
    const int stadtId = placeIdOf(stops, "Stadtmitte", "Baunatal");
    CHECK(stadtId >= 0 && stadtId != 622, "%s: shifted dataset has Baunatal Stadtmitte at id %d != 622", label, stadtId);
    if (hasTramTimetable) if (const TimetableLine* l9 = tt->tram(9)) {
      bool found = false;
      for (const TimetablePattern& p : l9->patterns)
        if (p.stops.size() >= 7 && p.stops[0] == "Großenritte Bahnhof") {
          const int stK = 3;  // Hünstein, AE, Stadtmitte
          CHECK(p.places[static_cast<size_t>(stK)] == stadtId, "%s: shifted dataset corridor Stadtmitte maps to %d (not hardcoded 622)", label, stadtId);
          found = true;
          break;
        }
      CHECK(found, "%s: shifted dataset line 5 inbound corridor found", label);
    }
    if (hasTramTimetable) if (const TimetableLine* l4 = tt->tram(4)) {
      CHECK(l4->index == 4, "%s: shifted dataset line 3 timetable present", label);
    }
  }

  // 5. Rail network augmentation on the loaded tracks: tram kinds, Stadtmitte stop mark, real line spot.
  {
    RailTraffic rail(augRails);
    smoothRailNetwork(rail.net);
    CHECK(patchRealRailStops(rail.net, info), "%s: Baunatal Stadtmitte tram stop mark added to the corridor tracks", label);
    bool foundStadt = false;
    for (int i = 0; i < static_cast<int>(rail.net.paths.size()); i++) {
      const RailPath& p = rail.net.paths[static_cast<size_t>(i)];
      for (size_t j = 0; j < p.stops.size() && j < p.stopNames.size(); j++) {
        if (p.stopNames[j] != "Stadtmitte") continue;
        RailSample s;
        rail.net.sample(i, p.stops[j], s);
        if (std::hypot(s.x - 690.4, s.z + 17.5) < 120.0) foundStadt = true;
      }
    }
    CHECK(foundStadt, "%s: Stadtmitte mark sits at Baunatal Stadtmitte (not Vellmar)", label);
    CHECK(cs.stadtmitte.first >= 0 && rail.net.paths[static_cast<size_t>(cs.stadtmitte.first)].kind == RAIL_TRAM, "%s: corridor stop track is a tram track", label);
    CHECK(cs.albertEinstein.first >= 0 && rail.net.paths[static_cast<size_t>(cs.albertEinstein.first)].kind == RAIL_TRAM, "%s: Albert-Einstein corridor track is a tram track", label);
    // Line 5 outbound: from VW-Werk to Großenritte via the rebuilt corridor (including the bridge).
    std::vector<RailLine> list;
    for (const LineJson& l : augLines->lines) {
      RailLine r{l.ref, l.from, l.to, l.colour, l.kind, {}};
      for (const auto& [p, d] : l.paths) r.seq.push_back(PathDir{p, d > 0 ? 1 : -1});
      list.push_back(std::move(r));
    }
    rail.setLines(std::move(list));
    const std::optional<LineSpot> spot = rail.lineSpot(8, PathMark{cs.vwWerk.first, cs.vwWerk.second}, PathMark{cs.groessenritte.first, cs.groessenritte.second}, 0.5);
    CHECK(spot.has_value(), "%s: line 5 course leads from VW-Werk to Großenritten Bahnhof along the real corridor", label);
    // A low-floor tram consist can be spawned on the converted corridor and on the bridge.
    RailVehicle* v = rail.spawnAt(cs.kleingarten.first, cs.kleingarten.second, 1, 0);
    CHECK(v != nullptr, "%s: tram can be spawned on the Kleingartenverein corridor track", label);
    if (bridge >= 0) {
      const RailVehicle* vb = rail.spawnAt(bridge, 30.0, 1, 0);
      CHECK(vb != nullptr, "%s: tram can be spawned on the real corridor bridge", label);
    }
  }

  // 6. Stop sign timetable case shows only real serving lines (servingLineRefs logic through the
  // public stopSign API; Baunatal Stadtmitte has 2/5 and 51/60/63/64/61/54/159, Rathaus has bus 60/63/67).
  if (hasTramTimetable) {
    const auto stadtSign = stopSign(StopKind::Both, "Stadtmitte", {"2", "5", "51", "54", "60", "61", "63", "64", "159"});
    const auto rathausSign = stopSign(StopKind::Bus, "Rathaus", {"60", "63", "67"});
    CHECK(stadtSign->children.size() == 3 && rathausSign->children.size() == 3, "%s: stop signs built with real line lists", label);
    CHECK(stadtSign->children[2]->as<Mesh>()->material != rathausSign->children[2]->as<Mesh>()->material,
          "%s: different stops with different real line lists get distinct timetable pages", label);
    releaseModel(*stadtSign);
    releaseModel(*rathausSign);
  }
  // 7. Big map line list uses the real timetable lines with real places (no invented refs).
  {
    const std::set<std::string> realBusSample = {"51", "52", "53", "54", "55", "56", "57", "58", "59", "60", "61", "62", "63", "64", "65", "66", "67"};
    int baunatalBus = 0, tramLines = 0;
    for (const auto& l : tt->lines)
      if (l) tramLines++;
    for (const auto& l : tt->buses) {
      if (!l) continue;
      if (realBusSample.count(l->ref)) baunatalBus++;
    }
    CHECK(tramLines > 0 || !hasTramTimetable, "%s: map has real tram line entries", label);
    CHECK(baunatalBus > 0, "%s: map has real Baunatal StadtBus entries", label);
  }

  // 8. No synthetic random timetable rows: asking a non-existent stop yields zero rows, never fabricated.
  {
    const std::vector<Departure> none = departuresAt(*tt, 999999, "Nonexistent Test Stop", "Nowhere", 50000, 50000, true, at, 20);
    CHECK(none.empty(), "%s: unknown stop never gets invented departures", label);
  }
}


}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  // Real cache map dataset (the main map).
  std::string mainDir;
  {
    std::vector<std::string> dirs;
    if (const char* d = std::getenv("MAP_DIR")) dirs.push_back(d);
    dirs.push_back("public/map");
    dirs.push_back("../driving-simulator/public/map");
    dirs.push_back("/home/user/driving-simulator/public/map");
    for (std::string d : dirs) {
      while (!d.empty() && d.back() == '/') d.pop_back();
      if (std::ifstream(d + "/stops.json.gz").good() && std::ifstream(d + "/rails.json.gz").good()) {
        mainDir = d;
        break;
      }
    }
  }
  checkRealDataset(mainDir, "real map", false);
  // Shifted-ID dataset (he43): same real Baunatal corridor, different stop place numbering.
  checkRealDataset("/home/user/he43/map", "he43 shifted map", true);

  // Printed stop timetable case: real serving lines, never invented times; sharing by name+lines.
  {
    auto emptyA = stopSign(StopKind::Both, "Real Sign Test");
    auto emptyB = stopSign(StopKind::Both, "Real Sign Test");
    CHECK(emptyA->children.size() == 3 && emptyB->children.size() == 3, "stop sign has 3 meshes");
    CHECK(emptyA->children[2]->as<Mesh>()->material == emptyB->children[2]->as<Mesh>()->material, "sign page shared for same stop name");
    auto withLines = stopSign(StopKind::Both, "Real Sign Test", {"2", "5", "51"});
    auto withLines2 = stopSign(StopKind::Both, "Real Sign Test", {"2", "5", "51"});
    CHECK(withLines->children.size() == 3, "stop sign with real lines has 3 meshes");
    CHECK(withLines->children[2]->as<Mesh>()->material != emptyA->children[2]->as<Mesh>()->material, "real line page differs from neutral page");
    CHECK(withLines->children[2]->as<Mesh>()->material == withLines2->children[2]->as<Mesh>()->material, "same stop + lines share one real timetable page");
    releaseModel(*emptyA);
    releaseModel(*emptyB);
    releaseModel(*withLines);
    releaseModel(*withLines2);
  }

  if (failures) {
    std::printf("real_transit_routes_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("real_transit_routes_test: all checks passed\n");
  return 0;
}
