// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.7.0: Unit & physics tests for SemiAutopilot (sim/semiauto.h):
 *  - Road & lane keeping: corrects lateral drift smoothly back toward lane center;
 *  - Turn signal yield: activating indicator suppresses lane centering cleanly;
 *  - Road-edge guard: strengthens assist when drifting out across the outer road boundary without indicator;
 *  - Predictive proportional curve braking: boosts light user braking proportionally to actual deceleration needed;
 *  - Autonomous overspeed braking: cuts throttle and brakes autonomously when approaching a sharp bend too fast;
 *  - Manual gearbox anti-stall & settings persistence (keeping full autopilot separate and untouched).
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "game/settings.h"
#include "game/vehicles.h"
#include "sim/rules.h"
#include "sim/semiauto.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "tests/sim_roads.h"
#include "tests/vehicle_harness.h"

using namespace fs;
using fs::roads::Net;
using fs::roads::Road3;

namespace {

int failures = 0;

#define CHECK(cond, ...)                \
  do {                                  \
    if (!(cond)) {                      \
      failures++;                       \
      std::printf("FAIL " #cond ": ");  \
      std::printf(__VA_ARGS__);         \
      std::printf("\n");                \
    }                                   \
  } while (0)

/** Build a 110 m straight road followed by a sharp 90° right turn (R ~ 14 m) and 100 m exit. */
Net curvedRoadNet() {
  std::vector<std::array<double, 3>> pts = {{0, 100, 0}, {0, 100, -110}, {6, 100, -118}, {14, 100, -124}, {120, 100, -124}};
  std::vector<Road3> edges = {
      Road3{.a = 0, .b = 1, .cls = SECONDARY, .lf = 1, .lb = 1, .lw = 3.5, .max = 80, .name = "Kurvenstrasse"},
      Road3{.a = 1, .b = 2, .cls = SECONDARY, .lf = 1, .lb = 1, .lw = 3.5, .max = 80, .name = "Kurvenstrasse"},
      Road3{.a = 2, .b = 3, .cls = SECONDARY, .lf = 1, .lb = 1, .lw = 3.5, .max = 80, .name = "Kurvenstrasse"},
      Road3{.a = 3, .b = 4, .cls = SECONDARY, .lf = 1, .lb = 1, .lw = 3.5, .max = 80, .name = "Kurvenstrasse"},
  };
  return roads::makeNet3(pts, edges);
}

/** Build a 2-lane motorway going straight north (-Z) with a shallow (~22 deg) 50 km/h off-ramp diverging right at z = -120 m. */
Net motorwayExitNet() {
  std::vector<std::array<double, 3>> pts = {
      {0, 100, 0},          // 0: motorway start
      {0, 100, -120},       // 1: exit split node
      {0, 100, -260},       // 2: motorway main continuation (120 km/h)
      {34, 100, -195},      // 3: off-ramp diverging ~24 deg to the right (50 km/h)
      {85, 100, -205},      // 4: off-ramp tight curve right
  };
  std::vector<Road3> edges = {
      Road3{.a = 0, .b = 1, .cls = MOTORWAY, .lf = 2, .lb = 0, .lw = 3.75, .max = 120, .name = "A7"},
      Road3{.a = 1, .b = 2, .cls = MOTORWAY, .lf = 2, .lb = 0, .lw = 3.75, .max = 120, .name = "A7"},
      Road3{.a = 1, .b = 3, .cls = MOTORWAY_LINK, .lf = 1, .lb = 0, .lw = 3.5, .max = 50, .name = "Ausfahrt"},
      Road3{.a = 3, .b = 4, .cls = MOTORWAY_LINK, .lf = 1, .lb = 0, .lw = 3.5, .max = 40, .name = "Ausfahrt"},
  };
  return roads::makeNet3(pts, edges);
}

}  // namespace

int main() {
  Net net = curvedRoadNet();
  SignalSystem signals(net.world->signals);
  Traffic traffic(*net.world, *net.lanes, signals);
  traffic.targetCount = 0;
  RuleMonitor rules(*net.world, *net.lanes, signals, traffic);
  SemiAutopilot semi(rules, &traffic);

  const Lane* fwdLane = nullptr;
  for (Lane* l : net.lanes->lanes)
    if (l && l->edge->id == 0 && l->dir > 0) fwdLane = l;
  CHECK(fwdLane != nullptr, "found forward lane on edge 0");
  if (!fwdLane) return 1;

  VehicleSpec spec = VEHICLES.find("car")->spec("manual", 115);
  harness::PlaneGround ground;

  // Helper to place car at distance `s` along forward lane with lateral offset `lat` (+ right) and speed `speedMs`.
  auto placeAt = [&](Vehicle& veh, double s, double lat, double speedMs) {
    PolySample smp = newPolySample();
    lanePoint(*fwdLane, s, smp);
    const double lrx = -smp.tz, lrz = smp.tx;
    const double yaw = std::atan2(-smp.tx, -smp.tz);
    const double px = smp.x + lrx * lat;
    const double pz = smp.z + lrz * lat;
    veh.pos = {px, 100.0, pz};
    veh.yaw = yaw;
    veh.engineRunning = true;
    veh.gear = 3;
    veh.speed = speedMs;
    veh.vel[0] = -std::sin(yaw) * speedMs;
    veh.vel[2] = -std::cos(yaw) * speedMs;
    veh.rpm = std::max(1400.0, speedMs * 110.0);
    rules.reset();
    PlayerSnapshot snap;
    snap.x = px;
    snap.y = 100.0;
    snap.z = pz;
    snap.yaw = yaw;
    snap.speed = speedMs;
    snap.seatbelt = true;
    snap.length = 4.3;
    snap.front = 2.1;
    rules.update(0.05, snap, {});
  };

  // 1. Road & lane keeping: vehicle offset +0.85 m to the right of lane center with hands off steering.
  {
    Vehicle v(spec, ground);
    placeAt(v, 20.0, 0.85, 14.0);
    double mp[3];
    v.getModelPosition(mp);
    DriverInput d{};
    d.gear = 3;
    d.steer = 0.0;
    d.throttle = 0.2;
    SemiAutoOptions opts{.front = 2.1, .heavy = false, .grip = 1.0, .indicator = 0};
    semi.reset();
    SemiAutoState st;
    for (int i = 0; i < 10; i++) {
      d.steer = 0.0;
      st = semi.step(0.05, v, mp, {}, d, opts);
    }
    CHECK(st.active && st.steerAssist < -0.04 && d.steer < -0.04,
          "lane keeping steers left toward center when offset right (lat=%.2f assist=%.3f d.steer=%.3f)", st.latOffset, st.steerAssist, d.steer);
  }

  // 2. Turn signal yield: activating right indicator suppresses lane-centering intervention cleanly.
  {
    Vehicle v(spec, ground);
    placeAt(v, 20.0, 0.85, 14.0);
    double mp[3];
    v.getModelPosition(mp);
    DriverInput d{};
    d.gear = 3;
    d.steer = 0.1;
    SemiAutoOptions opts{.front = 2.1, .heavy = false, .grip = 1.0, .indicator = 1};
    semi.reset();
    SemiAutoState st;
    for (int i = 0; i < 6; i++) {
      d.steer = 0.1;
      st = semi.step(0.05, v, mp, {}, d, opts);
    }
    CHECK(std::abs(st.steerAssist) < 0.02 && std::abs(d.steer - 0.1) < 0.02,
          "turn indicator yields lane keeping cleanly (assist=%.3f d.steer=%.3f)", st.steerAssist, d.steer);
  }

  // 3. Road-edge guard: drifting near/past outer road boundary triggers stronger corrective torque than gentle mid-lane drift.
  {
    Vehicle vMid(spec, ground), vEdge(spec, ground);
    placeAt(vMid, 25.0, 0.45, 15.0);
    double mp1[3], mp2[3];
    vMid.getModelPosition(mp1);
    DriverInput d1{}, d2{};
    d1.gear = d2.gear = 3;
    SemiAutoOptions opts{.front = 2.1, .heavy = false, .grip = 1.0, .indicator = 0};
    semi.reset();
    SemiAutoState sMid;
    for (int i = 0; i < 8; i++) {
      d1.steer = 0.15;  // slight outward steer
      sMid = semi.step(0.05, vMid, mp1, {}, d1, opts);
    }
    placeAt(vEdge, 25.0, 1.85, 15.0);
    vEdge.getModelPosition(mp2);
    semi.reset();
    SemiAutoState sEdge;
    for (int i = 0; i < 8; i++) {
      d2.steer = 0.15;
      sEdge = semi.step(0.05, vEdge, mp2, {}, d2, opts);
    }
    CHECK(sEdge.steerAssist < sMid.steerAssist - 0.05 && sEdge.reason == "edge",
          "road-edge guard intervenes strongly at road edge (mid=%.3f edge=%.3f reason=%s)", sMid.steerAssist, sEdge.steerAssist, sEdge.reason.c_str());
  }

  // 4. Predictive proportional braking boost: approaching sharp 90° bend 30 m ahead at 22 m/s (79 km/h) with light 0.15 user brake.
  {
    Vehicle v(spec, ground);
    placeAt(v, 80.0, 0.0, 22.0);
    double mp[3];
    v.getModelPosition(mp);
    DriverInput d{};
    d.gear = 4;
    d.brake = 0.15;
    SemiAutoOptions opts{.front = 2.1, .heavy = false, .grip = 1.0, .indicator = 0};
    semi.reset();
    SemiAutoState st;
    for (int i = 0; i < 10; i++) {
      d.brake = 0.15;
      st = semi.step(0.05, v, mp, {}, d, opts);
    }
    CHECK(st.safeSpeed < 12.0 && st.brakeCoeff > 1.5 && d.brake > 0.35,
          "proportional brake assist boosts light user braking into sharp curve (safeV=%.1f coeff=%.2f brake=%.2f)", st.safeSpeed, st.brakeCoeff, d.brake);
  }

  // 5. Autonomous braking when current speed is clearly excessive for the turn ahead (user pressing full throttle!).
  {
    Vehicle v(spec, ground);
    placeAt(v, 82.0, 0.0, 24.0);
    double mp[3];
    v.getModelPosition(mp);
    DriverInput d{};
    d.gear = 4;
    d.throttle = 1.0;
    d.brake = 0.0;
    SemiAutoOptions opts{.front = 2.1, .heavy = false, .grip = 1.0, .indicator = 0};
    semi.reset();
    SemiAutoState st;
    for (int i = 0; i < 10; i++) {
      d.throttle = 1.0;
      d.brake = 0.0;
      st = semi.step(0.05, v, mp, {}, d, opts);
    }
    CHECK(d.throttle == 0.0 && d.brake > 0.55 && st.brakeAssist > 0.55 && st.reason == "curve",
          "autonomous braking cuts throttle and brakes firmly on excessive curve speed (thr=%.2f brk=%.2f reason=%s)", d.throttle, d.brake, st.reason.c_str());
  }

  // 6. Settings persistence: semiAutopilot defaults to false and persists cleanly without affecting autopilotAssist.
  {
    Settings s = DEFAULT_SETTINGS();
    CHECK(!s.semiAutopilot && s.autopilotAssist, "default settings: semiAutopilot off, autopilotAssist on");
    s.semiAutopilot = true;
    saveSettings(s);
    const Settings loaded = loadSettings();
    CHECK(loaded.semiAutopilot && loaded.autopilotAssist, "semiAutopilot persists alongside autopilotAssist");
    s.semiAutopilot = false;
    saveSettings(s);
  }

  // 7–10 (2.7.1): Motorway off-ramp, turn-signal exit choice, no fighting valid lane change/exit, and speed-aware calm authority
  {
    Net hwy = motorwayExitNet();
    SignalSystem hSig(hwy.world->signals);
    Traffic hTraf(*hwy.world, *hwy.lanes, hSig);
    hTraf.targetCount = 0;
    RuleMonitor hRules(*hwy.world, *hwy.lanes, hSig, hTraf);
    SemiAutopilot hSemi(hRules, &hTraf);

    const Lane* rightLane = nullptr;
    const Lane* leftLane = nullptr;
    for (Lane* l : hwy.lanes->lanes) {
      if (l && l->edge->id == 0 && l->dir > 0) {
        if (l->idx == 0) rightLane = l;
        if (l->idx == 1) leftLane = l;
      }
    }
    CHECK(rightLane != nullptr && leftLane != nullptr, "found 2 motorway forward lanes");
    if (rightLane && leftLane) {
      auto placeOn = [&](Vehicle& veh, const Lane& ln, double s, double lat, double speedMs) {
        PolySample smp = newPolySample();
        lanePoint(ln, s, smp);
        const double lrx = -smp.tz, lrz = smp.tx;
        const double yaw = std::atan2(-smp.tx, -smp.tz);
        const double px = smp.x + lrx * lat;
        const double pz = smp.z + lrz * lat;
        veh.pos = {px, 100.0, pz};
        veh.yaw = yaw;
        veh.engineRunning = true;
        veh.gear = 5;
        veh.speed = speedMs;
        veh.vel[0] = -std::sin(yaw) * speedMs;
        veh.vel[2] = -std::cos(yaw) * speedMs;
        veh.rpm = std::max(1600.0, speedMs * 95.0);
        hRules.reset();
        PlayerSnapshot snap;
        snap.x = px;
        snap.y = 100.0;
        snap.z = pz;
        snap.yaw = yaw;
        snap.speed = speedMs;
        snap.seatbelt = true;
        snap.length = 4.3;
        snap.front = 2.1;
        hRules.update(0.05, snap, {});
      };

      // 7. Right blinker ON approaching motorway exit: anticipates the first right exit, brakes for ramp speed & guides right!
      {
        Vehicle v(spec, ground);
        placeOn(v, *rightLane, 92.0, 0.0, 28.0);  // 28 m before exit split at ~101 km/h
        double mp[3];
        v.getModelPosition(mp);
        DriverInput d{};
        d.gear = 5;
        d.throttle = 0.8;
        SemiAutoOptions opts{.front = 2.1, .heavy = false, .grip = 1.0, .indicator = 1};
        hSemi.reset();
        SemiAutoState st;
        for (int i = 0; i < 12; i++) {
          d.steer = 0.0;
          d.throttle = 0.8;
          d.brake = 0.0;
          st = hSemi.step(0.05, v, mp, {}, d, opts);
        }
        CHECK(st.safeSpeed < 17.5 && d.brake > 0.15 && d.throttle == 0.0,
              "right blinker selects first right exit and brakes safely for off-ramp (safeV=%.1f brk=%.2f thr=%.2f)", st.safeSpeed, d.brake, d.throttle);
        CHECK(st.steerAssist > 0.015 && d.steer > 0.015,
              "right blinker with hands neutral gently guides into first right exit (assist=%.3f d.steer=%.3f)", st.steerAssist, d.steer);
      }

      // 8. Steering onto motorway off-ramp WITHOUT blinker: semi-autopilot must NOT fight back toward the main highway!
      {
        Vehicle v(spec, ground);
        placeOn(v, *rightLane, 96.0, 0.75, 22.0);
        double mp[3];
        v.getModelPosition(mp);
        DriverInput d{};
        d.gear = 4;
        SemiAutoOptions opts{.front = 2.1, .heavy = false, .grip = 1.0, .indicator = 0};
        hSemi.reset();
        SemiAutoState st;
        for (int i = 0; i < 10; i++) {
          d.steer = 0.14;  // driver deliberately steering right toward off-ramp
          st = hSemi.step(0.05, v, mp, {}, d, opts);
        }
        CHECK(st.steerAssist >= -0.02 && d.steer >= 0.12 && st.reason != "edge",
              "does not fight driver taking highway off-ramp without blinker (assist=%.3f d.steer=%.3f reason=%s)", st.steerAssist, d.steer, st.reason.c_str());
      }

      // 9. Changing from left motorway lane to adjacent right lane without blinker: must NOT trigger outer edgeGuard!
      {
        Vehicle v(spec, ground);
        placeOn(v, *leftLane, 40.0, 1.65, 25.0);
        double mp[3];
        v.getModelPosition(mp);
        DriverInput d{};
        d.gear = 5;
        SemiAutoOptions opts{.front = 2.1, .heavy = false, .grip = 1.0, .indicator = 0};
        hSemi.reset();
        SemiAutoState st;
        for (int i = 0; i < 10; i++) {
          d.steer = 0.12;
          st = hSemi.step(0.05, v, mp, {}, d, opts);
        }
        CHECK(st.reason != "edge" && st.steerAssist > -0.05,
              "no aggressive edgeGuard across internal lane boundary into adjacent lane (assist=%.3f reason=%s)", st.steerAssist, st.reason.c_str());
      }

      // 10. Speed-aware calm steering authority: high motorway speed (35 m/s) uses calmer steering correction than urban speed (14 m/s)
      {
        Vehicle vSlow(spec, ground), vFast(spec, ground);
        placeOn(vSlow, *rightLane, 30.0, 0.85, 14.0);
        double mpSlow[3], mpFast[3];
        vSlow.getModelPosition(mpSlow);
        DriverInput dSlow{}, dFast{};
        dSlow.gear = dFast.gear = 4;
        SemiAutoOptions opts{.front = 2.1, .heavy = false, .grip = 1.0, .indicator = 0};
        hSemi.reset();
        SemiAutoState stSlow;
        for (int i = 0; i < 12; i++) {
          dSlow.steer = 0.0;
          stSlow = hSemi.step(0.05, vSlow, mpSlow, {}, dSlow, opts);
        }
        placeOn(vFast, *rightLane, 30.0, 0.85, 35.0);
        vFast.getModelPosition(mpFast);
        hSemi.reset();
        SemiAutoState stFast;
        for (int i = 0; i < 12; i++) {
          dFast.steer = 0.0;
          stFast = hSemi.step(0.05, vFast, mpFast, {}, dFast, opts);
        }
        CHECK(stFast.steerAssist < -0.01 && std::abs(stFast.steerAssist) < std::abs(stSlow.steerAssist),
              "high-speed lane assist is calmer and more damped than urban speed (slow=%.3f fast=%.3f)", stSlow.steerAssist, stFast.steerAssist);
      }

      // 11. Informative trajectory guidance: planPath populates smoothly along the active lane,
      //     and when approaching the motorway exit with the right indicator active, targetBranch == +1 and altPath exposes the straight option.
      {
        Vehicle v(spec, ground);
        placeOn(v, *rightLane, 88.0, 0.0, 22.0);
        double mp[3];
        v.getModelPosition(mp);
        DriverInput d{};
        d.gear = 4;
        SemiAutoOptions opts{.front = 2.1, .heavy = false, .grip = 1.0, .indicator = +1};
        hSemi.reset();
        SemiAutoState st = hSemi.step(0.05, v, mp, {}, d, opts);
        CHECK(st.active, "semi-autopilot active approaching exit fork");
        CHECK(st.planPath.size() >= 10, "planPath has smooth lookahead points (got %zu)", st.planPath.size());
        CHECK(st.targetBranch == 1, "signaled exit fork reports targetBranch == +1 (got %d)", st.targetBranch);
        CHECK(st.altPath.size() >= 4, "altPath exposes straight alternative branch at fork (got %zu)", st.altPath.size());
      }

      // 12-16 (2.7.3): Configurable semi-autopilot levels, speed rules, lane discipline, and smooth vs rare throttle modulation!
      {
        // 12. Assistance level scaling: `nearFull` applies stronger corrective steering than `minimal`
        Vehicle vMin(spec, ground), vFull(spec, ground);
        placeOn(vMin, *rightLane, 30.0, 0.85, 16.0);
        double mp1[3], mp2[3];
        vMin.getModelPosition(mp1);
        DriverInput d1{}, d2{};
        d1.gear = d2.gear = 4;
        SemiAutoOptions oMin{.front = 2.1, .level = "minimal", .throttleMode = "off"};
        SemiAutoOptions oFull{.front = 2.1, .level = "nearFull", .throttleMode = "smooth"};
        hSemi.reset();
        SemiAutoState sMin;
        for (int i = 0; i < 12; i++) {
          d1.steer = 0.0;
          sMin = hSemi.step(0.05, vMin, mp1, {}, d1, oMin);
        }
        placeOn(vFull, *rightLane, 30.0, 0.85, 16.0);
        vFull.getModelPosition(mp2);
        hSemi.reset();
        SemiAutoState sFull;
        for (int i = 0; i < 12; i++) {
          d2.steer = 0.0;
          sFull = hSemi.step(0.05, vFull, mp2, {}, d2, oFull);
        }
        CHECK(std::abs(sFull.steerAssist) > std::abs(sMin.steerAssist) + 0.04,
              "nearFull steers more decisively than minimal (min=%.3f full=%.3f)", sMin.steerAssist, sFull.steerAssist);

        // 13. Smooth human throttle: presses harder on motorway acceleration than in 50 km/h city!
        // Test motorway strong acceleration:
        Vehicle vMwy(spec, ground);
        placeOn(vMwy, *rightLane, 25.0, 0.0, 14.0);  // 50 km/h accelerating onto 120 km/h motorway!
        double mpMwy[3];
        vMwy.getModelPosition(mpMwy);
        DriverInput dMwy{};
        dMwy.gear = 3;
        dMwy.throttle = 0.0;
        SemiAutoOptions oMwy{.front = 2.1, .level = "strong", .speedRule = "limit", .throttleMode = "smooth"};
        hSemi.reset();
        for (int i = 0; i < 24; i++) {
          dMwy.throttle = 0.0;
          hSemi.step(0.05, vMwy, mpMwy, {}, dMwy, oMwy);
        }
        const double mwyThr = dMwy.throttle;

        // Build 50 km/h urban two-way road to test city throttle ceiling, city50 vs free speed rule, and center-lane discipline!
        std::vector<std::array<double, 3>> cPts = {{0, 100, 0}, {0, 100, -180}};
        std::vector<Road3> cEdges = {
            Road3{.a = 0, .b = 1, .cls = RESIDENTIAL, .lf = 1, .lb = 1, .lw = 3.2, .max = 50, .name = "Stadtstrasse"},
        };
        Net cityNet = roads::makeNet3(cPts, cEdges);
        SignalSystem cSig(cityNet.world->signals);
        Traffic cTraf(*cityNet.world, *cityNet.lanes, cSig);
        cTraf.targetCount = 0;
        RuleMonitor cRules(*cityNet.world, *cityNet.lanes, cSig, cTraf);
        SemiAutopilot cSemi(cRules, &cTraf);
        const Lane* cLane = nullptr;
        for (Lane* l : cityNet.lanes->lanes)
          if (l && l->dir > 0) cLane = l;
        CHECK(cLane != nullptr, "found urban forward lane");
        if (cLane) {
          auto placeCity = [&](Vehicle& veh, double s, double lat, double speedMs) {
            PolySample smp = newPolySample();
            lanePoint(*cLane, s, smp);
            const double lrx = -smp.tz, lrz = smp.tx;
            const double yaw = std::atan2(-smp.tx, -smp.tz);
            const double px = smp.x + lrx * lat;
            const double pz = smp.z + lrz * lat;
            veh.pos = {px, 100.0, pz};
            veh.yaw = yaw;
            veh.engineRunning = true;
            veh.gear = 3;
            veh.speed = speedMs;
            veh.vel[0] = -std::sin(yaw) * speedMs;
            veh.vel[2] = -std::cos(yaw) * speedMs;
            veh.rpm = std::max(1400.0, speedMs * 110.0);
            cRules.reset();
            PlayerSnapshot snap;
            snap.x = px;
            snap.y = 100.0;
            snap.z = pz;
            snap.yaw = yaw;
            snap.speed = speedMs;
            snap.seatbelt = true;
            snap.length = 4.3;
            snap.front = 2.1;
            cRules.update(0.05, snap, {});
          };

          // 13b. City smooth throttle stays calm (never floors in town!) and much lower than motorway acceleration
          Vehicle vCity(spec, ground);
          placeCity(vCity, 20.0, 0.0, 6.0);
          double mpCity[3];
          vCity.getModelPosition(mpCity);
          DriverInput dCity{};
          dCity.gear = 2;
          cSemi.reset();
          for (int i = 0; i < 24; i++) {
            dCity.throttle = 0.0;
            cSemi.step(0.05, vCity, mpCity, {}, dCity, oMwy);
          }
          const double cityThr = dCity.throttle;
          CHECK(cityThr > 0.08 && cityThr <= 0.42, "city smooth throttle stays calm and never floors (cityThr=%.2f)", cityThr);
          CHECK(mwyThr > cityThr + 0.25, "motorway acceleration presses significantly harder than city (mwy=%.2f city=%.2f)", mwyThr, cityThr);

          // 14. Speed rules: `city50` brakes at 62 km/h in town, while `free` does NOT brake on straight urban road!
          Vehicle vFastCity(spec, ground);
          placeCity(vFastCity, 25.0, 0.0, 17.5);  // 63 km/h on 50 km/h street
          double mpFC[3];
          vFastCity.getModelPosition(mpFC);
          DriverInput dLim{}, dFree{};
          dLim.gear = dFree.gear = 4;
          SemiAutoOptions oCity50{.front = 2.1, .level = "balanced", .speedRule = "city50", .throttleMode = "off"};
          SemiAutoOptions oFree{.front = 2.1, .level = "balanced", .speedRule = "free", .throttleMode = "off"};
          cSemi.reset();
          SemiAutoState s50, sFree;
          for (int i = 0; i < 12; i++) {
            dLim.brake = 0.0;
            s50 = cSemi.step(0.05, vFastCity, mpFC, {}, dLim, oCity50);
          }
          cSemi.reset();
          for (int i = 0; i < 12; i++) {
            dFree.brake = 0.0;
            sFree = cSemi.step(0.05, vFastCity, mpFC, {}, dFree, oFree);
          }
          CHECK(dLim.brake > 0.05 && s50.reason == "limit", "city50 enforces 50 km/h in town (brake=%.2f reason=%s)", dLim.brake, s50.reason.c_str());
          CHECK(dFree.brake < 0.01 && sFree.reason != "limit", "free speed rule never limits straight-road speed (brake=%.2f reason=%s)", dFree.brake, sFree.reason.c_str());

          // 15. Lane discipline: `center` biases smoothly toward road centerline on empty two-way street!
          Vehicle vCen(spec, ground);
          placeCity(vCen, 30.0, 0.0, 11.0);
          double mpCen[3];
          vCen.getModelPosition(mpCen);
          DriverInput dCen{};
          dCen.gear = 3;
          SemiAutoOptions oCenter{.front = 2.1, .level = "balanced", .laneRule = "center", .throttleMode = "off"};
          cSemi.reset();
          SemiAutoState sCen;
          for (int i = 0; i < 20; i++) {
            dCen.steer = 0.0;
            sCen = cSemi.step(0.05, vCen, mpCen, {}, dCen, oCenter);
          }
          CHECK(sCen.centerBiased && sCen.steerAssist < -0.01, "center lane rule biases left toward centerline on empty two-way road (assist=%.3f)", sCen.steerAssist);

          // 16. Settings persistence for all 5 new 2.7.3 semi-autopilot options
          Settings s = DEFAULT_SETTINGS();
          s.semiAutoLevel = "nearFull";
          s.semiAutoPath = "active";
          s.semiAutoSpeedRule = "city50";
          s.semiAutoLaneRule = "center";
          s.semiAutoThrottle = "rare";
          saveSettings(s);
          const Settings back = loadSettings();
          CHECK(back.semiAutoLevel == "nearFull" && back.semiAutoPath == "active" && back.semiAutoSpeedRule == "city50" &&
                    back.semiAutoLaneRule == "center" && back.semiAutoThrottle == "rare",
                "all 5 new semi-autopilot settings persist cleanly");
          saveSettings(DEFAULT_SETTINGS());

          // 17. 3.0.0 Low-grip (ice/snow) headway & AEB adaptation + center-bias safety suppression
          {
            Lane* mutCityLane = const_cast<Lane*>(cLane);
            TrafficCar* lead = cTraf.addCar(*mutCityLane, 68.0, false);
            CHECK(lead != nullptr, "spawned lead car for low-grip headway test");
            if (lead) {
              lead->v = 8.0;
              Vehicle vDry(spec, ground), vIce(spec, ground);
              placeCity(vDry, 30.0, 0.0, 15.0);  // 38 m behind slower lead car at 54 km/h
              double mpD[3], mpI[3];
              vDry.getModelPosition(mpD);
              DriverInput dDry{}, dIce{};
              dDry.gear = dIce.gear = 3;
              SemiAutoOptions oDry{.front = 2.1, .grip = 1.0, .level = "balanced", .laneRule = "center", .throttleMode = "off"};
              SemiAutoOptions oIce{.front = 2.1, .grip = 0.40, .level = "balanced", .laneRule = "center", .throttleMode = "off"};
              cSemi.reset();
              SemiAutoState sDry, sIce;
              for (int i = 0; i < 16; i++) {
                dDry.brake = 0.0;
                dDry.steer = 0.0;
                sDry = cSemi.step(0.05, vDry, mpD, {}, dDry, oDry);
              }
              placeCity(vIce, 30.0, 0.0, 15.0);
              vIce.getModelPosition(mpI);
              cSemi.reset();
              for (int i = 0; i < 16; i++) {
                dIce.brake = 0.0;
                dIce.steer = 0.0;
                sIce = cSemi.step(0.05, vIce, mpI, {}, dIce, oIce);
              }
              CHECK(sIce.reqDecel > sDry.reqDecel + 0.5 && sIce.brakeAssist > sDry.brakeAssist + 0.15,
                    "ice grip widens headway and triggers stronger AEB than dry (dryReq=%.2f iceReq=%.2f dryBrk=%.2f iceBrk=%.2f)",
                    sDry.reqDecel, sIce.reqDecel, sDry.brakeAssist, sIce.brakeAssist);
              CHECK(!sIce.centerBiased, "center-lane bias is disabled on slippery ice road");
              cTraf.removeCar(lead);
            }
          }

          // 18. 3.0.0 Dynamic RuleMonitor country/wet/time speed limit adherence (e.g. 30 km/h temporary zone on 50 km/h street)
          {
            Vehicle vDyn(spec, ground);
            placeCity(vDyn, 30.0, 0.0, 13.5);  // ~49 km/h (legal on base 50, exceeds dynamic 30!)
            double mpDyn[3];
            vDyn.getModelPosition(mpDyn);
            cRules.context.onRoad = true;
            cRules.context.limit = 30.0;  // dynamic Zone 30 / wet override
            DriverInput dDyn{};
            dDyn.gear = 3;
            SemiAutoOptions oLim{.front = 2.1, .grip = 1.0, .level = "strong", .speedRule = "limit", .throttleMode = "off"};
            cSemi.reset();
            SemiAutoState sDyn;
            for (int i = 0; i < 14; i++) {
              dDyn.brake = 0.0;
              dDyn.throttle = 0.6;
              sDyn = cSemi.step(0.05, vDyn, mpDyn, {}, dDyn, oLim);
            }
            CHECK(sDyn.targetSpeed <= 30.0 / 3.6 + 0.3 && dDyn.brake > 0.1 && sDyn.reason == "limit",
                  "honors dynamic RuleMonitor context limit (target=%.2f brk=%.2f reason=%s)",
                  sDyn.targetSpeed * 3.6, dDyn.brake, sDyn.reason.c_str());
          }

          // 19. 3.0.0 Red-light & green-right-arrow protection from live RuleMonitor junction context
          {
            Vehicle vSig(spec, ground);
            placeCity(vSig, 30.0, 0.0, 13.5);
            double mpSig[3];
            vSig.getModelPosition(mpSig);
            cRules.context.junction = RuleContext::Junction{
                .dist = 26.0, .role = ROLE_PRIORITY, .ctrl = CTRL_SIGNALS, .signal = SIG_RED, .arrow = -2, .dark = false};
            DriverInput dRed{}, dArrow{};
            dRed.gear = dArrow.gear = 3;
            SemiAutoOptions oRed{.front = 2.1, .grip = 1.0, .level = "balanced", .speedRule = "limit", .throttleMode = "off"};
            cSemi.reset();
            SemiAutoState sRed;
            for (int i = 0; i < 14; i++) {
              dRed.throttle = 0.8;
              dRed.brake = 0.0;
              sRed = cSemi.step(0.05, vSig, mpSig, {}, dRed, oRed);
            }
            CHECK(dRed.throttle == 0.0 && dRed.brake > 0.35 && sRed.safeSpeed < 0.5 && sRed.reason == "signal",
                  "red light triggers AEB stop before stop line (thr=%.2f brk=%.2f safeV=%.2f reason=%s)",
                  dRed.throttle, dRed.brake, sRed.safeSpeed, sRed.reason.c_str());

            // Green right arrow + right indicator allows proceeding without false red-light braking
            cRules.context.junction->arrow = SIG_GREEN;
            SemiAutoOptions oArrow = oRed;
            oArrow.indicator = +1;
            cSemi.reset();
            SemiAutoState sArrow;
            for (int i = 0; i < 10; i++) {
              dArrow.throttle = 0.5;
              dArrow.brake = 0.0;
              sArrow = cSemi.step(0.05, vSig, mpSig, {}, dArrow, oArrow);
            }
            CHECK(dArrow.brake < 0.02 && sArrow.reason != "signal",
                  "green right arrow with right indicator clears red-light hold (brk=%.2f reason=%s)",
                  dArrow.brake, sArrow.reason.c_str());
          }

          // 20. 3.0.0 Amber-light dilemma zone & STOP-sign braking
          {
            Vehicle vAmb(spec, ground);
            placeCity(vAmb, 30.0, 0.0, 12.0);
            double mpAmb[3];
            vAmb.getModelPosition(mpAmb);
            SemiAutoOptions oStr{.front = 2.1, .grip = 1.0, .level = "strong", .speedRule = "limit", .throttleMode = "off"};

            // Far amber (36 m): comfortable decel ~2.1 m/s^2 <= 0.55*7.2 -> brakes calmly
            cRules.context.junction = RuleContext::Junction{
                .dist = 36.0, .role = ROLE_PRIORITY, .ctrl = CTRL_SIGNALS, .signal = SIG_AMBER, .arrow = -2, .dark = false};
            DriverInput dFar{};
            dFar.gear = 3;
            cSemi.reset();
            SemiAutoState sFar;
            for (int i = 0; i < 12; i++) {
              dFar.brake = 0.0;
              sFar = cSemi.step(0.05, vAmb, mpAmb, {}, dFar, oStr);
            }
            CHECK(dFar.brake > 0.15 && sFar.reason == "signal",
                  "far amber brakes smoothly for stop line (brk=%.2f reason=%s)", dFar.brake, sFar.reason.c_str());

            // Point-blank amber (6 m at 12 m/s): reqDecel ~17 m/s^2 -> clears intersection instead of slamming brakes
            cRules.context.junction->dist = 6.0;
            DriverInput dNear{};
            dNear.gear = 3;
            cSemi.reset();
            SemiAutoState sNear;
            for (int i = 0; i < 10; i++) {
              dNear.brake = 0.0;
              sNear = cSemi.step(0.05, vAmb, mpAmb, {}, dNear, oStr);
            }
            CHECK(dNear.brake < 0.02 && sNear.reason != "signal",
                  "point-blank amber does not slam brakes on the stop line (brk=%.2f reason=%s)",
                  dNear.brake, sNear.reason.c_str());

            // Unsignalized STOP sign (24 m ahead): brakes calmly to a halt in strong mode
            cRules.context.junction = RuleContext::Junction{
                .dist = 24.0, .role = ROLE_STOP, .ctrl = CTRL_SIGNS, .signal = -1, .arrow = -2, .dark = true};
            DriverInput dStop{};
            dStop.gear = 3;
            cSemi.reset();
            SemiAutoState sStop;
            for (int i = 0; i < 12; i++) {
              dStop.brake = 0.0;
              sStop = cSemi.step(0.05, vAmb, mpAmb, {}, dStop, oStr);
            }
            CHECK(dStop.brake > 0.20 && sStop.reason == "signal",
                  "unsignalized STOP sign triggers smooth stop braking (brk=%.2f reason=%s)",
                  dStop.brake, sStop.reason.c_str());
          }
        }
      }
    }
  }

  if (failures) {
    std::printf("semiauto_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("semiauto_test: ok");
  return 0;
}
