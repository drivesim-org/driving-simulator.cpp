// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Regression tests for three verified bugs:
 *
 *  1. BUG 1 (steering): responsive keyboard / analog curve calibrated around a
 *     ~21 m turning radius at 50 km/h, while preserving speed gentling and
 *     full-lock ramp responsiveness.  KeyK must only glance right; F5 toggles
 *     speedGentling.
 *  2. BUG 2 (Nürburgring world-collider isolation):  when Racing (or Off-Road)
 *     is active at +95 m / +85 m above Baunatal, ground-level world colliders,
 *     traffic, rail, services and StVO RuleMonitor must be suppressed so
 *     invisible obstacles never block the track and the car always launches
 *     cleanly from the grid and after resetToRoad().
 *  3. BUG 3 (w8_biturbo automatic gearbox): swapping the 460 PS petrol W8
 *     Bi-Turbo into a diesel automatic (Passat 1.9 TDI) must rescale automatic
 *     shift points to the 7250 rpm redline instead of inheriting ~3700 rpm
 *     diesel upshifts.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "game/game.h"
#include "input/input.h"
#include "input/steerfeel.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "physics/collision.h"
#include "sim/racing.h"
#include "sim/vehicle/carmodels.h"
#include "physics/vehicle/spec.h"
#include "sim/vehicle/tuning.h"
#include "physics/vehicle/vehicle.h"

using namespace fs;

