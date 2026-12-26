// LINK: sim render engine world core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * RWD Burnout & Donut hero car test suite:
 *  - Verifies BMW E39 M5 (400 PS) registration, RWD + LSD spec, and asset/shape mapping.
 *  - Standing burnout (brake-stand / front line-lock): both rear wheels spin violently
 *    while vehicle speed stays low.
 *  - Full 360-degree donut: steering full lock + throttle spins the car >= 360 deg
 *    inside a tight circle with sustained rear slip and no instability.
 *  - Burnout smoke/skidmarks/screech triggering at v ~ 0.
 *  - Zero regression on FWD cars (no rear line-lock bleed).
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "render/carshapes.h"
#include "render/skidmarks.h"
#include "render/vehiclestream.h"
#include "render/wheelfx.h"
#include "sim/vehicle/carmodels.h"
#include "physics/vehicle/index.h"
#include "tests/vehicle_harness.h"

using namespace fs;
using namespace fs::harness;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

bool finiteVehicle(const Vehicle& v) {
  for (double x : v.pos) if (!std::isfinite(x)) return false;
  for (double x : v.vel) if (!std::isfinite(x)) return false;
  for (double x : v.angVel) if (!std::isfinite(x)) return false;
  for (double x : v.quat) if (!std::isfinite(x)) return false;
  if (!std::isfinite(v.speed) || !std::isfinite(v.yaw) || !std::isfinite(v.upright)) return false;
  for (const WheelState& wh : v.wheels)
    if (!std::isfinite(wh.omega) || !std::isfinite(wh.skid) || !std::isfinite(wh.slipRatio)) return false;
  return true;
}

void testModelMeta() {
  test("e39m5: registered hero car, RWD, ~400 PS, LSD, maps to dedicated e39m5 asset");
  const CarModel* m = findCarModel("e39m5");
  CHECK(m != nullptr, "findCarModel(\"e39m5\")");
  if (!m) return;
  const CarModel* inList = nullptr;
  for (const CarModel& cm : carModels())
    if (cm.id == "e39m5") inList = &cm;
  CHECK(inList == m, "e39m5 in carModels()");
  CHECK(m->spec.rearDrive, "e39m5 rearDrive");
  CHECK(m->spec.awd == false, "e39m5 RWD not AWD");
  CHECK(m->spec.lsdLock > 0.5 && m->spec.lsdLock <= 1.0, "e39m5 lsdLock=%.2f", m->spec.lsdLock);
  CHECK(m->spec.gearRatios.size() == 6, "6-speed Getrag");
  CHECK(std::fabs(m->spec.finalDrive - 3.15) < 1e-9, "finalDrive=%.2f", m->spec.finalDrive);
  CHECK(std::fabs(m->spec.limiterRpm - 7000) < 1e-9, "limiter=%.0f", m->spec.limiterRpm);
  CHECK(std::fabs(m->spec.mass - 1795) < 1e-9, "mass=%.0f", m->spec.mass);
  CHECK(std::fabs(peakPowerPs(m->spec) - 400.0) < 2.0, "peak power=%.1f PS", peakPowerPs(m->spec));
  CHECK(VehicleStream::carAssetId("e39m5") == "e39m5", "carAssetId(e39m5)=e39m5");
  const CarDims* d = carModelDims("e39m5");
  CHECK(d && d->shape && std::string(d->shape->id) == "e39m5", "procedural shape id e39m5");
  std::printf("  model: %s, %.1f PS, mass %.0f kg, lsd %.2f, asset=%s\n", m->name.c_str(), peakPowerPs(m->spec), m->spec.mass,
              m->spec.lsdLock, VehicleStream::carAssetId("e39m5").c_str());
}

