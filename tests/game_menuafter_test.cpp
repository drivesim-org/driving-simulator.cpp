// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world behind the main menu goes on after a drive ended (2.1.2's playtest, issue #2 item 2:
 * "after the driving test the 3D render stopped in the main menu – one frame only, the HUD kept working").
 *
 *   boot on the real map; the exam begins (where the map begins); the car is placed; some seconds;
 *   the test ends (finish: the result) – the result's "Menu" (toMenu);
 *   the following pictures: none of them fails, and the camera behind the menu moves (the picture is not one frame
 *   standing still); the same after the result's replay;
 *   a picture that fails (here: a step after the placing that throws) does not end the loop of pictures – 1.7.7 and
 *   2.1.2 asked for the next picture at the end of a frame, so in the browser an exception left the page's buttons
 *   working and the 3D picture standing: what the playtest saw.  It is said in the console once.
 *
 * It needs the real map and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <string>

#include "game/game.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/maps_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "ui/hud.h"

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
  plat::native::setLanguages({"de"});
  if (!plat::gl::createContext("game_menuafter_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }

  Game game(dom::el("canvas"), dom::el("div"));
  try {
    plat::native::wait([](Game& g) -> Task<int> {
      co_await g.boot(URLSearchParams("?"));
      co_return 0;
    }(game));
  } catch (const std::exception& e) {
    std::printf("boot failed: %s\n", e.what());
    return 1;
  }
  game.looping = false;
  // (the exam, without its question where it is to take place: where the map begins)
  game.lessonChosen = true;
  game.begin("exam", 0, true);
  double now = plat::nowMs();
  std::string failed;
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    try {
      game.frame(now);
    } catch (const std::exception& e) {
      if (failed.empty()) failed = e.what();
    }
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive") return 1;
  for (int i = 0; i < 120; i++) picture();
  // the test ends: its result, then the result's button "Menu"
  game.finish();
  CHECK(game.state == "result", "state %s after finish", game.state.c_str());
  for (int i = 0; i < 30; i++) picture();
  CHECK(failed.empty(), "a picture of the result failed: %s", failed.c_str());
  game.hud->onQuit();
  CHECK(game.state == "menu", "state %s after the result's Menu", game.state.c_str());
  // the pictures behind the menu: none fails (an exception ends the browser's loop of pictures), the camera moves
  failed.clear();
  picture();
  const Vector3 c0 = game.app.camera->position;
  const int f0 = game.frames;
  for (int i = 0; i < 600 && failed.empty(); i++) picture();
  const int asked = game.frames - f0;
  const Vector3 c1 = game.app.camera->position;
  const double moved = std::hypot(c1.x - c0.x, c1.y - c0.y, c1.z - c0.z);
  std::printf("menu: %d pictures, camera moved %.1f m, state %s\n", asked, moved, game.state.c_str());
  CHECK(failed.empty(), "a picture behind the menu failed: %s", failed.c_str());
  CHECK(asked >= 590, "the loop stopped: %d pictures of 600", asked);
  CHECK(moved > 1, "the camera behind the menu stood still (%.2f m)", moved);

  // ---- the same after the result's replay (it plays, and its bar's "back" brings the result again)
  game.lessonChosen = true;
  game.begin("exam", 0, true);
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  for (int i = 0; i < 300; i++) picture();
  game.finish();
  CHECK(game.hud->onReplay != nullptr, "no replay offered");
  if (game.hud->onReplay) {
    game.hud->onReplay();
    CHECK(game.state == "replay", "state %s after the result's replay", game.state.c_str());
    for (int i = 0; i < 120; i++) picture();
    game.onAction("pause");
    CHECK(game.state == "result", "state %s after the replay", game.state.c_str());
  }
  game.hud->onQuit();
  failed.clear();
  picture();
  const Vector3 r0 = game.app.camera->position;
  for (int i = 0; i < 600 && failed.empty(); i++) picture();
  const Vector3 r1 = game.app.camera->position;
  std::printf("menu after the replay: camera moved %.1f m\n", std::hypot(r1.x - r0.x, r1.y - r0.y, r1.z - r0.z));
  CHECK(failed.empty(), "a picture behind the menu failed: %s", failed.c_str());
  CHECK(std::hypot(r1.x - r0.x, r1.y - r0.y, r1.z - r0.z) > 1, "the camera behind the menu stood still");

  CHECK(game.frameFailures == 0, "%d pictures failed: %s", game.frameFailures, game.frameFailed.empty() ? "" : game.frameFailed.begin()->c_str());

  // ---- a picture that fails does not end the loop of pictures (1.7.7 asked for the next one at its end)
  game.looping = true;
  game.afterPlace = [] { throw std::runtime_error("a failing step (test)"); };
  game.begin("free", 0, true);
  game.frame(now += 1000.0 / 60);
  for (int i = 0; i < 20000 && game.state != "drive"; i++) {
    plat::native::pump();
    plat::native::runFrames();
  }
  const int fail0 = game.frames;
  for (int i = 0; i < 60; i++) {
    plat::native::pump();
    plat::native::runFrames();
  }
  game.looping = false;
  plat::native::runFrames();
  std::printf("after a failing picture: %d failed, %d pictures on\n", game.frameFailures, game.frames - fail0);
  CHECK(game.state == "drive", "state %s", game.state.c_str());
  CHECK(game.frameFailures == 1, "%d pictures failed", game.frameFailures);
  CHECK(game.frames - fail0 >= 59, "the loop stopped after the failing picture: %d pictures on", game.frames - fail0);

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_menuafter: ok\n");
  return 0;
}
