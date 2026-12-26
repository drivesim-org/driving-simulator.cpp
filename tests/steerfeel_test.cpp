// LINK: input sim game world core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tests/vehicle/steerfeel.test.ts @ v1.7.7
/**
 * How the keys and the steering bar steer (input/steerfeel.h): a car as
 * before; the truck and the bus with a slow steering wheel and gentle turns
 * at speed – driven with the real vehicles, the turning rate measured.
 *
 * (The original's third case drives the articulated lorry – sim/semitrailer.ts,
 * with TRACTOR_UNIT and SEMI_TRAILER –, which is not part of 2.0.0: it is not
 * here, and the lorries of the second case are the truck and the bus.)
 */
#include <cmath>
#include <string>

#include "input/steerfeel.h"
#include "sim/vehicle/fleet.h"
#include "physics/vehicle/index.h"
#include "tests/vehicle_harness.h"

using namespace fs;
using namespace fs::harness;

namespace {

const double TO_DEG = 180 / std::numbers::pi;

struct Turn {
  /** seconds from the first touch to the lock asked for */
  double toLock = 0;
  /** the fastest the steering wheel turned (°/s) */
  double wheelSpeed = 0;
  /** yaw rate after 6 s (°/s) and lateral acceleration (m/s²) */
  double yawRate = 0;
  double lateral = 0;
  /** the steering input at the end */
  double steer = 0;
};

/** Drive at `speed` (m/s), then hold the bar (or the key) fully left for 6 s. */
Turn turn(const VehicleSpec& spec, double speed, const std::string& how) {
  PlaneGround g;
  Vehicle v = makeCar(g, spec);
  v.vel[2] = -speed;
  const SteerFeel f = steerFeel(spec);
  double steer = 0;
  double toLock = -1;
  double wheelSpeed = 0;
  const int steps = static_cast<int>(jsRound(7 / DT));
  for (int i = 0; i < steps; i++) {
    const double time = i * DT;
    const double before = steer;
    if (time >= 1) {
      steer = how == "touch" ? analogSteer(f, steer, -1, v.speed, DT, 4) : keySteer(f, steer, -1, v.speed, 0, DT);
      const double want = -lockFor(f, how == "touch" ? ANALOG_LATERAL : keyLateral(v.speed), std::abs(v.speed));
      if (toLock < 0 && std::abs(steer - want) < 0.01) toLock = time - 1;
    }
    wheelSpeed = jsMax(wheelSpeed, (std::abs(steer - before) / DT) * spec.maxWheelAngle * spec.steeringRatio * TO_DEG);
    DriverInput inp;
    inp.gear = 1;
    inp.steer = steer;
    inp.throttle = jsMin(1, jsMax(0, (speed - v.speed) * 0.5));
    inp.brake = jsMin(1, jsMax(0, (v.speed - speed) * 0.3));
    v.step(DT, inp);
  }
  return Turn{toLock, wheelSpeed, std::abs(v.angVel[1]) * TO_DEG, std::abs(v.angVel[1] * v.speed), steer};
}

}  // namespace

