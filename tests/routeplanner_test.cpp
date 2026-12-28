// LINK: game world geo core platform i18n sim
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Unit tests for DriveSim 3.0.3 Zone Road-km Analyzer, Multi-Day Unique-Street Campaign Planner,
 * Transport-Aware & Cyclist Safety Mode routing, Dynamic Mid-Trip Recalculation, and SavedPlan persistence.
 *
 *   tools/t.sh routeplanner_test
 */
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_set>
#include <vector>

#include "geo/gpx.h"
#include "game/routeplanner.h"
#include "platform/native/native.h"
#include "platform/perflog.h"
#include "platform/plat.h"
#include "tests/town.h"
#include "world/lanes.h"
#include "world/routegraph.h"
#include "world/world.h"

using namespace fs;

namespace {

int failures = 0;
void check(bool ok, const std::string& msg) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", msg.c_str());
    ++failures;
  }
}

/** Build a synthetic NxN street grid RouteGraph + matching World edges (with arterial + safe bridge). */
struct SyntheticTown {
  Town town;
  RouteGraph g;
  int arterialEdge = -1;
  int bridgeEdge = -1;
};

SyntheticTown makeSyntheticGrid(int N, double stepM) {
  TownOptions opt;
  opt.cols = N;
  opt.rows = N;
  opt.block = stepM;
  opt.pavement = 2.0;
  for (int gx = 0; gx + 1 < N; ++gx) {
    opt.wide.push_back({gx, N / 2, gx + 1, N / 2});
  }
  SyntheticTown out;
  out.town = makeTown(opt);

  // Mark middle row as 4-lane 70 km/h primary arterial
  for (int gx = 0; gx + 1 < N; ++gx) {
    const int eid = out.town.street(gx, N / 2, gx + 1, N / 2);
    if (Edge* e = out.town.world->edges[eid]) {
      e->cls = PRIMARY;
      e->lanesF = 2;
      e->lanesB = 2;
      e->maxF = 70.0;
      e->maxB = 70.0;
      if (out.arterialEdge < 0) out.arterialEdge = eid;
    }
  }
  // Mark rightmost column across arterial as a calm grade-separated cycle bridge (EF_BRIDGE)
  for (int gz : {N / 2 - 1, N / 2}) {
    const int eid = out.town.street(N - 1, gz, N - 1, gz + 1);
    if (Edge* e = out.town.world->edges[eid]) {
      e->cls = RESIDENTIAL;
      e->maxF = 30.0;
      e->maxB = 30.0;
      e->flags |= EF_BRIDGE;
      if (out.bridgeEdge < 0) out.bridgeEdge = eid;
    }
  }

  out.g = routeGraphOf(*out.town.lanes, true);
  // Sync graph cls/secs with mutated edge classes/speeds
  for (int eid = 0; eid * 2 + 1 < out.g.n; ++eid) {
    if (const Edge* e = out.town.world->edges[eid]) {
      for (int d = 0; d < 2; ++d) {
        const size_t w = static_cast<size_t>(eid * 2 + d);
        out.g.cls[w] = static_cast<uint8_t>(e->cls);
        const double kmh = d == 0 ? e->maxF : e->maxB;
        if (kmh > 0 && out.g.len[w] > 0) out.g.secs[w] = static_cast<float>(out.g.len[w] / (kmh / 3.6));
      }
    }
  }
  return out;
}

}  // namespace

