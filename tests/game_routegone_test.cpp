// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The route of the driving test after its piece of the map went (2.1.2's playtest, issue #2 item 2: "after the
 * driving test the 3D render stopped in the main menu – one frame only, the HUD kept working").
 *
 * The road network comes in pieces; a piece taken out takes its roads' lanes with it, and they are freed when the
 * next piece goes (world/lanes.h).  The navigator and the HUD kept the route's lanes (`routeLanes`) past that: the
 * HUD's map drew the test's route from them in the result and in the next drive, reading memory that had been
 * freed – natively a crash, in the browser a trap of the WebAssembly (or garbage) that ended the loop of pictures,
 * the page's buttons still working.  1.7.7 is JavaScript: what is pointed to stays alive there.
 *
 *   boot on the real map; the exam begins and is driven until its route is laid; it ends, the menu;
 *   the map is told to look far outside itself, so that every piece goes – one after the other;
 *   no lane the navigator or the HUD keeps is one the lane graph has let go of (checked by address only);
 *   a drive begins again: its pictures (the HUD's map among them) draw.
 *
 * It needs the real map and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <cmath>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>
#include <unordered_set>

#include "game/game.h"
#include "game/nav.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/maps_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "ui/hud.h"
#include "world/lanes.h"
#include "world/loader.h"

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
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"de"});
  if (!plat::gl::createContext("game_routegone_test", 640, 360)) {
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
  if (!game.app.map->pieces) {
    std::printf("SKIP: the map is not in pieces\n");
    return 0;
  }
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };
  // the exam, until its route is laid
  game.lessonChosen = true;
  game.begin("exam", 0, true);
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive") return 1;
  for (int i = 0; i < 600 && game.hud->routeLanes.empty(); i++) picture();
  const size_t laid = game.hud->routeLanes.size();
  std::printf("the test's route: %zu lanes\n", laid);
  CHECK(laid > 0, "no route laid");
  game.finish();
  for (int i = 0; i < 10; i++) picture();
  game.hud->onQuit();
  CHECK(game.state == "menu", "state %s", game.state.c_str());

  // every piece of the map goes: the map looks far outside itself (one piece a call)
  World& world = *game.app.world;
  const uint64_t removals0 = world.removals;
  for (int i = 0; i < 5000; i++) game.app.map->update(1e7, 1e7, 5);
  std::printf("pieces taken out: %llu\n", static_cast<unsigned long long>(world.removals - removals0));
  CHECK(world.removals - removals0 >= 2, "fewer than two pieces went: %llu", static_cast<unsigned long long>(world.removals - removals0));

  // what is kept of the route: lanes the graph still has (by address – a freed one is not looked into)
  std::unordered_set<const Lane*> live;
  for (const Lane* l : game.lanes->lanes)
    if (l) live.insert(l);
  int deadHud = 0;
  for (const Lane* l : game.hud->routeLanes)
    if (!live.count(l)) deadHud++;
  int deadNav = 0;
  for (const Lane* l : *game.nav->routeLanes)
    if (!live.count(l)) deadNav++;
  std::printf("kept: the HUD %zu lanes (%d freed), the navigator %zu (%d freed)\n", game.hud->routeLanes.size(), deadHud, game.nav->routeLanes->size(), deadNav);
  CHECK(deadHud == 0, "the HUD keeps %d lanes that were freed", deadHud);
  CHECK(deadNav == 0, "the navigator keeps %d lanes that were freed", deadNav);

  // a drive again: its pictures draw (the HUD's map with them)
  game.lessonChosen = true;
  game.begin("exam", 0, true);
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing again", game.state.c_str());
  for (int i = 0; i < 60; i++) picture();
  CHECK(game.frameFailures == 0, "%d pictures failed", game.frameFailures);

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_routegone: ok\n");
  return 0;
}