void testStandingBurnout() {
  test("e39m5 standing burnout: brake-stand holds nose, both rear wheels spin > 57 km/h");
  const CarModel* m = findCarModel("e39m5");
  CHECK(m != nullptr, "findCarModel");
  if (!m) return;
  const VehicleSpec spec = carModelSpec(*m, "manual", 400);
  PlaneGround g;
  Vehicle v = makeCar(g, spec);
  // Select 1st gear with clutch pressed briefly, then release with throttle + brake.
  run(v, 0.2, [] { return DriverInput{.clutch = 1, .gear = 1}; });
  double maxSpeed = 0;
  double maxRearSurf = 0;
  double maxRearSlip = 0;
  double maxSkid = 0;
  double sumRearSurf = 0;
  double sumSpeed = 0;
  int samples = 0;
  run(
      v, 2.5,
      [] { return DriverInput{.throttle = 1.0, .brake = 0.75, .gear = 1}; },
      [&](double t, Vehicle& c) {
        const double surfL = std::fabs(c.wheels[2].omega) * c.spec.wheelRadius;
        const double surfR = std::fabs(c.wheels[3].omega) * c.spec.wheelRadius;
        const double spd = std::fabs(c.speed);
        if (t > 0.3) {
          maxSpeed = std::max(maxSpeed, spd);
          maxRearSurf = std::max(maxRearSurf, std::min(surfL, surfR));
          maxRearSlip = std::max(maxRearSlip, std::max(std::fabs(c.wheels[2].slipRatio), std::fabs(c.wheels[3].slipRatio)));
          maxSkid = std::max(maxSkid, std::max(c.wheels[2].skid, c.wheels[3].skid));
          sumRearSurf += 0.5 * (surfL + surfR);
          sumSpeed += spd;
          samples++;
        }
        CHECK(finiteVehicle(c), "finite at t=%.2f", t);
      });
  const double avgRearSurf = samples ? sumRearSurf / samples : 0;
  const double avgSpeed = samples ? sumSpeed / samples : 0;
  std::printf("  burnout: avg speed=%.2f m/s (max %.2f), avg rear surf=%.1f m/s (max %.1f, %.0f rpm, %.0f km/h), max slip=%.2f, skid=%.2f\n",
              avgSpeed, maxSpeed, avgRearSurf, maxRearSurf, maxRearSurf / spec.wheelRadius * 30.0 / M_PI, maxRearSurf * 3.6, maxRearSlip, maxSkid);
  CHECK(maxSpeed < 4.0, "burnout car speed stays < 4.0 m/s (max %.2f)", maxSpeed);
  CHECK(maxRearSurf > 16.0, "both rear wheels spin > 16 m/s (got %.2f m/s / %.1f km/h)", maxRearSurf, maxRearSurf * 3.6);
  CHECK(maxRearSlip > 0.2, "rear slip ratio high (%.2f)", maxRearSlip);
  CHECK(maxSkid > 0.5, "rear skid telemetry high for smoke/audio (%.2f)", maxSkid);

  // FWD regression: COMPACT_CAR holding throttle+brake should NOT get rear line-lock bleed (rear stays ~0).
  PlaneGround g2;
  Vehicle fwd = makeCar(g2, COMPACT_CAR);
  run(fwd, 0.2, [] { return DriverInput{.clutch = 1, .gear = 1}; });
  double fwdMaxRear = 0;
  run(
      fwd, 1.5, [] { return DriverInput{.throttle = 1.0, .brake = 0.75, .gear = 1}; },
      [&](double, Vehicle& c) { fwdMaxRear = std::max(fwdMaxRear, std::fabs(c.wheels[3].omega) * c.spec.wheelRadius); });
  std::printf("  FWD regression: rear wheel speed with brake+throttle = %.3f m/s\n", fwdMaxRear);
  CHECK(fwdMaxRear < 0.5, "FWD rear wheels remain braked (%.2f m/s)", fwdMaxRear);
}

