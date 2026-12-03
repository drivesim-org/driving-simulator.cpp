// SPDX-License-Identifier: AGPL-3.0-only
/**
 * "Loading surroundings …" that never ends (2.1.2's playtest, issue #2 item 3).  The drive waits in tryPlace for
 * the roads round the start place, then for the ground under it: a place outside the map's area (an address of
 * another region, a place kept from a region chosen before) has no ground that could come, and a tile whose fetch
 * never answers holds the loading for good.  1.7.7 waits in the same way, for ever.
 *
 *   a drive asked for at a place outside the map: the loading screen says so at once, and its "Back to the menu"
 *   takes the player there; its "Start at the map's starting point" begins the drive on the map;
 *   a drive whose tiles do not answer: after LOAD_STALL_S seconds without anything new the loading screen says so,
 *   "Keep waiting" takes that back; once the tiles answer again, the drive begins.
 *
 * It needs the real map and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <cstdio>
#include <filesystem>
#include <string>

#include "core/task.h"
#include "game/game.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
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
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_loadstuck_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  dom::El ui = dom::el("div");
  // (in the page: the loading screen's bar is told only while it is shown)
  dom::body().append(ui);
  Game game(dom::el("canvas"), ui);
  plat::native::wait(game.boot(URLSearchParams("?lang=en")));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };
  const auto stuck = [&]() -> std::string {
    const dom::El s = ui.querySelector(".load-stuck p");
    return s ? s.textContent() : "";
  };
  const auto press = [&](const std::string& label) {
    for (const dom::El& b : ui.querySelectorAll(".load-stuck button"))
      if (b.textContent() == label) {
        b.click();
        return true;
      }
    return false;
  };
  for (int i = 0; i < 60; i++) picture();
  CHECK(game.state == "menu", "state %s after the boot", game.state.c_str());

  // ---- a place outside the map
  // (a place kept from another region, say: far off this map's area)
  const auto beginFar = [&] {
    game.begin("free", 0, true);
    game.spawn->x = 900000;
    game.spawn->z = -900000;
    game.spawn->rough = false;
  };
  beginFar();
  for (int i = 0; i < 600 && stuck().empty(); i++) picture();
  std::printf("outside: state %s, says \"%s\"\n", game.state.c_str(), stuck().c_str());
  CHECK(game.state == "placing", "state %s", game.state.c_str());
  CHECK(stuck().find("outside the area of this map") != std::string::npos, "the loading screen says \"%s\"", stuck().c_str());
  CHECK(!press("Keep waiting"), "waiting is offered where nothing can come");
  CHECK(press("Back to the menu"), "no way back to the menu");
  CHECK(game.state == "menu", "state %s after \"Back to the menu\"", game.state.c_str());
  // … and the map's starting point instead
  beginFar();
  for (int i = 0; i < 600 && stuck().empty(); i++) picture();
  CHECK(press("Start at the map's starting point"), "no way to the map's starting point");
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after starting at the map's starting point", game.state.c_str());
  CHECK(game.spawn && game.spawn->x < 100000, "placed at %.0f", game.spawn ? game.spawn->x : -1.0);

  // ---- tiles that never answer
  game.toMenu();
  for (int i = 0; i < 10; i++) picture();
  TileManager& tiles = *game.app.tiles;
  const auto own = tiles.fetch;
  std::vector<Resolver<plat::Response>> held;
  bool answer = false;
  tiles.fetch = [&](std::string url) -> Task<plat::Response> {
    if (answer) return own ? own(std::move(url)) : plat::fetch(std::move(url));
    held.emplace_back();
    return held.back().task();
  };
  // (somewhere the tiles are not loaded yet: the far end of the map's places)
  const std::vector<SpawnJson>& spawns = game.app.world->json.spawns;
  const int last = static_cast<int>(spawns.size()) - 1;
  game.begin("free", last, true);
  const double t0 = game.time;
  for (int i = 0; i < 60 * 60 && stuck().empty() && game.state == "placing"; i++) picture();
  std::printf("tiles held: %zu asked, state %s after %.0f s, says \"%s\"\n", held.size(), game.state.c_str(), game.time - t0, stuck().c_str());
  CHECK(game.state == "placing", "state %s", game.state.c_str());
  CHECK(stuck().find("Nothing new has arrived for 40 s") != std::string::npos, "the loading screen says \"%s\"", stuck().c_str());
  CHECK(game.time - t0 >= Game::LOAD_STALL_S - 1, "said after %.0f s", game.time - t0);
  CHECK(press("Keep waiting") && stuck().empty(), "\"Keep waiting\" left \"%s\"", stuck().c_str());
  // the network answers again: what was asked for fails (as a fetch given up), is asked for anew – and comes
  answer = true;
  for (Resolver<plat::Response>& r : held) r.resolve(plat::Response{});
  for (int i = 0; i < 40000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s once the tiles answer", game.state.c_str());

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_loadstuck: ok\n");
  return 0;
}
