// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The tram in the game (2.1.2, the port's – issue #1 before 2.1.2): boot on the real map with ?vehicle=tram&start=free;
 * the player's tram stands at a stop –
 *
 *   standing, "Turn around" may be used (HudState::turnable): F3 changes ends – the camera's vehicle (the proxy) goes
 *   to the new front, facing the other way, and with power the tram drives off that way;
 *   moving, it is greyed out, and the key gives a tip instead;
 *   "Change vehicle" is in the pause menu in the tram (1.7.7: not there), and the car chosen there takes its place.
 *
 * It needs an OpenGL ES context off screen (as game_test).
 */
#include <filesystem>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <string>

#include "game/game.h"
#include "i18n/index.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "sim/rail.h"
#include "sim/tramdrive.h"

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
  if (!std::filesystem::exists(mapDir + "map.json") || !std::filesystem::exists(mapDir + "rails.json.gz")) {
    std::printf("SKIP: no map with tracks at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_tram_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }

  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?vehicle=tram&start=free&traffic=0")));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };

  // placing: the tracks are read, the tram put at the stop nearest
  for (int i = 0; i < 20000 && !(game.state == "drive" && game.tram); i++) picture();
  CHECK(game.state == "drive" && game.tram, "state %s, tram %d after placing", game.state.c_str(), game.tram ? 1 : 0);
  if (!game.tram) return 1;
  for (int i = 0; i < 30; i++) picture();
  TramDriver& tram = *game.tram;
  RailVehicle& v = tram.v;
  CHECK(tram.speed() < 0.1, "not standing: %.2f m/s", tram.speed());
  // standing: "Turn around" may be used
  CHECK(game.hud->lastState() && game.hud->lastState()->rail && game.hud->lastState()->turnable, "the HUD does not offer turning round in the standing tram");
  const RailCar back = v.cars.back();
  const int dir0 = v.dir, path0 = v.path;
  const double yaw0 = v.cars.front().yaw;
  std::printf("the tram at piece %d, %.1f m, dir %d, at %.1f, %.1f\n", v.path, v.s, v.dir, v.cars.front().x, v.cars.front().z);

  // F3: it changes ends – the camera's vehicle at the new front, facing back the way it came
  game.onAction("turn");
  picture();
  CHECK(v.dir == -dir0 || v.path != path0, "it did not change ends (dir %d, piece %d)", v.dir, v.path);
  CHECK(std::hypot(v.cars.front().x - back.x, v.cars.front().z - back.z) < 1.5, "the new front is not where the back was");
  CHECK(std::abs(std::remainder(v.cars.front().yaw - yaw0 - std::numbers::pi, 2 * std::numbers::pi)) < 0.3, "it does not face the other way");
  CHECK(std::hypot(game.mpos[0] - v.cars.front().x, game.mpos[2] - v.cars.front().z) < 0.5, "the proxy (the cab, the camera) is not at the new front");
  CHECK(tram.lever == 0, "the controller is not at 0: %.2f", tram.lever);

  // off the other way: the pantograph up, then power
  game.onAction("panto");
  for (int i = 0; i < 60 * 4; i++) picture();
  const double x0 = v.cars.front().x, z0 = v.cars.front().z;
  const double fx = -std::sin(v.cars.front().yaw), fz = -std::cos(v.cars.front().yaw);
  game.input->press("KeyW", true);
  for (int i = 0; i < 60 * 6; i++) picture();
  const double ahead = (v.cars.front().x - x0) * fx + (v.cars.front().z - z0) * fz;
  std::printf("after changing ends: %.1f m/s, %.1f m ahead\n", tram.speed(), ahead);
  CHECK(tram.speed() > 1 && ahead > 3, "it did not drive off the new way: %.1f m/s, %.1f m", tram.speed(), ahead);
  // moving: greyed out, the key gives a tip and changes nothing
  CHECK(!game.hud->lastState()->turnable, "turning round offered while moving");
  const int dir1 = v.dir;
  game.onAction("turn");
  CHECK(v.dir == dir1, "it changed ends while moving");
  CHECK(game.tipText == tr("tramChangeEnds", "en"), "no tip: '%s'", game.tipText.c_str());
  game.input->press("KeyW", false);

  // "Change vehicle" in the pause menu – in the tram too; the car chosen takes its place
  game.hud->showPause();
  dom::El tile;
  for (const dom::El& b : game.ui.querySelectorAll(".pause-tile"))
    if (dom::native::text(b).find(tr("changeVehicle", "en")) != std::string::npos) tile = b;
  CHECK(static_cast<bool>(tile), "no \"Change vehicle\" in the pause menu in the tram");
  game.changeVehicle("car");
  for (int i = 0; i < 20000 && !(game.state == "drive" && !game.tram && game.def && game.def->kind == "car"); i++) picture();
  CHECK(game.state == "drive" && !game.tram, "the car did not take the tram's place: state %s", game.state.c_str());

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_tram_test: ok\n");
  return 0;
}