int main() {
  test("a car steers as before: no limit on the steering speed, a car's lateral acceleration");
  {
    const SteerFeel f = steerFeel(COMPACT_CAR_AUTOMATIC);
    FS_OK(f.lateral == 1);
    FS_OK(f.rate == JS_INF);
    // the bar winds the lock on within a quarter of a second, as it always did
    const Turn r = turn(COMPACT_CAR_AUTOMATIC, 3, "touch");
    ok(r.toLock > 0.2 && r.toLock < 0.3, jsStr(r.toLock));
  }

  // BUG 1 regression: the keyboard curve is responsive in town and around 50 km/h (~21 m radius),
  // stays progressive at motorway speeds, and is still gentler at 100 km/h than at 10 km/h.
  test("the keys: agile town steering (~21 m turning radius at 50 km/h) and progressive speed-gentling");
  {
    const SteerFeel car = steerFeel(COMPACT_CAR_AUTOMATIC);
    // keyLateral curve anchors (m/s^2)
    ok(std::abs(keyLateral(13.89) - 9.15) < 0.25, "keyLateral(50 km/h) ~9.15: " + jsStr(keyLateral(13.89)));
    ok(keyLateral(22.22) > 8.0 && keyLateral(22.22) < 8.5, "keyLateral(80 km/h) ~8.23: " + jsStr(keyLateral(22.22)));
    ok(keyLateral(33.33) > 6.9 && keyLateral(33.33) < 7.3, "keyLateral(120 km/h) ~7.11: " + jsStr(keyLateral(33.33)));
    ok(keyLateral(50.0) > 5.8 && keyLateral(50.0) < 6.2, "keyLateral(180 km/h) ~6.00: " + jsStr(keyLateral(50.0)));
    ok(lockFor(car, keyLateral(27.78), 27.78) < lockFor(car, keyLateral(2.78), 2.78), "still gentler at 100 km/h than at 10 km/h");

    // Simulated 50 km/h (13.89 m/s) keyboard turn: reaches lock quickly and corners around 21 m radius.
    const double v50 = 50.0 / 3.6;
    const double a50 = keyLateral(v50);
    const double lock50 = lockFor(car, a50, v50);
    const double delta50 = lock50 * car.maxWheelAngle;
    const double radius50 = car.wheelbase / std::tan(delta50);
    ok(lock50 > 0.18 && lock50 < 0.26, "50 km/h key lock: " + jsStr(lock50));
    ok(radius50 > 18.0 && radius50 < 24.0, "50 km/h turning radius ~21 m: " + jsStr(radius50));
    ok(a50 > 8.6 && a50 < 9.8, "50 km/h lateral target ~9.15 m/s^2: " + jsStr(a50));

    // Snappy ramp: within 0.35 s of key press at 50 km/h the steering is at target lock.
    double cur = 0;
    for (int i = 0; i < static_cast<int>(0.35 / DT); i++) cur = keySteer(car, cur, 1, v50, 0, DT);
    ok(std::abs(cur - lock50) < 1e-6, "50 km/h key ramp reaches lock in ~0.26 s: " + jsStr(cur));

    // Analog stick / touch bar lock at 50 km/h approaches full street grip (10.5 m/s^2).
    const double lockAnalog50 = lockFor(car, ANALOG_LATERAL, v50);
    const double radiusAnalog50 = car.wheelbase / std::tan(lockAnalog50 * car.maxWheelAngle);
    FS_OK(ANALOG_LATERAL == 10.5);
    ok(radiusAnalog50 > 16.0 && radiusAnalog50 < 21.0, "50 km/h analog turning radius ~18.4 m: " + jsStr(radiusAnalog50));

    // Simulated full turn at 50 km/h (keyboard lock held for 6 s) produces ~9 m/s^2 of lateral accel.
    const Turn r50 = turn(COMPACT_CAR_AUTOMATIC, v50, "key");
    ok(r50.toLock > 0.18 && r50.toLock < 0.34, "50 km/h key toLock ~0.26 s: " + jsStr(r50.toLock));
    ok(r50.lateral > 7.5 && r50.lateral < 10.5, "50 km/h steady cornering lateral accel: " + jsStr(r50.lateral));

    // Highway lock shrinks progressively (120 km/h ~7.1 m/s^2, 180 km/h ~6.0 m/s^2).
    const double lock120 = lockFor(car, keyLateral(120.0 / 3.6), 120.0 / 3.6);
    const double lock180 = lockFor(car, keyLateral(180.0 / 3.6), 180.0 / 3.6);
    ok(lock120 > lock180 && lock180 > 0.008, "120/180 km/h locks: " + jsStr(lock120) + " / " + jsStr(lock180));
  }

  test("the lorries: a slow steering wheel, gentle turns at speed");
  for (const VehicleSpec* spec : {&TRUCK, &BUS}) {
    const SteerFeel f = steerFeel(*spec);
    ok(std::abs(f.lateral - LORRY_LATERAL) < 1e-9, spec->name);
    // the steering wheel at no more than about 1.4 turns a second
    ok(f.rate * spec->maxWheelAngle * spec->steeringRatio * TO_DEG <= 501, spec->name);
  }

  test("the steering sensitivity: a sharper feel asks for more lock, never past full lock");
  {
    const double speed = 8;   // m/s – a town turn, where the keys wind on meaningful lock
    const double gentle = keySteer(steerFeel(COMPACT_CAR_AUTOMATIC, 2.63, 0.576, 0.5), 0, 1, speed, 0, 0.5);
    const double asBuilt = keySteer(steerFeel(COMPACT_CAR_AUTOMATIC, 2.63, 0.576, 1), 0, 1, speed, 0, 0.5);
    const double sharp = keySteer(steerFeel(COMPACT_CAR_AUTOMATIC, 2.63, 0.576, 2), 0, 1, speed, 0, 0.5);
    // more sensitivity -> more lock for the same input at the same speed
    ok(gentle < asBuilt, jsStr(gentle) + " < " + jsStr(asBuilt));
    ok(asBuilt < sharp, jsStr(asBuilt) + " < " + jsStr(sharp));
    // but never more than full lock, however sharp
    const double full = keySteer(steerFeel(COMPACT_CAR_AUTOMATIC, 2.63, 0.576, 8), 0, 1, speed, 0, 0.5);
    ok(full <= 1, "never past full lock: " + jsStr(full));
    // the default feel (sens 1) is unchanged by building one without a sens
    FS_OK(steerFeel(COMPACT_CAR_AUTOMATIC).sens == 1);
  }

  // (issue #4 items 8, 9)
  test("the sensitivity now scales the steering bar and a gamepad's stick too");
  {
    const double speed = 25;   // m/s – on the motorway, where the shaping bites
    SteerFeel gentle = steerFeel(COMPACT_CAR_AUTOMATIC);
    gentle.sens = 0.5;
    SteerFeel sharp = steerFeel(COMPACT_CAR_AUTOMATIC);
    sharp.sens = 2;
    const double g = analogSteer(gentle, 0, 1, speed, 0.5, 4);
    const double s = analogSteer(sharp, 0, 1, speed, 0.5, 4);
    ok(g < s, "gentler sens gives less lock at speed: " + jsStr(g) + " < " + jsStr(s));
    // …and never past full lock, however sharp
    SteerFeel very = steerFeel(COMPACT_CAR_AUTOMATIC);
    very.sens = 8;
    ok(analogSteer(very, 0, 1, speed, 0.5, 4) <= 1, "never past full lock");
  }

  test("speed-gentling off: the full lock stays available at speed (settings speedGentle)");
  {
    const double speed = 30;   // m/s – where the gentle feel would leave only a sliver of lock
    SteerFeel gentle = steerFeel(COMPACT_CAR_AUTOMATIC);
    const double withIt = lockFor(gentle, ANALOG_LATERAL, speed);
    gentle.speedGentle = false;
    const double without = lockFor(gentle, ANALOG_LATERAL, speed);
    // off: full lock at every speed; on: much reduced at speed
    FS_OK(without == 1);
    ok(withIt < 0.5, "the gentle feel reduces the lock at speed: " + jsStr(withIt));
    // the keys honour it too: the lock they wind on toward reaches full (ramp over a few steps)
    SteerFeel keys = steerFeel(COMPACT_CAR_AUTOMATIC);
    keys.speedGentle = false;
    double cur = 0;
    for (int i = 0; i < 30; i++) cur = keySteer(keys, cur, 1, speed, 0, 0.5);
    ok(cur >= 0.9, "the keys wind on to full lock at speed when gentling is off: " + jsStr(cur));
    // the default feel has it on
    FS_OK(steerFeel(COMPACT_CAR_AUTOMATIC).speedGentle);
  }

  std::printf("steerfeel_test: ok\n");
  return 0;
}