void testDonut() {
  test("e39m5 full 360-degree donut: full lock + throttle spins >= 360 deg in tight circle");
  const CarModel* m = findCarModel("e39m5");
  CHECK(m != nullptr, "findCarModel");
  if (!m) return;
  const VehicleSpec spec = carModelSpec(*m, "manual", 400);
  PlaneGround g;
  Vehicle v = makeCar(g, spec);
  run(v, 0.2, [] { return DriverInput{.clutch = 1, .gear = 1}; });
  double totalYaw = 0;
  double prevYaw = v.yaw;
  double maxRadius = 0;
  double maxSpeed = 0;
  double maxRearSlip = 0;
  double avgRearSlip = 0;
  double maxLat = 0;
  double minUpright = 1;
  int slipSamples = 0;
  int samples = 0;
  struct Pt {
    double t, x, z, yaw, speed, rl, rr;
  };
  std::vector<Pt> trace;
  double first360 = -1;
  run(
      v, 6.0,
      [] { return DriverInput{.steer = 1.0, .throttle = 1.0, .gear = 1}; },
      [&](double t, Vehicle& c) {
        double dy = c.yaw - prevYaw;
        while (dy > M_PI) dy -= 2 * M_PI;
        while (dy < -M_PI) dy += 2 * M_PI;
        totalYaw += dy;
        prevYaw = c.yaw;
        if (first360 < 0 && std::fabs(totalYaw) >= 2 * M_PI) first360 = t;
        const double slipL = std::fabs(c.wheels[2].slipRatio);
        const double slipR = std::fabs(c.wheels[3].slipRatio);
        const double rSlip = 0.5 * (slipL + slipR);
        if (t > 1.0) {
          maxRearSlip = std::max(maxRearSlip, rSlip);
          avgRearSlip += rSlip;
          slipSamples++;
        }
        maxSpeed = std::max(maxSpeed, std::fabs(c.speed));
        maxLat = std::max(maxLat, std::fabs(c.accLat));
        minUpright = std::min(minUpright, c.upright);
        trace.push_back(Pt{t, c.pos[0], c.pos[2], c.yaw, c.speed, c.wheels[2].omega * c.spec.wheelRadius, c.wheels[3].omega * c.spec.wheelRadius});
        samples++;
        CHECK(finiteVehicle(c), "finite at t=%.2f", t);
      });
  avgRearSlip = slipSamples ? avgRearSlip / slipSamples : 0;
  // Compute donut center from the second half of trace and max radius from it.
  double cx = 0, cz = 0;
  int nC = 0;
  for (const Pt& p : trace) {
    if (p.t >= 1.5) {
      cx += p.x;
      cz += p.z;
      nC++;
    }
  }
  if (nC > 0) {
    cx /= nC;
    cz /= nC;
  }
  for (const Pt& p : trace) {
    if (p.t >= 1.5) {
      maxRadius = std::max(maxRadius, std::hypot(p.x - cx, p.z - cz));
    }
  }
  std::printf("  donut: totalYaw=%.2f rad (%.0f deg), first360=%.2f s, center=(%.2f,%.2f), maxRadius=%.2f m, maxSpeed=%.2f m/s, avgSlip=%.2f, maxSlip=%.2f, maxLat=%.1f m/s^2, minUpright=%.2f\n",
              totalYaw, totalYaw * 180 / M_PI, first360, cx, cz, maxRadius, maxSpeed, avgRearSlip, maxRearSlip, maxLat, minUpright);
  // Print sample trajectory every ~0.5s for diagnostics
  for (const Pt& p : trace) {
    static int k = 0;
    if (fmod(p.t, 0.5) < 0.005) {
      std::printf("    t=%.1f pos=(%.2f,%.2f) yaw=%.1f deg v=%.2f rl=%.1f rr=%.1f\n", p.t, p.x, p.z, p.yaw * 180 / M_PI, p.speed, p.rl, p.rr);
      (void)k;
    }
  }
  CHECK(std::fabs(totalYaw) >= 2 * M_PI - 1e-3, "total yaw >= 360 deg (got %.2f rad)", totalYaw);
  CHECK(first360 > 0 && first360 <= 6.0, "completed 360 deg within 6 s (t=%.2f)", first360);
  CHECK(maxRadius < 14.0, "donut circle max radius < 14 m (got %.2f m)", maxRadius);
  CHECK(maxRearSlip > 0.2 && avgRearSlip > 0.15, "sustained rear slip (avg %.2f, max %.2f)", avgRearSlip, maxRearSlip);
  CHECK(minUpright > 0.9, "stays upright (%.2f)", minUpright);
}

