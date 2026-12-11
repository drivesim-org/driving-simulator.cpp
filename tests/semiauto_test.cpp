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
#include "sim/vehicle/index.h"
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
    }
  }

  if (failures) {
    std::printf("semiauto_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("semiauto_test: ok");
  return 0;
}
