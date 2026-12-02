// LINK: game sim render i18n audio input engine world core platform geo ui reality
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The menus and the HUD in play (2.1.3, issue #2 – group B), on a free drive of the real map:
 *
 *   item 8: the engine burns what is in the tank while the car is driven – when the fuel
 *           simulation is switched on (a setting, off by default) – and burns nothing when it is
 *           off.  (1.7.7 always burnt fuel: sim/fuel.ts, game/serviceworld.ts drive().)
 *   item 5: "End the drive" of the pause menu shows the result with a "Continue" button, which
 *           goes back into the drive where it was – the vehicle, its place, the time counted.
 *           (1.7.7 has no way back: its result leads only to the main menu.)
 *
 * Needs the real map and an OpenGL ES context off screen, as game_test.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include "game/game.h"
#include "i18n/index.h"
#include "platform/native/dom_native.h"
#include "game/serviceworld.h"
#include "game/settings.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "sim/fuel.h"
#include "sim/vehicle/index.h"

using namespace fs;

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

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_menus_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }

  Game game(dom::el("canvas"), dom::el("div"));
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
  if (game.state != "drive") return 1;
  for (int i = 0; i < 60; i++) picture();

  /** drive with the throttle down for `seconds`: the litres burnt meanwhile */
  const auto drive = [&](double seconds) {
    FuelTank* tank = game.services->tank.get();
    const double before = tank ? tank->litres : -1;
    game.input->press("KeyW", true);
    for (int i = 0; i < static_cast<int>(seconds * 60); i++) picture();
    game.input->press("KeyW", false);
    for (int i = 0; i < 30; i++) picture();
    tank = game.services->tank.get();
    return tank ? before - tank->litres : -1;
  };

  // the car has a tank
  CHECK(game.services->tank != nullptr, "the car has no tank");
  if (!game.services->tank) return 1;

  // the fuel simulation switched on: driving burns fuel – about what an engine at work burns
  // (a compact car: a few millilitres a second at full throttle)
  game.settings.fuelSim = true;
  const double burnt = drive(6);
  std::printf("fuel simulation on: %.4f l burnt in 6 s (tank %.3f l, speed %.1f km/h)\n", burnt, game.services->tank->litres, game.vehicle->speed * 3.6);
  CHECK(burnt > 0.005, "%.5f l burnt with the fuel simulation on", burnt);
  CHECK(burnt < 0.5, "%.5f l burnt in 6 s", burnt);

  // … and off: the tank stays as it is
  game.settings.fuelSim = false;
  const double kept = drive(6);
  std::printf("fuel simulation off: %.4f l burnt in 6 s\n", kept);
  CHECK(kept == 0, "%.5f l burnt with the fuel simulation off", kept);

  // off by default
  CHECK(DEFAULT_SETTINGS().fuelSim == false, "the fuel simulation is on by default");

  // ---- item 5: the result of a drive ended by the player has "Continue"
  {
    const Vehicle* car = game.vehicle.get();
    const double x = game.mpos[0], z = game.mpos[2], yaw = game.vehicle->yaw;
    const double startTime = game.startTime, startOdo = game.startOdo;
    game.pause();
    CHECK(game.state == "pause", "state %s after pausing", game.state.c_str());
    game.hud->onFinish();
    CHECK(game.state == "result", "state %s after \"End the drive\"", game.state.c_str());
    dom::El go = game.ui.querySelector(".result-continue");
    CHECK(static_cast<bool>(go), "no \"Continue\" on the result");
    if (go) {
      CHECK(dom::native::text(go).find(tr("resultContinue", "en")) != std::string::npos, "the button says %s", dom::native::text(go).c_str());
      go.click();
    }
    CHECK(game.state == "drive", "state %s after \"Continue\"", game.state.c_str());
    CHECK(game.vehicle.get() == car, "another vehicle after \"Continue\"");
    CHECK(std::hypot(game.mpos[0] - x, game.mpos[2] - z) < 0.5 && std::abs(game.vehicle->yaw - yaw) < 0.05, "the car moved: %.2f m", std::hypot(game.mpos[0] - x, game.mpos[2] - z));
    CHECK(game.startTime == startTime && game.startOdo == startOdo, "the drive was begun anew");
    CHECK(game.input->enabled, "the controls are still off");
    for (int i = 0; i < 30; i++) picture();
    CHECK(game.state == "drive", "state %s a moment later", game.state.c_str());
    // … and the result of an ended lesson or test has none (the result of a drive that ended by itself)
    game.pause();
    game.finish();
    CHECK(game.state == "result", "state %s after finish()", game.state.c_str());
    CHECK(!game.ui.querySelector(".result-continue"), "\"Continue\" on a result that was not the player's own end");
    game.continueDrive();
    CHECK(game.state == "result", "continued a drive that ended by itself");
  }

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_menus_test: ok\n");
  return 0;
}