void testBurnoutFx() {
  test("burnout effects: smoke, skidmarks and screech trigger at v ~ 0");
  const CarModel* m = findCarModel("e39m5");
  CHECK(m != nullptr, "findCarModel");
  if (!m) return;
  const VehicleSpec spec = carModelSpec(*m, "manual", 400);
  PlaneGround g;
  Vehicle v = makeCar(g, spec);
  run(v, 0.2, [] { return DriverInput{.clutch = 1, .gear = 1}; });
  run(v, 1.2, [] { return DriverInput{.throttle = 1.0, .brake = 0.75, .gear = 1}; });
  // Check SkidMarks::strength and WheelFx::smokeRate at standing burnout
  double strength = 0;
  for (const WheelState& wh : v.wheels) strength = std::max(strength, SkidMarks::strength(wh, spec.slipRatioPeak, v.speed));
  const double rate = WheelFx::smokeRate(strength, 0.0);
  std::printf("  standing burnout v=%.2f m/s: skidStrength=%.2f smokeRate=%.1f/s/wheel\n", v.speed, strength, rate);
  CHECK(strength > 0.5, "skid strength > 0.5 at standing burnout (%.2f)", strength);
  CHECK(rate > 20.0, "smoke rate > 20/s/wheel at standing burnout (%.1f)", rate);
  // Run WheelFx for 1 s with sliding wheels and confirm particles spawn and persist
  WheelFx fx;
  WheelFx::Input in;
  in.speed = v.speed;
  in.yaw = v.yaw;
  in.wet = 0;
  in.snow = 0;
  for (size_t i = 0; i < 4; i++) {
    const WheelState& wh = v.wheels[i];
    const double slipSpeed = std::fabs(wh.omega * spec.wheelRadius);
    in.wheels[i] = WheelFx::Wheel{.contact = wh.contact,
                                  .x = wh.hx,
                                  .y = wh.hy - spec.wheelRadius,
                                  .z = wh.hz,
                                  .slide = SkidMarks::strength(wh, spec.slipRatioPeak, v.speed),
                                  .slip = wh.slipRatio,
                                  .hard = true,
                                  .water = 0,
                                  .slipSpeed = slipSpeed};
  }
  for (int i = 0; i < 60; i++) fx.update(1.0 / 60, &in);
  CHECK(fx.count(0) > 25, "WheelFx thick smoke particles spawned during burnout (%d)", fx.count(0));
  // Lay skidmarks while creeping / turning at low speed
  SkidMarks marks;
  int maxMarks = 0;
  for (int i = 0; i < 480; i++) {
    v.step(DT, DriverInput{.steer = 0.35, .throttle = 1.0, .brake = 0.35, .gear = 1});
    if (i % 4 == 0) {
      SkidMarks::Wheels w;
      w.wheels = &v.wheels;
      w.wheelRadius = spec.wheelRadius;
      w.width = 0.24;
      w.slipRatioPeak = spec.slipRatioPeak;
      w.speed = v.speed;
      marks.update(i * DT, w, nullptr);
      maxMarks = std::max(maxMarks, marks.count());
    }
  }
  CHECK(maxMarks > 4, "SkidMarks laid twin rear ribbons during low-speed burnout (count=%d)", maxMarks);
  std::printf("  fx: WheelFx smoke=%d, SkidMarks quads=%d\n", fx.count(0), maxMarks);
}

void testStraightAccel() {
  test("e39m5 straight-line sprint reaches 100 km/h in reasonable time");
  const CarModel* m = findCarModel("e39m5");
  CHECK(m != nullptr, "findCarModel");
  if (!m) return;
  {
    const VehicleSpec spec = carModelSpec(*m, "manual", 400);
    PlaneGround g;
    Vehicle v = makeCar(g, spec);
    sprintDriver d(spec.limiterRpm * 0.93);
    double t100 = -1;
    bool stalled = false;
    double maxYaw = 0;
    for (double t = 0; t < 12; t += DT) {
      const DriverInput inp = d(t, v);
      v.step(DT, inp);
      if (v.stalledEvent) stalled = true;
      if (t100 < 0 && v.speed * 3.6 >= 100) t100 = t;
      maxYaw = std::max(maxYaw, std::fabs(v.yaw));
    }
    std::printf("  manual sprintDriver: 0-100 = %.2f s, final v=%.1f km/h, stalled=%d, maxYaw=%.2f deg, gear=%d\n", t100, v.speed * 3.6, stalled ? 1 : 0,
                maxYaw * 180 / M_PI, v.gear);
    CHECK(t100 > 0 && t100 < 10.0, "manual sprint reaches 100 km/h (t100=%.2f)", t100);
    CHECK(maxYaw < 0.35, "sprint stays straight (max yaw %.1f deg)", maxYaw * 180 / M_PI);
  }
}

}  // namespace

int main() {
  std::printf("rwd_burnout_donut_test\n");
  testModelMeta();
  testStandingBurnout();
  testDonut();
  testBurnoutFx();
  testStraightAccel();
  if (failures > 0) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("rwd_burnout_donut_test: ok\n");
  return 0;
}
