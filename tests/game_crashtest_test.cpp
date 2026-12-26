// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The crash test in the running game (game/game_drive.cpp: openCrashTest, startCrashTest), on the real map:
 *
 *   the dialog's start button does not start: it asks first, saying what will happen and whether something
 *   stands in the way; "reposition" goes back into the drive with nothing begun;
 *   after the player's yes the car is launched and hits what the question said stands ahead; turned to a clear
 *   heading it meets the wall and is crushed at the nose – frame and all;
 *   the trolley from behind crushes the tail and leaves the nose;
 *   and on the road, with realistic damage on, a car of the traffic that is run into dents the nose;
 *   a new drive begins with a whole car – the bent suspension of the last one does not turn its wheels.
 *
 * It needs the map of the original and an OpenGL ES context off screen, as game_test.cpp does.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include "game/game.h"
#include "i18n/index.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/damage.h"
#include "physics/pe_jbeam.h"
#include "sim/traffic.h"

using namespace fs;

static int failures = 0;
#define CHECK(cond, ...)                         \
  do {                                           \
    if (!(cond)) {                               \
      std::printf("FAIL %s: ", #cond);           \
      std::printf(__VA_ARGS__);                  \
      std::printf("\n");                         \
      failures++;                                \
    }                                            \
  } while (0)

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_crashtest_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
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
  if (game.state != "drive" || !game.vehicle) return 1;
  for (int i = 0; i < 60; i++) picture();
  // (the free drive holds the car until the driver has given gas once: a tap, then standing again)
  game.input->press("KeyW", true);
  for (int i = 0; i < 45; i++) picture();
  game.input->press("KeyW", false);
  game.input->press("KeyS", true);
  for (int i = 0; i < 240 && std::abs(game.vehicle->speed) > 0.05; i++) picture();
  game.input->press("KeyS", false);

  const std::string lang = game.settings.lang;
  const auto t = [&](const std::string& key) { return tr(key, lang); };
  const auto overlayText = [&] {
    const dom::El o = root.querySelector(".overlay");
    return o ? dom::native::text(o) : std::string();
  };
  const auto button = [&](const std::string& label) {
    for (const dom::El& b : root.querySelectorAll(".overlay button"))
      if (dom::native::text(b).find(label) != std::string::npos) return b;
    return dom::El();
  };
  const auto choose = [&](const std::string& obstacle) {
    game.pause();
    game.openCrashTest();
    const dom::El sel = root.querySelector(".overlay select");
    CHECK(static_cast<bool>(sel), "the crash test's dialog has no obstacle list");
    if (!sel) return;
    sel.value(obstacle);
    dom::native::dispatch(sel, "change");
    const dom::El go = button(t("ctLaunch"));
    CHECK(static_cast<bool>(go), "no start button");
    if (go) go.click();
  };

  // ---- the start button asks first
  choose("concreteWall");
  CHECK(overlayText().find(t("ctConfirmTitle")) != std::string::npos, "no question before the start: %s", overlayText().c_str());
  CHECK(!game.crashTest || !game.crashTest->active, "the test began before the player said yes");
  {
    const std::string all = overlayText();
    const bool clear = all.find(t("ctConfirmClear")) != std::string::npos;
    const bool blocked = static_cast<bool>(root.querySelector(".overlay .warn"));
    CHECK(clear != blocked, "the question must say either that the way is clear or that it is not: %s", all.c_str());
    std::printf("asked before the start; the way ahead is %s\n", blocked ? "blocked" : "clear");
  }
  // ---- "reposition": back into the drive, nothing begun
  CHECK(static_cast<bool>(button(t("ctConfirmMove"))), "no button to reposition the vehicle");
  if (dom::El b = button(t("ctConfirmMove"))) b.click();
  CHECK(game.state == "drive" && (!game.crashTest || !game.crashTest->active) && !root.querySelector(".overlay .panel"),
        "'reposition' did not go back into the drive (state %s)", game.state.c_str());

  // ---- yes: launched, and crushed at the nose by what the question said stands ahead (the wall, or what is in the way)
  const auto launchAndWait = [&](double& top, double& moved) {
    if (dom::El b = button(t("ctConfirmGo"))) b.click();
    CHECK(game.state == "drive" && game.crashTest && game.crashTest->active && game.crashTest->launched, "the test did not begin");
    const double sx = game.vehicle->pos[0], sz = game.vehicle->pos[2];
    top = 0;
    for (int i = 0; i < 900 && !game.crashTest->impacted && !(i > 30 && std::abs(game.vehicle->speed) < 0.3); i++) {
      picture();
      top = std::max(top, std::abs(game.vehicle->speed));
    }
    for (int i = 0; i < 120; i++) picture();
    moved = std::hypot(game.vehicle->pos[0] - sx, game.vehicle->pos[2] - sz);
  };
  CrashTestConfig wall;
  wall.obstacle = "concreteWall";
  wall.vehicleSpeedKmh = 70;
  const CrashTestPlan plan = crashTestPlan(wall);
  {
    const double blockedAt = game.crashTestBlockedAt(plan);
    choose("concreteWall");
    double top = 0, moved = 0;
    launchAndWait(top, moved);
    CHECK(game.damageRig != nullptr, "no damage rig");
    if (!game.damageRig) return 1;
    const JBeamChassis& jb = game.damageRig->jbeam();
    const double nose = jb.cascade().maxNodeDisp;
    std::printf("as the car stood: %s, launched at %.0f km/h, stopped after %.1f m, crush %.2f m\n",
                blockedAt >= 0 ? "something in the way" : "the way clear", top * 3.6, moved, nose);
    if (blockedAt >= 0) {
      // what the question warned of is what was hit, before the wall
      std::printf("  (the question said: something %.0f m ahead)\n", blockedAt);
      CHECK(!game.crashTest->impacted && moved < plan.obstacleDist - 2.0 && moved > blockedAt - 6.0 && nose > 0.05,
            "warned of something %.0f m ahead: stopped after %.1f m, crush %.3f m", blockedAt, moved, nose);
    } else {
      CHECK(game.crashTest->impacted && nose > 0.20, "the way was clear, the wall was not met (moved %.1f m, crush %.3f m)", moved, nose);
    }
  }
  // ---- put another way round, as the question offers: where the way is clear, the wall is met – nose, rails and firewall give
  {
    std::array<double, 3> at{};
    game.vehicle->getModelPosition(at.data());
    const double yaw0 = game.vehicle->yaw;
    bool found = false;
    for (int k = 0; k < 16 && !found; k++) {
      const double yaw = yaw0 + k * (2 * M_PI / 16);
      game.vehicle->teleport(at[0], at[1] + 0.05, at[2], yaw);
      game.vehicle->resetDrivetrain(true);
      for (int i = 0; i < 20; i++) picture();
      found = game.crashTestBlockedAt(plan) < 0;
    }
    if (!found) {
      std::printf("no heading at this start place leaves %.0f m free: the wall itself is not tried here\n", plan.space);
    } else {
      choose("concreteWall");
      CHECK(overlayText().find(t("ctConfirmClear")) != std::string::npos && !root.querySelector(".overlay .warn"),
            "the way was found clear, the question does not say so: %s", overlayText().c_str());
      double top = 0, moved = 0;
      launchAndWait(top, moved);
      const JBeamChassis& jb = game.damageRig->jbeam();
      const double nose = jb.nodeDisplacement(JB_F_BUMP_C).z;
      const double rail = std::max(jb.nodeDisplacement(JB_F_RAIL_L).z, jb.nodeDisplacement(JB_F_RAIL_R).z);
      const double firewall = std::max(jb.nodeDisplacement(JB_FW_SILL_L).z, jb.nodeDisplacement(JB_FW_SILL_R).z);
      std::printf("turned to a clear heading: wall met after %.1f m at %.0f km/h: nose %.2f m, rails %.2f m, firewall %.3f m, crush %.0f cm\n",
                  moved, top * 3.6, nose, rail, firewall, game.vehicleHealth.maxCrushCm);
      CHECK(game.crashTest->impacted && moved > plan.obstacleDist - 6.0, "the wall was not met on a clear way (moved %.1f m)", moved);
      CHECK(nose > 0.20 && rail > 0.05 && firewall > 0.01 && game.vehicleHealth.maxCrushCm > 20, "the nose and the frame behind it were not crushed");
      CHECK(game.damageRig->maxVertexDisplacement() > 0.15, "the body did not follow (%.3f m)", game.damageRig->maxVertexDisplacement());
    }
  }

  // ---- the trolley from behind: the tail, not the nose
  choose("rearEnd");
  CHECK(overlayText().find(t("ctObsRear")) != std::string::npos, "the question does not name the obstacle");
  if (dom::El b = button(t("ctConfirmGo"))) b.click();
  CHECK(game.crashTest && game.crashTest->active && game.crashTest->config.obstacle == "rearEnd", "the trolley test did not begin");
  if (!(game.crashTest && game.crashTest->active)) return 1;
  for (int i = 0; i < 900 && !game.crashTest->impacted; i++) picture();
  CHECK(game.crashTest->impacted, "the trolley never arrived");
  for (int i = 0; i < 120; i++) picture();
  {
    const JBeamChassis& jb = game.damageRig->jbeam();
    const double tail = -jb.nodeDisplacement(JB_R_BUMP_C).z;
    const double nose = jb.nodeDisplacement(JB_F_BUMP_C).length();
    std::printf("trolley from behind: tail %.2f m, nose %.3f m\n", tail, nose);
    CHECK(tail > 0.10 && nose < tail * 0.25, "struck from behind: tail %.3f m, nose %.3f m", tail, nose);
  }

  // ---- on the road again, with realistic damage switched on: running into a car of the traffic dents the nose,
  //      and it sideways into the player dents that flank (before: the traffic left no mark at all)
  game.crashTest->stop();
  game.repairVehicle();
  game.settings.damageMode = "realistic";
  for (int i = 0; i < 30; i++) picture();
  {
    const auto pickCar = [&]() -> const TrafficCar* {
      const TrafficCar* best = nullptr;
      const TrafficCar* fallback = nullptr;
      double bestD = 1e18;
      double fbD = 1e18;
      for (const TrafficCar* c : game.traffic->cars) {
        if (!c || !c->lane || c->conn) continue;
        const double d = std::hypot(c->x - game.vehicle->pos[0], c->z - game.vehicle->pos[2]);
        if (d < fbD) fbD = d, fallback = c;
        // Prefer a car with straight runway ahead on its lane so it does not turn out of the head-on line.
        if (c->lane->len - c->s > 10.0 && d < bestD) bestD = d, best = c;
      }
      return best ? best : fallback;
    };
    const TrafficCar* car = pickCar();
    if (!car) {
      std::printf("no traffic near: the hit by a car is not tried here\n");
    } else {
      // Head-on from ~2.5 m bumper-to-bumper ahead of `car` at 54 km/h so the impact is deterministic at any traffic hour.
      const double yaw = car->yaw + M_PI;
      const double fx = -std::sin(yaw), fz = -std::cos(yaw);
      const double gap = std::max(6.8, car->length * 0.5 + 2.3 + 2.5);
      game.vehicle->teleport(car->x - fx * gap, car->y + 0.05, car->z - fz * gap, yaw);
      game.vehicle->resetDrivetrain(true);
      game.vehicle->vel = {fx * 15.0, 0.0, fz * 15.0};
      game.vehicle->speed = 15.0;
      game.repairVehicle();
      game.vehicle->vel = {fx * 15.0, 0.0, fz * 15.0};
      game.vehicle->speed = 15.0;
      double crush = 0;
      for (int i = 0; i < 180; i++) {
        picture();
        crush = std::max(crush, game.damageRig->jbeam().cascade().maxNodeDisp);
      }
      const JBeamChassis& jb = game.damageRig->jbeam();
      double front = 0, rear = 0;
      for (int n = JB_F_BUMP_L; n <= JB_F_CORE_R; n++) front = std::max(front, jb.nodeDisplacement(n).length());
      for (int n = JB_R_BUMP_L; n <= JB_TRUNK_R; n++) rear = std::max(rear, jb.nodeDisplacement(n).length());
      std::printf("into a car of the traffic at 54 km/h: nose %.2f m, tail %.3f m\n", front, rear);
      CHECK(front > 0.08 && rear < front * 0.4, "a car of the traffic run into left no dent in the nose (nose %.3f m, tail %.3f m)", front, rear);
    }
  }

  // ---- a new drive begins with a whole car: what the last one's crash bent does not pull at the steering
  {
    const auto mods = game.vehicleHealth.modifiers();
    std::printf("after the crash: steering pull %+.3f rad, suspension bent %.2f / %.2f\n", mods.steerPull, game.vehicleHealth.suspBend[0],
                game.vehicleHealth.suspBend[1]);
    // (one more, to one side, so that there is a pull for certain: clear the symmetric prior JBeam toe/bend first
    //  so that the asymmetric corner impact isolates its front-right steering pull)
    game.vehicleHealth.suspBend = {0, 0, 0, 0};
    game.vehicleHealth.wheelDamage = {0, 0, 0, 0};
    game.vehicleHealth.wheelToeRad = {0, 0, 0, 0};
    game.vehicleHealth.wheelWobblePhase = 0.0;
    const LocalImpact side{.lx = 0.88, .ly = 0.5, .lz = -1.334, .nx = 0, .ny = 0, .nz = 1, .speed = 16, .impulse = 20000};
    game.vehicleHealth.applyImpact(side, 4.6, 1.76, 1.46);
    CHECK(std::abs(game.vehicleHealth.modifiers().steerPull) > 0.01, "the test's crash left no pull to carry over");
    game.begin("free", 0, true);
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    for (int i = 0; i < 60; i++) picture();
    const double pull = game.vehicleHealth.modifiers().steerPull;
    const double wheels = game.vehicle ? std::max(std::abs(game.vehicle->wheels[0].steer), std::abs(game.vehicle->wheels[1].steer)) : 1.0;
    CHECK(game.state == "drive" && pull == 0.0 && wheels < 1e-6 && game.vehicleHealth.suspBend[0] == 0.0 && game.vehicleHealth.suspBend[1] == 0.0 &&
              game.vehicleHealth.maxCrushCm == 0.0 && (!game.damageRig || game.damageRig->jbeam().cascade().maxNodeDisp == 0.0),
          "a new drive carried the last one's damage over: pull %+.4f rad, front wheels at %.4f rad with no hand on the wheel", pull, wheels);
    std::printf("a new drive: steering pull %+.3f rad, front wheels straight\n", pull);
  }

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_crashtest: ok\n");
  return 0;
}
