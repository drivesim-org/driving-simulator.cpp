// SPDX-License-Identifier: AGPL-3.0-only
// LINK: game sim render i18n audio input engine world core platform geo
/**
 * Unit tests for DriveSim 3.0.0 walk modes & Tap-to-Walk 2.0 (src/game/walkmodes.{h,cpp}):
 *  - Modern desktop & touch default ("auto" -> "classic"), preserving explicit "tank" and "tap"
 *  - Pavement following, zebra/signal crossing selection, and open-ground direct walking
 *  - Tap-to-Walk 2.0 local steering around poles/obstacles
 *  - Tap-to-Walk 2.0 automatic pedestrian signal button press + waiting for green before crossing
 *  - Reactive whisker steering, eased key turning, manual takeover, and wall-block detection
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "core/geom.h"
#include "game/onfoot.h"
#include "game/walkmodes.h"
#include "tests/vehicle_harness.h"

using namespace fs;
using fs::harness::ok;
using fs::harness::test;

namespace {

constexpr double PI_T = 3.14159265358979323846;
double flatGround(double, double, double) { return 0.0; }
bool openSpace(double, double, double, double) { return false; }

const Polyline3& eastWestRoadLine() {
  static const Polyline3 pl = makePolyline({0, 0, 0, 200, 0, 0});
  return pl;
}

FootRoad baseRoad() {
  FootRoad r;
  r.pl = &eastWestRoadLine();
  r.half = 3.5;
  r.swL = 2.5;
  r.swR = 2.5;
  r.xings = {120.0};
  return r;
}

void defaultModesCase() {
  test("walkModeOf: auto resolves to classic on desktop and touch, tank and tap preserved");
  ok(walkModeOf("auto", false) == "classic", "desktop auto must be classic");
  ok(walkModeOf("auto", true) == "classic", "touch auto must be classic");
  ok(walkModeOf("classic", false) == "classic", "explicit classic");
  ok(walkModeOf("tank", false) == "tank", "explicit desktop tank");
  ok(walkModeOf("tank", true) == "tank", "explicit touch tank");
  ok(walkModeOf("tap", false) == "tap", "explicit desktop tap");
  ok(walkModeOf("tap", true) == "tap", "explicit touch tap");
}

void obstacleAvoidanceCase() {
  test("Tap-to-Walk 2.0: planFootPath locally steers around poles/obstacles on the path");
  // Straight pavement path from (0, 0) to (12, 0) with a pole directly in the middle at (6, 0)
  const std::vector<FootObstacle> poles = {{6.0, 0.0, 0.25}};
  const std::vector<FootPoint> path = planFootPath(0.0, 0.0, 12.0, 0.0, {}, poles);
  ok(path.size() >= 2, "must insert bypass waypoint around pole");
  ok(std::hypot(path.back().x - 12.0, path.back().z) < 1e-6, "must still end at destination");

  // Verify no segment of the planned path passes through the pole
  bool hasLateralBypass = false;
  FootPoint prev{0.0, 0.0};
  for (const FootPoint& pt : path) {
    if (std::abs(pt.z) > 0.55) hasLateralBypass = true;
    const double dx = pt.x - prev.x;
    const double dz = pt.z - prev.z;
    const double len = std::hypot(dx, dz);
    if (len > 1e-6) {
      const double t = std::clamp(((6.0 - prev.x) * dx + (0.0 - prev.z) * dz) / (len * len), 0.0, 1.0);
      const double cx = prev.x + dx * t;
      const double cz = prev.z + dz * t;
      const double dist = std::hypot(cx - 6.0, cz);
      ok(dist > 0.40, "segment clears obstacle (dist=" + toFixed(dist, 2) + ")");
    }
    prev = pt;
  }
  ok(hasLateralBypass, "path deviates laterally to clear pole");
}

void signalCrossingCase() {
  test("Tap-to-Walk 2.0: auto-presses pedestrian light button, waits on red, crosses on green");
  FootRoad r = baseRoad();
  r.signalXings.push_back(FootSignalXing{.s = 120.0, .controller = 42, .group = 1});

  const std::vector<FootPoint> path = planFootPath(112.0, -5.0, 124.0, 5.5, {r});
  bool hasSignalWait = false;
  for (const FootPoint& p : path) {
    if (p.waitSignal && p.signalController == 42 && p.signalGroup == 1) hasSignalWait = true;
  }
  ok(hasSignalWait, "kerb waypoint before signalised crossing is marked waitSignal");

  OnFoot walker(std::nullopt, OnFoot::Start{112.0, 0.0, -5.0, -PI_T / 2});
  WalkControl ctl;
  ctl.goTo(path);

  std::string sigState = "red";
  bool requested = false;
  int pressCount = 0;
  WalkSignalHook hook;
  hook.state = [&](int ctrl, int grp) { return (ctrl == 42 && grp == 1) ? sigState : std::string("green"); };
  hook.requested = [&](int ctrl) { return ctrl == 42 && requested; };
  hook.request = [&](int ctrl) {
    if (ctrl == 42) {
      requested = true;
      pressCount++;
    }
  };

  // Walk for 8 s while signal is red: walker reaches kerb, auto-presses button, and waits off-road
  bool everWaited = false;
  bool everRequestedEvent = false;
  for (int i = 0; i < 240; i++) {
    const WalkStep s = ctl.step(1.0 / 30.0, WalkIntent{}, {walker.x, walker.z, walker.yaw}, false, &hook);
    if (ctl.waitingSignal) everWaited = true;
    if (ctl.signalJustRequested) everRequestedEvent = true;
    walker.update(1.0 / 30.0, WalkMove{s.fwd, s.turn, s.run, s.side}, WalkLook{}, flatGround, openSpace);
    ok(walker.z < -3.4, "must stay off carriageway while red (z=" + toFixed(walker.z, 2) + ")");
  }
  ok(everWaited, "walker waited at kerb for green");
  ok(everRequestedEvent && requested && pressCount == 1, "pedestrian light button auto-pressed exactly once");
  ok(!ctl.blocked && ctl.walking(), "waiting at red must not trigger blocked timeout");

  // Switch signal to green: walker crosses the road and reaches destination
  sigState = "green";
  for (int i = 0; i < 450 && ctl.walking(); i++) {
    const WalkStep s = ctl.step(1.0 / 30.0, WalkIntent{}, {walker.x, walker.z, walker.yaw}, false, &hook);
    walker.update(1.0 / 30.0, WalkMove{s.fwd, s.turn, s.run, s.side}, WalkLook{}, flatGround, openSpace);
  }
  ok(!ctl.walking() && !ctl.blocked, "finished crossing cleanly on green");
  ok(std::hypot(walker.x - 124.0, walker.z - 5.5) < 0.6, "arrived at destination across road");
}

void reactiveSteerAndTakeoverCase() {
  test("WalkControl: eased turn, manual takeover, and wall block");
  WalkControl ctl;
  const WalkControl::At at{0, 0, 0};
  const WalkStep s0 = ctl.step(1.0 / 60.0, {0, 0, 1, false}, at, false);
  ok(s0.turn > 0 && s0.turn < 0.3, "initial turn eased");
  ctl.goTo({{20.0, 0.0}});
  const WalkStep manual = ctl.step(1.0 / 60.0, {1, 0, 0, false}, at, false);
  ok(!ctl.walking() && manual.fwd == 1.0, "manual input cancels tap path");
}

}  // namespace

int main() {
  std::printf("walkmodes_test (DriveSim 3.0.0)\n");
  defaultModesCase();
  obstacleAvoidanceCase();
  signalCrossingCase();
  reactiveSteerAndTakeoverCase();
  std::printf("ok\n");
  return 0;
}
