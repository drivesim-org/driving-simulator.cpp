// SPDX-License-Identifier: AGPL-3.0-only
// LINK: game ui editor patch sim render i18n audio input engine world worldgen core platform geo reality net
/**
 * Comprehensive SOTA Pedestrian Locomotion, Camera, Footsteps, TouchStick,
 * Tap-to-Walk 2.0 & Live Tram/Bus Passenger Boarding Tests (DriveSim 3.0.0).
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "core/geom.h"
#include "game/onfoot.h"
#include "game/settings.h"
#include "game/walkmodes.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "sim/rail.h"
#include "tests/vehicle_harness.h"
#include "input/touchstick.h"
#include "world/types.h"

using namespace fs;
using fs::harness::ok;
using fs::harness::test;

namespace {

constexpr double DT = 1.0 / 60.0;
constexpr double PI_T = 3.14159265358979323846;

double flat(double, double, double) { return 0.0; }
bool open(double, double, double, double) { return false; }

WalkMove makeMove(double fwd = 0, double side = 0, bool run = false) {
  WalkMove m;
  m.fwd = fwd;
  m.side = side;
  m.run = run;
  return m;
}

void diagonalWallSlideCase() {
  test("SOTA 2D capsule wall-normal sliding: zero snagging on 45-degree diagonal wall and round pole");
  // 45-degree wall: half-plane x + z > 2.0 is blocked (outward normal (-1/sqrt2, -1/sqrt2))
  const auto wall45 = [](double x, double, double z, double r) { return (x + z) > (2.0 - r * std::sqrt(2.0)); };
  OnFoot w(std::nullopt, OnFoot::Start{0.0, 0.0, 0.0, -PI_T / 2});  // facing due east (+x)
  for (int i = 0; i < 240; i++) {
    w.update(DT, makeMove(1.0, 0.0, false), WalkLook{}, flat, wall45);
  }
  // Naive axis-only tries {dx,0}/{0,dz} snagged dead at x~1.6, z=0.
  // True wall-normal projection slides smoothly along the 45-deg wall in (+x, -z).
  ok(w.x > 2.4 && w.z < -0.9, "glided smoothly along 45 deg wall (x=" + toFixed(w.x, 2) + ", z=" + toFixed(w.z, 2) + ")");
  ok((w.x + w.z) < 2.05, "never penetrated 45 deg wall (x+z=" + toFixed(w.x + w.z, 2) + ")");

  // Round pole of radius 0.25 m at (0, -2.0), walking north slightly off-center at x = 0.12 m
  const auto pole = [](double x, double, double z, double r) { return std::hypot(x - 0.0, z + 2.0) < (0.25 + r); };
  OnFoot wp(std::nullopt, OnFoot::Start{0.12, 0.0, 0.0, 0.0});
  for (int i = 0; i < 210; i++) {
    wp.update(DT, makeMove(1.0, 0.0, false), WalkLook{}, flat, pole);
  }
  ok(wp.z < -3.2, "glided cleanly past round pole without snagging (z=" + toFixed(wp.z, 2) + ")");
}

void inertiaAndPivotCase() {
  test("Velocity controller: smooth acceleration (~0.18 s), snappy deceleration (~0.14 s), 180-deg pivot");
  OnFoot w(std::nullopt, OnFoot::Start{0.0, 0.0, 0.0, 0.0});
  // Accelerate from rest: intermediate speed at 0.05 s, >90% WALK by ~0.25 s
  for (int i = 0; i < 3; i++) w.update(DT, makeMove(1.0), WalkLook{}, flat, open);
  const double spEarly = w.speed;
  ok(spEarly > 0.45 && spEarly < 1.15, "smooth initial acceleration (speed=" + toFixed(spEarly, 2) + ")");
  for (int i = 0; i < 12; i++) w.update(DT, makeMove(1.0), WalkLook{}, flat, open);
  ok(w.speed > WALK * 0.90, "reached >90% walk speed in ~0.25 s (speed=" + toFixed(w.speed, 2) + ")");

  // Sharp 180-deg reversal: inertia smoothly damps forward speed before reversing
  const double vzBefore = w.vz;
  w.update(DT, makeMove(-1.0), WalkLook{}, flat, open);
  ok(w.vz < 0.0 && w.vz > vzBefore, "180 deg pivot smoothly decelerates forward momentum first");
  for (int i = 0; i < 25; i++) w.update(DT, makeMove(-1.0), WalkLook{}, flat, open);
  ok(w.vz > WALK * 0.85, "settled into reverse velocity smoothly (vz=" + toFixed(w.vz, 2) + ")");

  // Decelerate to rest upon release: not instant in 1 frame, snappy within ~0.2 s
  w.update(DT, makeMove(0.0), WalkLook{}, flat, open);
  ok(w.speed > 0.6, "does not snap to zero in 1 frame (speed=" + toFixed(w.speed, 2) + ")");
  for (int i = 0; i < 12; i++) w.update(DT, makeMove(0.0), WalkLook{}, flat, open);
  ok(w.speed < 0.20, "snappy deceleration within ~0.2 s (speed=" + toFixed(w.speed, 2) + ")");
}

void paceWheelSlowAndCrouchCase() {
  test("Analog pace wheel (0.45..1.35), slow walk (~0.85 m/s), and crouch eye-height transition (1.62 -> 0.96 m)");
  OnFoot w(std::nullopt, OnFoot::Start{0.0, 0.0, 0.0, 0.0});

  // Scroll pace wheel up to max
  for (int i = 0; i < 20; i++) {
    WalkMove m = makeMove(1.0);
    m.paceDelta = 1.0;
    w.update(DT, m, WalkLook{}, flat, open);
  }
  ok(std::abs(w.paceScale - PACE_MAX) < 1e-6, "paceScale clamped to 1.35");
  for (int i = 0; i < 25; i++) w.update(DT, makeMove(1.0), WalkLook{}, flat, open);
  ok(w.speed > WALK * 1.25, "fast pace wheel increases walk speed (" + toFixed(w.speed, 2) + " m/s)");

  // Scroll pace wheel down to min
  for (int i = 0; i < 30; i++) {
    WalkMove m = makeMove(1.0);
    m.paceDelta = -1.0;
    w.update(DT, m, WalkLook{}, flat, open);
  }
  ok(std::abs(w.paceScale - PACE_MIN) < 1e-6, "paceScale clamped to 0.45");
  for (int i = 0; i < 30; i++) w.update(DT, makeMove(1.0), WalkLook{}, flat, open);
  ok(w.speed < WALK * 0.55, "slow pace wheel decreases walk speed (" + toFixed(w.speed, 2) + " m/s)");

  // Slow walk (KeyZ)
  w.paceScale = 1.0;
  for (int i = 0; i < 35; i++) {
    WalkMove m = makeMove(1.0);
    m.slow = true;
    w.update(DT, m, WalkLook{}, flat, open);
  }
  ok(std::abs(w.speed - WALK_SLOW) < 0.08, "slow walk near 0.85 m/s (" + toFixed(w.speed, 2) + ")");

  // Crouch: eyeHeight smoothly drops from 1.62 m to 0.96 m, speed ~0.75 m/s
  WalkMove cm = makeMove(1.0);
  cm.crouch = true;
  w.update(DT, cm, WalkLook{}, flat, open);
  ok(w.eyeHeight < EYE && w.eyeHeight > EYE_CROUCH + 0.3, "crouch transitions smoothly, not in 1 frame");
  for (int i = 0; i < 45; i++) w.update(DT, cm, WalkLook{}, flat, open);
  ok(std::abs(w.eyeHeight - EYE_CROUCH) < 0.03, "crouch settled near 0.96 m (eyeHeight=" + toFixed(w.eyeHeight, 3) + ")");
  ok(std::abs(w.speed - WALK_CROUCH) < 0.08, "crouch walk speed near 0.75 m/s (" + toFixed(w.speed, 2) + ")");

  // Stand back up cleanly
  for (int i = 0; i < 45; i++) w.update(DT, makeMove(0.0), WalkLook{}, flat, open);
  ok(std::abs(w.eyeHeight - EYE) < 0.03, "stood back up cleanly to 1.62 m");
}

void jumpGravityCoyoteBufferAndVaultCase() {
  test("Gravity (-18 m/s^2), jump (4.6 m/s), landing, coyote time (0.10 s), jump buffer (0.12 s), and vault (<=0.95 m)");
  // 1) Standard jump and landing
  OnFoot w(std::nullopt, OnFoot::Start{0.0, 0.0, 0.0, 0.0});
  WalkMove jm;
  jm.jump = true;
  const OnFoot::Result launch = w.update(DT, jm, WalkLook{}, flat, open);
  ok(launch.jumped && !w.grounded && w.vy > 4.0, "jump launched cleanly");
  double peakY = 0;
  bool landedFlag = false;
  for (int i = 0; i < 90; i++) {
    const OnFoot::Result r = w.update(DT, WalkMove{}, WalkLook{}, flat, open);
    peakY = std::max(peakY, w.y);
    if (r.landed) landedFlag = true;
  }
  ok(peakY > 0.50 && peakY < 0.66, "parabolic jump apex ~0.58 m (peak=" + toFixed(peakY, 3) + ")");
  ok(landedFlag && w.grounded && std::abs(w.y) < 1e-6, "landed cleanly on ground");

  // 2) Coyote time (0.10 s): step off a 2 m ledge (y=2.0 for z > -0.5, y=0 for z <= -0.5)
  const auto ledge = [](double, double z, double) { return z > -0.5 ? 2.0 : 0.0; };
  OnFoot wc(std::nullopt, OnFoot::Start{0.0, 2.0, -0.40, 0.0});
  for (int i = 0; i < 20 && wc.grounded; i++) wc.update(DT, makeMove(1.0), WalkLook{}, ledge, open);
  ok(!wc.grounded, "stepped off 2 m ledge into air");
  // Wait 0.05 s (< 0.10 s coyote time) then press jump: must succeed
  for (int i = 0; i < 3; i++) wc.update(DT, makeMove(1.0), WalkLook{}, ledge, open);
  WalkMove cj = makeMove(1.0);
  cj.jump = true;
  const OnFoot::Result coyoteRes = wc.update(DT, cj, WalkLook{}, ledge, open);
  ok(coyoteRes.jumped && wc.vy > 3.8, "coyote time allowed jump shortly after leaving ledge");

  // 3) Jump buffering (0.12 s): fall long enough for coyote time to expire, then press Space ~0.08 s before touchdown
  OnFoot wb(std::nullopt, OnFoot::Start{0.0, 0.90, 0.0, 0.0});
  wb.grounded = false;
  wb.vy = 0.0;
  for (int i = 0; i < 14; i++) wb.update(DT, WalkMove{}, WalkLook{}, flat, open);
  ok(!wb.grounded && wb.y > 0.15, "falling mid-air with coyote time expired (y=" + toFixed(wb.y, 2) + ")");
  WalkMove bufJump;
  bufJump.jump = true;
  const OnFoot::Result midAir = wb.update(DT, bufJump, WalkLook{}, flat, open);
  ok(!midAir.jumped, "cannot double-jump mid-air after coyote time expires");
  bool relaunched = false;
  for (int i = 0; i < 15; i++) {
    const OnFoot::Result r = wb.update(DT, WalkMove{}, WalkLook{}, flat, open);
    if (r.jumped) {
      relaunched = true;
      break;
    }
  }
  ok(relaunched && !wb.grounded && wb.vy > 2.0, "jump buffer triggered crisp jump upon touchdown");

  // 4) Low-obstacle vault (<= 0.95 m): 0.80 m ledge ahead (z < -0.4)
  const auto wallLedge = [](double, double z, double) { return z < -0.4 ? 0.80 : 0.0; };
  OnFoot wv(std::nullopt, OnFoot::Start{0.0, 0.0, 0.0, 0.0});
  WalkMove vj;
  vj.jump = true;
  const OnFoot::Result vr = wv.update(DT, vj, WalkLook{}, wallLedge, open);
  ok(vr.jumped && wv.vaulting, "initiated low-obstacle vault onto 0.80 m ledge");
  for (int i = 0; i < 30; i++) wv.update(DT, WalkMove{}, WalkLook{}, wallLedge, open);
  ok(!wv.vaulting && wv.grounded && std::abs(wv.y - 0.80) < 0.02, "completed vault onto 0.80 m ledge (y=" + toFixed(wv.y, 2) + ")");
}

void smoothKerbAndStairsCase() {
  test("Smooth spring-damped kerb & stair step-up (eyeY never snaps in 1 frame)");
  // Stairs (like Rathaus Freitreppe): 4 steps of 0.18 m every 0.8 m along -Z
  const auto stairs = [](double, double z, double) {
    if (z > -0.8) return 0.0;
    const int stepN = std::min(4, static_cast<int>(std::floor((-z) / 0.8)));
    return stepN * 0.18;
  };
  OnFoot w(std::nullopt, OnFoot::Start{0.0, 0.0, -0.68, 0.0});
  double maxSingleFrameEyeJump = 0.0;
  double prevEyeY = w.eyeY;
  for (int i = 0; i < 180; i++) {
    w.update(DT, makeMove(1.0), WalkLook{}, stairs, open);
    maxSingleFrameEyeJump = std::max(maxSingleFrameEyeJump, std::abs(w.eyeY - prevEyeY));
    prevEyeY = w.eyeY;
  }
  ok(w.y >= 0.70, "climbed all 4 stairs (y=" + toFixed(w.y, 2) + ")");
  ok(maxSingleFrameEyeJump < 0.08, "eyeY glided smoothly without 1-frame 0.18 m snaps (maxDelta=" + toFixed(maxSingleFrameEyeJump, 4) + ")");
  // Stop and verify eyeY settles cleanly to y + EYE
  for (int i = 0; i < 45; i++) w.update(DT, makeMove(0.0), WalkLook{}, stairs, open);
  ok(std::abs(w.eyeY - (w.y + EYE)) < 0.005, "eyeY settled cleanly to y + EYE");
}

void cameraFeelSpringArmAndFootstepsCase() {
  test("Camera feel (head-bob, strafe roll <=1.2 deg, focus zoom, bodyYaw), spring-arm collision & surface footsteps");
  OnFoot w(std::nullopt, OnFoot::Start{0.0, 0.0, 0.0, 0.0});
  WalkMove m = makeMove(0.0, 1.0, true);
  m.focusZoom = true;
  for (int i = 0; i < 40; i++) w.update(DT, m, WalkLook{}, flat, open);
  ok(w.bobAmp > 0.3, "head-bob active while moving");
  ok(std::abs(w.strafeRoll) > 0.005 && std::abs(w.strafeRoll) <= FOOT_MAX_ROLL_RAD + 1e-6,
     "strafe roll active and clamped <= 1.2 deg (" + toFixed(w.strafeRoll * 180.0 / PI_T, 2) + " deg)");
  ok(w.focusBlend > 0.9, "focus zoom smoothly engaged");
  // Strafing east (+X, moveYaw = -PI/2): body smoothly turns toward movement velocity
  ok(std::abs(w.bodyYaw + PI_T / 2) < 0.25, "GTA/RDR2 bodyYaw aligned with travel velocity (bodyYaw=" + toFixed(w.bodyYaw, 2) + ")");

  // Spring-arm camera collision: wall at z = +1.5 m behind the player
  const auto wallBehind = [](double, double, double z) { return z >= 1.5; };
  const SpringArmHit blocked = solveSpringArm(0.0, 1.5, 0.0, 0.0, 0.0, 1.0, 3.3, 0.55, wallBehind);
  ok(blocked.hit && blocked.dist < 1.45 && blocked.dist >= 0.55, "spring-arm pulled forward in front of wall (dist=" + toFixed(blocked.dist, 2) + ")");
  const SpringArmHit clear = solveSpringArm(0.0, 1.5, 0.0, 0.0, 0.0, 1.0, 3.3, 0.55, [](double, double, double) { return false; });
  ok(!clear.hit && std::abs(clear.dist - 3.3) < 1e-6, "spring-arm stays at full distance when unobstructed");

  // Surface-aware footsteps
  ok(detectFootSurface(true, 0, SURF_ASPHALT, 0.0) == FootSurface::Asphalt, "asphalt surface detected");
  ok(detectFootSurface(true, 1, SURF_PAVING, 0.0) == FootSurface::Cobble, "pavement/cobble detected");
  ok(detectFootSurface(false, 2, SURF_GRASS, 0.0) == FootSurface::Grass, "grass/verge detected");
  ok(detectFootSurface(true, 0, SURF_GRAVEL, 0.0) == FootSurface::Gravel, "gravel detected");
  ok(detectFootSurface(true, 0, SURF_ASPHALT, 0.8) == FootSurface::Wet, "wet puddle surface detected");

  const FootstepAcoustic walkAc = footstepAcoustic(FootSurface::Asphalt, 0.0, false, false, false);
  const FootstepAcoustic runAc = footstepAcoustic(FootSurface::Asphalt, 0.0, true, false, false);
  const FootstepAcoustic crouchAc = footstepAcoustic(FootSurface::Asphalt, 0.0, false, true, false);
  const FootstepAcoustic wetAc = footstepAcoustic(FootSurface::Wet, 0.9, false, false, false);
  ok(runAc.gain > walkAc.gain && crouchAc.gain < walkAc.gain * 0.6, "running louder and crouching quieter");
  ok(wetAc.splashGain > 0.5, "wet surface produces splash layer");
}

void floatingTouchStickCase() {
  test("Floating dynamic touch stick: touch-down anchor, radial walk/jog/sprint zones & upward sprint lock");
  dom::native::reset();
  dom::El ui = dom::el("div");
  ui.id("ui");
  dom::body().append(ui);
  dom::El canvas = dom::el("canvas");
  ui.append(canvas);
  Settings settings;
  Input input(canvas, settings);
  TouchStick stick(ui, input, [](const std::string& k) { return k; });
  stick.frame("walk");

  const dom::El zone = ui.querySelector(".tstick-zone");
  const dom::El pad = ui.querySelector(".tstick");
  ok(zone && !zone.hidden(), "floating capture zone visible in walk mode");
  dom::native::setRect(ui, dom::Rect{0, 0, 800, 600});
  dom::native::setRect(pad, dom::Rect{80, 420, 150, 150});

  auto ptr = [](const char* type, int id, double x, double y) {
    dom::Event e;
    e.type = type;
    e.pointerType = "touch";
    e.pointerId = id;
    e.clientX = x;
    e.clientY = y;
    return e;
  };

  // Touch anywhere inside the left floating zone -> stick centers at (160, 460)
  auto down = ptr("pointerdown", 11, 160, 460);
  dom::native::dispatch(zone, down);
  ok(stick.isFloating() && std::abs(stick.anchorX() - 160) < 1 && std::abs(stick.anchorY() - 460) < 1, "stick centered at touch-down");

  // Walk radial zone: drag up by 25 px (m = 0.33)
  auto mvWalk = ptr("pointermove", 11, 160, 435);
  dom::native::dispatch(zone, mvWalk);
  ok(stick.radialZone() == 1 && input.stick.y > 0.15 && input.stick.y < 0.5, "radial walk zone");

  // Jog radial zone: drag up by 60 px (m = 0.80)
  auto mvJog = ptr("pointermove", 11, 160, 400);
  dom::native::dispatch(zone, mvJog);
  ok(stick.radialZone() == 2 && input.stick.y > 0.75, "radial jog zone");

  // Upward drag sprint lock past top rim (y = 1.55 > 1.35)
  auto mvLock = ptr("pointermove", 11, 160, 460 - 118);
  dom::native::dispatch(zone, mvLock);
  ok(stick.isSprintLocked() && stick.radialZone() == 3 && input.runToggle, "upward drag locked sprint");

  // Release thumb: stick returns to rest while sprintLock stays active
  auto up = ptr("pointerup", 11, 160, 460 - 118);
  dom::native::dispatch(zone, up);
  ok(!stick.isFloating() && stick.isSprintLocked() && input.runToggle, "sprint lock persists after thumb release");
}

void liveTransitBoardingAndAlightingCase() {
  test("Live KVG tram & city bus boarding, cabin tracking, and safe pavement/platform alighting");
  // 1) Spawn a live KVG tram on a straight track along -Z (120 m long, stop at 50 m)
  RailJson track;
  track.k = RAIL_TRAM;
  track.p = {0, 0, 0, 0, 0, -120};
  track.st = {50.0};
  track.sn = {"Rathaus/Fünffensterstraße"};
  track.ss = {1};
  track.e = 1;
  RailTraffic rail({track});
  RailVehicle* tram = rail.spawnAt(0, 50.0, 1, 0.0, "single");
  ok(tram != nullptr && !tram->cars.empty(), "spawned live KVG tram at stop");

  const RailCar& car0 = tram->cars[0];
  const std::vector<CarRole>& roles = carLayout(*tram->consist);
  const double carLen = roles[0].len;
  const double carW = tram->consist->width;

  // Pedestrian standing on right-hand platform beside doors (~1.0 m outside car side)
  const double px = car0.x + (carW * 0.5 + 1.0);
  const double pz = car0.z;

  // Moving at 5 m/s: boarding disallowed
  const TransitDoorMatch tooFast = matchTransitDoors(px, pz, car0.x, car0.z, car0.yaw, carLen, carW, 5.0, 1, false);
  ok(!tooFast.found, "moving tram (>=1.2 m/s) cannot be boarded");

  // Further than 4.5 m: boarding disallowed
  const TransitDoorMatch tooFar = matchTransitDoors(px + 7.0, pz, car0.x, car0.z, car0.yaw, carLen, carW, 0.0, 1, false);
  ok(!tooFar.found, "tram further than 4.5 m cannot be boarded");

  // Stopped near doors: boarding allowed
  const TransitDoorMatch okTram = matchTransitDoors(px, pz, car0.x, car0.z, car0.yaw, carLen, carW, 0.0, 1, false);
  ok(okTram.found && okTram.dist <= 4.5, "stopped KVG tram within 4.5 m is boardable (dist=" + toFixed(okTram.dist, 2) + ")");

  // During ride, cabin seat pose follows the moving tram with free look-around yaw
  const CabinSeatPose seat0 = transitSeatPose(car0.x, car0.y, car0.z, car0.yaw, carLen, false, 0.65);
  rail.advance(*tram, 18.0);
  rail.place(*tram);
  const CabinSeatPose seat1 = transitSeatPose(tram->cars[0].x, tram->cars[0].y, tram->cars[0].z, tram->cars[0].yaw, carLen, false, 0.65);
  ok(std::hypot(seat1.x - seat0.x, seat1.z - seat0.z) > 15.0, "passenger cabin seat moves with live tram");
  ok(std::abs(seat1.yaw - (tram->cars[0].yaw + 0.65)) < 1e-6, "free look-around yaw preserved inside cabin");

  // Alight onto platform side clear of tram body and tracks
  const auto tramBlocked = [&](double x, double y, double z, double r) {
    return rail.touching(RailPlayer{x, y, z, 0, r * 2.0, r * 2.0}).has_value();
  };
  const AlightSpot alightTram = findAlightSpot(tram->cars[0].x, tram->cars[0].y, tram->cars[0].z, tram->cars[0].yaw, carW, 1, flat, tramBlocked);
  ok(alightTram.valid, "found valid platform alight spot for tram");
  ok(!tramBlocked(alightTram.x, alightTram.y, alightTram.z, 0.30), "alighted clear of tram & tracks");
  ok(alightTram.x > tram->cars[0].x + carW * 0.5 + 0.8, "alighted onto right-side platform");

  // 2) Live city bus: board at stop, ride in cabin, alight onto pavement clear of road traffic
  const double busX = 10.0, busZ = 0.0, busYaw = 0.0, busLen = 12.0, busW = 2.55;
  const TransitDoorMatch okBus = matchTransitDoors(busX + busW * 0.5 + 1.1, busZ - 3.5, busX, busZ, busYaw, busLen, busW, 0.2, 1, true);
  ok(okBus.found && okBus.dist <= 4.5, "stopped city bus within 4.5 m of doors is boardable");

  const CabinSeatPose busSeat = transitSeatPose(busX, 0.0, busZ - 25.0, busYaw, busLen, true, -0.4);
  ok(busSeat.y > 2.0 && busSeat.x > busX + 0.5, "bus window passenger seat positioned inside cabin");

  // Carriageway occupies x < busX + 2.0; pavement starts at x >= busX + 2.0
  const auto isRoad = [busX](double x, double) { return x < busX + 2.0; };
  const AlightSpot alightBus = findAlightSpot(busX, 0.0, busZ - 25.0, busYaw, busW, 1, flat, open, isRoad);
  ok(alightBus.valid && !isRoad(alightBus.x, alightBus.z), "alighted onto pavement clear of road traffic (x=" + toFixed(alightBus.x, 2) + ")");
}

}  // namespace

int main() {
  std::printf("onfoot_sota_test (DriveSim 3.0.0 Phases 1 + 2)\n");
  diagonalWallSlideCase();
  inertiaAndPivotCase();
  paceWheelSlowAndCrouchCase();
  jumpGravityCoyoteBufferAndVaultCase();
  smoothKerbAndStairsCase();
  cameraFeelSpringArmAndFootstepsCase();
  floatingTouchStickCase();
  liveTransitBoardingAndAlightingCase();
  std::printf("ok\n");
  return 0;
}
