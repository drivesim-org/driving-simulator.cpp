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
#include <memory>
#include <string>
#include <vector>

#include "game/gpx.h"
#include "game/routeplanner.h"
#include "platform/native/native.h"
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
    savePlannerSettings(cfg);
    const PlannerSettings back = loadPlannerSettings();
    check(back.transport == "bicycle" && back.defaultDays == 5 &&
              std::fabs(back.bikeSafety.avoidMultiLaneCrossings - 9.0) < 1e-6 &&
              std::fabs(back.rainLockHoldSec - 2.5) < 1e-6 && !back.syncToAccount,
          "PlannerSettings persists cleanly");
  }

  if (failures) {
    std::fprintf(stderr, "routeplanner_test: %d failed\n", failures);
    return 1;
  }
  std::printf("routeplanner_test: ok\n");
  return 0;
}