namespace {

int gFailures = 0;

#define CHECK(cond, ...)                         \
  do {                                           \
    if (!(cond)) {                               \
      std::printf("FAIL %s: ", #cond);           \
      std::printf(__VA_ARGS__);                  \
      std::printf("\n");                         \
      gFailures++;                               \
    }                                            \
  } while (0)

struct FlatGround : Ground {
  double grip = 1.0;
  void sample(double, double, double, GroundSample& out) override {
    out.y = 0.0;
    out.nx = 0.0;
    out.ny = 1.0;
    out.nz = 0.0;
    out.grip = grip;
    out.rolling = 1.0;
  }
};

// ------------------------------------------------------------------------- BUG 1
void testSteerfeelCurve() {
  std::printf("BUG 1: steerfeel responsive curve & turning radii\n");
  const double v30 = 30.0 / 3.6;
  const double v50 = 50.0 / 3.6;
  const double v80 = 80.0 / 3.6;
  const double v120 = 120.0 / 3.6;
  const double v180 = 180.0 / 3.6;

  const SteerFeel car = steerFeel(COMPACT_CAR_AUTOMATIC);
  struct Case {
    const char* label;
    double speed;
  };
  for (const Case& c : {Case{"30 km/h", v30}, Case{"50 km/h", v50}, Case{"80 km/h", v80}, Case{"120 km/h", v120}, Case{"180 km/h", v180}}) {
    const double aKey = keyLateral(c.speed);
    const double lock = lockFor(car, aKey, c.speed);
    const double deltaRad = lock * car.maxWheelAngle;
    const double deltaDeg = deltaRad * 180.0 / std::numbers::pi;
    const double radius = car.wheelbase / std::tan(deltaRad);
    const double aAnalog = ANALOG_LATERAL;
    const double lockA = lockFor(car, aAnalog, c.speed);
    const double deltaADeg = lockA * car.maxWheelAngle * 180.0 / std::numbers::pi;
    const double radiusA = car.wheelbase / std::tan(lockA * car.maxWheelAngle);
    std::printf("  %-9s key: a=%.2f m/s^2, delta=%.2f deg, R=%.1f m | analog: delta=%.2f deg, R=%.1f m\n",
                c.label, aKey, deltaDeg, radius, deltaADeg, radiusA);
  }

  // Target mobile anchors
  const double a50 = keyLateral(v50);
  const double r50 = car.wheelbase / std::tan(lockFor(car, a50, v50) * car.maxWheelAngle);
  CHECK(a50 > 8.6 && a50 < 9.8, "50 km/h keyLateral=%.2f not in [8.6, 9.8]", a50);
  CHECK(r50 > 18.0 && r50 < 24.0, "50 km/h turning radius=%.1f m not ~21 m", r50);
  CHECK(keyLateral(v30) > 9.2, "30 km/h lateral %.2f too weak", keyLateral(v30));
  CHECK(keyLateral(v80) > 8.0 && keyLateral(v80) < 8.5, "80 km/h lateral %.2f ~8.2", keyLateral(v80));
  CHECK(keyLateral(v120) > 6.9 && keyLateral(v120) < 7.3, "120 km/h lateral %.2f ~7.1", keyLateral(v120));
  CHECK(keyLateral(v180) > 5.8 && keyLateral(v180) < 6.2, "180 km/h lateral %.2f ~6.0", keyLateral(v180));
  CHECK(lockFor(car, keyLateral(27.78), 27.78) < lockFor(car, keyLateral(2.78), 2.78),
        "must still be gentler at 100 km/h than at 10 km/h");
  CHECK(ANALOG_LATERAL == 10.5, "ANALOG_LATERAL=%g", ANALOG_LATERAL);

  // Snappy steering wheel ramp at 50 km/h (under ~0.35 s).
  double cur = 0;
  double toLock = -1;
  const double target50 = lockFor(car, a50, v50);
  for (int i = 0; i < 240; i++) {
    cur = keySteer(car, cur, 1, v50, 0, 1.0 / 240.0);
    if (toLock < 0 && std::abs(cur - target50) < 1e-5) toLock = (i + 1) / 240.0;
  }
  CHECK(toLock > 0.18 && toLock < 0.34, "50 km/h key ramp time=%.3f s", toLock);
  CHECK(std::abs(cur - target50) < 1e-6, "did not reach 50 km/h lock");

  // Simulated 50 km/h turn on a skidpad to measure actual lateral acceleration.
  FlatGround ground;
  Vehicle v(COMPACT_CAR_AUTOMATIC, ground);
  v.teleport(0, 0, 0, 0);
  v.resetDrivetrain(true);
  double maxLat = 0;
  double s = 0;
  for (int i = 0; i < 240 * 12; i++) {
    const double t = i / 240.0;
    if (t >= 1.0) s = keySteer(car, s, -1, v.speed, 0, 1.0 / 240.0);
    const double thr = std::clamp((v50 - v.speed) * 0.8 + 0.15, 0.0, 1.0);
    const double brk = std::clamp((v.speed - v50) * 0.5, 0.0, 1.0);
    v.step(1.0 / 240.0, {.steer = s, .throttle = thr, .brake = brk, .gear = 1});
    if (t > 6.0) maxLat = std::max(maxLat, std::abs(v.accLat));
  }
  std::printf("  simulated 50 km/h skidpad steady lateral accel: %.2f m/s^2 (speed %.1f km/h)\n", maxLat, v.speed * 3.6);
  CHECK(maxLat > 7.5 && maxLat < 10.5, "50 km/h simulated lateral accel %.2f out of range", maxLat);
}

// ------------------------------------------------------------------------- BUG 3
void testW8BiTurboAutoShift() {
  std::printf("BUG 3: w8_biturbo automatic gearbox shift schedule\n");
  const CarModel* pm = findCarModel("passat3bg");
  CHECK(pm != nullptr, "passat3bg model missing");
  if (!pm) return;
  const VehicleSpec baseAuto = carModelSpec(*pm, "automatic", 130);
  CHECK(baseAuto.auto_.has_value() && baseAuto.auto_->up[1] < 4500.0, "base TDI auto should use diesel shift schedule (up2=%.0f)",
        baseAuto.auto_ ? baseAuto.auto_->up[1] : -1.0);

  TuningSpec biturbo;
  biturbo.engine = "w8_biturbo";
  const VehicleSpec tuned = applyTuning(baseAuto, biturbo);
  CHECK(tuned.limiterRpm == 7250.0, "limiter=%.0f", tuned.limiterRpm);
  CHECK(tuned.auto_.has_value(), "w8_biturbo automatic spec missing auto_ schedule");
  if (tuned.auto_) {
    const auto& a = *tuned.auto_;
    std::printf("  w8_biturbo auto schedule: up={%.0f, %.0f}, down={%.0f, %.0f}, kickdown=%.0f\n",
                a.up[0], a.up[1], a.down[0], a.down[1], a.kickdownRpm);
    CHECK(a.up[1] >= 0.90 * 7250.0 && a.up[1] <= 0.96 * 7250.0, "WOT upshift %.0f not near 90..96%% of 7250", a.up[1]);
    CHECK(a.down[0] < a.down[1] && a.down[1] < a.up[1], "downshift schedule inconsistent");
    CHECK(a.kickdownRpm >= 0.78 * 7250.0 && a.kickdownRpm <= 0.90 * 7250.0, "kickdown %.0f out of range", a.kickdownRpm);
  }

  // Also verify w8_40 and stage3 rescale from the diesel base.
  TuningSpec w8Tune;
  w8Tune.engine = "w8_40";
  const VehicleSpec w8 = applyTuning(baseAuto, w8Tune);
  CHECK(w8.auto_.has_value() && w8.auto_->up[1] > 0.90 * w8.limiterRpm, "w8_40 upshift %.0f", w8.auto_ ? w8.auto_->up[1] : 0.0);
  TuningSpec st3Tune;
  st3Tune.engine = "stage3";
  const VehicleSpec st3 = applyTuning(baseAuto, st3Tune);
  // A diesel stage3 raises limiter 4700 -> 5350: its WOT upshift scales proportionally (3700 -> ~4212).
  const double expectedDieselUp = baseAuto.auto_->up[1] * (st3.limiterRpm / baseAuto.limiterRpm);
  CHECK(st3.auto_.has_value() && std::abs(st3.auto_->up[1] - expectedDieselUp) < 35.0,
        "diesel stage3 auto upshift %.0f not proportional to %.0f", st3.auto_ ? st3.auto_->up[1] : 0.0, expectedDieselUp);
  const VehicleSpec petrolSt3 = applyTuning(COMPACT_CAR_AUTOMATIC, st3Tune);
  CHECK(petrolSt3.auto_.has_value() && petrolSt3.auto_->up[1] > 0.90 * petrolSt3.limiterRpm, "petrol stage3 auto upshift %.0f",
        petrolSt3.auto_ ? petrolSt3.auto_->up[1] : 0.0);

  // Simulate full-throttle straight-line acceleration: gear 1 must wind up past ~6200 rpm
  // before upshifting (old diesel schedule shifted near ~3700-5300 rpm).
  FlatGround ground;
  Vehicle v(tuned, ground);
  v.awdActive = tuned.awd;
  v.teleport(0, 0.06, 0, 0);
  v.resetDrivetrain(true);
  double prevGear = 1;
  double rpmAtFirstShift = 0.0;
  double maxRpmGear1 = 0.0;
  for (int i = 0; i < 240 * 20; i++) {
    v.step(1.0 / 240.0, {.throttle = 1.0, .brake = 0.0, .gear = 1});
    if (v.gear == 1) maxRpmGear1 = std::max(maxRpmGear1, v.rpm);
    if (v.gear > prevGear && rpmAtFirstShift == 0.0) {
      rpmAtFirstShift = std::max(maxRpmGear1, v.rpm);
    }
    prevGear = v.gear;
  }
  std::printf("  simulated launch: peak gear-1 rpm %.0f, upshift around %.0f rpm, speed %.1f km/h\n",
              maxRpmGear1, rpmAtFirstShift, v.speed * 3.6);
  CHECK(maxRpmGear1 > 6100.0, "460 PS engine shifted too early (peak gear-1 rpm=%.0f)", maxRpmGear1);
  CHECK(rpmAtFirstShift > 6000.0 || rpmAtFirstShift == 0.0, "first upshift rpm=%.0f", rpmAtFirstShift);
}

// ------------------------------------------------------------------------- BUG 2
void testRacingIsolationAndLaunch() {
  std::printf("BUG 2: Nürburgring world-collider isolation & launch\n");
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("  SKIP: no map at %s\n", mapDir.c_str());
    return;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("fix_regressions_test", 640, 360)) {
    std::printf("  SKIP: no OpenGL ES here\n");
    return;
  }

  const dom::El root = dom::el("div");
  Game game(dom::el("canvas"), root);
  plat::native::wait(game.boot(URLSearchParams("?start=free")));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive" || !game.vehicle) return;
  for (int i = 0; i < 30; i++) picture();

  // Enter Racing through the real pause menu overlay.
  game.pause();
  game.openRacing();
  const auto button = [&](const std::string& label) {
    for (const dom::El& b : root.querySelectorAll(".overlay button"))
      if (dom::native::text(b).find(label) != std::string::npos) return b;
    return dom::El();
  };
  const dom::El go = button("Start race");
  CHECK(static_cast<bool>(go), "no Start race button in racing dialog");
  if (go) go.click();
  CHECK(game.racing && game.racing->active, "racing not active after start");
  if (!game.racing || !game.racing->active || !game.vehicle) return;

  const double sy = game.vehicle->pos[1];
  const double trackY = game.racing->track.atArc(0.0).y;
  std::printf("  entered race: state=%s spawnHold=%d handbrake=%.0f gear=%d carY=%.1f trackY=%.1f\n",
              game.state.c_str(), game.spawnHold ? 1 : 0, game.input->c.handbrake, game.input->c.gear, sy, trackY);
  CHECK(game.state == "drive", "state %s after clicking Start race", game.state.c_str());
  CHECK(!game.spawnHold, "spawnHold must be cleared on entering racing");
  CHECK(game.input->c.handbrake == 0, "handbrake %.0f must be cleared on entering racing", game.input->c.handbrake);
  CHECK(game.input->c.gear == 1, "gear %d must be D1/1 on entering racing", game.input->c.gear);
  CHECK(trackY > 60.0, "Nürburgring track should be elevated (+95 m), got %.1f", trackY);
  CHECK(std::abs(sy - trackY) < 12.0, "car Y %.1f far from elevated track Y %.1f", sy, trackY);

  // Inject a height-unbounded ground-level building footprint on top of the grid stretch
  // (simulating Baunatal buildings whose rings have y=NaN and apply at every height).
  const double gx = game.vehicle->pos[0], gz = game.vehicle->pos[2];
  std::vector<float> boxRing = {
      static_cast<float>(gx - 10.0), static_cast<float>(gz - 20.0),
      static_cast<float>(gx + 10.0), static_cast<float>(gz - 20.0),
      static_cast<float>(gx + 10.0), static_cast<float>(gz + 20.0),
      static_cast<float>(gx - 10.0), static_cast<float>(gz + 20.0),
  };
  static const std::vector<uint16_t> boxCounts = {4};
  CollisionSource cs;
  cs.key = "test:baunatal_footprint";
  cs.rings = &boxRing;
  cs.ringCounts = &boxCounts;
  game.collider->add(cs);
  // The footprint is registered unbounded in height: it blocks along its edge if consulted.
  bool hitEdge = false;
  for (double dist = 0.0; dist <= 30.0 && !hitEdge; dist += 1.0) {
    hitEdge = game.collider->blocked(gx, sy, gz - 20.0 + dist, game.vehicle->yaw, 0.1);
  }
  CHECK(hitEdge, "test collider edge should block if consulted");

  // Hold throttle through the countdown and launch; collider must be ignored while racing.
  game.input->press("KeyW", true);
  const double startS = game.racing->playerS;
  for (int i = 0; i < 600; i++) picture();
  game.input->press("KeyW", false);
  const double endS = game.racing->playerS;
  double ds = endS - startS;
  if (ds < -game.racing->track.totalLength * 0.5) ds += game.racing->track.totalLength;
  std::printf("  launch with overlapping footprint (front edge +20 m): countdown=%.2f s, moved along track=%.1f m, speed=%.1f km/h, damage=%.2f, spawnHold=%d, handbrake=%.0f\n",
              game.racing->countdown, ds, game.vehicle->speed * 3.6, game.vehicleHealth.totalDamage, game.spawnHold ? 1 : 0,
              game.input->c.handbrake);
  CHECK(game.racing->countdown <= 0.0, "countdown did not finish (%.2f)", game.racing->countdown);
  CHECK(ds > 32.0, "car blocked / did not launch past +20 m footprint edge (ds=%.1f m)", ds);
  CHECK(game.vehicle->speed > 15.0, "launch speed too low (%.1f m/s)", game.vehicle->speed);
  CHECK(game.vehicleHealth.totalDamage < 0.5, "invisible collider caused damage (%.2f)", game.vehicleHealth.totalDamage);
  CHECK(!game.spawnHold, "spawnHold re-engaged during race");

  // resetToRoad() while racing must keep the car elevated, ready to launch and ignore colliders.
  game.resetToRoad();
  CHECK(game.racing && game.racing->active, "resetToRoad ended racing");
  CHECK(!game.spawnHold, "resetToRoad left spawnHold on");
  CHECK(game.input->c.handbrake == 0, "resetToRoad left handbrake %.0f", game.input->c.handbrake);
  CHECK(game.input->c.gear == 1, "resetToRoad left gear %d", game.input->c.gear);
  CHECK(game.vehicle->pos[1] > 60.0, "resetToRoad dropped car below elevated track (y=%.1f)", game.vehicle->pos[1]);
  const double rs0 = game.racing->playerS;
  game.input->press("KeyW", true);
  for (int i = 0; i < 180; i++) picture();
  game.input->press("KeyW", false);
  double rds = game.racing->playerS - rs0;
  if (rds < -game.racing->track.totalLength * 0.5) rds += game.racing->track.totalLength;
  CHECK(rds > 4.0 && game.vehicle->speed > 5.0, "car failed to launch after racing resetToRoad (ds=%.1f m, v=%.1f m/s)", rds, game.vehicle->speed);
  CHECK(game.vehicleHealth.totalDamage < 0.5, "resetToRoad launch caused damage (%.2f)", game.vehicleHealth.totalDamage);

  // Clear test collider.
  game.collider->remove("test:baunatal_footprint");
}

}  // namespace

int main() {
  testSteerfeelCurve();
  testW8BiTurboAutoShift();
  testRacingIsolationAndLaunch();
  if (gFailures > 0) {
    std::printf("fix_regressions_test: %d failure(s)\n", gFailures);
    return 1;
  }
  std::printf("fix_regressions_test: ok\n");
  return 0;
}
