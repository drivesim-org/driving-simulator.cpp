// LINK: game world geo core platform i18n sim
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Unit tests for DriveSim 3.0.3 GPX 1.1 serializer/parser and RealWorldNavigator
 * (continuous sub-second GPS watch, 3D phone orientation & accelerometer IMU logging,
 * turn-by-turn guidance, off-route detection, live route swap, and GPX+IMU export).
 *
 *   tools/t.sh gpx_tracker_test
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "game/gpx.h"
#include "game/gpstracker.h"
#include "platform/native/maps_native.h"
#include "platform/native/native.h"
#include "platform/native/sensors_native.h"
#include "platform/plat.h"

using namespace fs;

namespace {

int failures = 0;
void check(bool ok, const std::string& msg) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", msg.c_str());
    ++failures;
  }
}

}  // namespace

int main() {
  plat::native::manualClock(true);
  plat::localStorage().removeItem(GPS_CONFIG_KEY);
  plat::localStorage().removeItem(GPS_TRACKS_KEY);

  std::printf("  1. GPX 1.1 serialization & parsing with waypoints, trackpoints & IMU telemetry\n");
  {
    GpxDocument doc;
    doc.name = "Baunatal <Test> & Ride";
    doc.desc = "Cycle test";
    doc.timeMs = 1766400000000.0;

    GpxWaypoint wp;
    wp.lat = 51.2561;
    wp.lon = 9.4182;
    wp.ele = 212.5;
    wp.hasEle = true;
    wp.name = "Start & Home";
    doc.waypoints.push_back(wp);

    GpxTrack trk;
    trk.name = "Day 1";
    trk.type = "bicycle";
    GpxTrackPoint p1;
    p1.lat = 51.2561;
    p1.lon = 9.4182;
    p1.ele = 212.5;
    p1.hasEle = true;
    p1.timeMs = 1766400001000.0;
    p1.accuracy = 4.2;
    p1.speedMs = 5.4;
    p1.hasSpeed = true;
    p1.headingDeg = 90.0;
    p1.hasHeading = true;
    p1.hasImu = true;
    p1.ax = 0.2;
    p1.ay = 0.1;
    p1.az = 9.81;
    p1.pitchDeg = 14.5;
    p1.rollDeg = -2.3;
    p1.yawDeg = 88.0;
    trk.points.push_back(p1);

    plat::ImuSample s;
    s.tMs = 1766400001020.0;
    s.ax = 0.25;
    s.ay = -0.1;
    s.az = 9.82;
    s.hasAccel = true;
    s.pitchDeg = 14.8;
    s.rollDeg = -2.1;
    s.yawDeg = 88.2;
    s.hasOrientation = true;
    trk.imuLog.push_back(s);
    doc.tracks.push_back(trk);

    const std::string xml = serializeGpx(doc);
    check(xml.find("<gpx version=\"1.1\"") != std::string::npos, "GPX 1.1 header present");
    check(xml.find("&lt;Test&gt; &amp; Ride") != std::string::npos, "XML special characters escaped");
    check(xml.find("<drivesim:attitude") != std::string::npos, "3D attitude extension emitted");
    check(xml.find("<drivesim:imuLog") != std::string::npos, "high-rate IMU log extension emitted");

    const GpxDocument parsed = parseGpx(xml);
    check(parsed.waypoints.size() == 1 && parsed.waypoints[0].name == "Start & Home", "waypoint parsed back");
    check(parsed.tracks.size() == 1 && parsed.tracks[0].points.size() == 1, "trackpoint parsed back");
    check(std::fabs(parsed.tracks[0].points[0].lat - 51.2561) < 1e-6, "latitude preserved");
    check(parsed.tracks[0].points[0].hasEle && std::fabs(parsed.tracks[0].points[0].ele - 212.5) < 0.1, "elevation preserved");
    check(gpxFileName("Baunatal / Day 1!") == "baunatal-day-1.gpx", "gpxFileName sanitizes cleanly");
  }

  std::printf("  2. RealWorldNavigator continuous GPS watch + 50Hz 3D IMU + guidance + off-route\n");
  {
    plat::native::setGeolocation(plat::GeoCoords{51.2500, 9.4000, 3.0});
    plat::native::setImuAvailable(true);

    // Simple L-shaped route: north 200 m (0,0 -> 0,-200), then right turn east 200 m (0,-200 -> 200,-200)
    const std::vector<double> route = {0.0, 0.0, 0.0, -200.0, 200.0, -200.0};
    auto worldFromLL = [](double lat, double lon) -> std::pair<double, double> {
      const double x = (lon - 9.4000) * 69600.0;
      const double z = -(lat - 51.2500) * 111320.0;
      return {x, z};
    };

    GpsTrackerConfig cfg;
    cfg.pollIntervalMs = 0;  // continuous maximum precision
    cfg.minDistanceM = 0.0;
    cfg.maxAccuracyM = 30.0;
    cfg.highAccuracy = true;
    cfg.logImu = true;
    cfg.imuRateHz = 50;
    cfg.autoRecalcOffRouteM = 35.0;
    cfg.voiceGuidance = true;

    int spokenCount = 0;
    std::string lastSpokenTurn;
    int offRouteCalls = 0;

    RealWorldNavigator nav;
    LiveNavCallbacks cbs;
    cbs.worldFromLatLon = worldFromLL;
    cbs.onSpeak = [&](const std::string& turn, double) {
      spokenCount++;
      lastSpokenTurn = turn;
    };
    cbs.onAutoRecalc = [&](double, double, double) { offRouteCalls++; };

    check(nav.start(cfg, route, "bicycle", "Morning Ride", "plan_1", 0, std::move(cbs)), "navigator starts");
    check(plat::native::isKeepScreenOn(), "starting GPS navigation enables Wake Lock (keepScreenOn)");

    // Emit 3D phone orientation + accelerometer samples
    for (int i = 0; i < 10; ++i) {
      plat::ImuSample s;
      s.tMs = 1766400100000.0 + i * 20.0;
      s.ax = 0.1 * i;
      s.ay = 0.0;
      s.az = 9.81;
      s.hasAccel = true;
      s.gx = 0.02;
      s.gy = -0.01;
      s.gz = 0.05;
      s.hasGyro = true;
      s.pitchDeg = 22.0;
      s.rollDeg = -4.5;
      s.yawDeg = 12.0 + i;
      s.hasOrientation = true;
      plat::native::emitImu(s);
    }
    check(nav.state().hasImu && nav.state().imuSamplesLogged == 10, "IMU samples logged continuously");
    check(std::fabs(nav.state().pitchDeg - 22.0) < 0.1 && std::fabs(nav.state().rollDeg + 4.5) < 0.1,
          "3D smartphone pitch/roll orientation captured");
    check(nav.state().accelG > 0.9 && nav.state().accelG < 1.2, "accelerometer magnitude in g computed");

    // Move along first leg toward the right turn at (0, -200)
    auto emitWorld = [&](double wx, double wz, double tMs, double speedMs) {
      plat::GeoCoords c;
      c.latitude = 51.2500 - wz / 111320.0;
      c.longitude = 9.4000 + wx / 69600.0;
      c.accuracy = 4.0;
      c.speed = speedMs;
      c.hasSpeed = true;
      c.timestampMs = tMs;
      plat::native::emitWatchPosition(c);
    };

    emitWorld(0.0, -10.0, 1766400101000.0, 5.0);
    emitWorld(0.0, -100.0, 1766400119000.0, 5.0);
    nav.step(1.0);
    check(nav.state().hasFix && nav.state().gpsPointsLogged >= 2, "GPS fixes recorded");
    check(nav.state().distanceDoneM > 80.0, "distance done accumulated");
    check(nav.state().nextTurnKind == "right", "upcoming 90-deg right turn detected (" + nav.state().nextTurnKind + ")");
    check(spokenCount >= 1 && lastSpokenTurn == "right", "voice guidance announced upcoming right turn");

    // Drift 60 m off route -> triggers off-route & auto-recalc callback
    emitWorld(-60.0, -100.0, 1766400130000.0, 5.0);
    check(nav.state().offRoute && nav.state().offRouteM > 50.0, "off-route detected accurately");
    check(offRouteCalls == 1, "auto-recalc callback triggered when exceeding threshold");

    // Swap active route mid-trip without stopping recording
    nav.updateActiveRoute({-60.0, -100.0, -60.0, -200.0}, "plan_1", 0);
    check(!nav.state().offRoute, "updateActiveRoute seamlessly re-locks onto new recalculated route");

    // Pause unique-street counting mid-trip ("Don't count further"): navigation continues, but new fixes are uncounted
    const size_t countedPtsBeforePause = nav.countedWorldLine().size();
    nav.setCountingUnique(false);
    check(!nav.state().countingUnique, "setCountingUnique(false) pauses unique-street counting");
    emitWorld(-60.0, -160.0, 1766400145000.0, 5.0);
    emitWorld(-60.0, -200.0, 1766400155000.0, 5.0);
    check(nav.state().hasFix && nav.state().distanceLeftM < 15.0,
          "live guidance continues accurately while unique counting is paused");
    check(nav.countedWorldLine().size() <= countedPtsBeforePause + 2,
          "uncounted fixes are not added to countedWorldLine");
    check(nav.uncountedWorldLine().size() >= 4,
          "uncounted fixes are stored separately in uncountedWorldLine");

    // Stop, save to localStorage, and export to GPX
    auto rec = nav.stop(true);
    check(!plat::native::isKeepScreenOn(), "stopping GPS navigation releases Wake Lock");
    check(rec.has_value(), "stop returns finalized GpsTrackRecord");
    if (rec) {
      check(rec->countForUnique, "mixed track keeps countForUnique=true for its earlier counted segment");
      check(!rec->points.empty() && rec->points.front().counted && !rec->points.back().counted,
            "points before pause remain counted=true while points after pause are marked counted=false");
      check(rec->imuLog.size() == 10, "finalized record preserves full IMU log in memory");
      const GpxDocument gpx = RealWorldNavigator::toGpx(*rec);
      const std::string xml = serializeGpx(gpx);
      check(xml.find("<drivesim:imuLog") != std::string::npos, "exported GPX includes full IMU log");
      // 3.0.5: Import external GPX directly as a counted driven track
      auto imported = RealWorldNavigator::fromGpx(parseGpx(xml), "External Ride", "ebike");
      check(imported.has_value() && imported->countForUnique && imported->points.size() == rec->points.size() &&
                imported->points.back().counted,
            "RealWorldNavigator::fromGpx imports external GPX as a counted track for unique streets");
      const std::vector<GpsTrackRecord> stored = loadGpsTracks();
      check(stored.size() == 1 && stored[0].id == rec->id &&
                !stored[0].points.empty() && stored[0].points.front().counted && !stored[0].points.back().counted,
            "track persisted to localStorage with per-point counted flags preserved");
      deleteGpsTrack(rec->id);
      check(loadGpsTracks().empty(), "deleteGpsTrack deletes persisted track");
    }

    // 3.0.5: Auto-pause, retroactive uncount rollback, and full-trip return-home time budget alert
    {
      GpsTrackerConfig bcfg;
      bcfg.autoPause = true;
      bcfg.autoPauseSpeedKmh = 2.0;
      bcfg.tripTimeBudgetSec = 9000.0;  // 2.5 h total including return home
      bcfg.returnBufferSec = 600.0;     // 10 min safety margin
      bcfg.voiceGuidance = true;
      int returnSpoken = 0;
      RealWorldNavigator bnav;
      LiveNavCallbacks bcbs;
      bcbs.worldFromLatLon = worldFromLL;
      bcbs.onSpeak = [&](const std::string& kind, double) {
        if (kind == "return_home") returnSpoken++;
      };
      bnav.setHomeTarget(true, 0.0, 0.0, 25.0);  // Home at origin, 25 km/h e-bike
      bnav.start(bcfg, {}, "ebike", "Chill 2.5h", "", -1, std::move(bcbs));

      // Move 10 km away from Home -> ~12.8 km road return -> ~34 min return ETA
      emitWorld(1000.0, 0.0, 1766401000000.0, 7.0);
      emitWorld(5000.0, 0.0, 1766401600000.0, 7.0);
      emitWorld(10000.0, 0.0, 1766402300000.0, 7.0);
      // Retroactively uncount last 5 minutes (300 s) -> last point becomes uncounted, earlier points stay counted
      const int rb = bnav.uncountLastSeconds(300.0);
      check(rb == 1, "uncountLastSeconds retroactively uncounts fixes within the rollback window");

      // Stand still for 5 s -> auto-pause engages
      emitWorld(10000.0, 0.0, 1766402305000.0, 0.1);
      for (int s = 0; s < 6; ++s) bnav.step(1.0);
      check(bnav.state().autoPaused, "auto-pause triggers when stopped below speed threshold");

      // Advance time until remaining budget (9000 - elapsed) <= etaHome (~2048 s) + 600 s buffer (~6400 s elapsed)
      for (int s = 0; s < 6500; ++s) bnav.step(1.0);
      check(bnav.state().returnHomeAlert && bnav.state().etaHomeSec > 1500.0 && returnSpoken >= 1,
            "return-home alert fires in time to return Home within the 2.5 h total trip budget");
      bnav.stop(false);
    }

    plat::native::clearGeolocation();
    plat::native::setImuAvailable(false);
  }

  std::printf("  3. GpsTrackerConfig persistence\n");
  {
    GpsTrackerConfig cfg;
    cfg.pollIntervalMs = 0;
    cfg.imuRateHz = 100;
    cfg.logImu = true;
    cfg.syncToAccount = false;
    saveGpsConfig(cfg);
    const GpsTrackerConfig back = loadGpsConfig();
    check(back.pollIntervalMs == 0 && back.imuRateHz == 100 && back.logImu && !back.syncToAccount,
          "GpsTrackerConfig roundtrips cleanly");
  }

  if (failures) {
    std::fprintf(stderr, "gpx_tracker_test: %d failed\n", failures);
    return 1;
  }
  std::printf("gpx_tracker_test: ok\n");
  return 0;
}
