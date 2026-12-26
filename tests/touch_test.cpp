// LINK: input ui reality engine game sim world core platform geo net
// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tests/ui/tiltsteer.test.ts @ v1.7.7
/**
 * The phone's controls (src/ui): steering by tilt – the phone's left/right tilt
 * as the steer −1 … +1, calibrated at the moment it was switched on –, and then,
 * driven through the page as a player's fingers drive them: the tilt steering's
 * listeners and its permission, the stick on the screen, a tap on the vehicle's
 * screen and a tap on the world.
 */
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "game/settings.h"
#include "game/spawnplace.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/native/sensors_native.h"
#include "platform/plat.h"
#include "render/navscreen.h"
#include "ui/screentap.h"
#include "input/tiltsteer.h"
#include "input/touchstick.h"
#include "ui/worldtap.h"

using namespace fs;

namespace {

bool near(double a, double b, double eps = 1e-9) { return std::abs(a - b) < eps; }

void test(const char* name) { std::printf("  %s\n", name); }

// --- tests/ui/tiltsteer.test.ts ------------------------------------------------------

void tiltArithmetic() {
  test("the calibrated angle is straight ahead: no steer");
  assert(steerFromTilt(12, 12) == 0);
  assert(steerFromTilt(0, 0) == 0);

  test("tilted right turns right, tilted left turns left");
  assert(steerFromTilt(TILT_DEG, 0) > 0);    // 30° right = full lock right
  assert(steerFromTilt(-TILT_DEG, 0) < 0);   // 30° left = full lock left
  assert(steerFromTilt(10, 0) > 0);
  assert(steerFromTilt(-10, 0) < 0);

  test("TILT_DEG of tilt is full lock, and more is clipped");
  assert(steerFromTilt(TILT_DEG, 0) == 1);
  assert(steerFromTilt(-TILT_DEG, 0) == -1);
  assert(steerFromTilt(TILT_DEG * 3, 0) == 1);
  assert(steerFromTilt(-TILT_DEG * 3, 0) == -1);
  // half the tilt is half the lock
  assert(std::abs(steerFromTilt(TILT_DEG / 2, 0) - 0.5) < 1e-9);

  test("calibration shifts with the held angle");
  // held at 15° when switched on: 15° is straight, 30° is 15° of turn
  assert(steerFromTilt(15, 15) == 0);
  assert(steerFromTilt(30, 15) > 0);
  assert(steerFromTilt(0, 15) < 0);

  test("a device that reports nothing (null gamma) does not steer");
  assert(steerFromTilt(JS_NAN, 0) == 0);
}

// --- the page a player holds -----------------------------------------------------------

/** a page with the game's #ui element in it, a clock that the test moves, a phone */
dom::El page() {
  dom::native::reset();
  plat::native::resetSensors();
  plat::native::manualClock(true);
  plat::native::setCoarsePointer(true);
  plat::native::setViewport(800, 600);
  dom::El ui = dom::el("div");
  ui.id("ui");
  dom::body().append(ui);
  dom::native::setRect(ui, dom::Rect{0, 0, 800, 600});
  return ui;
}

dom::Event pointer(const std::string& type, const std::string& pointerType, int id, double x, double y, int button = 0) {
  dom::Event e;
  e.type = type;
  e.pointerType = pointerType;
  e.pointerId = id;
  e.clientX = x;
  e.clientY = y;
  e.button = button;
  return e;
}

/** send it; false: a handler prevented the default */
bool send(const dom::El& to, dom::Event e) { return dom::native::dispatch(to, e); }

/** the phone is held at these angles (an event of the orientation sensor) */
void tilt(double gamma, double beta) {
  dom::Event e;
  e.type = "deviceorientation";
  e.gamma = gamma;
  e.beta = beta;
  e.hasOrientation = true;
  dom::native::dispatch(dom::window(), e, false);
}

/** send an orientationchange event to window */
void fireOrientationChange() {
  dom::Event e;
  e.type = "orientationchange";
  dom::native::dispatch(dom::window(), e, false);
}

/** feed 5 steady 60 Hz samples so multi-sample calibration locks cleanly */
void calibrateAt(double gamma, double beta) {
  for (int i = 0; i < 5; i++) {
    if (i > 0) plat::native::advance(16.67);
    tilt(gamma, beta);
  }
}

/** a finger down and up again at the same place, `ms` later */
void tapAt(const dom::El& canvas, double x, double y, double ms = 80, int id = 1) {
  send(canvas, pointer("pointerdown", "touch", id, x, y));
  plat::native::advance(ms);
  send(canvas, pointer("pointerup", "touch", id, x, y));
}

// --- ui/tiltsteer: 3D gravity projection & response curve ------------------------------

void tiltMathAndCurve() {
  test("tiltAngleDeg: all 4 screen orientations, signs, and angle normalization");
  // Portrait 0 deg: gamma +30 -> +30 deg right turn; gamma -30 -> -30 deg left turn
  assert(near(tiltAngleDeg(0, 30, 0), 30.0, 1e-6));
  assert(near(tiltAngleDeg(0, -30, 0), -30.0, 1e-6));
  assert(near(tiltAngleDeg(0, 30, 360), 30.0, 1e-6));
  // Portrait 0 deg pitched at beta=45, gamma=+30 -> positive right turn, continuous
  assert(tiltAngleDeg(45, 30, 0) > 15.0 && tiltAngleDeg(45, 30, 0) < 25.0);
  // Portrait inverted 180 deg: opposite gamma sign for right turn
  assert(near(tiltAngleDeg(0, -30, 180), 30.0, 1e-6));
  assert(near(tiltAngleDeg(0, 30, 180), -30.0, 1e-6));
  // Landscape 90 deg: beta +20 -> +20 deg right turn; beta -20 -> -20 deg left turn
  assert(near(tiltAngleDeg(20, -60, 90), 20.0, 1e-6));
  assert(near(tiltAngleDeg(-20, -60, 90), -20.0, 1e-6));
  // Landscape 270 deg (and -90 deg alias): opposite beta sign for right turn
  assert(near(tiltAngleDeg(-20, 60, 270), 20.0, 1e-6));
  assert(near(tiltAngleDeg(-20, 60, -90), 20.0, 1e-6));
  assert(near(tiltAngleDeg(20, 60, 270), -20.0, 1e-6));
  // Non-finite inputs return 0
  assert(tiltAngleDeg(JS_NAN, 10, 0) == 0.0);
  assert(tiltAngleDeg(10, JS_NAN, 90) == 0.0);

  test("tiltAngleDeg: gimbal-lock crossover has < 0.5 deg discontinuity");
  // Landscape 90 deg crossing vertical: (gamma=-89, beta=20) -> (gamma=+89, beta=160)
  const double pre90 = tiltAngleDeg(20, -89, 90);
  const double at90 = tiltAngleDeg(20, -90, 90);
  const double post90 = tiltAngleDeg(160, 89, 90);
  const double deep90 = tiltAngleDeg(160, 85, 90);
  assert(near(pre90, 20.0, 1e-6) && near(at90, 20.0, 1e-6));
  assert(std::abs(post90 - pre90) < 0.5 && near(post90, 20.0, 1e-6));
  assert(std::abs(deep90 - pre90) < 0.5 && near(deep90, 20.0, 1e-6));
  // Landscape 270 deg crossing vertical: (gamma=+89, beta=-20) -> (gamma=-89, beta=-160)
  const double pre270 = tiltAngleDeg(-20, 89, 270);
  const double post270 = tiltAngleDeg(-160, -89, 270);
  assert(std::abs(post270 - pre270) < 0.5 && near(post270, 20.0, 1e-6));

  test("tiltAngleDeg: pitch invariance from 25 deg to 85 deg (< 0.1 deg drift)");
  // Landscape 90 deg: sweeping viewing pitch (gamma) from -25 to -85 at fixed roll beta=+18
  const double refLand90 = tiltAngleDeg(18, -25, 90);
  for (double g = -25; g >= -85; g -= 5) {
    assert(std::abs(tiltAngleDeg(18, g, 90) - refLand90) < 0.1);
  }
  // Landscape 270 deg: sweeping viewing pitch (gamma) from +25 to +85 at fixed roll beta=-15
  const double refLand270 = tiltAngleDeg(-15, 25, 270);
  for (double g = 25; g <= 85; g += 5) {
    assert(std::abs(tiltAngleDeg(-15, g, 270) - refLand270) < 0.1);
  }
  // Portrait 0 deg: physical 20 deg steering roll while viewing pitch sweeps 25..85 deg
  constexpr double kRad = std::numbers::pi / 180.0;
  constexpr double kDeg = 180.0 / std::numbers::pi;
  const double rollRad = 20.0 * kRad;
  for (double pitchDeg = 25; pitchDeg <= 85; pitchDeg += 5) {
    const double pitchRad = pitchDeg * kRad;
    // World-UP for pure pitch phi followed by screen roll theta: ux=-sin(theta), uy=cos(theta)*sin(phi), uz=cos(theta)*cos(phi)
    const double betaDeg = std::asin(std::cos(rollRad) * std::sin(pitchRad)) * kDeg;
    const double gammaDeg = std::atan2(std::sin(rollRad), std::cos(rollRad) * std::cos(pitchRad)) * kDeg;
    assert(std::abs(tiltAngleDeg(betaDeg, gammaDeg, 0) - 20.0) < 0.1);
  }

  test("shapeTiltSteer: deadzone, continuous ramp, expo concavity, full lock, invert");
  TiltConfig cfg;   // default: maxDeg=35, deadzoneDeg=2.2, expo=1.45, invert=false
  // Strictly zero inside and on the edge of the deadzone
  assert(shapeTiltSteer(0.0, cfg) == 0.0);
  assert(shapeTiltSteer(1.5, cfg) == 0.0);
  assert(shapeTiltSteer(-1.5, cfg) == 0.0);
  assert(shapeTiltSteer(cfg.deadzoneDeg, cfg) == 0.0);
  assert(shapeTiltSteer(-cfg.deadzoneDeg, cfg) == 0.0);
  // Smooth continuous ramp right outside the deadzone (zero step jump)
  const double justOut = shapeTiltSteer(cfg.deadzoneDeg + 0.01, cfg);
  assert(justOut > 0.0 && justOut < 1e-3);
  // Expo concavity: midpoint past deadzone is softer than linear 0.5
  const double midDeg = 0.5 * (cfg.deadzoneDeg + cfg.maxDeg);
  const double midSteer = shapeTiltSteer(midDeg, cfg);
  assert(near(midSteer, std::pow(0.5, cfg.expo), 1e-9) && midSteer < 0.5);
  // Linear when expo = 1.0
  TiltConfig linear = cfg;
  linear.expo = 1.0;
  assert(near(shapeTiltSteer(midDeg, linear), 0.5, 1e-9));
  // Full lock at maxDeg and clipped beyond
  assert(near(shapeTiltSteer(cfg.maxDeg, cfg), 1.0, 1e-9));
  assert(near(shapeTiltSteer(-cfg.maxDeg, cfg), -1.0, 1e-9));
  assert(near(shapeTiltSteer(cfg.maxDeg * 2.0, cfg), 1.0, 1e-9));
  assert(near(shapeTiltSteer(-cfg.maxDeg * 2.0, cfg), -1.0, 1e-9));
  // Invert flag reverses sign cleanly
  TiltConfig inv = cfg;
  inv.invert = true;
  assert(near(shapeTiltSteer(midDeg, inv), -midSteer, 1e-9));
  assert(near(shapeTiltSteer(-cfg.maxDeg, inv), 1.0, 1e-9));
  // Non-finite delta and extreme config values are clamped safely
  assert(shapeTiltSteer(JS_NAN, cfg) == 0.0);
  TiltConfig bad;
  bad.maxDeg = 2.0;        // clamped to 20
  bad.deadzoneDeg = 99.0;  // clamped to 8
  bad.expo = 0.2;          // clamped to 1.0
  assert(near(shapeTiltSteer(20.0, bad), 1.0, 1e-9));
  assert(shapeTiltSteer(8.0, bad) == 0.0);
}

// --- ui/tiltsteer: listeners, filtering, calibration, orientation, iOS -----------------

void tiltSteer() {
  test("tilt steering: no sensor, no steering");
  page();
  std::vector<double> out;
  {
    TiltSteer t([&out](double steer) { out.push_back(steer); });
    assert(plat::native::wait(t.start()) == false);
    assert(!t.steer() && !t.calibrated());
    tilt(20, 40);
    assert(out.empty() && !t.steer());
    t.stop();
    assert(out.empty());
  }

  test("tilt steering: screenOrientationDeg native mock normalizes and resets");
  page();
  assert(plat::screenOrientationDeg() == 0);
  plat::native::setScreenOrientationDeg(-90);
  assert(plat::screenOrientationDeg() == 270);
  plat::native::setScreenOrientationDeg(450);
  assert(plat::screenOrientationDeg() == 90);
  plat::native::resetSensors();
  assert(plat::screenOrientationDeg() == 0);

  test("tilt steering: calibration, steering, debug log throttling, stop/restart");
  page();
  plat::native::setDeviceOrientation(true);
  out.clear();
  {
    TiltSteer t([&out](double steer) { out.push_back(steer); });
    assert(plat::native::wait(t.start()) == true);
    assert(plat::native::wait(t.start()) == true);   // (once is enough)
    assert(!t.steer() && !t.calibrated() && out.empty());
    {
      // (an event without readings: a device that reports nothing)
      dom::Event e;
      e.type = "deviceorientation";
      dom::native::dispatch(dom::window(), e, false);
      assert(!t.steer() && out.empty());
    }
    // Multi-sample calibration with initial tap-jolt outlier (13 deg) followed by steady 10 deg
    tilt(13.0, 0.0);
    assert(t.steer() == 0.0 && !t.calibrated());
    plat::native::advance(16.67);
    tilt(10.0, 0.0);
    plat::native::advance(16.67);
    tilt(10.1, 0.0);
    plat::native::advance(16.67);
    tilt(9.9, 0.0);
    plat::native::advance(16.67);
    tilt(10.0, 0.0);
    assert(t.calibrated() && t.steer() == 0.0 && near(t.angleDeg(), 0.0, 1e-6));

    // Tilt right by +20 deg from calibrated 10 deg neutral (steady for a few frames)
    for (int i = 0; i < 10; i++) {
      plat::native::advance(16.67);
      tilt(30.0, 0.0);
    }
    assert(near(t.angleDeg(), 20.0, 0.5));
    assert(near(*t.steer(), shapeTiltSteer(20.0, t.config()), 0.03));

    // Tilt hard left beyond -maxDeg -> full lock -1
    for (int i = 0; i < 12; i++) {
      plat::native::advance(16.67);
      tilt(-45.0, 0.0);
    }
    assert(*t.steer() == -1.0);

    // Console debug lines are rate-limited to at most once per second
    const std::vector<std::string>& lines = plat::native::debugLines();
    assert(lines.size() == 2 && lines[0] == "[tilt] listening for deviceorientation");
    plat::native::advance(1001);
    tilt(-45.0, 0.0);
    assert(lines.size() == 3);

    // Stop centres steer and detaches listeners
    const size_t n = out.size();
    t.stop();
    assert(!t.steer() && !t.calibrated() && out.size() == n + 1 && out.back() == 0.0);
    tilt(30.0, 0.0);
    assert(!t.steer() && out.size() == n + 1);

    // Restart recalibrates anew
    assert(plat::native::wait(t.start()) == true);
    calibrateAt(15.0, 0.0);
    assert(t.calibrated() && t.steer() == 0.0);
    t.stop();
  }

  test("tilt steering: 1-Euro filter damps +-1.2 deg jitter while tracking sharp 25 deg swerve");
  page();
  plat::native::setDeviceOrientation(true);
  out.clear();
  {
    TiltSteer t([&out](double steer) { out.push_back(steer); });
    assert(plat::native::wait(t.start()) == true);
    calibrateAt(0.0, 0.0);
    assert(t.calibrated());

    // 1) High-frequency +-1.2 deg jitter around neutral stays strictly zero steer and strongly damped
    double maxNeutralNoiseDeg = 0.0;
    for (int i = 0; i < 40; i++) {
      plat::native::advance(16.67);
      const double raw = (i % 2 == 0) ? 1.2 : -1.2;
      tilt(raw, 0.0);
      assert(*t.steer() == 0.0);
      maxNeutralNoiseDeg = std::max(maxNeutralNoiseDeg, std::abs(t.angleDeg()));
    }
    assert(maxNeutralNoiseDeg < 0.35);   // (>3.4x damping vs 1.2 deg peak input)

    // 2) Same +-1.2 deg jitter around a steady +15 deg turn: peak-to-peak damped dramatically
    for (int i = 0; i < 20; i++) {
      plat::native::advance(16.67);
      tilt(15.0, 0.0);
    }
    double lo = 1e9, hi = -1e9;
    for (int i = 0; i < 40; i++) {
      plat::native::advance(16.67);
      tilt(15.0 + ((i % 2 == 0) ? 1.2 : -1.2), 0.0);
      if (i >= 10) {
        lo = std::min(lo, t.angleDeg());
        hi = std::max(hi, t.angleDeg());
      }
    }
    assert((hi - lo) < 0.55);   // (raw peak-to-peak is 2.4 deg -> >4x attenuation)

    // 3) Reset to neutral then execute a sharp +25 deg swerve: rapid low-lag tracking with no overshoot
    for (int i = 0; i < 30; i++) {
      plat::native::advance(16.67);
      tilt(0.0, 0.0);
    }
    assert(std::abs(t.angleDeg()) < 0.2);
    double after5Frames = 0.0;
    double after8Frames = 0.0;
    double peakSwerve = 0.0;
    for (int i = 1; i <= 10; i++) {
      plat::native::advance(16.67);
      tilt(25.0, 0.0);
      peakSwerve = std::max(peakSwerve, t.angleDeg());
      if (i == 5) after5Frames = t.angleDeg();
      if (i == 8) after8Frames = t.angleDeg();
    }
    assert(after5Frames > 22.0);   // (>88% of 25 deg within ~83 ms)
    assert(after8Frames > 24.5);   // (>98% of 25 deg within ~133 ms)
    assert(peakSwerve <= 25.05);   // (zero overshoot)
    t.stop();
  }

  test("tilt steering: startup clamp vs explicit recenter() and orientationchange auto-recalibration");
  page();
  plat::native::setDeviceOrientation(true);
  out.clear();
  {
    TiltSteer t([&out](double steer) { out.push_back(steer); });
    assert(plat::native::wait(t.start()) == true);
    // Starting with phone sideways at +45 deg clamps auto-neutral to +25 deg
    calibrateAt(45.0, 0.0);
    assert(t.calibrated());
    plat::native::advance(16.67);
    tilt(45.0, 0.0);
    assert(near(t.angleDeg(), 20.0, 0.2) && *t.steer() > 0.3);

    // Explicit recenter() allows up to +-35 deg: recentering at 30 deg sets new zero at 30 deg
    t.recenter();
    assert(!t.calibrated() && t.steer() == 0.0 && out.back() == 0.0);
    calibrateAt(30.0, 0.0);
    assert(t.calibrated() && t.steer() == 0.0 && near(t.angleDeg(), 0.0, 1e-6));
    for (int i = 0; i < 10; i++) {
      plat::native::advance(16.67);
      tilt(45.0, 0.0);
    }
    assert(near(t.angleDeg(), 15.0, 0.5) && *t.steer() > 0.2);

    // Rotate screen to landscape 90 deg + orientationchange -> auto-recalibrates in landscape
    plat::native::setScreenOrientationDeg(90);
    fireOrientationChange();
    assert(!t.calibrated() && t.steer() == 0.0 && out.back() == 0.0);
    calibrateAt(-60.0, 5.0);   // (steady in landscape 90: gamma=-60, beta=+5 -> neutral=+5)
    assert(t.calibrated() && t.steer() == 0.0);
    for (int i = 0; i < 10; i++) {
      plat::native::advance(16.67);
      tilt(-60.0, 25.0);       // (+20 deg right turn in landscape 90)
    }
    assert(near(t.angleDeg(), 20.0, 0.5) && *t.steer() > 0.35);

    // Rotate to landscape 270 deg + orientationchange -> opposite beta sign steers right
    plat::native::setScreenOrientationDeg(270);
    fireOrientationChange();
    assert(!t.calibrated() && t.steer() == 0.0);
    calibrateAt(60.0, 0.0);
    assert(t.calibrated());
    for (int i = 0; i < 10; i++) {
      plat::native::advance(16.67);
      tilt(60.0, -20.0);       // (beta=-20 in landscape 270 = +20 deg right turn)
    }
    assert(near(t.angleDeg(), 20.0, 0.5) && *t.steer() > 0.35);
    t.stop();
  }

  test("tilt steering: iOS deferred permission on boot (fromUserGesture=false)");
  for (const std::string answer : {"granted", "denied", "throw"}) {
    page();
    plat::native::setDeviceOrientation(true, true, answer);
    out.clear();
    TiltSteer t([&out](double steer) { out.push_back(steer); });
    assert(plat::native::wait(t.start()) == true);
    assert(plat::native::permissionAsked() == 0);
    tilt(10, 0);   // (before the asking: the listener is there already)
    assert(t.steer() == 0.0);
    if (answer == "throw") dom::native::key("KeyW");
    else send(dom::body(), pointer("pointerdown", "touch", 1, 100, 100));
    assert(plat::native::permissionAsked() == 1);
    send(dom::body(), pointer("pointerdown", "touch", 1, 100, 100));
    dom::native::key("KeyW");
    assert(plat::native::permissionAsked() == 1);
    assert(t.steer().has_value());   // (the answer has not come yet)
    plat::native::drain();
    for (int i = 0; i < 8; i++) {
      plat::native::advance(16.67);
      tilt(30, 0);
    }
    if (answer == "granted") assert(t.steer().has_value() && *t.steer() > 0.3);
    else assert(!t.steer() && out.back() == 0.0);   // (refused: switched off, the steer centred)
    t.stop();
  }

  test("tilt steering: iOS immediate permission on Settings toggle gesture (fromUserGesture=true)");
  for (const std::string answer : {"granted", "denied", "throw"}) {
    page();
    plat::native::setDeviceOrientation(true, true, answer);
    out.clear();
    TiltSteer t([&out](double steer) { out.push_back(steer); });
    const bool ok = plat::native::wait(t.start(true));
    // Asked immediately inside start(true) with zero extra pointerdown/keydown gesture
    assert(plat::native::permissionAsked() == 1);
    if (answer == "granted") {
      assert(ok);
      calibrateAt(0.0, 0.0);
      for (int i = 0; i < 8; i++) {
        plat::native::advance(16.67);
        tilt(20.0, 0.0);
      }
      assert(t.steer().has_value() && *t.steer() > 0.3);
    } else {
      assert(!ok);
      assert(!t.steer() && out.empty());
      tilt(20.0, 0.0);
      assert(!t.steer() && out.empty());
    }
    t.stop();
  }
}

// --- ui/touchstick ---------------------------------------------------------------------

void touchStick() {
  test("the stick on the screen: hidden until it is of use, and what hides with it");
  dom::El ui = page();
  dom::El canvas = dom::el("canvas");
  ui.append(canvas);
  Settings settings;
  Input input(canvas, settings);
  input.mode = "keys";
  TouchStick stick(ui, input, [](const std::string& key) { return "<" + key + ">"; });
  const dom::El pad = ui.querySelector(".tstick");
  const std::vector<dom::El> buttons = ui.querySelectorAll(".tstick-btn");
  const dom::El badge = ui.querySelector(".tstick-badge");
  assert(pad && buttons.size() == 3 && badge && pad.hidden() && pad.childElementCount() == 1);
  const dom::El knob = pad.firstElementChild();
  const dom::El run = buttons[0], up = buttons[1], down = buttons[2];
  assert(run.hidden() && up.hidden() && down.hidden());
  assert(dom::native::text(run) == "🏃" && run.get("title") == "<walk.run>" && run.getAttribute("aria-label") == "<walk.run>" && run.get("type") == "button");
  assert(dom::native::text(up) == "▲" && up.get("title") == "<fly.up>" && dom::native::text(down) == "▼" && down.get("title") == "<fly.down>");
  assert(run.style("left") == "calc(max(12px, env(safe-area-inset-left)) + 68px + min(36vw, 30vh, 150px) + 14px)" && run.style("bottom") == "max(4vh, env(safe-area-inset-bottom))");
  assert(up.style("bottom") == "calc(max(4vh, env(safe-area-inset-bottom)) + 62px)" && down.style("bottom") == run.style("bottom"));
  assert(badge.style("opacity") == "0");
  stick.frame("walk");
  assert(!pad.hidden() && ui.hasClass("stickmode") && !run.hidden() && up.hidden() && down.hidden());
  stick.frame("fly");
  assert(!pad.hidden() && ui.hasClass("stickmode") && run.hidden() && !up.hidden() && !down.hidden());
  stick.frame(std::nullopt);
  assert(pad.hidden() && !ui.hasClass("stickmode") && run.hidden() && up.hidden() && down.hidden());

  test("the stick: pushed up it goes forwards, to the side it steps aside, let go it springs back");
  stick.frame("walk");
  dom::native::setRect(pad, dom::Rect{100, 400, 150, 150});   // (its middle at 175, 475; 75 px to the edge)
  int below = 0;
  ui.on("pointerdown", [&below] { below++; });
  assert(!send(pad, pointer("pointerdown", "touch", 5, 175, 400)));   // (the page does not scroll, and the view below is not turned)
  assert(below == 0 && pad.hasPointerCapture(5));
  assert(input.stick.x == 0 && input.stick.y == 1 && input.touch.active && input.mode == "touch");
  assert(knob.style("transform") == "translate(0px, -46.5px)");
  {
    const Input::Walk w = input.walkInput("classic");
    assert(w.fwd == 1 && w.side == 0);
  }
  send(pad, pointer("pointermove", "touch", 5, 212.5, 475));
  // (a little play in the middle – 12 % –, then all the way out a little before the edge – at 90 %)
  assert(near(input.stick.x, (0.5 - 0.12) / 0.78) && input.stick.y == 0);
  assert(knob.style("transform") == "translate(23.25px, 0px)");
  send(pad, pointer("pointermove", "touch", 5, 182.5, 475));
  assert(input.stick.x == 0 && input.stick.y == 0);
  send(pad, pointer("pointermove", "touch", 5, 175 - 67.5, 475));
  assert(near(input.stick.x, -1) && input.stick.y == 0);
  send(pad, pointer("pointermove", "touch", 5, 325, 325));   // (beyond the edge: the knob stays on it)
  assert(near(input.stick.x, std::sqrt(0.5)) && near(input.stick.y, std::sqrt(0.5)));
  assert(near(input.walkInput("classic").side, std::sqrt(0.5)));
  // (another finger is not the stick's)
  send(pad, pointer("pointerdown", "touch", 6, 175, 550));
  send(pad, pointer("pointermove", "touch", 6, 175, 550));
  send(pad, pointer("pointerup", "touch", 6, 175, 550));
  assert(near(input.stick.x, std::sqrt(0.5)) && near(input.stick.y, std::sqrt(0.5)));
  send(pad, pointer("pointerup", "touch", 5, 325, 325));
  assert(input.stick.x == 0 && input.stick.y == 0 && knob.style("transform").empty());
  send(pad, pointer("pointermove", "touch", 5, 175, 400));   // (no finger down: nothing moves)
  assert(input.stick.y == 0);
  send(pad, pointer("pointerdown", "touch", 7, 175, 550));
  assert(input.stick.y == -1);
  send(pad, pointer("pointercancel", "touch", 7, 175, 550));
  assert(input.stick.y == 0);
  // hidden while a finger is on it: let go
  send(pad, pointer("pointerdown", "touch", 8, 175, 400));
  assert(input.stick.y == 1);
  stick.frame(std::nullopt);
  assert(input.stick.y == 0 && knob.style("transform").empty());
  send(pad, pointer("pointermove", "touch", 8, 175, 400));
  assert(input.stick.y == 0);
  send(pad, pointer("pointerup", "touch", 8, 175, 400));

  test("the runner's button switches running on and off; the buttons for up and down are held");
  stick.frame("walk");
  assert(!run.hasClass("on"));
  input.untouched();
  assert(!send(run, pointer("pointerdown", "touch", 2, 300, 550)));
  assert(input.runToggle && input.touch.active);
  stick.frame("walk");
  assert(run.hasClass("on") && input.walkInput("classic").run);
  send(run, pointer("pointerdown", "touch", 2, 300, 550));
  stick.frame("walk");
  assert(!input.runToggle && !run.hasClass("on"));
  stick.frame("fly");
  input.flyCam = true;
  assert(!send(up, pointer("pointerdown", "touch", 3, 300, 480)) && up.hasPointerCapture(3));
  for (int i = 0; i < 30; i++) input.update(1.0 / 60, 0, 0);
  assert(near(input.takeCam().keyUp, 0.5));
  send(up, pointer("pointerup", "touch", 3, 300, 480));
  send(down, pointer("pointerdown", "touch", 3, 300, 550));
  for (int i = 0; i < 30; i++) input.update(1.0 / 60, 0, 0);
  assert(near(input.takeCam().keyUp, -0.5));
  send(down, pointer("pointercancel", "touch", 3, 300, 550));
  for (int i = 0; i < 30; i++) input.update(1.0 / 60, 0, 0);
  assert(input.takeCam().keyUp == 0 && input.mode == "touch");

  test("the badge says something for a moment");
  stick.badge("12 m/s");
  assert(dom::native::text(badge) == "12 m/s" && badge.style("opacity") == "1");
  plat::native::advance(1300);
  stick.frame("fly");
  assert(badge.style("opacity") == "1");
  plat::native::advance(200);
  stick.frame("fly");
  assert(badge.style("opacity") == "0");
  stick.badge("3 m/s", 100);
  plat::native::advance(150);
  stick.frame(std::nullopt);
  assert(dom::native::text(badge) == "3 m/s" && badge.style("opacity") == "0");
}

// --- ui/screentap ----------------------------------------------------------------------

/** a vehicle's screen with a picture in the scene (or none) */
class Screen : public VehicleScreen {
 public:
  std::shared_ptr<Mesh> mesh;
  Screen() : VehicleScreen(Canvas()) {}
  void drawn() override {}
  void setLive(bool) override {}
  Object3D* hitMesh() override { return mesh.get(); }
};

void screenTap() {
  test("a tap on the vehicle's screen opens the big map – or, as the settings choose, brings the corner map back");
  dom::El ui = page();
  dom::El canvas = dom::el("canvas");
  ui.append(canvas);
  dom::native::setRect(canvas, dom::Rect{0, 0, 800, 600});
  const std::shared_ptr<Camera> camera = perspectiveCamera(60, 800.0 / 600, 0.1, 100);
  camera->updateMatrixWorld();
  // the screen: 1 m × 0.5 m, 2 m ahead – on the picture about 260 × 130 px round the middle
  Screen screen;
  screen.mesh = make<Mesh>(planeGeometry(1, 0.5), basic());
  screen.mesh->position.set(0, 0, -2);
  screen.mesh->updateMatrixWorld();
  std::string mode = "bigmap";
  int opened = 0;
  ScreenTap tap(canvas, camera, [&mode] { return mode; }, [&opened] { opened++; });
  tapAt(canvas, 430, 310);
  assert(opened == 0 && !tap.covers(430, 310));   // (no screen named)
  tap.setScreen(&screen);
  assert(tap.covers(430, 310) && tap.covers(300, 250) && !tap.covers(560, 310) && !tap.covers(430, 400) && !tap.covers(50, 50));
  tapAt(canvas, 430, 310);
  assert(opened == 1 && !tap.peek);
  tapAt(canvas, 560, 310);   // (beside it)
  assert(opened == 1);
  mode = "minimap";
  tapAt(canvas, 430, 310);
  assert(opened == 1 && tap.peek);
  tapAt(canvas, 430, 310);
  assert(opened == 1 && !tap.peek);
  mode = "bigmap";
  // only a tap: let go soon and near where it came down, with the left button
  tap.setScreen(&screen);
  tapAt(canvas, 430, 310, 451);
  assert(opened == 1);
  tap.setScreen(&screen);
  send(canvas, pointer("pointerdown", "touch", 1, 430, 310));
  send(canvas, pointer("pointerup", "touch", 1, 443, 310));
  assert(opened == 1);
  send(canvas, pointer("pointerdown", "touch", 1, 430, 310));
  send(canvas, pointer("pointerup", "touch", 2, 430, 310));   // (another finger)
  assert(opened == 1);
  send(canvas, pointer("pointerup", "touch", 1, 440, 316));   // (11.7 px: still a tap)
  assert(opened == 2);
  send(canvas, pointer("pointerdown", "mouse", 1, 430, 310, 2));
  send(canvas, pointer("pointerup", "mouse", 1, 430, 310, 2));
  assert(opened == 2);
  send(canvas, pointer("pointerdown", "mouse", 1, 430, 310, 0));
  send(canvas, pointer("pointerup", "mouse", 1, 430, 310, 0));
  assert(opened == 3);
  // only a screen the game named a moment ago: not after the drive has ended
  plat::native::advance(500);
  assert(!tap.covers(430, 310));
  tapAt(canvas, 430, 310);
  assert(opened == 3);
  // a screen without a picture in the scene, and none at all
  Screen blank;
  tap.setScreen(&blank);
  tapAt(canvas, 430, 310);
  assert(opened == 3 && !tap.covers(430, 310));
  tap.setScreen(&screen);
  assert(tap.covers(430, 310));
  tap.setScreen(nullptr);
  tapAt(canvas, 430, 310);
  assert(opened == 3 && !tap.covers(430, 310));
}

// --- ui/worldtap -----------------------------------------------------------------------

/** the number in '123.5px' */
double px(const std::string& css) { return std::stod(css); }

void worldTap() {
  test("a tap on a place in the picture offers to teleport or to drive there");
  dom::El ui = page();
  dom::El canvas = dom::el("canvas");
  ui.append(canvas);
  dom::native::setRect(canvas, dom::Rect{0, 0, 800, 600});
  // the camera 10 m above flat ground, looking down at 45° to the north: the middle of the picture is 10 m ahead
  const std::shared_ptr<Camera> camera = perspectiveCamera(60, 800.0 / 600, 0.1, 4500);
  camera->position.set(0, 10, 0);
  camera->lookAt(0, 0, -10);
  camera->updateMatrixWorld();
  bool allowed = true, canDrive = true, claimedDown = false, claimedUp = false, ground = true;
  // (2.2: the world editor's offer – not there until the test switches it on)
  bool canEdit = false;
  std::vector<std::array<double, 4>> edited;
  std::vector<GroundPoint> tapped, teleported, driven;
  std::vector<double> yaws;
  std::string lang = "en";
  WorldTapHost host;
  host.canvas = canvas;
  host.camera = camera;
  host.ui = ui;
  host.heightAt = [&ground](double, double) { return ground ? 0.0 : JS_NAN; };
  host.allowed = [&allowed] { return allowed; };
  host.canDrive = [&canDrive] { return canDrive; };
  host.claimed = [&claimedDown, &claimedUp](double, double, bool down) { return down ? claimedDown : claimedUp; };
  host.tapped = [&tapped](const GroundPoint& p) { tapped.push_back(p); };
  host.teleport = [&teleported, &yaws](const GroundPoint& p, double yaw) {
    teleported.push_back(p);
    yaws.push_back(yaw);
  };
  host.drive = [&driven](const GroundPoint& p) { driven.push_back(p); };
  host.canEdit = [&canEdit] { return canEdit; };
  host.edit = [&edited](double cx, double cy, const GroundPoint& p) { edited.push_back({cx, cy, p.x, p.z}); };
  host.t = [&lang](const std::string& key) { return lang + ":" + key; };
  WorldTap tap(host);
  const dom::El bar = ui.querySelector(".world-tap");
  assert(bar && bar.childElementCount() == 3 && bar.style("display") == "none" && bar.style("z-index") == "7" && bar.style("touch-action") == "manipulation");
  dom::native::setRect(bar, dom::Rect{0, 0, 200, 44});
  const dom::El ring = bar.previousElementSibling();
  const dom::El teleportBtn = bar.child(0), driveBtn = bar.child(1), editBtn = bar.child(2);
  assert(ring && ring.style("display") == "none" && ring.style("pointer-events") == "none" && ring.style("border-radius") == "50%");
  assert(dom::native::text(teleportBtn) == "⤓ en:teleportHere" && teleportBtn.get("title") == "en:teleportHere" && teleportBtn.getAttribute("aria-label") == "en:teleportHere");
  assert(dom::native::text(driveBtn) == "🚗 en:tapDrive" && driveBtn.get("type") == "button" && driveBtn.style("min-height") == "44px");
  tap.frame();
  assert(bar.style("display") == "none");

  lang = "de";
  tapAt(canvas, 400, 300);
  assert(tapped.size() == 1 && near(tapped[0].x, 0, 1e-3) && tapped[0].y == 0 && near(tapped[0].z, -10, 1e-3));
  assert(bar.style("display") == "flex" && ring.style("display") == "block");
  assert(teleportBtn.style("display") == "flex" && driveBtn.style("display") == "flex");
  // (the ring at the place, the bar with it – and the words of the language in use now)
  assert(near(px(ring.style("left")), 400, 0.01) && near(px(ring.style("top")), 300, 0.01) && near(px(bar.style("left")), 400, 0.01) && near(px(bar.style("top")), 300, 0.01));
  assert(dom::native::text(teleportBtn) == "⤓ de:teleportHere" && driveBtn.get("title") == "de:tapDrive");
  // 2.2: "Edit" only where the world editor may be opened
  assert(editBtn.style("display") == "none" && dom::native::text(editBtn) == "✎ de:editHere" && editBtn.style("min-height") == "44px");
  canEdit = true;
  tap.frame();
  assert(editBtn.style("display") == "flex" && teleportBtn.style("display") == "flex");
  canEdit = false;
  tap.frame();
  assert(editBtn.style("display") == "none" && bar.style("display") == "flex");

  test("the buttons do what they offer, once, where it is allowed");
  int below = 0;
  ui.on("click", [&below] { below++; });
  teleportBtn.click();
  assert(teleported.size() == 1 && near(teleported[0].z, -10, 1e-3) && near(yaws[0], 0) && driven.empty() && below == 0);
  assert(bar.style("display") == "none" && ring.style("display") == "none");
  teleportBtn.click();
  driveBtn.click();
  assert(teleported.size() == 1 && driven.empty());   // (nothing is offered any more)
  // a place to the right of the middle, further away
  tapAt(canvas, 600, 200);
  assert(tapped.size() == 2 && tapped[1].x > 3 && tapped[1].z < -12);
  driveBtn.click();
  assert(driven.size() == 1 && driven[0].x == tapped[1].x && driven[0].z == tapped[1].z && teleported.size() == 1);
  tapAt(canvas, 400, 300);
  allowed = false;   // (it was allowed when it was offered, and is not any more)
  teleportBtn.click();
  assert(teleported.size() == 1);
  // the camera looked to the east: that way a lane is chosen
  allowed = true;
  camera->lookAt(10, 0, 0);
  camera->updateMatrixWorld();
  tapAt(canvas, 400, 300);
  teleportBtn.click();
  assert(teleported.size() == 2 && near(teleported[1].x, 10, 1e-3) && near(teleported[1].z, 0, 1e-3) && near(yaws[1], -std::numbers::pi / 2));
  camera->lookAt(0, 0, -10);
  camera->updateMatrixWorld();

  test("each button only where it may be used; neither: the place is told (tap to walk), nothing is offered");
  canDrive = false;
  tapAt(canvas, 400, 300);
  assert(bar.style("display") == "flex" && teleportBtn.style("display") == "flex" && driveBtn.style("display") == "none");
  canDrive = true;
  allowed = false;
  tap.frame();
  assert(teleportBtn.style("display") == "none" && driveBtn.style("display") == "flex");
  canDrive = false;
  tap.frame();
  assert(bar.style("display") == "none");
  canDrive = true;
  tap.frame();
  assert(bar.style("display") == "none");   // (gone is gone)
  canDrive = false;
  size_t n = tapped.size();
  tapAt(canvas, 400, 300);
  assert(tapped.size() == n + 1 && bar.style("display") == "none");
  allowed = canDrive = true;

  test("the bar follows its place, keeps clear of the edges, and goes after a few seconds or at the next touch");
  tapAt(canvas, 400, 300);
  camera->lookAt(0, 0, -20);   // (the camera looks further ahead: the place is lower in the picture)
  camera->updateMatrixWorld();
  tap.frame();
  assert(near(px(ring.style("left")), 400, 0.01) && px(ring.style("top")) > 400 && px(bar.style("top")) == px(ring.style("top")));
  camera->lookAt(-8, 0, -7);   // (the place near the right edge of the picture: the bar stays within it – half its width and 8 px)
  camera->updateMatrixWorld();
  tap.frame();
  assert(px(ring.style("left")) > 700 && px(ring.style("left")) < 800 && px(bar.style("left")) == 800 - 108 && bar.style("display") == "flex");
  camera->lookAt(0, 0, 10);   // (behind the camera: not shown until it is back)
  camera->updateMatrixWorld();
  tap.frame();
  assert(bar.style("display") == "none" && ring.style("display") == "none");
  camera->lookAt(0, 0, -3);   // (the camera looks down before its feet: the place is near the upper edge, the bar stays 70 px below it)
  camera->updateMatrixWorld();
  tap.frame();
  assert(bar.style("display") == "flex" && px(ring.style("top")) > 0 && px(ring.style("top")) < 40 && px(bar.style("top")) == 70);
  camera->lookAt(0, 0, -10);
  camera->updateMatrixWorld();
  tap.frame();
  assert(bar.style("display") == "flex" && ring.style("display") == "block" && near(px(ring.style("top")), 300, 0.01));
  plat::native::advance(4400);
  tap.frame();
  assert(bar.style("display") == "flex");
  plat::native::advance(200);
  tap.frame();
  assert(bar.style("display") == "none");
  tapAt(canvas, 400, 300);
  assert(bar.style("display") == "flex");
  send(canvas, pointer("pointerdown", "touch", 1, 100, 100));   // (another touch elsewhere: the button offered before goes)
  assert(bar.style("display") == "none");
  send(canvas, pointer("pointercancel", "touch", 1, 100, 100));
  assert(bar.style("display") == "none");
  tapAt(canvas, 400, 300);
  tap.hide();
  assert(bar.style("display") == "none" && ring.style("display") == "none");
  teleportBtn.click();
  assert(teleported.size() == 2);

  test("only a tap counts – and not one that is somebody else's");
  n = tapped.size();
  tapAt(canvas, 400, 300, 451);   // (held too long)
  send(canvas, pointer("pointerdown", "touch", 1, 400, 300));
  send(canvas, pointer("pointerup", "touch", 1, 400, 311));   // (a drag that looks round)
  send(canvas, pointer("pointerdown", "mouse", 1, 400, 300, 2));   // (the right button)
  send(canvas, pointer("pointerup", "mouse", 1, 400, 300, 2));
  send(canvas, pointer("pointerdown", "touch", 1, 400, 300));   // (two fingers: a pinch)
  send(canvas, pointer("pointerdown", "touch", 2, 500, 300));
  send(canvas, pointer("pointerup", "touch", 2, 500, 300));
  send(canvas, pointer("pointerup", "touch", 1, 400, 300));
  claimedDown = true;   // (a place for a car is being picked)
  tapAt(canvas, 400, 300);
  claimedDown = false;
  claimedUp = true;     // (the vehicle's screen, a parked car)
  tapAt(canvas, 400, 300);
  claimedUp = false;
  ground = false;       // (the ground is not loaded there)
  tapAt(canvas, 400, 300);
  ground = true;
  dom::native::setRect(canvas, dom::Rect{0, 0, 0, 0});   // (no picture)
  tapAt(canvas, 400, 300);
  dom::native::setRect(canvas, dom::Rect{0, 0, 800, 600});
  send(ui, pointer("pointerdown", "touch", 1, 400, 300));   // (on the HUD, not on the picture)
  send(ui, pointer("pointerup", "touch", 1, 400, 300));
  assert(tapped.size() == n && bar.style("display") == "none");
  send(canvas, pointer("pointerdown", "mouse", 1, 400, 300, 0));   // (a click is a tap; let go over the HUD it still counts: the window hears it)
  send(ui, pointer("pointerup", "mouse", 1, 404, 309, 0));
  assert(tapped.size() == n + 1 && bar.style("display") == "flex");
  int reached = 0;
  ui.on("pointerdown", [&reached] { reached++; });
  send(teleportBtn, pointer("pointerdown", "touch", 1, 400, 280));   // (a finger on the button is the button's)
  assert(reached == 0 && bar.style("display") == "flex");
  test("2.2: \"Edit\" opens the world editor for what was tapped – also where nothing else is offered");
  allowed = false;
  canDrive = false;
  canEdit = true;
  tapAt(canvas, 400, 300);
  assert(bar.style("display") == "flex" && editBtn.style("display") == "flex" && teleportBtn.style("display") == "none" && driveBtn.style("display") == "none");
  const size_t teleportedBefore = teleported.size(), drivenBefore = driven.size();
  editBtn.click();
  // (the editor is told where on the page the tap was, and the place on the ground)
  assert(edited.size() == 1 && edited[0][0] == 400 && edited[0][1] == 300 && near(edited[0][2], 0, 1e-3) && near(edited[0][3], -10, 1e-3));
  assert(bar.style("display") == "none" && teleported.size() == teleportedBefore && driven.size() == drivenBefore);
  canEdit = false;
  tapAt(canvas, 400, 300);
  assert(bar.style("display") == "none");
  editBtn.click();
  assert(edited.size() == 1);
  allowed = true;
  canDrive = true;
}

}  // namespace

int main() {
  tiltArithmetic();
  tiltMathAndCurve();
  tiltSteer();
  touchStick();
  screenTap();
  worldTap();
  std::printf("touch_test: ok\n");
  return 0;
}