int main() {
  plat::native::manualClock(true);
  plat::localStorage().removeItem(SAVED_PLANS_KEY);
  plat::localStorage().removeItem(PLANNER_SETTINGS_KEY);

  SyntheticTown syn = makeSyntheticGrid(5, 120.0);
  const RouteGraph& g = syn.g;
  const World* world = syn.town.world.get();

  std::printf("  1. Zone road-km breakdown (circle, box, filters, known mask, tramways)\n");
  {
    PlanZone z;
    z.kind = "circle";
    z.name = "TestTown";
    z.cx = 240.0;
    z.cz = 240.0;
    z.radiusM = 400.0;
    ZoneFilters f = defaultFiltersForTransport("car");
    const std::vector<std::vector<float>> trams = {{0.0f, 240.0f, 480.0f, 240.0f}};
    const ZoneRoadStats st = analyzeZoneRoads(g, world, &trams, z, f, "car", nullptr);
    check(st.totalM > 3000.0, "zone counts total road metres");
    check(st.mainM > 300.0, "zone separates main/arterial road metres");
    check(st.residentialM > 1500.0, "zone separates residential road metres");
    check(st.tramM > 450.0, "zone counts tramway track metres");
    check(st.remainingM == st.totalM, "without known mask, remaining == total");

    // Mark a known line and verify coveredM > 0 and remainingM < totalM
    std::vector<uint8_t> known(static_cast<size_t>(g.n >> 1), 0);
    markEdgesNearLine(g, {0.0, 0.0, 480.0, 0.0}, 15.0, known);
    const ZoneRoadStats st2 = analyzeZoneRoads(g, world, &trams, z, f, "car", &known);
    check(st2.coveredM > 200.0 && st2.remainingM < st2.totalM, "known edges reduce remaining km");
  }

  std::printf("  2. Cyclist Safety Mode risk scoring & bridge preference\n");
  {
    ZoneFilters f = defaultFiltersForTransport("bicycle");
    BikeSafetyConfig safe;
    safe.enabled = true;
    safe.avoidMultiLaneCrossings = 10.0;
    safe.preferSafeCrossings = 10.0;
    safe.avoidHighSpeed = 10.0;
    safe.allowSafeBridgeRepeat = true;
    safe.maxSafeSpeedKmh = 50.0;

    TourOptions opt = buildTransportTourOptions(g, world, f, "bicycle", safe, "strict");
    check(static_cast<bool>(opt.wayRisk), "bicycle safety builds wayRisk");
    check(static_cast<bool>(opt.turnRisk), "bicycle safety builds turnRisk");
    check(static_cast<bool>(opt.freeRepeat), "bicycle safety allows freeRepeat on safe bridges");

    check(syn.arterialEdge >= 0 && syn.bridgeEdge >= 0, "synthetic grid has arterial and bridge edges");
    const double arterialRisk = opt.wayRisk(syn.arterialEdge * 2);
    const double bridgeRisk = opt.wayRisk(syn.bridgeEdge * 2);
    check(arterialRisk > bridgeRisk + 50.0, "multi-lane 70km/h arterial penalized heavily vs calm bridge");
    check(opt.freeRepeat(syn.bridgeEdge), "safe bridge marked freeRepeat so cyclist can reuse it safely");
  }

  std::printf("  3. Multi-day unique-street campaign planning + dynamic recalculation\n");
  {
    MultiDayRequest req;
    req.title = "Baunatal Bike Tour";
    req.scheduledDate = "2026-12-23";
    req.transport = "bicycle";
    req.zone.kind = "box";
    req.zone.minX = -20.0;
    req.zone.maxX = 500.0;
    req.zone.minZ = -20.0;
    req.zone.maxZ = 500.0;
    req.filters = defaultFiltersForTransport("bicycle");
    req.bikeSafety.enabled = true;
    req.start.x = 0.0;
    req.start.z = 0.0;
    req.roundTrip = true;
    req.numDays = 3;
    req.budgetPerDayMs = 120.0;

    std::optional<SavedPlan> plan = plat::native::wait(planMultiDayZone(g, world, nullptr, nullptr, req));
    check(plan.has_value(), "planMultiDayZone produces a campaign");
    if (plan) {
      check(plan->days.size() == 3, "campaign split into 3 days");
      check(plan->days[0].scheduledDate == "2026-12-23", "day 1 scheduled date");
      check(plan->days[1].scheduledDate == "2026-12-24", "day 2 consecutive date");
      check(plan->days[2].scheduledDate == "2026-12-25", "day 3 consecutive date");
      double sumM = 0;
      for (const DayPlan& d : plan->days) {
        check(d.metres > 200.0 && d.line.size() >= 4, "each day has a valid non-empty route");
        sumM += d.metres;
      }
      check(sumM > 1500.0, "multi-day campaign covers substantial distance");

      // Persistence roundtrip (localStorage + JSON)
      saveSavedPlan(*plan);
      const std::vector<SavedPlan> loaded = loadSavedPlans();
      check(loaded.size() == 1 && loaded[0].id == plan->id && loaded[0].days.size() == 3,
            "SavedPlan roundtrips through localStorage JSON");

      // GPX export + parse roundtrip
      const auto ll = [](double x, double z) { return std::pair<double, double>{51.25 - z * 1e-5, 9.4 + x * 1e-5}; };
      const GpxDocument gpx = savedPlanToGpx(*plan, -1, ll);
      check(gpx.tracks.size() == 3, "GPX exports all 3 days as separate tracks");
      const std::string xml = serializeGpx(gpx);
      const GpxDocument parsed = parseGpx(xml);
      check(parsed.tracks.size() == 3 && !parsed.tracks[0].points.empty(), "GPX parses back all 3 day tracks");

      // Dynamic mid-trip recalculation from a user-chosen point with actual track covered
      SpawnJson detourSpot;
      detourSpot.x = 240.0;
      detourSpot.z = 120.0;
      const std::vector<double> actualDriven = {0.0, 0.0, 120.0, 0.0, 240.0, 0.0, 240.0, 120.0};
      std::optional<SavedPlan> recalced = plat::native::wait(
          recalculatePlanFrom(*plan, 0, detourSpot, actualDriven, g, world, nullptr, nullptr));
      check(recalced.has_value(), "recalculatePlanFrom updates active day and future days");
      if (recalced) {
        check(recalced->days.size() >= 2, "recalculated plan preserves multi-day structure");
        check(!recalced->days[0].actualLine.empty(), "recalculated day records actual driven breadcrumb");
      }

      deleteSavedPlan(plan->id);
      check(loadSavedPlans().empty(), "deleteSavedPlan removes plan cleanly");
    }
  }

  std::printf("  4. PlannerSettings persistence\n");
  {
    PlannerSettings cfg;
    cfg.transport = "bicycle";
    cfg.defaultDays = 5;
    cfg.bikeSafety.avoidMultiLaneCrossings = 9.0;
    cfg.rainLockHoldSec = 2.5;
    cfg.syncToAccount = false;
    cfg.panelVertical = true;
    cfg.panelScale = 1.35;
    cfg.panelTransparent = true;
    cfg.panelBgOpacity = 0.55;
    cfg.home.hasHome = true;
    cfg.home.spot.name = "My Home";
    cfg.home.spot.x = 12.0;
    cfg.home.spot.z = 34.0;
    cfg.home.priority = "unique";
    cfg.home.uniqueWeight = 9.0;
    cfg.home.safetyWeight = 10.0;
    cfg.home.maxDetourFactor = 1.5;
    savePlannerSettings(cfg);
    const PlannerSettings back = loadPlannerSettings();
    check(back.transport == "bicycle" && back.defaultDays == 5 &&
              std::fabs(back.bikeSafety.avoidMultiLaneCrossings - 9.0) < 1e-6 &&
              std::fabs(back.rainLockHoldSec - 2.5) < 1e-6 && !back.syncToAccount &&
              back.panelVertical && std::fabs(back.panelScale - 1.35) < 1e-6 &&
              back.panelTransparent && std::fabs(back.panelBgOpacity - 0.55) < 1e-6 &&
              back.home.hasHome && back.home.spot.name == "My Home" &&
              back.home.priority == "unique" && std::fabs(back.home.maxDetourFactor - 1.5) < 1e-6,
          "PlannerSettings persists cleanly (including HomeConfig, panelVertical, panelScale & transparency)");
  }

  std::printf("  6. Smart Go Home route (unique, safe, flexible detour limit)\n");
  {
    HomeRouteRequest req;
    req.from.x = 360.0;
    req.from.z = 360.0;
    req.from.kind = "street";
    req.home.x = 0.0;
    req.home.z = 0.0;
    req.home.name = "Home";
    req.home.kind = "street";
    req.transport = "bicycle";
    req.filters = defaultFiltersForTransport("bicycle");
    req.bikeSafety.enabled = true;
    // Simulate outbound path along top-right edges so the return avoids retracing them
    req.actualTrackLine = {0.0, 0.0, 120.0, 0.0, 240.0, 0.0, 360.0, 0.0, 360.0, 120.0, 360.0, 240.0, 360.0, 360.0};

    req.homeCfg.priority = "shortest";
    req.homeCfg.uniqueWeight = 0.0;
    req.homeCfg.maxDetourFactor = 1.2;
    const auto shortRes = plat::native::wait(planRouteHome(g, world, nullptr, nullptr, req));
    check(shortRes.has_value() && shortRes->route.metres > 200.0 && shortRes->route.line.size() >= 4,
          "planRouteHome finds a valid shortest route back home");

    req.homeCfg.priority = "unique";
    req.homeCfg.uniqueWeight = 9.0;
    req.homeCfg.safetyWeight = 9.0;
    req.homeCfg.maxDetourFactor = 1.6;
    const auto uniqRes = plat::native::wait(planRouteHome(g, world, nullptr, nullptr, req));
    check(uniqRes.has_value() && uniqRes->route.metres > 200.0 && uniqRes->route.line.size() >= 4,
          "planRouteHome finds a valid unique & safe route back home");
    if (shortRes && uniqRes) {
      check(uniqRes->uniqueShare >= 0.70, "unique route home avoids retracing outbound streets (>= 70% fresh)");
      check(uniqRes->detourRatio <= 1.65, "unique route home respects maxDetourFactor bound");
      check(shortRes->route.metres <= uniqRes->route.metres + 5.0, "shortest home mode is no longer than unique mode");
    }
  }

  std::printf("  5. Administrative city boundary polygons (with holes, exclaves & offline Voronoi fallback)\n");
  {
    PlanZone city;
    city.kind = "polygon";
    city.name = "TestStadt";
    city.adminLevel = "municipality";
    city.boundarySource = "osm";
    ZonePolygon mainPoly;
    mainPoly.outer = {-50.0, -50.0, 500.0, -50.0, 500.0, 500.0, -50.0, 500.0};
    // Enclave hole in the middle [180..300] x [180..300]
    mainPoly.holes.push_back({180.0, 180.0, 300.0, 180.0, 300.0, 300.0, 180.0, 300.0});
    city.polygons.push_back(std::move(mainPoly));
    // Disconnected exclave [700..900] x [0..200]
    ZonePolygon exclave;
    exclave.outer = {700.0, 0.0, 900.0, 0.0, 900.0, 200.0, 700.0, 200.0};
    city.polygons.push_back(std::move(exclave));
    finalizePolygonZone(city);

    check(city.valid(), "multi-polygon city zone is valid");
    check(zoneContains(city, 60.0, 60.0), "point inside main city polygon is contained");
    check(!zoneContains(city, 240.0, 240.0), "point inside enclave hole is excluded");
    check(zoneContains(city, 800.0, 100.0), "point inside city exclave is contained");
    check(!zoneContains(city, 600.0, 100.0), "point outside all city polygons is excluded");
    // Area: 550*550 - 120*120 + 200*200 = 302500 - 14400 + 40000 = 328100 m^2 = 0.3281 km^2
    check(std::fabs(city.areaSqKm - 0.3281) < 0.005, "polygon area subtracts holes and sums exclaves");

    const ZoneRoadStats polyStats = analyzeZoneRoads(g, world, nullptr, city, defaultFiltersForTransport("car"), "car");
    check(polyStats.totalM > 500.0, "analyzeZoneRoads counts roads inside polygon boundary");

    // Round-trip through SavedPlan JSON
    SavedPlan sp;
    sp.id = "city_poly_test";
    sp.title = "TestStadt";
    sp.kind = "multiday";
    sp.zone = city;
    const Json serialized = savedPlanToJson(sp);
    const std::optional<SavedPlan> restored = savedPlanFromJson(serialized);
    check(restored.has_value() && restored->zone.has_value() && restored->zone->kind == "polygon" &&
              restored->zone->polygons.size() == 2 && restored->zone->polygons[0].holes.size() == 1 &&
              restored->zone->boundarySource == "osm" && zoneContains(*restored->zone, 60.0, 60.0) &&
              !zoneContains(*restored->zone, 240.0, 240.0) && zoneContains(*restored->zone, 800.0, 100.0),
          "polygon PlanZone (with holes & exclaves) roundtrips through JSON cleanly");

    // Offline Voronoi city boundary fallback against neighbouring towns
    PlaceJson target{"Baunatal", "town", 0.0, 0.0};
    PlaceJson neighbor{"Kassel", "city", 3000.0, 0.0};
    const PlanZone off = buildOfflineCityBoundary(target, {target, neighbor});
    check(off.valid() && off.kind == "polygon" && off.boundarySource == "offline",
          "buildOfflineCityBoundary produces a valid offline polygon");
    check(zoneContains(off, 0.0, 0.0), "offline city polygon contains target centre");
    check(!zoneContains(off, 2800.0, 0.0), "offline city polygon is clipped away from neighbouring city");
  }

  std::printf("  7. Fast E-Bike mode & duration-based route planning (2.5 h total / hoursPerDay)\n");
  {
    const double ebikeMs = nominalSpeedMs("ebike", 30.0, 0.0);
    const double bikeMs = nominalSpeedMs("bicycle", 30.0, 0.0);
    check(ebikeMs > bikeMs * 1.5 && std::fabs(ebikeMs * 3.6 - 30.0) < 0.05,
          "fast ebike mode uses configurable cruise speed (30 km/h)");
    const double target25h = durationHoursToTargetMetres(2.5, "ebike", 30.0, 0.0);
    check(target25h > 60000.0 && target25h < 75000.0,
          "2.5 h on a 30 km/h fast ebike converts to ~67.5 km target distance");
    const double customMs = nominalSpeedMs("bicycle", 28.0, 40.0);
    check(std::fabs(customMs * 3.6 - 40.0) < 0.05, "customSpeedKmh overrides transport cruise speed");

    ZoneFilters ebFilters = defaultFiltersForTransport("ebike");
    check(ebFilters.includeCycleways && !ebFilters.includeMotorway,
          "ebike default filters include cycleways and exclude motorways");
    BikeSafetyConfig ebSafe;
    ebSafe.enabled = true;
    TourOptions ebOpt = buildTransportTourOptions(g, world, ebFilters, "ebike", ebSafe, "strict", nullptr, nullptr, 32.0, 0.0);
    check(static_cast<bool>(ebOpt.wayRisk) && std::fabs(ebOpt.speedOverrideMs * 3.6 - 32.0) < 0.05,
          "ebike enables cyclist safety scoring and sets speedOverrideMs");

    // Multi-day zone planning using splitMode == "totalHours" (total duration budget across days)
    MultiDayRequest req;
    req.title = "E-Bike 2.5h Total";
    req.transport = "ebike";
    req.ebikeSpeedKmh = 30.0;
    req.splitMode = "totalHours";
    req.totalTargetHours = 0.25;  // compact grid test: 0.25 h total across 2 days
    req.numDays = 2;
    req.zone.kind = "box";
    req.zone.minX = -20.0;
    req.zone.maxX = 500.0;
    req.zone.minZ = -20.0;
    req.zone.maxZ = 500.0;
    req.filters = ebFilters;
    req.bikeSafety = ebSafe;
    req.start.x = 0.0;
    req.start.z = 0.0;
    req.roundTrip = true;
    req.budgetPerDayMs = 120.0;
    std::optional<SavedPlan> ebPlan = plat::native::wait(planMultiDayZone(g, world, nullptr, nullptr, req));
    check(ebPlan.has_value() && ebPlan->transport == "ebike" && ebPlan->days.size() == 2,
          "planMultiDayZone supports ebike with splitMode=totalHours");
    if (ebPlan) {
      check(ebPlan->days[0].estSeconds > 10.0 && ebPlan->days[0].metres > 200.0,
            "ebike totalHours plan computes positive distance and duration");
    }

    // PlannerSettings persistence of duration, ebike speed & countUniqueStreets fields
    PlannerSettings cfg = loadPlannerSettings();
    cfg.transport = "ebike";
    cfg.splitMode = "totalHours";
    cfg.targetHoursPerDay = 1.5;
    cfg.totalTargetHours = 2.5;
    cfg.tourByDuration = true;
    cfg.tourHours = 2.5;
    cfg.ebikeSpeedKmh = 35.0;
    cfg.customSpeedKmh = 32.0;
    cfg.countUniqueStreets = false;
    savePlannerSettings(cfg);
    const PlannerSettings back = loadPlannerSettings();
    check(back.transport == "ebike" && back.splitMode == "totalHours" &&
              std::fabs(back.targetHoursPerDay - 1.5) < 1e-6 &&
              std::fabs(back.totalTargetHours - 2.5) < 1e-6 &&
              back.tourByDuration && std::fabs(back.tourHours - 2.5) < 1e-6 &&
              std::fabs(back.ebikeSpeedKmh - 35.0) < 1e-6 &&
              std::fabs(back.customSpeedKmh - 32.0) < 1e-6 && !back.countUniqueStreets,
          "PlannerSettings persists duration-based routing, ebike/custom speed, and countUniqueStreets");

    // NaN break markers in markEdgesNearLine must not mark edges across an uncounted gap
    std::vector<uint8_t> gapMask(static_cast<size_t>(g.n >> 1), 0);
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    markEdgesNearLine(g, {0.0, 0.0, 120.0, 0.0, qnan, qnan, 360.0, 0.0, 480.0, 0.0}, 15.0, gapMask);
    const int midEdge = syn.town.street(1, 0, 2, 0);
    check(midEdge >= 0 && static_cast<size_t>(midEdge) < gapMask.size() && gapMask[static_cast<size_t>(midEdge)] == 0,
          "markEdgesNearLine respects NaN break markers so uncounted gaps do not spend skipped streets");
  }

  std::printf("  8. 3.0.5 Chill profile, elevation/battery, blacklist, Fog-of-War, lasso simplify & full backup\n");
  {
    // Synthetic sloped FarGround terrain (rising east along X: +20 m per 100 m)
    FarGround fg;
    fg.minX = -100;
    fg.minZ = -100;
    fg.cell = 100;
    fg.w = 8;
    fg.h = 8;
    fg.base = 100.0;
    fg.step = 1.0;
    fg.heights.resize(64, 0);
    fg.cover.resize(64, 0);
    fg.buildings = std::vector<uint8_t>(64, 0);  // open countryside
    for (int gz = 0; gz < 8; ++gz) {
      for (int gx = 0; gx < 8; ++gx) {
        fg.heights[static_cast<size_t>(gz * 8 + gx)] = static_cast<uint16_t>(gx * 20);
      }
    }

    // Elevation & battery estimate along uphill east path (0 -> 400 m: +80 m climb)
    const ElevationBatteryStats eb = estimateElevationAndBattery(
        {0.0, 0.0, 100.0, 0.0, 200.0, 0.0, 300.0, 0.0, 400.0, 0.0},
        world, &fg, "ebike", 25.0, 0.0, 500.0);
    check(eb.climbM > 65.0 && eb.climbM < 95.0, "estimateElevationAndBattery measures uphill elevation gain");
    check(eb.maxGradePct > 10.0, "estimateElevationAndBattery detects slope gradient");
    check(eb.batteryWh > 25.0 && eb.batteryPct > 4.0, "estimateElevationAndBattery estimates e-bike battery Wh & %");

    // Hill mode ("flat" penalizes uphill way more than "hilly") + AvoidSpot blacklist
    ZoneFilters f = defaultFiltersForTransport("ebike");
    BikeSafetyConfig bs;
    bs.enabled = true;
    AvoidSpot av{240.0, 0.0, 50.0, "Blocked Street"};
    const std::vector<AvoidSpot> avoids = {av};
    TourOptions flatOpt = buildTransportTourOptions(
        g, world, f, "ebike", bs, "strict", nullptr, nullptr, 25.0, 0.0, "chill", "flat", &avoids, &fg, 1.0);
    TourOptions hillOpt = buildTransportTourOptions(
        g, world, f, "ebike", bs, "strict", nullptr, nullptr, 25.0, 0.0, "normal", "hilly", nullptr, &fg, 0.0);
    const int eastEdge = syn.town.street(0, 0, 1, 0);
    const int avoidEdge = syn.town.street(2, 0, 3, 0);
    check(eastEdge >= 0 && flatOpt.wayRisk(eastEdge * 2) > hillOpt.wayRisk(eastEdge * 2),
          "flat hillMode penalizes climbing edges vs hilly mode");
    check(avoidEdge >= 0 && !flatOpt.allow(avoidEdge * 2),
          "AvoidSpot blacklist blocks ways inside avoided radius");

    // Fog-of-War ZoneCoverageOverlay
    PlanZone bz;
    bz.kind = "box";
    bz.minX = -20.0;
    bz.maxX = 500.0;
    bz.minZ = -20.0;
    bz.maxZ = 500.0;
    std::vector<uint8_t> known(static_cast<size_t>(g.n >> 1), 0);
    markEdgesNearLine(g, {0.0, 0.0, 480.0, 0.0}, 15.0, known);
    const ZoneCoverageOverlay ov = buildZoneCoverageOverlay(g, world, bz, f, "ebike", &known);
    check(ov.totalM > 2000.0 && ov.coveredM > 200.0 && ov.pct > 2.0 && ov.pct < 99.0 &&
              !ov.coveredSegs.empty() && !ov.remainingSegs.empty(),
          "buildZoneCoverageOverlay splits covered (green) and remaining (orange) segments accurately");

    // Freehand lasso polygon simplification
    std::vector<double> noisyRing = {0, 0, 50, 1, 100, 0, 100, 100, 50, 101, 0, 100};
    const std::vector<double> simp = simplifyPolygonRing(noisyRing, 5.0);
    check(simp.size() < noisyRing.size() && simp.size() >= 6,
          "simplifyPolygonRing removes redundant collinear points while keeping polygon valid");

    // Full JSON backup export + clean wipe + restore merge
    PlannerSettings ps = loadPlannerSettings();
    ps.rideProfile = "chillFirst";
    ps.hillMode = "flat";
    ps.ebikeBatteryWh = 625.0;
    ps.tripTimeBudgetHours = 2.5;
    ps.returnBufferMin = 12.0;
    ps.avoidAreas = avoids;
    savePlannerSettings(ps);
    const std::string backupJson = exportPlannerBackupJson();
    plat::localStorage().removeItem(PLANNER_SETTINGS_KEY);
    const BackupImportResult imp = importPlannerBackupJson(backupJson);
    const PlannerSettings restoredPs = loadPlannerSettings();
    check(imp.ok && restoredPs.rideProfile == "chillFirst" && restoredPs.hillMode == "flat" &&
              std::fabs(restoredPs.ebikeBatteryWh - 625.0) < 1e-6 &&
              std::fabs(restoredPs.tripTimeBudgetHours - 2.5) < 1e-6 &&
              restoredPs.avoidAreas.size() == 1 && restoredPs.avoidAreas[0].name == "Blocked Street",
          "exportPlannerBackupJson & importPlannerBackupJson roundtrip settings, avoidAreas & plans cleanly");
  }

  std::printf("  9. 3.0.6 Terrain- & segment-speed-aware route adaptation (buildRouteSegmentProfile & adaptRouteToTimeBudget)\n");
  {
    // Build FarGround with a steep hill ridge along z = 0..120 (north) and a flat/downhill valley along z = 360..480 (south)
    FarGround fg;
    fg.minX = -100;
    fg.minZ = -100;
    fg.cell = 100;
    fg.w = 8;
    fg.h = 8;
    fg.base = 100.0;
    fg.step = 1.0;
    fg.heights.resize(64, 0);
    fg.cover.resize(64, 0);
    fg.buildings = std::vector<uint8_t>(64, 0);
    for (int gz = 0; gz < 8; ++gz) {
      for (int gx = 0; gx < 8; ++gx) {
        // Steep central hill peak at x=200..240 along z=0 (gz <= 1, gx == 3 -> +160 m), flat valley along z=120 (gz >= 2)
        int h = 20;
        if (gz <= 1 && gx == 3) {
          h = 185;
        } else if (gz >= 2) {
          h = std::max(0, 26 - gx * 4);
        }
        fg.heights[static_cast<size_t>(gz * 8 + gx)] = static_cast<uint16_t>(h);
      }
    }
    // Valley corridor along z = 120 has a fast smooth cycleway (realistic valley bike path bypassing the steep ridge)
    for (int gx = 0; gx < 4; ++gx) {
      if (Edge* ev = syn.town.world->edges[syn.town.street(gx, 1, gx + 1, 1)]) {
        ev->flags |= EF_BICYCLE_ROAD;
      }
    }

    // 1. Verify buildRouteSegmentProfile captures positive uphill and negative downhill grades
    const std::vector<double> testLine = {0.0, 0.0, 120.0, 0.0, 240.0, 0.0, 360.0, 0.0, 480.0, 0.0};
    const auto segProf = buildRouteSegmentProfile(testLine, &g, world, &fg, "ebike", 25.0, 0.0);
    check(segProf.size() == 4 && segProf[1].grade > 0.15 && segProf[2].grade < -0.10,
          "buildRouteSegmentProfile accurately extracts positive climb and negative descent grades along route");

    // 2. Rider profile with strong uphill slowdown and brisk downhill/flat speed on smooth cycleways
    RiderPaceProfile slowClimber = RiderPaceProfile::makeDefault("ebike", 24.0);
    for (int i = 0; i < 20; ++i) slowClimber.observe(40.0, 40.0 / (24.0 / 3.6), 0.0, 1);
    for (int i = 0; i < 20; ++i) slowClimber.observe(30.0, 30.0 / (7.0 / 3.6), 0.08, 1);
    for (int i = 0; i < 20; ++i) slowClimber.observe(40.0, 40.0 / (33.0 / 3.6), -0.02, 0);

    // Tight budget: from (0, 0) to (480, 0) -> smart adapter avoids the +160 m ridge on z=0 using the fast valley cycleway at z=120!
    PaceAdjustRequest tightReq;
    tightReq.from.name = "Current";
    tightReq.from.x = 0.0;
    tightReq.from.z = 0.0;
    tightReq.from.kind = "street";
    tightReq.goal.name = "Home";
    tightReq.goal.x = 480.0;
    tightReq.goal.z = 0.0;
    tightReq.goal.kind = "street";
    tightReq.transport = "ebike";
    tightReq.filters = defaultFiltersForTransport("ebike");
    tightReq.bikeSafety.enabled = true;
    tightReq.remainingBudgetSec = 110.0;
    tightReq.currentRemainingEtaSec = 260.0;
    tightReq.pace = slowClimber;
    tightReq.ebikeSpeedKmh = 24.0;
    tightReq.farGround = &fg;

    std::optional<PaceAdjustResult> tightRes = plat::native::wait(adaptRouteToTimeBudget(g, world, nullptr, nullptr, tightReq));
    check(tightRes.has_value() && !tightRes->route.ways.empty() && tightRes->route.line.size() >= 4,
          "adaptRouteToTimeBudget produces a valid terrain-adapted route under tight time budget");
    if (tightRes) {
      check(tightRes->savedSec > 50.0 && tightRes->predictedSec < tightReq.currentRemainingEtaSec,
            "adaptRouteToTimeBudget saves substantial time over previous lagging route");
      check(tightRes->route.climbM < 50.0,
            "adaptRouteToTimeBudget routes around steep hill ridge using flatter/downhill valley corridor");
    }

    // Generous remaining budget (with room for trimmed unique exploration loop)
    PaceAdjustRequest loopReq = tightReq;
    loopReq.remainingBudgetSec = 420.0;
    loopReq.currentRemainingEtaSec = 900.0;
    std::optional<PaceAdjustResult> loopRes = plat::native::wait(adaptRouteToTimeBudget(g, world, nullptr, nullptr, loopReq));
    check(loopRes.has_value() && loopRes->fitsBudget && loopRes->predictedSec <= loopReq.remainingBudgetSec * 1.03 &&
              loopRes->route.fresh > (tightRes ? tightRes->route.fresh : 0.0),
          "adaptRouteToTimeBudget keeps a trimmed unique exploration loop when remaining time budget allows");

    // 3. Specific road blacklist (AvoidRoad: individual segment + entire named street) & route street list extraction
    if (Edge* eNamed = syn.town.world->edges[syn.town.street(1, 1, 2, 1)]) {
      eNamed->name = "Busy Bypass Road";
    }
    if (Edge* eNamed2 = syn.town.world->edges[syn.town.street(2, 1, 3, 1)]) {
      eNamed2->name = "Busy Bypass Road";
    }
    auto pickedRoad = pickRoadAtPoint(g, world, 180.0, 120.0, true);
    check(pickedRoad.has_value() && pickedRoad->name == "Busy Bypass Road" && pickedRoad->entireStreet,
          "pickRoadAtPoint resolves specific street name and geometry at map tap");
    if (pickedRoad) {
      const std::vector<AvoidRoad> blockedRoads = {*pickedRoad};
      TourOptions roadBlockOpt = buildTransportTourOptions(
          g, world, defaultFiltersForTransport("ebike"), "ebike", BikeSafetyConfig{}, "strict",
          nullptr, nullptr, 25.0, 0.0, "normal", "any", nullptr, &fg, 1.0, &blockedRoads);
      const int e1 = syn.town.street(1, 1, 2, 1);
      const int e2 = syn.town.street(2, 1, 3, 1);
      check(!roadBlockOpt.allow(e1 * 2) && !roadBlockOpt.allow(e2 * 2),
            "AvoidRoad with entireStreet=true blocks every edge sharing the blacklisted street name");
      // Persistence roundtrip for avoidRoads
      PlannerSettings ps2 = loadPlannerSettings();
      ps2.avoidRoads = blockedRoads;
      savePlannerSettings(ps2);
      const PlannerSettings psBack = loadPlannerSettings();
      check(psBack.avoidRoads.size() == 1 && psBack.avoidRoads[0].name == "Busy Bypass Road" && psBack.avoidRoads[0].entireStreet,
            "PlannerSettings persists and reloads specific blacklisted roads");
    }
    if (tightRes) {
      const auto streets = extractRouteStreets(tightRes->route.ways, g, world, &fg, {});
      check(!streets.empty(), "extractRouteStreets builds grouped street list for pre-trip route editor");
    }
    // 4. Mid-navigation replan honoring user hillMode="hilly" ("more hills" on the go!)
    PaceAdjustRequest hillyReq = loopReq;
    hillyReq.hillMode = "hilly";
    hillyReq.honorHillMode = true;
    std::optional<PaceAdjustResult> hillyRes = plat::native::wait(adaptRouteToTimeBudget(g, world, nullptr, nullptr, hillyReq));
    check(hillyRes.has_value() && !hillyRes->route.ways.empty(),
          "adaptRouteToTimeBudget with honorHillMode=true replans mid-navigation honoring more-hills preference");

    // 5. 3.0.7: Exact off-road pin endpoints preserved in planRouteHome / adaptRouteToTimeBudget & exactMapPin persistence
    {
      const PlannerSettings defPs;
      check(defPs.exactMapPin, "PlannerSettings::exactMapPin defaults to true for exact Navigator pin placement");
      PlannerSettings psPin = loadPlannerSettings();
      psPin.exactMapPin = false;
      savePlannerSettings(psPin);
      check(!loadPlannerSettings().exactMapPin, "PlannerSettings persists exactMapPin=false");
      psPin.exactMapPin = true;
      savePlannerSettings(psPin);
      check(loadPlannerSettings().exactMapPin, "PlannerSettings persists exactMapPin=true");

      HomeRouteRequest offReq;
      offReq.from = SpawnJson{"Start", 15.0, 25.0, 0.0, "street"};
      offReq.home = SpawnJson{"Courtyard", 345.0, 355.0, 0.0, "street"};  // ~45 m off-road corner
      offReq.transport = "ebike";
      offReq.filters = defaultFiltersForTransport("ebike");
      const auto offRes = plat::native::wait(planRouteHome(g, world, nullptr, nullptr, offReq));
      check(offRes.has_value() && offRes->route.line.size() >= 4 &&
                std::hypot(offRes->route.line[0] - 15.0, offRes->route.line[1] - 25.0) < 1e-3 &&
                std::hypot(offRes->route.line[offRes->route.line.size() - 2] - 345.0, offRes->route.line.back() - 355.0) < 1e-3,
            "planRouteHome anchors route line endpoints to exact off-road start and destination coordinates");
    }
  }

  std::printf("  8. 3.1.4 City 50 km radial unique round-trip loops covering whole city from one shared depot\n");
  {
    // 8x8 grid with 400 m blocks (~44.8 km of streets) split into ~18 km round-trip loops from one shared depot
    SyntheticTown bigCity = makeSyntheticGrid(8, 400.0);
    MultiDayRequest req;
    req.title = "City Loop Split";
    req.transport = "bicycle";
    req.zone.kind = "box";
    req.zone.name = "GridCity";
    req.zone.minX = -40.0;
    req.zone.maxX = 2840.0;
    req.zone.minZ = -40.0;
    req.zone.maxZ = 2840.0;
    req.filters = defaultFiltersForTransport("bicycle");
    req.start.x = 1400.0;
    req.start.z = 1400.0;
    req.roundTrip = true;
    req.splitMode = "kmPerDay";
    req.splitByKm = true;
    req.targetKmPerDay = 18.0;
    req.strategy = "strict";
    req.budgetPerDayMs = 180.0;

    const std::optional<SavedPlan> plan = plat::native::wait(planMultiDayZone(bigCity.g, bigCity.town.world.get(), nullptr, nullptr, req));
    check(plan.has_value() && plan->days.size() >= 2,
          "3.1.4 kmPerDay roundTrip splits whole city into multiple routes (" +
              std::to_string(plan ? plan->days.size() : 0) + " routes)");
    if (plan && !plan->days.empty()) {
      double sumM = 0.0, sumFresh = 0.0;
      bool allClosedAtDepot = true;
      for (const DayPlan& d : plan->days) {
        sumM += d.metres;
        sumFresh += d.fresh;
        const bool okLen = d.line.size() >= 4;
        const double startDist = okLen ? std::hypot(d.line[0] - req.start.x, d.line[1] - req.start.z) : 1e9;
        const double endDist = okLen ? std::hypot(d.line[d.line.size() - 2] - req.start.x, d.line.back() - req.start.z) : 1e9;
        // Start/finish are anchored on the nearest depot edge (block length 400 m -> endpoints within <= 420 m of depot)
        if (!okLen || startDist > 420.0 || endDist > 420.0) allClosedAtDepot = false;
      }
      const double covPct = plan->totalZoneM > 1.0 ? (100.0 * plan->coveredZoneM / plan->totalZoneM) : 0.0;
      const double uniqPct = sumM > 1.0 ? (100.0 * sumFresh / sumM) : 0.0;
      check(allClosedAtDepot, "3.1.4 every split route starts and ends at the shared departure point");
      check(covPct >= 80.0, "3.1.4 split routes together cover >= 80% of all city streets (got " + std::to_string(covPct) + "%)");
      check(uniqPct >= 55.0, "3.1.4 split routes maintain high cumulative uniqueness with low overlap (got " + std::to_string(uniqPct) + "%)");
    }
  }

  std::printf("  9. Home-start regression: dead-end cul-de-sac, isolated courtyard driveway, high-risk return & anonymous perf log\n");
  {
    // 9a: Home located at the tip of a dead-end cul-de-sac street (Sackgasse)
    TownOptions deOpt;
    deOpt.cols = 5;
    deOpt.rows = 5;
    deOpt.block = 150.0;
    deOpt.pavement = 2.0;
    deOpt.deadEnd = 110.0;  // Dead-end extends east from (4*150, 0) = (600, 0) to (710, 0)
    Town deTown = makeTown(deOpt);
    RouteGraph deG = routeGraphOf(*deTown.lanes, true);

    MultiDayRequest deReq;
    deReq.title = "DeadEnd City 50";
    deReq.transport = "ebike";
    deReq.zone.kind = "box";
    deReq.zone.name = "DeadEndTown";
    deReq.zone.minX = -40.0;
    deReq.zone.maxX = 760.0;
    deReq.zone.minZ = -40.0;
    deReq.zone.maxZ = 640.0;
    deReq.filters = defaultFiltersForTransport("ebike");
    deReq.bikeSafety.enabled = true;
    // Depart from the very end of the cul-de-sac (705, 0)
    deReq.start.x = 705.0;
    deReq.start.z = 0.0;
    deReq.roundTrip = true;
    deReq.splitMode = "kmPerDay";
    deReq.splitByKm = true;
    deReq.targetKmPerDay = 3.0;
    deReq.strategy = "strict";
    deReq.budgetPerDayMs = 180.0;

    const std::optional<SavedPlan> dePlan = plat::native::wait(planMultiDayZone(deG, deTown.world.get(), nullptr, nullptr, deReq));
    check(dePlan.has_value() && !dePlan->days.empty(),
          "planMultiDayZone roundTrip succeeds from a home on a dead-end cul-de-sac (wayOut -> wayIn)");

    // 9b: Home sitting right next to an isolated courtyard/parking segment disconnected from the main street graph
    RouteGraph isoG = deG;
    const int isoEdge = isoG.n >> 1;
    isoG.n += 2;
    // Place an isolated 20 m driveway right at (705, 2) — closer to home (705, 3) than the real road at (705, 0)
    for (int d = 0; d < 2; ++d) {
      isoG.len.push_back(20.0f);
      isoG.secs.push_back(4.0f);
      isoG.kind.push_back(RG_URBAN);
      isoG.cls.push_back(RESIDENTIAL);
      isoG.x0.push_back(d == 0 ? 695.0f : 715.0f);
      isoG.z0.push_back(2.5f);
      isoG.x1.push_back(d == 0 ? 715.0f : 695.0f);
      isoG.z1.push_back(2.5f);
      isoG.first.push_back(isoG.first.back());
      isoG.firstIn.push_back(isoG.firstIn.back());
    }
    if (!isoG.no.empty()) {
      isoG.no.push_back(0);
      isoG.no.push_back(0);
    }
    (void)isoEdge;
    MultiDayRequest isoReq = deReq;
    isoReq.start.x = 705.0;
    isoReq.start.z = 2.6;  // 0.1 m from isolated courtyard, 2.6 m from real cul-de-sac road
    const std::optional<SavedPlan> isoPlan = plat::native::wait(planMultiDayZone(isoG, nullptr, nullptr, nullptr, isoReq));
    check(isoPlan.has_value() && !isoPlan->days.empty(),
          "planMultiDayZone skips isolated courtyard driveway next to home and snaps to nearest connected street");

    HomeRouteRequest isoHomeReq;
    isoHomeReq.from = SpawnJson{"Away", 150.0, 450.0, 0.0, "street"};
    isoHomeReq.home = SpawnJson{"Home", 705.0, 2.6, 0.0, "street"};
    isoHomeReq.transport = "ebike";
    isoHomeReq.filters = defaultFiltersForTransport("ebike");
    const auto isoHomeRes = plat::native::wait(planRouteHome(isoG, nullptr, nullptr, nullptr, isoHomeReq));
    check(isoHomeRes.has_value() && !isoHomeRes->route.ways.empty(),
          "planRouteHome skips isolated courtyard segment at home and routes cleanly to nearest connected street");

    // 9c: High-risk return leg near home must strictly converge to goal (never loop for 100k iterations and return nullopt)
    TourOptions riskyOpt;
    riskyOpt.budgetMs = 60.0;
    riskyOpt.seed = 7.0;
    riskyOpt.wayRisk = [](int) -> double { return 320.0; };
    riskyOpt.turnRisk = [](int, int, int) -> double { return 210.0; };
    const int rStart = syn.town.street(1, 1, 2, 1) * 2;
    const std::optional<TourPlan> riskyPlan = planTour(syn.g, rStart, rStart, 900.0, riskyOpt);
    check(riskyPlan.has_value() && !riskyPlan->ways.empty() && riskyPlan->ways.back() == rStart,
          "planTour return leg converges cleanly to goal even under heavy arterial/turn risk penalties");

    // 9d: Optional anonymous PerfLog (off by default; records timings when enabled; never leaks device/location info)
    perfLog().clear();
    perfLog().setEnabled(false);
    perfLog().recordFrame(FramePerfSample{"map", 50.0, 40.0, 0.0, 0.0, true});
    check(!perfLog().hasData(), "PerfLog records nothing while disabled (opt-in off by default)");
    perfLog().setConfig("3.1.6", "medium", true, true, true);
    perfLog().setEnabled(true);
    MapDrawPerfSample msmp;
    msmp.mode = MapDrawMode::GpuFast;
    msmp.totalMs = 1.4;
    msmp.aerialMs = 0.5;
    msmp.overlayFgMs = 0.6;
    msmp.quads = 12;
    msmp.polylines = 6;
    msmp.gesturing = true;
    perfLog().recordMapDraw(msmp);
    perfLog().recordFrame(FramePerfSample{"map-2.5d", 42.0, 18.5, 0.0, 0.0, true});
    perfLog().recordRouteEvent("city50", true, 125.0, 3, 148.5, 84);
    const std::string md = perfLog().formatForIssue();
    check(perfLog().hasData() && md.find("NO device, OS, GPU") != std::string::npos &&
              md.find("map-2.5d") != std::string::npos && md.find("gpu_fast") != std::string::npos &&
              md.find("kind=city50 ok=1") != std::string::npos,
          "PerfLog formats compact anonymous GitHub Issue diagnostics with map GPU/DOM/route breakdown");
    perfLog().clear();
    perfLog().setEnabled(false);
  }

  // 10. 3.1.8: Optional dead-end (cul-de-sac) routing with U-turn turnaround markers + bikeable OSM footpaths
  {
    // 10a: Build a 3x3 street grid with a 160 m cul-de-sac spur sticking east off corner (320, 0) -> (480, 0)
    TownOptions spurOpt;
    spurOpt.cols = 3;
    spurOpt.rows = 3;
    spurOpt.block = 160.0;
    spurOpt.pavement = 2.0;
    spurOpt.deadEnd = 160.0;
    Town spurTown = makeTown(spurOpt);
    RouteGraph spurG = routeGraphOf(*spurTown.lanes, true);

    int deadEndEdgeId = -1;
    for (size_t e = 0; e < (static_cast<size_t>(spurG.n) >> 1); ++e) {
      const size_t w = e * 2;
      if (spurG.x0[w] > 325.0f || spurG.x1[w] > 325.0f) {
        deadEndEdgeId = static_cast<int>(e);
        break;
      }
    }
    check(deadEndEdgeId >= 0, "3.1.8 test town constructed cul-de-sac spur edge");

    // Mark all grid edges except the dead-end spur as already known so the ONLY fresh street is the cul-de-sac!
    const int startW = spurTown.street(1, 0, 2, 0) * 2;
    TourOptions noDeadOpt;
    noDeadOpt.budgetMs = 80.0;
    noDeadOpt.seed = 3.0;
    noDeadOpt.mode = "strict";
    noDeadOpt.allowDeadEnds = false;
    noDeadOpt.known = [deadEndEdgeId](int e) { return e != deadEndEdgeId; };
    const std::optional<TourPlan> planNoDead = planTour(spurG, startW, startW, 1200.0, noDeadOpt);
    bool visitedWithoutOpt = false;
    if (planNoDead) {
      for (int w : planNoDead->ways)
        if ((w >> 1) == deadEndEdgeId) visitedWithoutOpt = true;
    }
    check(!visitedWithoutOpt && (!planNoDead || planNoDead->turnaroundCount == 0),
          "3.1.8 planTour skips cul-de-sac dead-end when allowDeadEnds is false");

    TourOptions withDeadOpt = noDeadOpt;
    withDeadOpt.allowDeadEnds = true;
    const std::optional<TourPlan> planWithDead = planTour(spurG, startW, startW, 1200.0, withDeadOpt);
    bool visitedWithOpt = false;
    if (planWithDead) {
      for (int w : planWithDead->ways)
        if ((w >> 1) == deadEndEdgeId) visitedWithOpt = true;
    }
    check(planWithDead.has_value() && visitedWithOpt && planWithDead->turnaroundCount >= 1 &&
              !planWithDead->turnarounds.empty() && planWithDead->fresh >= 140.0,
          "3.1.8 planTour enters cul-de-sac dead-end, executes clean U-turn at tip, and counts unique coverage when allowDeadEnds is true");

    // Verify extractRouteTurnarounds detects 180-deg dead-end turnaround from raw polyline
    const std::vector<double> uturnPoly = {0.0, 0.0, 40.0, 0.0, 80.0, 0.0, 40.0, 0.0, 0.0, 0.0};
    const std::vector<TurnaroundPoint> utPts = extractRouteTurnarounds(uturnPoly);
    check(utPts.size() == 1 && std::fabs(utPts[0].x - 80.0) < 1.0 && std::fabs(utPts[0].z) < 1.0 && utPts[0].dirX > 0.9,
          "3.1.8 extractRouteTurnarounds locates exact 180-degree turnaround point and inbound heading");

    // Verify ZoneFilters::includeDeadEnds defaults to true in 3.1.9 and round-trips both true & false in JSON
    check(ZoneFilters{}.includeDeadEnds == true,
          "3.1.9 ZoneFilters::includeDeadEnds defaults to true");
    SavedPlan rtPlan;
    rtPlan.id = "plan_v318_deadend_rt";
    rtPlan.title = "DeadEnd RT";
    rtPlan.filters.includeDeadEnds = true;
    DayPlan rtDay;
    rtDay.dayIndex = 0;
    rtDay.turnaroundCount = 3;
    rtDay.line = uturnPoly;
    rtPlan.days.push_back(rtDay);
    const std::optional<SavedPlan> parsedRt = savedPlanFromJson(savedPlanToJson(rtPlan));
    check(parsedRt.has_value() && parsedRt->filters.includeDeadEnds &&
              parsedRt->days.size() == 1 && parsedRt->days[0].turnaroundCount == 3,
          "3.1.8 ZoneFilters::includeDeadEnds and DayPlan::turnaroundCount persist cleanly in JSON");
    rtPlan.filters.includeDeadEnds = false;
    const std::optional<SavedPlan> parsedRtOff = savedPlanFromJson(savedPlanToJson(rtPlan));
    check(parsedRtOff.has_value() && !parsedRtOff->filters.includeDeadEnds,
          "3.1.9 ZoneFilters::includeDeadEnds=false persists cleanly in JSON");

    // 10b: Bikeable OSM footpaths / park & pedestrian paths — parsing, graph stitching, eligibility, stats & unique coverage
    check(defaultFiltersForTransport("bicycle").includeFootpaths && defaultFiltersForTransport("ebike").includeFootpaths,
          "3.1.8 bicycle and ebike default filters enable bikeable footpaths by default");

    const std::string sampleOverpass = R"({
      "elements": [
        {
          "type": "way", "id": 1001,
          "tags": {"highway": "footway", "name": "Stadtparkweg", "surface": "asphalt"},
          "geometry": [{"lat": 51.2500, "lon": 9.4000}, {"lat": 51.2500, "lon": 9.4020}]
        },
        {
          "type": "way", "id": 1002,
          "tags": {"highway": "cycleway", "name": "Bauna-Radweg"},
          "geometry": [{"lat": 51.2510, "lon": 9.4000}, {"lat": 51.2510, "lon": 9.4025}]
        },
        {
          "type": "way", "id": 1003,
          "tags": {"highway": "pedestrian", "name": "Marktplatz"},
          "geometry": [{"lat": 51.2520, "lon": 9.4000}, {"lat": 51.2520, "lon": 9.4018}]
        },
        {
          "type": "way", "id": 1004,
          "tags": {"highway": "footway", "bicycle": "no"},
          "geometry": [{"lat": 51.2530, "lon": 9.4000}, {"lat": 51.2530, "lon": 9.4020}]
        },
        {
          "type": "way", "id": 1005,
          "tags": {"highway": "footway", "footway": "sidewalk"},
          "geometry": [{"lat": 51.2540, "lon": 9.4000}, {"lat": 51.2540, "lon": 9.4020}]
        },
        {
          "type": "way", "id": 1006,
          "tags": {"highway": "steps"},
          "geometry": [{"lat": 51.2550, "lon": 9.4000}, {"lat": 51.2550, "lon": 9.4020}]
        },
        {
          "type": "way", "id": 1007,
          "tags": {"highway": "path", "sac_scale": "mountain_hiking"},
          "geometry": [{"lat": 51.2560, "lon": 9.4000}, {"lat": 51.2560, "lon": 9.4020}]
        }
      ]
    })";
    auto simpleProj = [](double lat, double lon) -> std::pair<double, double> {
      return {(lon - 9.4000) * 70000.0, -(lat - 51.2500) * 111000.0};
    };
    const std::vector<OsmPathWay> parsedPaths = parseOverpassBikeablePaths(sampleOverpass, simpleProj);
    check(parsedPaths.size() == 3,
          "3.1.8 parseOverpassBikeablePaths keeps footway/cycleway/pedestrian and drops bicycle=no, sidewalk, steps, and alpine trails");
    bool hasPark = false, hasCycle = false;
    for (const OsmPathWay& pw : parsedPaths) {
      if (pw.name == "Stadtparkweg") hasPark = true;
      if (pw.name == "Bauna-Radweg" && pw.bikeDesignated) hasCycle = true;
    }
    check(hasPark && hasCycle, "3.1.8 parsed OSM paths preserve path names and cycleway designation");

    // Stitch a bikeable park footpath diagonal shortcut across syn.g between node (0,0) = (0,0) and node (1,1) = (120,120)
    OsmPathNetwork osmNet;
    osmNet.version = 1;
    osmNet.minX = -50.0;
    osmNet.maxX = 650.0;
    osmNet.minZ = -50.0;
    osmNet.maxZ = 650.0;
    OsmPathWay parkLink;
    parkLink.osmId = 9001;
    parkLink.kind = "footway";
    parkLink.name = "Parkdurchgang";
    parkLink.pts = {0.0f, 0.0f, 60.0f, 60.0f, 120.0f, 120.0f};
    parkLink.minX = 0.0f;
    parkLink.minZ = 0.0f;
    parkLink.maxX = 120.0f;
    parkLink.maxZ = 120.0f;
    osmNet.ways.push_back(parkLink);

    const OsmAugmentedGraph aug = augmentRouteGraphWithOsmPaths(syn.g, osmNet);
    check(aug.graph.n > syn.g.n && !aug.extraEdgePolys.empty(),
          "3.1.8 augmentRouteGraphWithOsmPaths appends stitched bikeable footpath ways and polylines");
    const size_t pathW = static_cast<size_t>(aug.baseEdgeCount) * 2;
    check(pathW < aug.graph.kind.size() && (aug.graph.kind[pathW] & RG_BIKE_FOOTPATH) != 0 &&
              (aug.graph.no[pathW] & NO_MOTOR) != 0,
          "3.1.8 stitched OSM footpath carries RG_BIKE_FOOTPATH flag and NO_MOTOR exclusion");

    PlanZone parkZone;
    parkZone.kind = "box";
    parkZone.minX = -20.0;
    parkZone.maxX = 620.0;
    parkZone.minZ = -20.0;
    parkZone.maxZ = 620.0;
    const ZoneRoadStats carBaseSt = analyzeZoneRoads(syn.g, syn.town.world.get(), nullptr, parkZone, defaultFiltersForTransport("car"), "car");
    const ZoneRoadStats carAugSt = analyzeZoneRoads(aug.graph, syn.town.world.get(), nullptr, parkZone, defaultFiltersForTransport("car"), "car");
    const ZoneRoadStats bikeBaseSt = analyzeZoneRoads(syn.g, syn.town.world.get(), nullptr, parkZone, defaultFiltersForTransport("bicycle"), "bicycle");
    const ZoneRoadStats bikeAugSt = analyzeZoneRoads(aug.graph, syn.town.world.get(), nullptr, parkZone, defaultFiltersForTransport("bicycle"), "bicycle");
    check(std::fabs(carAugSt.totalM - carBaseSt.totalM) < 1.0,
          "3.1.8 car zone stats strictly ignore RG_BIKE_FOOTPATH pedestrian routes");
    check(bikeAugSt.totalM > bikeBaseSt.totalM + 150.0 && bikeAugSt.footpathM > bikeBaseSt.footpathM + 150.0,
          "3.1.8 bicycle zone stats include bikeable OSM footpaths in both footpathM and totalM unique road coverage");

    // Verify bike multi-day planner can actually traverse the stitched park footpath & count it as unique coverage
    MultiDayRequest parkReq;
    parkReq.title = "Park Bike Sweep";
    parkReq.transport = "ebike";
    parkReq.zone = parkZone;
    parkReq.filters = defaultFiltersForTransport("ebike");
    parkReq.filters.excludeAlreadyDriven = true;
    parkReq.extraPaths = &aug;
    parkReq.start.x = 0.0;
    parkReq.start.z = 0.0;
    parkReq.roundTrip = true;
    parkReq.numDays = 1;
    parkReq.strategy = "strict";
    parkReq.budgetPerDayMs = 150.0;
    // Mark all motor roads as already known so the planner specifically seeks out the bikeable footpath!
    parkReq.knownEdges.assign(static_cast<size_t>(aug.graph.n) >> 1, 1);
    for (int e = aug.baseEdgeCount; e < (aug.graph.n >> 1); ++e) parkReq.knownEdges[static_cast<size_t>(e)] = 0;
    const std::optional<SavedPlan> parkPlan = plat::native::wait(planMultiDayZone(aug.graph, syn.town.world.get(), nullptr, nullptr, parkReq));
    bool rodeFootpath = false;
    if (parkPlan && !parkPlan->days.empty()) {
      for (int w : parkPlan->days[0].ways) {
        if ((w >> 1) >= aug.baseEdgeCount) rodeFootpath = true;
      }
    }
    check(parkPlan.has_value() && rodeFootpath && parkPlan->days[0].fresh >= 150.0,
          "3.1.8 e-bike multi-day planner routes through stitched bikeable OSM footpath and counts it as fresh unique metres");
  }

  // 11. 3.2.0: Near-100% road & branching dead-end coverage, synthetic tip U-turns, unloaded agri tracks,
  //     mid-segment OSM footpath stitching, strictly monotonic progress, and fast incremental dead-end toggle
  std::printf("  11. 3.2.0 near-100%% coverage, branching dead-ends, fast dead-end toggle & mid-segment footpaths\n");
  {
    // 11a: Build a 3x3 town and attach a branching 5-edge dead-end tree (trunk + 2 branches, one with NO stored TURN_UTURN!)
    TownOptions brOpt;
    brOpt.cols = 3;
    brOpt.rows = 3;
    brOpt.block = 120.0;
    brOpt.pavement = 2.0;
    Town brTown = makeTown(brOpt);
    RouteGraph brG = routeGraphOf(*brTown.lanes, true);

    // Find a junction way ending at corner (240, 0) to attach a branching dead-end tree extending east!
    std::vector<uint32_t> cornerIn, cornerOut;
    for (int w = 0; w < brG.n; ++w) {
      if (brG.len[static_cast<size_t>(w)] <= 0.0f) continue;
      if (std::hypot(brG.x1[static_cast<size_t>(w)] - 240.0f, brG.z1[static_cast<size_t>(w)] - 0.0f) < 6.0f) {
        cornerIn.push_back(static_cast<uint32_t>(w));
      }
      if (std::hypot(brG.x0[static_cast<size_t>(w)] - 240.0f, brG.z0[static_cast<size_t>(w)] - 0.0f) < 6.0f) {
        cornerOut.push_back(static_cast<uint32_t>(w));
      }
    }
    // Append 5 dead-end tree edges:
    //   e0 (trunk):    (240,0) -> (310,0)
    //   e1 (branch A): (310,0) -> (380,-40)
    //   e2 (tip A):    (380,-40) -> (450,-40)   [explicit TURN_UTURN]
    //   e3 (branch B): (310,0) -> (380,+40)
    //   e4 (tip B):    (380,+40) -> (450,+40)   [NO stored TURN_UTURN -> must be solved via synthetic cul-de-sac tip U-turn!]
    const int baseWays = brG.n;
    const int baseEdges = baseWays >> 1;
    struct SegDef { float x0, z0, x1, z1, len; };
    const std::array<SegDef, 5> treeSegs = {{
        {240.f, 0.f, 310.f, 0.f, 70.f},
        {310.f, 0.f, 380.f, -40.f, 80.6f},
        {380.f, -40.f, 450.f, -40.f, 70.f},
        {310.f, 0.f, 380.f, 40.f, 80.6f},
        {380.f, 40.f, 450.f, 40.f, 70.f},
    }};
    const int newWays = baseWays + 10;
    brG.n = newWays;
    brG.len.resize(static_cast<size_t>(newWays), 0.f);
    brG.secs.resize(static_cast<size_t>(newWays), 0.f);
    brG.kind.resize(static_cast<size_t>(newWays), RG_URBAN);
    brG.cls.resize(static_cast<size_t>(newWays), RESIDENTIAL);
    brG.x0.resize(static_cast<size_t>(newWays), 0.f);
    brG.z0.resize(static_cast<size_t>(newWays), 0.f);
    brG.x1.resize(static_cast<size_t>(newWays), 0.f);
    brG.z1.resize(static_cast<size_t>(newWays), 0.f);
    if (!brG.no.empty()) brG.no.resize(static_cast<size_t>(newWays), 0);

    for (size_t i = 0; i < treeSegs.size(); ++i) {
      const size_t w0 = static_cast<size_t>(baseWays) + i * 2;
      const size_t w1 = w0 + 1;
      brG.len[w0] = brG.len[w1] = treeSegs[i].len;
      brG.secs[w0] = brG.secs[w1] = treeSegs[i].len / 5.0f;
      brG.x0[w0] = treeSegs[i].x0;
      brG.z0[w0] = treeSegs[i].z0;
      brG.x1[w0] = treeSegs[i].x1;
      brG.z1[w0] = treeSegs[i].z1;
      brG.x0[w1] = treeSegs[i].x1;
      brG.z0[w1] = treeSegs[i].z1;
      brG.x1[w1] = treeSegs[i].x0;
      brG.z1[w1] = treeSegs[i].z0;
    }
    std::vector<std::vector<std::tuple<uint32_t, uint8_t, float>>> adj(static_cast<size_t>(newWays));
    for (int w = 0; w < baseWays; ++w) {
      for (uint32_t k = brG.first[static_cast<size_t>(w)]; k < brG.first[static_cast<size_t>(w + 1)]; ++k) {
        adj[static_cast<size_t>(w)].emplace_back(brG.to[k], brG.turn[k], brG.across[k]);
      }
    }
    auto addC = [&](int u, int v, uint8_t tk, float ac = 2.0f) {
      adj[static_cast<size_t>(u)].emplace_back(static_cast<uint32_t>(v), tk, ac);
    };
    const int e0f = baseWays + 0, e0b = baseWays + 1;
    const int e1f = baseWays + 2, e1b = baseWays + 3;
    const int e2f = baseWays + 4, e2b = baseWays + 5;
    const int e3f = baseWays + 6, e3b = baseWays + 7;
    const int e4f = baseWays + 8, e4b = baseWays + 9;
    for (uint32_t cw : cornerIn) addC(static_cast<int>(cw), e0f, TURN_STRAIGHT);
    for (uint32_t cw : cornerOut) addC(e0b, static_cast<int>(cw), TURN_STRAIGHT);
    // Trunk <-> Branch A & Branch B
    addC(e0f, e1f, TURN_LEFT);
    addC(e0f, e3f, TURN_RIGHT);
    addC(e1b, e3f, TURN_LEFT);
    addC(e1b, e0b, TURN_RIGHT);
    addC(e3b, e1f, TURN_RIGHT);
    addC(e3b, e0b, TURN_LEFT);
    // Branch A <-> Tip A (stored U-turn at tip A)
    addC(e1f, e2f, TURN_STRAIGHT);
    addC(e2f, e2b, TURN_UTURN, 1.5f);
    addC(e2b, e1b, TURN_STRAIGHT);
    // Branch B <-> Tip B (INTENTIONALLY NO stored TURN_UTURN at e4f -> tests synthetic cul-de-sac tip U-turn!)
    addC(e3f, e4f, TURN_STRAIGHT);
    addC(e4b, e3b, TURN_STRAIGHT);

    brG.first.assign(static_cast<size_t>(newWays) + 1, 0);
    brG.to.clear();
    brG.turn.clear();
    brG.across.clear();
    for (int w = 0; w < newWays; ++w) {
      brG.first[static_cast<size_t>(w)] = static_cast<uint32_t>(brG.to.size());
      for (const auto& [tv, tk, ac] : adj[static_cast<size_t>(w)]) {
        brG.to.push_back(tv);
        brG.turn.push_back(tk);
        brG.across.push_back(ac);
      }
    }
    brG.first[static_cast<size_t>(newWays)] = static_cast<uint32_t>(brG.to.size());
    {
      const size_t nw = static_cast<size_t>(newWays);
      std::vector<uint32_t> cnt(nw + 1, 0);
      for (uint32_t t : brG.to)
        if (t < nw) cnt[static_cast<size_t>(t) + 1]++;
      for (size_t w = 0; w < nw; ++w) cnt[w + 1] += cnt[w];
      brG.firstIn = cnt;
      brG.from.assign(brG.to.size(), 0);
      brG.inTurn.assign(brG.to.size(), 0);
      std::vector<uint32_t> fill(cnt.begin(), cnt.begin() + static_cast<ptrdiff_t>(nw));
      for (size_t w = 0; w < nw; ++w) {
        for (uint32_t k = brG.first[w]; k < brG.first[w + 1]; ++k) {
          const uint32_t t = brG.to[k];
          if (t >= nw) continue;
          const uint32_t at = fill[t]++;
          brG.from[at] = static_cast<uint32_t>(w);
          brG.inTurn[at] = k;
        }
      }
    }

    MultiDayRequest brReq;
    brReq.title = "Branching Dead-Ends";
    brReq.transport = "ebike";
    brReq.zone.kind = "box";
    brReq.zone.name = "BranchTown";
    brReq.zone.minX = -30.0;
    brReq.zone.maxX = 480.0;
    brReq.zone.minZ = -80.0;
    brReq.zone.maxZ = 300.0;
    brReq.filters = defaultFiltersForTransport("ebike");
    brReq.filters.includeDeadEnds = true;
    brReq.bikeSafety.enabled = true;
    brReq.start.x = 60.0;
    brReq.start.z = 0.0;
    brReq.roundTrip = true;
    brReq.splitMode = "kmPerDay";
    brReq.splitByKm = true;
    brReq.targetKmPerDay = 6.0;
    brReq.strategy = "strict";
    brReq.budgetPerDayMs = 180.0;

    bool monotonicOk = true;
    double lastShare = -1.0;
    int detailedCalls = 0;
    brReq.detailedProgress = [&](const PlanProgressInfo& info) {
      detailedCalls++;
      if (info.share + 1e-9 < lastShare) monotonicOk = false;
      lastShare = info.share;
    };

    const std::optional<SavedPlan> brPlanOn = plat::native::wait(planMultiDayZone(brG, nullptr, nullptr, nullptr, brReq));
    check(brPlanOn.has_value() && !brPlanOn->days.empty(),
          "3.2.0 planMultiDayZone succeeds on town with branching 5-edge dead-end tree & synthetic tip U-turn");
    check(monotonicOk && detailedCalls >= 2 && lastShare >= 0.99,
          "3.2.0 planMultiDayZone emits strictly monotonic PlanProgressInfo up to 100%");
    if (brPlanOn && !brPlanOn->days.empty()) {
      std::unordered_set<int> hitEdges;
      for (const DayPlan& d : brPlanOn->days) {
        for (int w : d.ways) hitEdges.insert(w >> 1);
      }
      int deadHit = 0;
      for (int i = 0; i < 5; ++i) {
        if (hitEdges.count(baseEdges + i)) deadHit++;
      }
      const double covPct = brPlanOn->totalZoneM > 1.0 ? (100.0 * brPlanOn->coveredZoneM / brPlanOn->totalZoneM) : 0.0;
      check(deadHit == 5,
            "3.2.0 branching dead-end tree sweeper covers all 5/5 dead-end edges including synthetic-U-turn tip (got " +
                std::to_string(deadHit) + "/5)");
      check(covPct >= 98.0,
            "3.2.0 planMultiDayZone covers >= 98% of all reachable streets & dead-ends (got " + std::to_string(covPct) + "%)");

      // 11b: Fast incremental dead-end toggle ON -> OFF and OFF -> ON without full replan!
      PlannerSettings toggleCfg;
      toggleCfg.transport = "ebike";
      toggleCfg.splitMode = "kmPerDay";
      toggleCfg.targetKmPerDay = 6.0;
      bool toggleMono = true;
      double tLast = -1.0;
      const std::optional<SavedPlan> strippedOff = plat::native::wait(togglePlanDeadEndsFast(
          *brPlanOn, false, brG, nullptr, nullptr, nullptr, toggleCfg, nullptr, nullptr,
          [&](const PlanProgressInfo& pi) {
            if (pi.share + 1e-9 < tLast) toggleMono = false;
            tLast = pi.share;
          }));
      check(strippedOff.has_value() && !strippedOff->days.empty() && !strippedOff->filters.includeDeadEnds && toggleMono,
            "3.2.0 togglePlanDeadEndsFast (ON -> OFF) strips dead-ends cleanly with monotonic progress");
      if (strippedOff && !strippedOff->days.empty()) {
        int deadLeft = 0;
        int uturnsLeft = 0;
        std::unordered_set<int> coreHitOff;
        for (const DayPlan& d : strippedOff->days) {
          uturnsLeft += d.turnaroundCount;
          for (int w : d.ways) {
            if ((w >> 1) >= baseEdges) deadLeft++;
            else coreHitOff.insert(w >> 1);
          }
        }
        check(deadLeft == 0 && uturnsLeft == 0 && static_cast<int>(coreHitOff.size()) >= baseEdges - 1,
              "3.2.0 fast ON -> OFF strip removes all dead-ends & U-turns while preserving core road coverage");

        const std::optional<SavedPlan> splicedOn = plat::native::wait(togglePlanDeadEndsFast(
            *strippedOff, true, brG, nullptr, nullptr, nullptr, toggleCfg));
        int splicedDeadHit = 0;
        if (splicedOn) {
          std::unordered_set<int> spEdges;
          for (const DayPlan& d : splicedOn->days)
            for (int w : d.ways) spEdges.insert(w >> 1);
          for (int i = 0; i < 5; ++i)
            if (spEdges.count(baseEdges + i)) splicedDeadHit++;
        }
        check(splicedOn.has_value() && splicedOn->filters.includeDeadEnds && splicedDeadHit == 5,
              "3.2.0 fast OFF -> ON splice restores all 5/5 branching dead-end edges (got " + std::to_string(splicedDeadHit) + "/5)");
      }
    }

    // 11c: Unloaded regional agricultural TRACK (world == nullptr, RG_NO_ENTRY, cls == TRACK) is eligible for bike/ebike/foot, blocked for car
    RouteGraph agriG = syn.g;
    const size_t agriW0 = static_cast<size_t>(agriG.n);
    agriG.n += 2;
    for (int d = 0; d < 2; ++d) {
      agriG.len.push_back(180.0f);
      agriG.secs.push_back(40.0f);
      agriG.kind.push_back(static_cast<uint8_t>(RG_NO_ENTRY));
      agriG.cls.push_back(static_cast<uint8_t>(TRACK));
      agriG.x0.push_back(d == 0 ? 5050.0f : 5230.0f);
      agriG.z0.push_back(5050.0f);
      agriG.x1.push_back(d == 0 ? 5230.0f : 5050.0f);
      agriG.z1.push_back(5050.0f);
      agriG.first.push_back(agriG.first.back());
      agriG.firstIn.push_back(agriG.firstIn.back());
    }
    if (!agriG.no.empty()) {
      agriG.no.push_back(0);
      agriG.no.push_back(0);
    }
    (void)agriW0;
    PlanZone agriZone;
    agriZone.kind = "box";
    agriZone.minX = 5000.0;
    agriZone.maxX = 5300.0;
    agriZone.minZ = 5020.0;
    agriZone.maxZ = 5080.0;
    ZoneFilters carAgriFilters = defaultFiltersForTransport("car");
    carAgriFilters.includeTracks = true;
    const ZoneRoadStats carAgri = analyzeZoneRoads(agriG, nullptr, nullptr, agriZone, carAgriFilters, "car");
    const ZoneRoadStats bikeAgri = analyzeZoneRoads(agriG, nullptr, nullptr, agriZone, defaultFiltersForTransport("ebike"), "ebike");
    check(bikeAgri.totalM >= 170.0 && bikeAgri.eligibleEdges >= 1 && carAgri.totalM < 1.0 && carAgri.eligibleEdges == 0,
          "3.2.0 unloaded regional agricultural TRACK edges are included for e-bike/bicycle and excluded for car");

    // 11d: Mid-segment OSM footpath stitching (joins midpoint (60,0) of a 120 m street, 60 m away from endpoints!)
    OsmPathNetwork midNet;
    midNet.version = 2;
    midNet.minX = -50.0;
    midNet.maxX = 650.0;
    midNet.minZ = -120.0;
    midNet.maxZ = 650.0;
    OsmPathWay midFoot;
    midFoot.osmId = 9901;
    midFoot.kind = "footway";
    midFoot.name = "Mittelpfad";
    midFoot.pts = {60.0f, -2.0f, 60.0f, -82.0f};  // 60 m from both road endpoints (0,0) and (120,0), 2 m from segment!
    midFoot.minX = 58.0f;
    midFoot.maxX = 62.0f;
    midFoot.minZ = -82.0f;
    midFoot.maxZ = 0.0f;
    midNet.ways.push_back(midFoot);

    const OsmAugmentedGraph midAug = augmentRouteGraphWithOsmPaths(syn.g, midNet);
    bool midStitchedToRoad = false;
    for (int w = midAug.baseEdgeCount * 2; w < midAug.graph.n; ++w) {
      for (uint32_t k = midAug.graph.first[static_cast<size_t>(w)]; k < midAug.graph.first[static_cast<size_t>(w + 1)]; ++k) {
        if (static_cast<int>(midAug.graph.to[k]) < midAug.baseEdgeCount * 2) midStitchedToRoad = true;
      }
    }
    check(midAug.graph.n > syn.g.n && midStitchedToRoad,
          "3.2.0 augmentRouteGraphWithOsmPaths stitches mid-block footpaths (>18 m from endpoints) cleanly onto base roads");
  }

  // 12. Configurable near-100% coverage fixes:
  //     (a) Isolated parking stubs like Theodor-Heuss-Allee 5 (3.6 m mid-segment gap, SERVICE + RG_ACCESS_ONLY)
  //         with configurable includeParkingAisles / stitchDisconnectedStubs / disconnectedStitchRadiusM + fast toggle
  //     (b) One-way calm cul-de-sac unlock (allowOneWayDeadEndUturn) for bike/ebike/foot vs car
  //     (c) finalSweep far-cluster reachability budget fix
  //     (d) Strict multi-point markEdgesNearLine overlap matching vs midpoint-only
  //     (e) ZoneFilters JSON persistence round-trip for all new options
  std::printf("  12. Configurable coverage fixes (THA5 stub stitching, parking aisles, one-way stubs, finalSweep, strict overlap)\n");
  {
    auto rebuildInLists = [](RouteGraph& rg) {
      const size_t nw = static_cast<size_t>(std::max(0, rg.n));
      std::vector<uint32_t> cnt(nw + 1, 0);
      for (uint32_t t : rg.to)
        if (t < nw) cnt[static_cast<size_t>(t) + 1]++;
      for (size_t w = 0; w < nw; ++w) cnt[w + 1] += cnt[w];
      rg.firstIn = cnt;
      rg.from.assign(rg.to.size(), 0);
      rg.inTurn.assign(rg.to.size(), 0);
      std::vector<uint32_t> fill(cnt.begin(), cnt.begin() + static_cast<ptrdiff_t>(nw));
      for (size_t w = 0; w < nw; ++w) {
        for (uint32_t k = rg.first[w]; k < rg.first[w + 1]; ++k) {
          const uint32_t t = rg.to[k];
          if (t >= nw) continue;
          const uint32_t at = fill[t]++;
          rg.from[at] = static_cast<uint32_t>(w);
          rg.inTurn[at] = k;
        }
      }
    };

    // 12a: 3x3 town + disconnected Theodor-Heuss-Allee 5 parking stub (3.6 m south of mid-block)
    //      + connected public SERVICE street (without RG_ACCESS_ONLY) at east corner (240, 0).
    TownOptions thaOpt;
    thaOpt.cols = 3;
    thaOpt.rows = 3;
    thaOpt.block = 120.0;
    thaOpt.pavement = 2.0;
    Town thaTown = makeTown(thaOpt);
    RouteGraph thaG = routeGraphOf(*thaTown.lanes, true);

    // Find the south-edge horizontal street between x=0 and x=120 near z=0.
    double amx = 60.0, amz = 0.0;
    for (int e = 0; e * 2 < thaG.n; ++e) {
      const size_t w0 = static_cast<size_t>(e * 2);
      if (thaG.len[w0] <= 0.0f) continue;
      const double mx = 0.5 * (thaG.x0[w0] + thaG.x1[w0]);
      const double mz = 0.5 * (thaG.z0[w0] + thaG.z1[w0]);
      if (mx > 30.0 && mx < 90.0 && std::fabs(mz) < 8.0) {
        amx = mx;
        amz = mz;
        break;
      }
    }
    std::vector<uint32_t> eastIn, eastOut;
    for (int w = 0; w < thaG.n; ++w) {
      if (thaG.len[static_cast<size_t>(w)] <= 0.0f) continue;
      if (std::hypot(thaG.x1[static_cast<size_t>(w)] - 240.0f, thaG.z1[static_cast<size_t>(w)] - 0.0f) < 6.0f) {
        eastIn.push_back(static_cast<uint32_t>(w));
      }
      if (std::hypot(thaG.x0[static_cast<size_t>(w)] - 240.0f, thaG.z0[static_cast<size_t>(w)] - 0.0f) < 6.0f) {
        eastOut.push_back(static_cast<uint32_t>(w));
      }
    }

    const int baseWays = thaG.n;
    const int parkEdge = baseWays >> 1;      // Disconnected SERVICE + RG_ACCESS_ONLY parking bay (3.6 m gap!)
    const int pubSvcEdge = parkEdge + 1;     // Connected public SERVICE street (no RG_ACCESS_ONLY)
    const int newWays = baseWays + 4;
    thaG.n = newWays;
    thaG.len.resize(static_cast<size_t>(newWays), 0.f);
    thaG.secs.resize(static_cast<size_t>(newWays), 0.f);
    thaG.kind.resize(static_cast<size_t>(newWays), RG_URBAN);
    thaG.cls.resize(static_cast<size_t>(newWays), SERVICE);
    thaG.x0.resize(static_cast<size_t>(newWays), 0.f);
    thaG.z0.resize(static_cast<size_t>(newWays), 0.f);
    thaG.x1.resize(static_cast<size_t>(newWays), 0.f);
    thaG.z1.resize(static_cast<size_t>(newWays), 0.f);
    if (!thaG.no.empty()) thaG.no.resize(static_cast<size_t>(newWays), 0);

    // parkEdge: physically disconnected 1-edge island (no turns!) 3.6 m south of road midpoint
    const size_t pw0 = static_cast<size_t>(parkEdge * 2);
    const size_t pw1 = pw0 + 1;
    thaG.len[pw0] = thaG.len[pw1] = 60.0f;
    thaG.secs[pw0] = thaG.secs[pw1] = 12.0f;
    thaG.cls[pw0] = thaG.cls[pw1] = static_cast<uint8_t>(SERVICE);
    thaG.kind[pw0] = thaG.kind[pw1] = static_cast<uint8_t>(RG_ACCESS_ONLY | RG_MINOR | RG_URBAN);
    thaG.x0[pw0] = static_cast<float>(amx);
    thaG.z0[pw0] = static_cast<float>(amz - 3.6);
    thaG.x1[pw0] = static_cast<float>(amx);
    thaG.z1[pw0] = static_cast<float>(amz - 63.6);
    thaG.x0[pw1] = thaG.x1[pw0];
    thaG.z0[pw1] = thaG.z1[pw0];
    thaG.x1[pw1] = thaG.x0[pw0];
    thaG.z1[pw1] = thaG.z0[pw0];

    // pubSvcEdge: connected public service road extending east from (240, 0)
    const size_t sw0 = static_cast<size_t>(pubSvcEdge * 2);
    const size_t sw1 = sw0 + 1;
    thaG.len[sw0] = thaG.len[sw1] = 65.0f;
    thaG.secs[sw0] = thaG.secs[sw1] = 13.0f;
    thaG.cls[sw0] = thaG.cls[sw1] = static_cast<uint8_t>(SERVICE);
    thaG.kind[sw0] = thaG.kind[sw1] = static_cast<uint8_t>(RG_MINOR | RG_URBAN);
    thaG.x0[sw0] = 240.0f;
    thaG.z0[sw0] = 0.0f;
    thaG.x1[sw0] = 305.0f;
    thaG.z1[sw0] = 0.0f;
    thaG.x0[sw1] = 305.0f;
    thaG.z0[sw1] = 0.0f;
    thaG.x1[sw1] = 240.0f;
    thaG.z1[sw1] = 0.0f;

    std::vector<std::vector<std::tuple<uint32_t, uint8_t, float>>> adj(static_cast<size_t>(newWays));
    for (int w = 0; w < baseWays; ++w) {
      for (uint32_t k = thaG.first[static_cast<size_t>(w)]; k < thaG.first[static_cast<size_t>(w + 1)]; ++k) {
        adj[static_cast<size_t>(w)].emplace_back(thaG.to[k], thaG.turn[k], thaG.across[k]);
      }
    }
    for (uint32_t u : eastIn) adj[u].emplace_back(static_cast<uint32_t>(sw0), TURN_STRAIGHT, 2.0f);
    for (uint32_t v : eastOut) adj[sw1].emplace_back(v, TURN_STRAIGHT, 2.0f);
    adj[sw0].emplace_back(static_cast<uint32_t>(sw1), TURN_UTURN, 1.5f);

    thaG.first.assign(static_cast<size_t>(newWays) + 1, 0);
    thaG.to.clear();
    thaG.turn.clear();
    thaG.across.clear();
    for (int w = 0; w < newWays; ++w) {
      thaG.first[static_cast<size_t>(w)] = static_cast<uint32_t>(thaG.to.size());
      for (const auto& [tv, tk, ac] : adj[static_cast<size_t>(w)]) {
        thaG.to.push_back(tv);
        thaG.turn.push_back(tk);
        thaG.across.push_back(ac);
      }
    }
    thaG.first[static_cast<size_t>(newWays)] = static_cast<uint32_t>(thaG.to.size());
    rebuildInLists(thaG);

    PlanZone thaZone;
    thaZone.kind = "box";
    thaZone.name = "THA5Test";
    thaZone.minX = -30.0;
    thaZone.maxX = 330.0;
    thaZone.minZ = -90.0;
    thaZone.maxZ = 270.0;

    // Default car filters now enable includeService=true, includeParkingAisles=true, stitchDisconnectedStubs=true!
    const ZoneFilters carDef = defaultFiltersForTransport("car");
    check(carDef.includeService && carDef.includeParkingAisles && carDef.stitchDisconnectedStubs &&
              carDef.strictEdgeOverlapMatch && carDef.allowOneWayDeadEndUturn,
          "defaultFiltersForTransport(car) enables service roads, parking aisles, stub stitching, strict overlap & one-way toggle");

    const std::optional<RepairedPlannerGraph> repCar =
        preparePlannerGraph(thaG, nullptr, nullptr, nullptr, thaZone, carDef, "car");
    check(repCar.has_value() && repCar->stitchedStubCount == 1 && repCar->aug.extraEdgePolys.size() == 1 &&
              repCar->aug.extraEdgePolys[0].size() >= 6,
          "preparePlannerGraph stitches isolated 3.6 m parking stub with on-road multi-vertex connector polyline");

    ZoneFilters noStitchF = carDef;
    noStitchF.stitchDisconnectedStubs = false;
    const std::optional<RepairedPlannerGraph> repNoStitch =
        preparePlannerGraph(thaG, nullptr, nullptr, nullptr, thaZone, noStitchF, "car");
    check(!repNoStitch.has_value(), "disabling stitchDisconnectedStubs suppresses auto-stitching");

    ZoneFilters tinyRadF = carDef;
    tinyRadF.disconnectedStitchRadiusM = 2.0;
    const std::optional<RepairedPlannerGraph> repTiny =
        preparePlannerGraph(thaG, nullptr, nullptr, nullptr, thaZone, tinyRadF, "car");
    check(!repTiny.has_value(), "disconnectedStitchRadiusM smaller than 3.6 m gap does not stitch parking stub");

    MultiDayRequest thaReq;
    thaReq.title = "THA5 Car Coverage";
    thaReq.transport = "car";
    thaReq.zone = thaZone;
    thaReq.filters = carDef;
    thaReq.start.x = 60.0;
    thaReq.start.z = 0.0;
    thaReq.roundTrip = true;
    thaReq.splitMode = "kmPerDay";
    thaReq.splitByKm = true;
    thaReq.targetKmPerDay = 8.0;
    thaReq.strategy = "strict";
    thaReq.budgetPerDayMs = 180.0;

    auto planHitsEdge = [](const std::optional<SavedPlan>& p, int eid) -> bool {
      if (!p) return false;
      for (const DayPlan& d : p->days)
        for (int w : d.ways)
          if ((w >> 1) == eid) return true;
      return false;
    };

    const std::optional<SavedPlan> thaCarOn = plat::native::wait(planMultiDayZone(thaG, nullptr, nullptr, nullptr, thaReq));
    check(thaCarOn.has_value() && planHitsEdge(thaCarOn, parkEdge) && planHitsEdge(thaCarOn, pubSvcEdge),
          "car City 50 km covers both isolated THA5 parking stub and public service road by default");

    // Fast dead-end toggle ON -> OFF strips the stitched parking stub cleanly, and OFF -> ON restores it!
    if (thaCarOn) {
      PlannerSettings tCfg;
      tCfg.transport = "car";
      tCfg.splitMode = "kmPerDay";
      tCfg.targetKmPerDay = 8.0;
      const std::optional<SavedPlan> thaCarOff =
          plat::native::wait(togglePlanDeadEndsFast(*thaCarOn, false, thaG, nullptr, nullptr, nullptr, tCfg));
      check(thaCarOff.has_value() && !planHitsEdge(thaCarOff, parkEdge) && !planHitsEdge(thaCarOff, pubSvcEdge),
            "togglePlanDeadEndsFast (ON -> OFF) strips stitched parking stub and service dead-end");
      if (thaCarOff) {
        const std::optional<SavedPlan> thaCarBackOn =
            plat::native::wait(togglePlanDeadEndsFast(*thaCarOff, true, thaG, nullptr, nullptr, nullptr, tCfg));
        check(thaCarBackOn.has_value() && planHitsEdge(thaCarBackOn, parkEdge) && planHitsEdge(thaCarBackOn, pubSvcEdge),
              "togglePlanDeadEndsFast (OFF -> ON) restores stitched THA5 parking stub and service dead-end");
      }
    }

    // ebike mode also covers isolated THA5 parking stub by default
    MultiDayRequest thaBikeReq = thaReq;
    thaBikeReq.transport = "ebike";
    thaBikeReq.filters = defaultFiltersForTransport("ebike");
    const std::optional<SavedPlan> thaBikeOn = plat::native::wait(planMultiDayZone(thaG, nullptr, nullptr, nullptr, thaBikeReq));
    check(thaBikeOn.has_value() && planHitsEdge(thaBikeOn, parkEdge),
          "e-bike City 50 km covers isolated THA5 parking stub by default");

    // Disabling stitchDisconnectedStubs leaves isolated THA5 stub uncovered while still covering connected service street
    MultiDayRequest thaNoStitchReq = thaReq;
    thaNoStitchReq.filters.stitchDisconnectedStubs = false;
    const std::optional<SavedPlan> thaNoStitchPlan =
        plat::native::wait(planMultiDayZone(thaG, nullptr, nullptr, nullptr, thaNoStitchReq));
    check(thaNoStitchPlan.has_value() && !planHitsEdge(thaNoStitchPlan, parkEdge) && planHitsEdge(thaNoStitchPlan, pubSvcEdge),
          "disabling stitchDisconnectedStubs skips disconnected stub while covering connected service road");

    // Disabling includeParkingAisles excludes RG_ACCESS_ONLY parking bay while preserving public non-parking SERVICE road
    MultiDayRequest thaNoParkReq = thaReq;
    thaNoParkReq.filters.includeParkingAisles = false;
    const ZoneRoadStats stWithPark = analyzeZoneRoads(thaG, nullptr, nullptr, thaZone, carDef, "car");
    const ZoneRoadStats stNoPark = analyzeZoneRoads(thaG, nullptr, nullptr, thaZone, thaNoParkReq.filters, "car");
    check(stWithPark.totalM >= stNoPark.totalM + 55.0,
          "analyzeZoneRoads reflects configurable includeParkingAisles toggle (+60 m parking aisle)");
    const std::optional<SavedPlan> thaNoParkPlan =
        plat::native::wait(planMultiDayZone(thaG, nullptr, nullptr, nullptr, thaNoParkReq));
    check(thaNoParkPlan.has_value() && !planHitsEdge(thaNoParkPlan, parkEdge) && planHitsEdge(thaNoParkPlan, pubSvcEdge),
          "disabling includeParkingAisles excludes RG_ACCESS_ONLY parking bay but keeps public SERVICE street");

    // 12b: One-way calm cul-de-sac trap (allowOneWayDeadEndUturn ON vs OFF for ebike vs car)
    Town owTown = makeTown(thaOpt);
    RouteGraph owG = routeGraphOf(*owTown.lanes, true);
    std::vector<uint32_t> owIn;
    for (int w = 0; w < owG.n; ++w) {
      if (owG.len[static_cast<size_t>(w)] <= 0.0f) continue;
      if (std::hypot(owG.x1[static_cast<size_t>(w)] - 240.0f, owG.z1[static_cast<size_t>(w)] - 0.0f) < 6.0f) {
        owIn.push_back(static_cast<uint32_t>(w));
      }
    }
    const int owBaseWays = owG.n;
    const int owEdge = owBaseWays >> 1;
    const int owNewWays = owBaseWays + 2;
    owG.n = owNewWays;
    owG.len.resize(static_cast<size_t>(owNewWays), 0.f);
    owG.secs.resize(static_cast<size_t>(owNewWays), 0.f);
    owG.kind.resize(static_cast<size_t>(owNewWays), RG_URBAN);
    owG.cls.resize(static_cast<size_t>(owNewWays), SERVICE);
    owG.x0.resize(static_cast<size_t>(owNewWays), 0.f);
    owG.z0.resize(static_cast<size_t>(owNewWays), 0.f);
    owG.x1.resize(static_cast<size_t>(owNewWays), 0.f);
    owG.z1.resize(static_cast<size_t>(owNewWays), 0.f);
    if (!owG.no.empty()) owG.no.resize(static_cast<size_t>(owNewWays), 0);
    // One-way entry only: len[ow0] = 75, len[ow1] = 0!
    const size_t ow0 = static_cast<size_t>(owEdge * 2);
    owG.len[ow0] = 75.0f;
    owG.secs[ow0] = 15.0f;
    owG.cls[ow0] = static_cast<uint8_t>(SERVICE);
    owG.kind[ow0] = static_cast<uint8_t>(RG_MINOR | RG_URBAN);
    owG.x0[ow0] = 240.0f;
    owG.z0[ow0] = 0.0f;
    owG.x1[ow0] = 315.0f;
    owG.z1[ow0] = 0.0f;

    std::vector<std::vector<std::tuple<uint32_t, uint8_t, float>>> owAdj(static_cast<size_t>(owNewWays));
    for (int w = 0; w < owBaseWays; ++w) {
      for (uint32_t k = owG.first[static_cast<size_t>(w)]; k < owG.first[static_cast<size_t>(w + 1)]; ++k) {
        owAdj[static_cast<size_t>(w)].emplace_back(owG.to[k], owG.turn[k], owG.across[k]);
      }
    }
    for (uint32_t u : owIn) owAdj[u].emplace_back(static_cast<uint32_t>(ow0), TURN_STRAIGHT, 2.0f);
    owG.first.assign(static_cast<size_t>(owNewWays) + 1, 0);
    owG.to.clear();
    owG.turn.clear();
    owG.across.clear();
    for (int w = 0; w < owNewWays; ++w) {
      owG.first[static_cast<size_t>(w)] = static_cast<uint32_t>(owG.to.size());
      for (const auto& [tv, tk, ac] : owAdj[static_cast<size_t>(w)]) {
        owG.to.push_back(tv);
        owG.turn.push_back(tk);
        owG.across.push_back(ac);
      }
    }
    owG.first[static_cast<size_t>(owNewWays)] = static_cast<uint32_t>(owG.to.size());
    rebuildInLists(owG);

    const ZoneFilters bikeOwOn = defaultFiltersForTransport("ebike");
    ZoneFilters bikeOwOff = bikeOwOn;
    bikeOwOff.allowOneWayDeadEndUturn = false;
    const auto repOwBikeOn = preparePlannerGraph(owG, nullptr, nullptr, nullptr, thaZone, bikeOwOn, "ebike");
    const auto repOwBikeOff = preparePlannerGraph(owG, nullptr, nullptr, nullptr, thaZone, bikeOwOff, "ebike");
    const auto repOwCar = preparePlannerGraph(owG, nullptr, nullptr, nullptr, thaZone, defaultFiltersForTransport("car"), "car");
    check(repOwBikeOn.has_value() && repOwBikeOn->unlockedOneWayCount == 1,
          "preparePlannerGraph unlocks calm one-way dead-end trap for e-bike when allowOneWayDeadEndUturn=true");
    check(!repOwBikeOff.has_value() || repOwBikeOff->unlockedOneWayCount == 0,
          "disabling allowOneWayDeadEndUturn leaves one-way trap locked for e-bike");
    check(!repOwCar.has_value() || repOwCar->unlockedOneWayCount == 0,
          "one-way cul-de-sac turnaround unlock never applies to car mode");

    MultiDayRequest owReq = thaBikeReq;
    owReq.filters = bikeOwOn;
    const std::optional<SavedPlan> owPlanOn = plat::native::wait(planMultiDayZone(owG, nullptr, nullptr, nullptr, owReq));
    owReq.filters = bikeOwOff;
    const std::optional<SavedPlan> owPlanOff = plat::native::wait(planMultiDayZone(owG, nullptr, nullptr, nullptr, owReq));
    check(owPlanOn.has_value() && planHitsEdge(owPlanOn, owEdge),
          "e-bike planner covers one-way calm cul-de-sac trap when allowOneWayDeadEndUturn=true");
    check(owPlanOff.has_value() && !planHitsEdge(owPlanOff, owEdge),
          "e-bike planner skips one-way trap when allowOneWayDeadEndUturn=false");

    // 12c: finalSweep reachability budget fix — single far remaining edge 1320 m away from depot
    TownOptions farOpt;
    farOpt.cols = 12;
    farOpt.rows = 2;
    farOpt.block = 120.0;
    farOpt.pavement = 2.0;
    Town farTown = makeTown(farOpt);
    RouteGraph farG = routeGraphOf(*farTown.lanes, true);
    const size_t farEdges = static_cast<size_t>(farG.n >> 1);
    std::vector<uint8_t> farKnown(farEdges, 1);
    int farTargetEdge = -1;
    for (size_t e = 0; e < farEdges; ++e) {
      const size_t w0 = e * 2;
      if (farG.len[w0] <= 0.0f) continue;
      const double mx = 0.5 * (farG.x0[w0] + farG.x1[w0]);
      if (mx > 1310.0) {
        farKnown[e] = 0;
        farTargetEdge = static_cast<int>(e);
        break;
      }
    }
    PlanZone farZone;
    farZone.kind = "box";
    farZone.name = "LongCorridor";
    farZone.minX = -20.0;
    farZone.maxX = 1400.0;
    farZone.minZ = -20.0;
    farZone.maxZ = 160.0;
    MultiDayRequest farReq;
    farReq.title = "Far FinalSweep";
    farReq.transport = "ebike";
    farReq.zone = farZone;
    farReq.filters = defaultFiltersForTransport("ebike");
    farReq.filters.excludeAlreadyDriven = true;
    farReq.knownEdges = farKnown;
    farReq.start.x = 10.0;
    farReq.start.z = 0.0;
    farReq.roundTrip = true;
    farReq.splitMode = "kmPerDay";
    farReq.splitByKm = true;
    farReq.targetKmPerDay = 6.0;
    farReq.strategy = "strict";
    farReq.budgetPerDayMs = 180.0;
    const std::optional<SavedPlan> farPlan = plat::native::wait(planMultiDayZone(farG, nullptr, nullptr, nullptr, farReq));
    check(farTargetEdge >= 0 && farPlan.has_value() && planHitsEdge(farPlan, farTargetEdge),
          "finalSweep never shrinks target budget below actual road round-trip distance to far uncovered edge");

    // 12d: Strict multi-point markEdgesNearLine vs midpoint-only on a 20 m perpendicular parking stub
    RouteGraph ovG;
    ovG.n = 4;
    ovG.len = {120.f, 120.f, 20.f, 20.f};
    ovG.secs = {12.f, 12.f, 4.f, 4.f};
    ovG.kind = {RG_URBAN, RG_URBAN, RG_URBAN, RG_URBAN};
    ovG.cls = {RESIDENTIAL, RESIDENTIAL, SERVICE, SERVICE};
    ovG.x0 = {0.f, 120.f, 60.f, 60.f};
    ovG.z0 = {0.f, 0.f, 0.f, -20.f};
    ovG.x1 = {120.f, 0.f, 60.f, 60.f};
    ovG.z1 = {0.f, 0.f, -20.f, 0.f};
    std::vector<uint8_t> mLoose(2, 0), mStrict(2, 0);
    const std::vector<double> mainTrack = {0.0, 0.0, 120.0, 0.0};
    markEdgesNearLine(ovG, mainTrack, 14.0, mLoose, false);
    markEdgesNearLine(ovG, mainTrack, 14.0, mStrict, true);
    check(mLoose[0] == 1 && mLoose[1] == 1,
          "midpoint-only markEdgesNearLine (strictOverlap=false) marks nearby 20 m perpendicular stub");
    check(mStrict[0] == 1 && mStrict[1] == 0,
          "strictOverlap=true marks driven main road without falsely marking 20 m perpendicular parking stub");

    // 12e: ZoneFilters JSON persistence round-trip for all new configurable coverage fields
    PlannerSettings ps;
    ps.filters.includeService = true;
    ps.filters.includeParkingAisles = false;
    ps.filters.strictEdgeOverlapMatch = false;
    ps.filters.stitchDisconnectedStubs = false;
    ps.filters.disconnectedStitchRadiusM = 25.0;
    ps.filters.allowOneWayDeadEndUturn = false;
    savePlannerSettings(ps);
    const PlannerSettings loadedPs = loadPlannerSettings();
    check(loadedPs.filters.includeService && !loadedPs.filters.includeParkingAisles &&
              !loadedPs.filters.strictEdgeOverlapMatch && !loadedPs.filters.stitchDisconnectedStubs &&
              std::fabs(loadedPs.filters.disconnectedStitchRadiusM - 25.0) < 0.01 &&
              !loadedPs.filters.allowOneWayDeadEndUturn,
          "PlannerSettings JSON round-trips all 5 new configurable ZoneFilters fields accurately");
    plat::localStorage().removeItem(PLANNER_SETTINGS_KEY);

    // 12f: Multi-day dead-end uniqueness — neither the bridged THA5 parking stub nor a connected SERVICE
    //      cul-de-sac may be repeated across multiple routes (as a cheap bikeSafe U-turn pocket or accidental depot!).
    {
      RouteGraph mdG = thaG;
      // Make main horizontal roads 50 km/h (PRIMARY) so bikeSafe mode strongly penalizes arterial turnaround loops
      // — this used to tempt Days 2..N into dipping into already-covered THA5 cul-de-sacs to U-turn!
      for (int w = 0; w < baseWays; ++w) {
        const size_t wu = static_cast<size_t>(w);
        if (mdG.len[wu] <= 0.0f) continue;
        if (std::fabs(mdG.z0[wu] - mdG.z1[wu]) < 2.0f) {
          mdG.cls[wu] = static_cast<uint8_t>(PRIMARY);
          mdG.secs[wu] = std::max(1.0f, mdG.len[wu] / (50.0f / 3.6f));
        }
      }
      auto countDaysHitting = [](const SavedPlan& p, int eid) -> int {
        int hits = 0;
        for (const DayPlan& d : p.days) {
          for (int w : d.ways) {
            if ((w >> 1) == eid) {
              hits++;
              break;
            }
          }
        }
        return hits;
      };
      const int bridgeEdgeId = mdG.n >> 1;

      // Case 1: Start right on the main road near THA5
      MultiDayRequest mdReq;
      mdReq.title = "THA5 Multi-Day Uniqueness (Road Start)";
      mdReq.transport = "ebike";
      mdReq.zone = thaZone;
      mdReq.filters = defaultFiltersForTransport("ebike");
      mdReq.bikeSafety.enabled = true;
      mdReq.start.x = amx;
      mdReq.start.z = amz;
      mdReq.roundTrip = true;
      mdReq.splitMode = "kmPerDay";
      mdReq.splitByKm = true;
      mdReq.targetKmPerDay = 1.1;
      mdReq.strategy = "strict";
      mdReq.budgetPerDayMs = 180.0;
      const std::optional<SavedPlan> mdRoadPlan = plat::native::wait(planMultiDayZone(mdG, nullptr, nullptr, nullptr, mdReq));
      check(mdRoadPlan.has_value() && mdRoadPlan->days.size() >= 3,
            "multi-day e-bike THA5 plan produces >= 3 routes (got " +
                std::to_string(mdRoadPlan ? mdRoadPlan->days.size() : 0) + ")");
      if (mdRoadPlan) {
        const int parkDays = countDaysHitting(*mdRoadPlan, parkEdge);
        const int svcDays = countDaysHitting(*mdRoadPlan, pubSvcEdge);
        const int brDays = countDaysHitting(*mdRoadPlan, bridgeEdgeId);
        check(parkDays == 1,
              "isolated THA5 parking cul-de-sac is visited by exactly 1 route across multi-day batch (got " +
                  std::to_string(parkDays) + "/" + std::to_string(mdRoadPlan->days.size()) + ")");
        check(svcDays == 1,
              "connected SERVICE cul-de-sac is visited by exactly 1 route across multi-day batch (got " +
                  std::to_string(svcDays) + "/" + std::to_string(mdRoadPlan->days.size()) + ")");
        check(brDays == 1,
              "synthetic stub bridge to THA5 is traversed by exactly 1 route across multi-day batch (got " +
                  std::to_string(brDays) + "/" + std::to_string(mdRoadPlan->days.size()) + ")");
      }

      // Case 2: Start beside the house right next to the THA5 parking stub (closer to parkEdge than to the main road!)
      MultiDayRequest mdHouseReq = mdReq;
      mdHouseReq.title = "THA5 Multi-Day Uniqueness (House Start)";
      mdHouseReq.start.x = amx - 10.0;
      mdHouseReq.start.z = amz - 22.0;  // 10 m from parkEdge, 22 m from main road!
      const std::optional<SavedPlan> mdHousePlan = plat::native::wait(planMultiDayZone(mdG, nullptr, nullptr, nullptr, mdHouseReq));
      check(mdHousePlan.has_value() && mdHousePlan->days.size() >= 3,
            "house-beside-THA5 multi-day e-bike plan produces >= 3 routes (got " +
                std::to_string(mdHousePlan ? mdHousePlan->days.size() : 0) + ")");
      if (mdHousePlan) {
        const int parkDays = countDaysHitting(*mdHousePlan, parkEdge);
        const int svcDays = countDaysHitting(*mdHousePlan, pubSvcEdge);
        check(parkDays == 1,
              "house-beside-THA5 start snaps depot to main road so THA5 parking cul-de-sac is visited by exactly 1 route (got " +
                  std::to_string(parkDays) + "/" + std::to_string(mdHousePlan->days.size()) + ")");
        check(svcDays == 1,
              "house-beside-THA5 start keeps connected SERVICE cul-de-sac unique across multi-day batch (got " +
                  std::to_string(svcDays) + "/" + std::to_string(mdHousePlan->days.size()) + ")");
      }
    }

    // 12g: 3.3.1 Motor-restricted bike-legal corridors (ZOB Maximilian-Kolbe-Strasse, EAM open parking, THS service)
    //      + explicit NO_BICYCLE exclusion + 1-tap AvoidRoad blacklisting + OSM footpath stitching onto ZOB/THS.
    {
      RouteGraph zg;
      // 4 edges forming a loop/hub around (0, 0):
      // e0: main public street (0,0)-(100,0) [RESIDENTIAL, public]
      // e1: ZOB main road (100,0)-(200,0) [RESIDENTIAL, RG_NO_ENTRY, no=0 (motor_vehicle=no, psv=yes, bicycle=yes)]
      // e2: EAM/THS service spine (200,0)-(200,80) [SERVICE, RG_NO_ENTRY | RG_ACCESS_ONLY, no=0]
      // e3: return street (200,80)-(0,80)-(0,0) split into e3 (200,80)-(0,80) and e4 (0,80)-(0,0) [RESIDENTIAL, public]
      // e5: genuinely bike- and bus-banned private road (100,0)-(100,-70) [SERVICE, RG_NO_ENTRY, no=NO_BICYCLE|NO_BUS]
      const std::array<std::array<float, 4>, 6> segs = {{
          {0.0f, 0.0f, 100.0f, 0.0f},
          {100.0f, 0.0f, 200.0f, 0.0f},
          {200.0f, 0.0f, 200.0f, 80.0f},
          {200.0f, 80.0f, 0.0f, 80.0f},
          {0.0f, 80.0f, 0.0f, 0.0f},
          {100.0f, 0.0f, 100.0f, -70.0f},
      }};
      const std::array<uint8_t, 6> clss = {RESIDENTIAL, RESIDENTIAL, SERVICE, RESIDENTIAL, RESIDENTIAL, SERVICE};
      const std::array<uint8_t, 6> kinds = {
          RG_URBAN,
          static_cast<uint8_t>(RG_URBAN | RG_NO_ENTRY),
          static_cast<uint8_t>(RG_URBAN | RG_MINOR | RG_NO_ENTRY | RG_ACCESS_ONLY),
          RG_URBAN,
          RG_URBAN,
          static_cast<uint8_t>(RG_URBAN | RG_MINOR | RG_NO_ENTRY),
      };
      const std::array<uint8_t, 6> nos = {0, 0, 0, 0, 0, static_cast<uint8_t>(NO_BICYCLE | NO_BUS)};
      zg.n = 12;
      zg.len.resize(12);
      zg.secs.resize(12);
      zg.cls.resize(12);
      zg.kind.resize(12);
      zg.no.resize(12);
      zg.x0.resize(12);
      zg.z0.resize(12);
      zg.x1.resize(12);
      zg.z1.resize(12);
      for (size_t e = 0; e < 6; ++e) {
        const float l = std::hypot(segs[e][2] - segs[e][0], segs[e][3] - segs[e][1]);
        for (int d = 0; d < 2; ++d) {
          const size_t w = e * 2 + static_cast<size_t>(d);
          zg.len[w] = l;
          zg.secs[w] = l / 5.0f;
          zg.cls[w] = clss[e];
          zg.kind[w] = kinds[e];
          zg.no[w] = nos[e];
          zg.x0[w] = d == 0 ? segs[e][0] : segs[e][2];
          zg.z0[w] = d == 0 ? segs[e][1] : segs[e][3];
          zg.x1[w] = d == 0 ? segs[e][2] : segs[e][0];
          zg.z1[w] = d == 0 ? segs[e][3] : segs[e][1];
        }
      }
      // Build full endpoint-matched adjacency (no U-turns except via dead-end analysis)
      std::vector<std::vector<uint32_t>> adj(12);
      for (size_t u = 0; u < 12; ++u) {
        for (size_t v = 0; v < 12; ++v) {
          if ((u >> 1) == (v >> 1)) continue;
          if (std::hypot(zg.x1[u] - zg.x0[v], zg.z1[u] - zg.z0[v]) < 1.0f) {
            adj[u].push_back(static_cast<uint32_t>(v));
          }
        }
      }
      zg.first.assign(13, 0);
      for (size_t u = 0; u < 12; ++u) {
        zg.first[u] = static_cast<uint32_t>(zg.to.size());
        for (uint32_t v : adj[u]) {
          zg.to.push_back(v);
          zg.turn.push_back(TURN_STRAIGHT);
          zg.across.push_back(1.0f);
        }
      }
      zg.first[12] = static_cast<uint32_t>(zg.to.size());
      zg.firstIn.assign(13, 0);
      for (uint32_t v : zg.to) zg.firstIn[v + 1]++;
      for (size_t i = 0; i < 12; ++i) zg.firstIn[i + 1] += zg.firstIn[i];
      zg.from.assign(zg.to.size(), 0);
      zg.inTurn.assign(zg.to.size(), 0);
      std::vector<uint32_t> fill(zg.firstIn.begin(), zg.firstIn.begin() + 12);
      for (size_t u = 0; u < 12; ++u) {
        for (uint32_t k = zg.first[u]; k < zg.first[u + 1]; ++k) {
          const uint32_t at = fill[zg.to[k]]++;
          zg.from[at] = static_cast<uint32_t>(u);
          zg.inTurn[at] = k;
        }
      }

      PlanZone zZone;
      zZone.kind = "box";
      zZone.minX = -20.0;
      zZone.maxX = 240.0;
      zZone.minZ = -90.0;
      zZone.maxZ = 110.0;

      const ZoneFilters bikeF = defaultFiltersForTransport("ebike");
      const ZoneRoadStats bikeSt = analyzeZoneRoads(zg, nullptr, nullptr, zZone, bikeF, "ebike");
      const ZoneRoadStats carSt = analyzeZoneRoads(zg, nullptr, nullptr, zZone, defaultFiltersForTransport("car"), "car");
      const ZoneRoadStats busSt = analyzeZoneRoads(zg, nullptr, nullptr, zZone, defaultFiltersForTransport("bus"), "bus");
      ZoneFilters bikeStrictF = bikeF;
      bikeStrictF.includeMotorRestrictedForBike = false;
      const ZoneRoadStats bikeStrictSt = analyzeZoneRoads(zg, nullptr, nullptr, zZone, bikeStrictF, "ebike");

      check(bikeF.includeMotorRestrictedForBike, "3.3.1 default e-bike filters enable includeMotorRestrictedForBike");
      check(bikeSt.eligibleEdges == 5, "3.3.1 e-bike covers ZOB + EAM/THS RG_NO_ENTRY roads while excluding NO_BICYCLE (got " +
                                           std::to_string(bikeSt.eligibleEdges) + ")");
      check(carSt.eligibleEdges == 3, "3.3.1 car strictly excludes all RG_NO_ENTRY corridors (got " +
                                          std::to_string(carSt.eligibleEdges) + ")");
      check(busSt.eligibleEdges == 5, "3.3.1 bus covers ZOB/PSV corridors (got " + std::to_string(busSt.eligibleEdges) + ")");
      check(bikeStrictSt.eligibleEdges == 3, "3.3.1 disabling includeMotorRestrictedForBike excludes RG_NO_ENTRY for e-bike (got " +
                                                 std::to_string(bikeStrictSt.eligibleEdges) + ")");

      // Plan e-bike tour: must traverse ZOB (e1) and EAM/THS (e2), never e5 (NO_BICYCLE)!
      MultiDayRequest zReq;
      zReq.zone = zZone;
      zReq.start.x = 10.0;
      zReq.start.z = 0.0;
      zReq.transport = "ebike";
      zReq.filters = bikeF;
      zReq.numDays = 1;
      zReq.roundTrip = true;
      const std::optional<SavedPlan> zPlan = plat::native::wait(planMultiDayZone(zg, nullptr, nullptr, nullptr, zReq));
      bool hitZob = false, hitEam = false, hitBanned = false;
      if (zPlan && !zPlan->days.empty()) {
        for (int w : zPlan->days[0].ways) {
          const int e = w >> 1;
          if (e == 1) hitZob = true;
          if (e == 2) hitEam = true;
          if (e == 5) hitBanned = true;
        }
      }
      check(hitZob && hitEam && !hitBanned,
            "3.3.1 e-bike multi-day plan rides cleanly through ZOB + EAM/THS and skips NO_BICYCLE road");

      // User clicks "Can't pass here" on EAM/THS edge (e2) -> planner strictly excludes it!
      AvoidRoad blockedEam;
      blockedEam.edgeId = 2;
      blockedEam.name = "Blocked Yard";
      blockedEam.x = 200.0;
      blockedEam.z = 40.0;
      blockedEam.x0 = 200.0;
      blockedEam.z0 = 0.0;
      blockedEam.x1 = 200.0;
      blockedEam.z1 = 80.0;
      blockedEam.entireStreet = false;
      zReq.avoidRoads.push_back(blockedEam);
      const std::optional<SavedPlan> zPlanBlocked = plat::native::wait(planMultiDayZone(zg, nullptr, nullptr, nullptr, zReq));
      bool hitBlockedEam = false;
      if (zPlanBlocked) {
        for (const DayPlan& dp : zPlanBlocked->days) {
          for (int w : dp.ways) {
            if ((w >> 1) == 2) hitBlockedEam = true;
          }
        }
      }
      check(zPlanBlocked.has_value() && !zPlanBlocked->days.empty() && !hitBlockedEam,
            "3.3.1 AvoidRoad ('Can't pass here') excludes blocked road from zone planning and routing");

      // OSM footpath joining ZOB (RG_NO_ENTRY, no=0) must stitch cleanly!
      OsmPathNetwork zOsm;
      zOsm.version = 1;
      zOsm.minX = -20.0;
      zOsm.maxX = 240.0;
      zOsm.minZ = -90.0;
      zOsm.maxZ = 110.0;
      OsmPathWay fp;
      fp.osmId = 99331;
      fp.kind = "footway";
      fp.name = "ZOB Link";
      fp.bikeDesignated = true;
      fp.pts = {150.0f, 0.0f, 150.0f, -45.0f};
      fp.minX = 148.0f;
      fp.maxX = 152.0f;
      fp.minZ = -45.0f;
      fp.maxZ = 0.0f;
      zOsm.ways.push_back(fp);
      const OsmAugmentedGraph zAug = augmentRouteGraphWithOsmPaths(zg, zOsm);
      check(zAug.graph.n > zg.n, "3.3.1 OSM footpath stitches onto motor-restricted ZOB/THS road (no=0)");

      // Persistence round-trip for includeMotorRestrictedForBike
      PlannerSettings ps331;
      ps331.filters.includeMotorRestrictedForBike = false;
      savePlannerSettings(ps331);
      const PlannerSettings loaded331 = loadPlannerSettings();
      check(!loaded331.filters.includeMotorRestrictedForBike,
            "3.3.1 PlannerSettings persists includeMotorRestrictedForBike");
    }

    // 12h: 3.3.3 Complete reachable road coverage under Strict + bikeSafety (issue #16):
    //      - Covers 100% of reachable uncovered grid streets, 50 km/h TERTIARY links, side-branch behind an
    //        already-known dead-end trunk, and a 2-hop chained one-way SERVICE parking pocket.
    //      - Tight 7 m polyline match radius avoids falsely marking parallel streets 10 m away as already driven.
    {
      TownOptions covOpt;
      covOpt.cols = 4;
      covOpt.rows = 4;
      covOpt.block = 100.0;
      covOpt.pavement = 2.0;
      Town covTown = makeTown(covOpt);
      RouteGraph covG = routeGraphOf(*covTown.lanes, true);

      const int covBaseWays = covG.n;
      for (int w = 0; w < covBaseWays; ++w) {
        const size_t wu = static_cast<size_t>(w);
        if (covG.len[wu] <= 0.0f) continue;
        if (std::fabs(covG.z0[wu] - covG.z1[wu]) < 2.0f &&
            (std::fabs(covG.z0[wu] - 100.0f) < 6.0f || std::fabs(covG.z0[wu] - 200.0f) < 6.0f)) {
          covG.cls[wu] = static_cast<uint8_t>(TERTIARY);
          covG.secs[wu] = std::max(1.0f, covG.len[wu] / (50.0f / 3.6f));
        }
      }

      std::vector<uint32_t> jEastIn, jEastOut, jWestIn;
      for (int w = 0; w < covBaseWays; ++w) {
        const size_t wu = static_cast<size_t>(w);
        if (covG.len[wu] <= 0.0f) continue;
        if (std::hypot(covG.x1[wu] - 300.0f, covG.z1[wu] - 0.0f) < 7.0f) jEastIn.push_back(static_cast<uint32_t>(w));
        if (std::hypot(covG.x0[wu] - 300.0f, covG.z0[wu] - 0.0f) < 7.0f) jEastOut.push_back(static_cast<uint32_t>(w));
        if (std::hypot(covG.x1[wu] - 0.0f, covG.z1[wu] - 300.0f) < 7.0f) jWestIn.push_back(static_cast<uint32_t>(w));
      }

      // Append 6 extra edges:
      // 0: trunkE (300,0)<->(360,0) [RESIDENTIAL, 2-way, pre-marked known]
      // 1: branchAE (360,0)<->(410,-40) [RESIDENTIAL, 2-way, pre-marked known]
      // 2: branchBE (360,0)<->(410,40) [RESIDENTIAL, 2-way, UNCOVERED child behind known trunk!]
      // 3: chainOw1E (0,300)->(-50,300) [SERVICE, 1-way only]
      // 4: chainOw2E (-50,300)->(-100,300) [SERVICE, 1-way only]
      // 5: trapped2WayE (-100,300)<->(-100,350) [SERVICE, 2-way pocket trapped behind 2 one-way hops]
      const int trunkE = covBaseWays >> 1;
      const int branchAE = trunkE + 1;
      const int branchBE = trunkE + 2;
      const int chainOw1E = trunkE + 3;
      const int chainOw2E = trunkE + 4;
      const int trapped2WayE = trunkE + 5;
      const int covNewWays = covBaseWays + 12;

      covG.n = covNewWays;
      covG.len.resize(static_cast<size_t>(covNewWays), 0.f);
      covG.secs.resize(static_cast<size_t>(covNewWays), 0.f);
      covG.kind.resize(static_cast<size_t>(covNewWays), RG_URBAN);
      covG.cls.resize(static_cast<size_t>(covNewWays), RESIDENTIAL);
      covG.x0.resize(static_cast<size_t>(covNewWays), 0.f);
      covG.z0.resize(static_cast<size_t>(covNewWays), 0.f);
      covG.x1.resize(static_cast<size_t>(covNewWays), 0.f);
      covG.z1.resize(static_cast<size_t>(covNewWays), 0.f);
      if (!covG.no.empty()) covG.no.resize(static_cast<size_t>(covNewWays), 0);

      auto setEdge = [&](int eid, float ax, float az, float bx, float bz, uint8_t cls, uint8_t kind, bool twoWay) {
        const float l = std::hypot(bx - ax, bz - az);
        const size_t w0 = static_cast<size_t>(eid * 2);
        const size_t w1 = w0 + 1;
        covG.len[w0] = l;
        covG.secs[w0] = l / 5.0f;
        covG.cls[w0] = cls;
        covG.kind[w0] = kind;
        covG.x0[w0] = ax;
        covG.z0[w0] = az;
        covG.x1[w0] = bx;
        covG.z1[w0] = bz;
        if (twoWay) {
          covG.len[w1] = l;
          covG.secs[w1] = l / 5.0f;
          covG.cls[w1] = cls;
          covG.kind[w1] = kind;
          covG.x0[w1] = bx;
          covG.z0[w1] = bz;
          covG.x1[w1] = ax;
          covG.z1[w1] = az;
        }
      };
      setEdge(trunkE, 300.f, 0.f, 360.f, 0.f, RESIDENTIAL, RG_URBAN, true);
      setEdge(branchAE, 360.f, 0.f, 410.f, -40.f, RESIDENTIAL, RG_URBAN, true);
      setEdge(branchBE, 360.f, 0.f, 410.f, 40.f, RESIDENTIAL, RG_URBAN, true);
      setEdge(chainOw1E, 0.f, 300.f, -50.f, 300.f, SERVICE, static_cast<uint8_t>(RG_MINOR | RG_URBAN), false);
      setEdge(chainOw2E, -50.f, 300.f, -100.f, 300.f, SERVICE, static_cast<uint8_t>(RG_MINOR | RG_URBAN), false);
      setEdge(trapped2WayE, -100.f, 300.f, -100.f, 350.f, SERVICE, static_cast<uint8_t>(RG_MINOR | RG_URBAN), true);

      std::vector<std::vector<std::tuple<uint32_t, uint8_t, float>>> covAdj(static_cast<size_t>(covNewWays));
      for (int w = 0; w < covBaseWays; ++w) {
        for (uint32_t k = covG.first[static_cast<size_t>(w)]; k < covG.first[static_cast<size_t>(w + 1)]; ++k) {
          covAdj[static_cast<size_t>(w)].emplace_back(covG.to[k], covG.turn[k], covG.across[k]);
        }
      }
      const uint32_t tw0 = static_cast<uint32_t>(trunkE * 2), tw1 = tw0 + 1;
      const uint32_t baw0 = static_cast<uint32_t>(branchAE * 2), baw1 = baw0 + 1;
      const uint32_t bbw0 = static_cast<uint32_t>(branchBE * 2), bbw1 = bbw0 + 1;
      const uint32_t c1w0 = static_cast<uint32_t>(chainOw1E * 2);
      const uint32_t c2w0 = static_cast<uint32_t>(chainOw2E * 2);
      const uint32_t trw0 = static_cast<uint32_t>(trapped2WayE * 2);
      for (uint32_t u : jEastIn) covAdj[u].emplace_back(tw0, TURN_STRAIGHT, 2.0f);
      for (uint32_t v : jEastOut) covAdj[tw1].emplace_back(v, TURN_STRAIGHT, 2.0f);
      covAdj[tw0].emplace_back(baw0, TURN_LEFT, 2.0f);
      covAdj[tw0].emplace_back(bbw0, TURN_RIGHT, 2.0f);
      covAdj[baw1].emplace_back(bbw0, TURN_STRAIGHT, 2.0f);
      covAdj[baw1].emplace_back(tw1, TURN_RIGHT, 2.0f);
      covAdj[bbw1].emplace_back(baw0, TURN_STRAIGHT, 2.0f);
      covAdj[bbw1].emplace_back(tw1, TURN_LEFT, 2.0f);
      for (uint32_t u : jWestIn) covAdj[u].emplace_back(c1w0, TURN_STRAIGHT, 2.0f);
      covAdj[c1w0].emplace_back(c2w0, TURN_STRAIGHT, 2.0f);
      covAdj[c2w0].emplace_back(trw0, TURN_RIGHT, 2.0f);

      covG.first.assign(static_cast<size_t>(covNewWays) + 1, 0);
      covG.to.clear();
      covG.turn.clear();
      covG.across.clear();
      for (int w = 0; w < covNewWays; ++w) {
        covG.first[static_cast<size_t>(w)] = static_cast<uint32_t>(covG.to.size());
        for (const auto& [tv, tk, ac] : covAdj[static_cast<size_t>(w)]) {
          covG.to.push_back(tv);
          covG.turn.push_back(tk);
          covG.across.push_back(ac);
        }
      }
      covG.first[static_cast<size_t>(covNewWays)] = static_cast<uint32_t>(covG.to.size());
      rebuildInLists(covG);

      PlanZone covZone;
      covZone.kind = "box";
      covZone.name = "Issue16CoverageTown";
      covZone.minX = -120.0;
      covZone.maxX = 440.0;
      covZone.minZ = -60.0;
      covZone.maxZ = 380.0;

      const ZoneFilters covFilters = defaultFiltersForTransport("ebike");
      const auto repCov = preparePlannerGraph(covG, nullptr, nullptr, nullptr, covZone, covFilters, "ebike");
      check(repCov.has_value() && repCov->unlockedOneWayCount == 2,
            "3.3.3 preparePlannerGraph unlocks 2-hop chained one-way SERVICE entry into trapped parking pocket");

      std::vector<uint8_t> covKnown(static_cast<size_t>(covNewWays >> 1), 0);
      covKnown[static_cast<size_t>(trunkE)] = 1;
      covKnown[static_cast<size_t>(branchAE)] = 1;

      MultiDayRequest covReq;
      covReq.title = "Issue16 Full Coverage";
      covReq.transport = "ebike";
      covReq.zone = covZone;
      covReq.filters = covFilters;
      covReq.filters.excludeAlreadyDriven = true;
      covReq.knownEdges = covKnown;
      covReq.bikeSafety.enabled = true;
      covReq.start.x = 50.0;
      covReq.start.z = 0.0;
      covReq.roundTrip = true;
      covReq.splitMode = "kmPerDay";
      covReq.splitByKm = true;
      covReq.targetKmPerDay = 1.6;
      covReq.strategy = "strict";
      covReq.budgetPerDayMs = 180.0;

      const std::optional<SavedPlan> covPlan = plat::native::wait(planMultiDayZone(covG, nullptr, nullptr, nullptr, covReq));
      check(covPlan.has_value() && !covPlan->days.empty(),
            "3.3.3 Strict + bikeSafety multi-day planner succeeds on town with TERTIARY roads, partial dead-end tree & chained one-way pocket");
      if (covPlan) {
        const size_t totalOrigE = static_cast<size_t>(covNewWays >> 1);
        std::vector<uint8_t> hitE(totalOrigE, 0);
        const RouteGraph& valG = repCov ? repCov->aug.graph : covG;
        bool allTransitionsValid = true;
        for (const DayPlan& dp : covPlan->days) {
          for (size_t i = 0; i < dp.ways.size(); ++i) {
            const int w = dp.ways[i];
            if (w >= 0 && static_cast<size_t>(w >> 1) < totalOrigE) hitE[static_cast<size_t>(w >> 1)] = 1;
            if (i > 0) {
              const size_t u = static_cast<size_t>(dp.ways[i - 1]);
              const size_t v = static_cast<size_t>(w);
              bool okStep = (v == (u ^ 1));
              if (!okStep && u < static_cast<size_t>(valG.n)) {
                for (uint32_t k = valG.first[u]; k < valG.first[u + 1]; ++k) {
                  if (valG.to[k] == v) {
                    okStep = true;
                    break;
                  }
                }
              }
              if (!okStep) allTransitionsValid = false;
            }
          }
        }
        int missedUncovered = 0;
        for (size_t e = 0; e < totalOrigE; ++e) {
          if (covKnown[e]) continue;
          if (!hitE[e]) missedUncovered++;
        }
        check(allTransitionsValid,
              "3.3.3 every way transition across spliced and mop-up multi-day routes is strictly turn-valid");
        check(hitE[static_cast<size_t>(branchBE)] == 1,
              "3.3.3 planner enters already-known dead-end trunk to cover uncovered side-branch");
        check(hitE[static_cast<size_t>(chainOw1E)] == 1 && hitE[static_cast<size_t>(chainOw2E)] == 1 &&
                  hitE[static_cast<size_t>(trapped2WayE)] == 1,
              "3.3.3 planner covers 2-hop chained one-way SERVICE entry and trapped 2-way parking pocket");
        check(missedUncovered == 0,
              "3.3.3 Strict + bikeSafety City 50 km covers 100% of reachable uncovered streets (missed=" +
                  std::to_string(missedUncovered) + ")");
      }

      // Parallel carriageway / cycleway 10 m apart must NOT cross-contaminate known mask at 7 m polyline radius
      RouteGraph parG;
      parG.n = 4;
      parG.len = {120.f, 120.f, 120.f, 120.f};
      parG.secs = {12.f, 12.f, 12.f, 12.f};
      parG.kind = {RG_URBAN, RG_URBAN, RG_URBAN, RG_URBAN};
      parG.cls = {TERTIARY, TERTIARY, TERTIARY, TERTIARY};
      parG.x0 = {0.f, 120.f, 0.f, 120.f};
      parG.z0 = {0.f, 0.f, 10.f, 10.f};
      parG.x1 = {120.f, 0.f, 120.f, 0.f};
      parG.z1 = {0.f, 0.f, 10.f, 10.f};
      std::vector<uint8_t> parOld(2, 0), parTight(2, 0);
      const std::vector<double> drivenLane = {0.0, 0.0, 120.0, 0.0};
      markEdgesNearLine(parG, drivenLane, 14.0, parOld, true);
      markEdgesNearLine(parG, drivenLane, 7.0, parTight, true);
      check(parOld[0] == 1 && parOld[1] == 1,
            "legacy 14 m match radius falsely marks parallel carriageway 10 m away as already driven");
      check(parTight[0] == 1 && parTight[1] == 0,
            "3.3.3 tight 7 m match radius marks only the driven road and leaves parallel street 10 m away uncovered");
    }
  }

  std::printf("  3.3.4 repeat policy presets + overlap statistics\n");
  {
    // Presets resolve to objective parameters; custom values are clamped
    ZoneFilters pf;
    const RepeatTune tMin = resolveRepeatTune(pf);
    check(tMin.weight == 1.0 && tMin.freeShare == 0.0, "3.3.4 default repeat policy is the classic 'minimize' (weight 1, no free share)");
    pf.repeatMode = "balanced";
    const RepeatTune tBal = resolveRepeatTune(pf);
    pf.repeatMode = "tolerant";
    const RepeatTune tTol = resolveRepeatTune(pf);
    check(tTol.weight < tBal.weight && tBal.weight < tMin.weight && tTol.freeShare > tBal.freeShare,
          "3.3.4 presets get progressively more tolerant of repeats: minimize > balanced > tolerant");
    pf.repeatMode = "custom";
    pf.repeatWeight = 9.0;
    pf.repeatFreeShare = -1.0;
    const RepeatTune tCus = resolveRepeatTune(pf);
    check(tCus.weight == 4.0 && tCus.freeShare == 0.0, "3.3.4 custom repeat policy values are clamped (weight 0..4, free share 0..0.6)");

    // The policy reaches the tour options and survives the planner settings roundtrip
    ZoneFilters cf = defaultFiltersForTransport("bicycle");
    cf.repeatMode = "custom";
    cf.repeatWeight = 0.5;
    cf.repeatFreeShare = 0.2;
    const TourOptions to = buildTransportTourOptions(g, world, cf, "bicycle", BikeSafetyConfig{}, "strict");
    check(std::fabs(to.repeatWeight - 0.5) < 1e-9 && std::fabs(to.repeatFreeShare - 0.2) < 1e-9,
          "3.3.4 repeat policy is handed to the tour options");
    PlannerSettings ps = loadPlannerSettings();
    ps.filters = cf;
    savePlannerSettings(ps);
    const PlannerSettings back = loadPlannerSettings();
    check(back.filters.repeatMode == "custom" && std::fabs(back.filters.repeatWeight - 0.5) < 1e-9 &&
              std::fabs(back.filters.repeatFreeShare - 0.2) < 1e-9,
          "3.3.4 repeat policy roundtrips through the planner settings");

    // Overlap statistics on a hand-built graph: 3 edges of 100 m (ways 0/1, 2/3, 4/5); edge 2 lies 1 km away
    RouteGraph sg;
    sg.n = 6;
    sg.len = {100.f, 100.f, 100.f, 100.f, 100.f, 100.f};
    sg.x0 = {0.f, 100.f, 100.f, 200.f, 1000.f, 1100.f};
    sg.z0 = {0.f, 0.f, 0.f, 0.f, 0.f, 0.f};
    sg.x1 = {100.f, 0.f, 200.f, 100.f, 1100.f, 1000.f};
    sg.z1 = {0.f, 0.f, 0.f, 0.f, 0.f, 0.f};
    SavedPlan sp;
    sp.days.resize(4);
    sp.days[0].ways = {0, 2};
    sp.days[1].ways = {0, 2};
    sp.days[2].ways = {0, 4};
    sp.days[3].ways = {4, 5};
    const PlanOverlapStats os = computePlanOverlapStats(sp, sg);
    check(os.routeCount == 4 && std::fabs(os.totalM - 800.0) < 1e-6 && std::fabs(os.uniqueM - 300.0) < 1e-6 &&
              std::fabs(os.repeatM - 500.0) < 1e-6,
          "3.3.4 overlap stats: total / distinct / repeated metres");
    check(std::fabs(os.repeatShare - 500.0 / 800.0) < 1e-9 && os.maxPasses == 3, "3.3.4 overlap stats: repeat share and max passes");
    check(os.metresByPasses.size() == 6 && std::fabs(os.metresByPasses[0]) < 1e-9 && std::fabs(os.metresByPasses[1] - 100.0) < 1e-6 &&
              std::fabs(os.metresByPasses[2] - 200.0) < 1e-6,
          "3.3.4 overlap stats: km by number of passes (none once, 100 m twice, 200 m three times)");
    check(os.perRouteRepeatM.size() == 4 && std::fabs(os.perRouteRepeatM[0]) < 1e-9 && std::fabs(os.perRouteRepeatM[1] - 200.0) < 1e-6 &&
              std::fabs(os.perRouteRepeatM[2] - 100.0) < 1e-6 && std::fabs(os.perRouteRepeatM[3] - 200.0) < 1e-6,
          "3.3.4 overlap stats: repeated metres of each route");
    check(os.hotspots.size() == 2 && os.hotspots[0].edgeId == 0 && os.hotspots[0].routes == 3 && os.hotspots[1].edgeId == 2 &&
              os.hotspots[1].routes == 2,
          "3.3.4 overlap stats: busiest place first (edges within 150 m merged), then the second place");
    check(os.hotspots.size() == 2 && os.hotspots[0].routeIdx == std::vector<int>({0, 1, 2}), "3.3.4 overlap stats: hotspot lists its routes");
    const PlanOverlapStats os2 = computePlanOverlapStats(sp, sg, 2, 0);
    check(os2.metresByPasses.size() == 2 && std::fabs(os2.metresByPasses[1] - 300.0) < 1e-6 && os2.hotspots.empty(),
          "3.3.4 overlap stats: last bucket is 'that many or more', zero hotspots on request");

    // A real planned campaign: stats are consistent with the routes (and tolerant mode still plans every day)
    MultiDayRequest rq;
    rq.title = "Overlap stats";
    rq.transport = "bicycle";
    rq.zone.kind = "box";
    rq.zone.minX = -20.0;
    rq.zone.maxX = 500.0;
    rq.zone.minZ = -20.0;
    rq.zone.maxZ = 500.0;
    rq.filters = defaultFiltersForTransport("bicycle");
    rq.filters.repeatMode = "tolerant";
    rq.bikeSafety.enabled = true;
    rq.start.x = 0.0;
    rq.start.z = 0.0;
    rq.numDays = 3;
    rq.budgetPerDayMs = 120.0;
    const std::optional<SavedPlan> rp = plat::native::wait(planMultiDayZone(g, world, nullptr, nullptr, rq));
    check(rp.has_value() && rp->days.size() == 3, "3.3.4 tolerant repeat policy still plans a full multi-day campaign");
    if (rp) {
      const PlanOverlapStats rs = computePlanOverlapStats(*rp, g);
      double bucketSum = 0.0;
      for (double m : rs.metresByPasses) bucketSum += m;
      check(rs.totalM > 500.0 && rs.uniqueM > 0.0 && rs.uniqueM <= rs.totalM + 1e-6 && std::fabs(bucketSum - rs.uniqueM) < 1e-3,
            "3.3.4 overlap stats of a planned campaign are self-consistent (buckets add up to the distinct road)");
    }
  }

  std::printf("  3.3.5 main-streets-first ride style\n");
  {
    ZoneFilters mf = defaultFiltersForTransport("car");
    const TourOptions optMain = buildTransportTourOptions(g, world, mf, "car", BikeSafetyConfig{}, "strict", nullptr, nullptr, 28.0, 0.0,
                                                          "mainFirst", "any", nullptr, nullptr, 1.0, nullptr);
    const TourOptions optMainLate = buildTransportTourOptions(g, world, mf, "car", BikeSafetyConfig{}, "strict", nullptr, nullptr, 28.0, 0.0,
                                                              "mainFirst", "any", nullptr, nullptr, 0.0, nullptr);
    const int sideEdge = syn.town.street(0, 0, 1, 0);
    check(syn.arterialEdge >= 0 && sideEdge >= 0 && sideEdge != syn.arterialEdge, "3.3.5 test grid has an arterial and a side street");
    if (optMain.like && optMainLate.like && syn.arterialEdge >= 0 && sideEdge >= 0) {
      check(optMain.like(syn.arterialEdge) > 2.0 * optMain.like(sideEdge),
            "3.3.5 main-streets-first: early routes value the arterial far above a side street");
      check(std::fabs(optMainLate.like(syn.arterialEdge) - optMainLate.like(sideEdge)) < 1e-6,
            "3.3.5 main-streets-first: with zero strength (last route) arterial and side street are equal");
    } else {
      check(false, "3.3.5 main-streets-first options expose an edge preference");
    }
    MultiDayRequest mq;
    mq.title = "Main first";
    mq.transport = "car";
    mq.zone.kind = "box";
    mq.zone.minX = -20.0;
    mq.zone.maxX = 500.0;
    mq.zone.minZ = -20.0;
    mq.zone.maxZ = 500.0;
    mq.filters = defaultFiltersForTransport("car");
    mq.rideProfile = "mainFirst";
    mq.start.x = 0.0;
    mq.start.z = 0.0;
    mq.numDays = 3;
    mq.budgetPerDayMs = 120.0;
    const std::optional<SavedPlan> mp = plat::native::wait(planMultiDayZone(g, world, nullptr, nullptr, mq));
    check(mp.has_value() && mp->days.size() == 3, "3.3.5 main-streets-first still plans a full multi-day campaign");
    // main streets last: the strength grows towards the last route; the pavement option eases the carriageway risk of a main street
    ZoneFilters sw = defaultFiltersForTransport("bicycle");
    BikeSafetyConfig swSafe;
    swSafe.enabled = true;
    const TourOptions swOff = buildTransportTourOptions(g, world, sw, "bicycle", swSafe, "strict");
    sw.mainViaSidewalk = true;
    const TourOptions swOn = buildTransportTourOptions(g, world, sw, "bicycle", swSafe, "strict");
    if (swOff.wayRisk && swOn.wayRisk && syn.arterialEdge >= 0) {
      const Edge* ae = world->edges[syn.arterialEdge];
      const bool hasPad = ae && (ae->swL > 0.2 || ae->swR > 0.2);
      const double rOff = swOff.wayRisk(syn.arterialEdge * 2), rOn = swOn.wayRisk(syn.arterialEdge * 2);
      check(hasPad ? rOn < rOff : std::fabs(rOn - rOff) < 1e-9,
            "3.3.5 pavement option eases the risk of a main street only where it has a pavement (risk off=" + std::to_string(rOff) + " on=" + std::to_string(rOn) + ")");
    }
    // farm roads by surface: "paved only" drops a gravel track, "avoid soft" keeps it but values it less
    {
      Edge* te = world ? syn.town.world->edges[syn.town.street(0, 0, 1, 0)] : nullptr;
      if (te) {
        const int savedCls = te->cls, savedSurf = te->surf;
        const size_t tw = static_cast<size_t>(syn.town.street(0, 0, 1, 0)) * 2;
        RouteGraph tg = g;
        tg.cls[tw] = TRACK;
        tg.cls[tw + 1] = TRACK;
        te->cls = TRACK;
        te->surf = SURF_GRAVEL;
        ZoneFilters tf = defaultFiltersForTransport("bicycle");
        tf.includeTracks = true;
        const TourOptions trAny = buildTransportTourOptions(tg, world, tf, "bicycle", BikeSafetyConfig{}, "strict");
        check(trAny.allow && trAny.allow(static_cast<int>(tw)), "3.3.5 any-surface farm roads include a gravel track");
        tf.trackSurface = "pavedOnly";
        const TourOptions trPaved = buildTransportTourOptions(tg, world, tf, "bicycle", BikeSafetyConfig{}, "strict");
        check(trPaved.allow && !trPaved.allow(static_cast<int>(tw)), "3.3.5 paved-only farm roads drop a gravel track");
        te->surf = SURF_ASPHALT;
        const TourOptions trAsph = buildTransportTourOptions(tg, world, tf, "bicycle", BikeSafetyConfig{}, "strict");
        check(trAsph.allow && trAsph.allow(static_cast<int>(tw)), "3.3.5 paved-only farm roads keep an asphalt track");
        te->cls = savedCls;
        te->surf = savedSurf;
      }
    }
    // the surface rule limited to the first route: settings roundtrip, plan keeps the rider's setting, every day is still planned
    {
      MultiDayRequest sq = mq;
      sq.transport = "bicycle";
      sq.filters = defaultFiltersForTransport("bicycle");
      sq.filters.includeTracks = true;
      sq.filters.trackSurface = "pavedOnly";
      sq.filters.trackSurfaceDays = 1;
      const std::optional<SavedPlan> sp1 = plat::native::wait(planMultiDayZone(g, world, nullptr, nullptr, sq));
      check(sp1.has_value() && sp1->days.size() == 3, "3.3.5 surface rule on the first route only still plans every route");
      check(sp1.has_value() && sp1->filters.trackSurface == "pavedOnly" && sp1->filters.trackSurfaceDays == 1,
            "3.3.5 the saved plan remembers the surface rule and its scope");
      PlannerSettings ps2 = loadPlannerSettings();
      ps2.filters.trackSurface = "avoidSoft";
      ps2.filters.trackSurfaceDays = 2;
      savePlannerSettings(ps2);
      const PlannerSettings back2 = loadPlannerSettings();
      check(back2.filters.trackSurface == "avoidSoft" && back2.filters.trackSurfaceDays == 2, "3.3.5 surface rule scope roundtrips through the settings");
    }
    MultiDayRequest lq = mq;
    lq.rideProfile = "mainLast";
    const std::optional<SavedPlan> lp = plat::native::wait(planMultiDayZone(g, world, nullptr, nullptr, lq));
    check(lp.has_value() && lp->days.size() == 3, "3.3.5 main-streets-last still plans a full multi-day campaign");
    PlannerSettings pm = loadPlannerSettings();
    pm.rideProfile = "mainFirst";
    savePlannerSettings(pm);
    check(loadPlannerSettings().rideProfile == "mainFirst", "3.3.5 main-streets-first ride style survives the settings roundtrip");
  }

  std::printf("  3.3.6 imported GPX tracks: duplicates, thinning, keeping away from driven roads\n");
  {
    GpsTrackRecord ta;
    ta.distanceM = 400.0;
    for (int i = 0; i <= 400; ++i) {
      GpxTrackPoint p;
      p.lat = 51.25 + i * 9e-6;  // ~1 m per point
      p.lon = 9.40;
      p.counted = true;
      ta.points.push_back(p);
    }
    GpsTrackRecord tb = ta;
    check(sameImportedTrack(ta, tb), "3.3.6 the same GPX ride imported twice is recognised");
    tb.points.back().lat += 0.001;
    tb.distanceM = 520.0;
    check(!sameImportedTrack(ta, tb), "3.3.6 a different ride is not taken for a duplicate");
    GpsTrackRecord thin = ta;
    thinImportedTrack(thin, 8.0);
    check(thin.points.size() < 80 && thin.points.size() > 40 && thin.points.front().lat == ta.points.front().lat &&
              thin.points.back().lat == ta.points.back().lat,
          "3.3.6 imported tracks are thinned to about one point per 8 m, ends kept (" + std::to_string(thin.points.size()) + " points)");

    // how strongly new routes keep away from roads already driven is configurable
    std::vector<uint8_t> knownMask(static_cast<size_t>(g.n) >> 1, 0);
    check(syn.arterialEdge >= 0, "3.3.6 grid has an arterial");
    if (syn.arterialEdge >= 0) {
      knownMask[static_cast<size_t>(syn.arterialEdge)] = 1;
      ZoneFilters kf = defaultFiltersForTransport("bicycle");
      const auto riskWith = [&](int pct) {
        kf.knownAvoidPct = pct;
        const TourOptions o = buildTransportTourOptions(g, world, kf, "bicycle", BikeSafetyConfig{}, "strict", &knownMask);
        return o.wayRisk ? o.wayRisk(syn.arterialEdge * 2) : -1.0;
      };
      const double rOff = riskWith(0), rNormal = riskWith(100), rHigh = riskWith(250);
      check(rOff >= 0.0 && rHigh > rNormal + 1e-9 && rNormal <= rOff + 1e-9,
            "3.3.6 single tours keep away from driven roads only when asked (off " + std::to_string(rOff) + ", normal " + std::to_string(rNormal) +
                ", high " + std::to_string(rHigh) + ")");
    }
    PlannerSettings pk = loadPlannerSettings();
    pk.filters.knownAvoidPct = 250;
    savePlannerSettings(pk);
    check(loadPlannerSettings().filters.knownAvoidPct == 250, "3.3.6 the keep-away strength roundtrips through the planner settings");
  }

  std::printf("  3.3.6 road-type mix (sliders) of the first routes\n");
  {
    const std::shared_ptr<std::vector<uint8_t>> cats = buildRoadMixCategories(g, world);
    const int sideE = syn.town.street(0, 0, 1, 0);
    check(cats && syn.arterialEdge >= 0 && static_cast<size_t>(syn.arterialEdge) < cats->size() && (*cats)[static_cast<size_t>(syn.arterialEdge)] == 1 &&
              static_cast<size_t>(sideE) < cats->size() && (*cats)[static_cast<size_t>(sideE)] == 2,
          "3.3.6 road types: the arterial is a main road, a residential street an ordinary one");
    const int mixStart = syn.town.street(1, 1, 2, 1) * 2;
    const auto run = [&](int farm, int main, int side, const char* mainAt) {
      ZoneFilters mf = defaultFiltersForTransport("car");
      mf.mixOn = true;
      mf.mixFarmPct = farm;
      mf.mixMainPct = main;
      mf.mixSidePct = side;
      mf.mixMainAt = mainAt;
      TourOptions o = buildTransportTourOptions(g, world, mf, "car", BikeSafetyConfig{}, "balanced");
      applyRoadMix(o, mf, cats);
      o.budgetMs = 250;
      o.seed = 3;
      return planTour(g, mixStart, mixStart, 1800.0, o);
    };
    const std::optional<TourPlan> mainHeavy = run(0, 90, 10, "any");
    const std::optional<TourPlan> sideHeavy = run(0, 5, 95, "any");
    check(mainHeavy && sideHeavy && mainHeavy->metres > 200.0 && sideHeavy->metres > 200.0, "3.3.6 mixed tours are found");
    if (mainHeavy && sideHeavy) {
      const double shareMain = mainHeavy->mixM[1] / mainHeavy->metres;
      const double shareSide = sideHeavy->mixM[1] / sideHeavy->metres;
      check(shareMain > shareSide + 0.05,
            "3.3.6 the main-road slider moves the tour onto main roads (" + std::to_string(shareMain) + " vs " + std::to_string(shareSide) + ")");
      check(std::fabs(mainHeavy->mixM[0]) < 1e-6, "3.3.6 a 0% farm-road share keeps the tour off farm roads (the grid has none)");
    }
    // the mix is part of the filters: it survives the settings roundtrip and unusable shares are repaired
    PlannerSettings pmx = loadPlannerSettings();
    pmx.filters.mixOn = true;
    pmx.filters.mixFarmPct = 55;
    pmx.filters.mixMainPct = 15;
    pmx.filters.mixSidePct = 30;
    pmx.filters.mixMainAt = "end";
    pmx.filters.mixRoutes = 2;
    savePlannerSettings(pmx);
    const PlannerSettings bmx = loadPlannerSettings();
    check(bmx.filters.mixOn && bmx.filters.mixFarmPct == 55 && bmx.filters.mixMainPct == 15 && bmx.filters.mixSidePct == 30 &&
              bmx.filters.mixMainAt == "end" && bmx.filters.mixFarmAt == "any" && bmx.filters.mixRoutes == 2,
          "3.3.6 the road-type mix roundtrips through the planner settings");
    ZoneFilters off = defaultFiltersForTransport("car");
    TourOptions plainOpt;
    check(!applyRoadMix(plainOpt, off, cats) && !plainOpt.mix.on, "3.3.6 without the mix switched on the tour options stay untouched");
    // a plan with the mix on its first route still plans every route
    MultiDayRequest xq;
    xq.title = "Mix";
    xq.transport = "car";
    xq.zone.kind = "box";
    xq.zone.minX = -20.0;
    xq.zone.maxX = 500.0;
    xq.zone.minZ = -20.0;
    xq.zone.maxZ = 500.0;
    xq.filters = defaultFiltersForTransport("car");
    xq.filters.mixOn = true;
    xq.filters.mixMainPct = 70;
    xq.filters.mixSidePct = 30;
    xq.filters.mixFarmPct = 0;
    xq.filters.mixRoutes = 1;
    xq.start.x = 0.0;
    xq.start.z = 0.0;
    xq.numDays = 3;
    xq.budgetPerDayMs = 120.0;
    const std::optional<SavedPlan> xp = plat::native::wait(planMultiDayZone(g, world, nullptr, nullptr, xq));
    check(xp.has_value() && xp->days.size() == 3, "3.3.6 a road-type mix on the first route still plans every route");
  }

  if (failures) {
    std::fprintf(stderr, "routeplanner_test: %d failed\n", failures);
    return 1;
  }
  std::printf("routeplanner_test: ok\n");
  return 0;
}
