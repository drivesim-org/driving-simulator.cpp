// LINK: game editor patch worldgen sim render i18n audio input engine world core platform geo ui reality net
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
 *   item 6: the arcade mode is in the pause menu again, as in 1.7.7 (ui/arcade.ts): its tile opens the
 *           panel – the chores (arcade driving, road physics, 2.1.3: the fuel simulation), the moment,
 *           the speed of time, the season and the weather – and a faster time shows in the HUD's clock.
 *   item 10: a sign tapped – one of the HUD's, or one standing in the picture (the tap's ray passes its
 *           post) – shows its card: its number and name from the sign trainer's catalogue, what to do.
 *
 * Needs the real map and an OpenGL ES context off screen, as game_test.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include "game/game.h"
#include "render/tiles.h"
#include "ui/arcade.h"
#include "ui/hud.h"
#include "ui/signinfo.h"
#include "world/tilefmt.h"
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
#include "physics/vehicle/index.h"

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

  // ---- item 6: the arcade mode in the pause menu (a new free drive: the last one ended for good)
  {
    game.toMenu();
    game.begin("free", 0, true);
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive", "state %s after a new free drive", game.state.c_str());
    game.pause();
    dom::El tile;
    for (const dom::El& b : game.ui.querySelectorAll(".pause-tile"))
      if (dom::native::text(b).find(tr("arcadeTitle", "en")) != std::string::npos) tile = b;
    CHECK(static_cast<bool>(tile), "no arcade mode in the pause menu");
    if (tile) tile.click();
    const dom::El panel = game.ui.querySelector(".panel.arcade");
    CHECK(static_cast<bool>(panel), "the tile did not open the arcade panel");
    if (panel) {
      const std::string text = dom::native::text(panel);
      for (const char* key : {"arcadeDrive", "evenRoads", "fuelSim", "arcadeTime", "arcadeSpeed", "season", "weather"})
        CHECK(text.find(tr(key, "en")) != std::string::npos, "the panel has no \"%s\"", key);
      CHECK(panel.querySelectorAll(".arc-chips .chip").size() >= 4 + 4, "the quick choices and the speeds are missing");
    }
    // the switches set the settings
    game.arcadeHost->setFuelSim(true);
    CHECK(game.settings.fuelSim, "the panel's fuel switch did not set the setting");
    game.arcadeHost->setFuelSim(false);
    // the time four times faster: the clock in the HUD says so, once the drive goes on
    game.arcadeHost->setRate(4);
    game.arcadeHost->close();
    CHECK(game.state == "drive", "state %s after closing the panel", game.state.c_str());
    for (int i = 0; i < 60; i++) picture();
    const dom::El clock = game.ui.querySelector(".clock-badge");
    CHECK(clock && !clock.hidden() && dom::native::text(clock).find("4×") != std::string::npos, "the HUD's clock: %s", clock ? dom::native::text(clock).c_str() : "none");
    game.arcadeHost->setTime(std::nullopt);
    for (int i = 0; i < 60; i++) picture();
    CHECK(clock && clock.hidden(), "the clock still shown at the real time");
  }

  // ---- item 10: what a sign means
  {
    // a sign of the HUD (the card of "Give way", as the HUD's sign of the right of way gives it)
    game.hud->onSignInfo("205");
    for (int i = 0; i < 20 && !game.hud->signCard->shown(); i++) picture();
    CHECK(game.hud->signCard->shown(), "no card for the HUD's sign");
    const std::string card = dom::native::text(game.hud->signCard->node);
    CHECK(card.find("Sign 205: Give way") != std::string::npos && card.find(tr("signInfo.giveWay", "en")) != std::string::npos, "the card says: %s", card.c_str());
    // … a tap on the same sign closes it
    game.hud->onSignInfo("205");
    for (int i = 0; i < 5; i++) picture();
    CHECK(!game.hud->signCard->shown(), "the card stayed after the second tap");
    // a sign standing in the picture: a ray from 20 m before a post of the loaded tiles, at the height of its plates
    const SignPost* post = nullptr;
    for (const auto& [key, tile] : game.app.tiles->tiles)
      for (const SignPost& p : tile->header.signs)
        if (!post && !p.s.empty() && std::hypot(p.x - game.mpos[0], p.z - game.mpos[2]) < 300) post = &p;
    CHECK(post != nullptr, "no sign post near the car");
    if (post) {
      // (from where the plates face: the facing vector is (-sin, -cos) of its yaw)
      const double fx = -std::sin(post->yaw), fz = -std::cos(post->yaw);
      const double ox = post->x + fx * 20, oz = post->z + fz * 20, oy = post->y + post->h + 0.3;
      const std::optional<std::string> code = game.signAlong(ox, oy, oz, post->x - ox, 0, post->z - oz);
      CHECK(code && *code == post->s.back(), "the ray at the lowest plate found %s, not %s", code ? code->c_str() : "nothing", post->s.back().c_str());
      const std::optional<std::string> up = game.signAlong(ox, oy, oz, 0, 1, 0);
      CHECK(!up, "a ray straight up found %s", up ? up->c_str() : "");
    }
  }

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_menus_test: ok\n");
  return 0;
}
