// LINK: game world geo core platform i18n sim
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Unit tests for DriveSim 3.0.3 Zone Road-km Analyzer, Multi-Day Unique-Street Campaign Planner,
 * Transport-Aware & Cyclist Safety Mode routing, Dynamic Mid-Trip Recalculation, and SavedPlan persistence.
 *
 *   tools/t.sh routeplanner_test
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "game/gpx.h"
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
    const int rStart = findNearestAllowedWay(syn.g, 120.0, 120.0, nullptr);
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

  if (failures) {
    std::fprintf(stderr, "routeplanner_test: %d failed\n", failures);
    return 1;
  }
  std::printf("routeplanner_test: ok\n");
  return 0;
}
