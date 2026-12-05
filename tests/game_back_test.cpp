// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The phone's back button (2026-12-05, v2.2.1's promise, issue #4 item 2): a step back asks
 * before it leaves the drive – the page's history guard calls Game::backPressed
 * (platform/web/library_fahrsim.js), and the answers here are what it needs:
 *
 *   1: the game handled the step back and the drive is still on – the guard must stay;
 *   2: the drive was left (the menu) – the next step back leaves the page;
 *   0: nothing was open.
 *
 *   in the drive, "no" to the question keeps the drive (and asks again next time);
 *   "yes" goes to the menu; the next drive guards again; in the pause a step back resumes.
 *
 * It needs the real map (MAP_DIR) and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>

#include "game/game.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "tests/game_realmap.h"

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
  const std::string mapDir = realMapDir();
  if (mapDir.empty()) {
    std::printf("SKIP: no map (MAP_DIR, public/map or the original's public/map)\n");
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_back_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }

  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?start=free&traffic=0&quality=low&lang=en")));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };
  for (int i = 0; i < 50000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive") return 1;

  // (the drive is guarded as soon as it is on – resume)
  CHECK(plat::native::backGuarded, "the drive did not arm the back guard");

  // "no" to the question: the drive stays, and it asks again next time
  plat::native::confirmAnswer = false;
  plat::native::confirmed.clear();
  CHECK(game.backPressed() == 1, "a cancelled step back did not say 1");
  CHECK(game.state == "drive", "the drive was left although the question was answered no (state %s)", game.state.c_str());
  CHECK(plat::native::backGuarded, "the guard was dropped although the drive goes on");
  CHECK(!plat::native::confirmed.empty() && plat::native::confirmed.back() == tr("backAsk", "en"), "the question was not asked (%zu)", plat::native::confirmed.size());

  // "yes": the menu, and the guard lets go
  plat::native::confirmAnswer = true;
  CHECK(game.backPressed() == 2, "leaving the drive did not say 2");
  CHECK(game.state == "menu", "not in the menu after leaving the drive (state %s)", game.state.c_str());
  CHECK(!plat::native::backGuarded, "the menu is still guarded");
  // (nothing is open in the menu: a step back there leaves the page)
  CHECK(game.backPressed() == 0, "a step back in the menu did not say 0");

  // the next drive guards again
  game.begin("free", 0, true);
  for (int i = 0; i < 50000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "the next drive did not begin (state %s)", game.state.c_str());
  CHECK(plat::native::backGuarded, "the next drive did not arm the back guard");

  // in the pause a step back resumes the drive
  game.onAction("pause");
  CHECK(game.state == "pause", "not paused (state %s)", game.state.c_str());
  CHECK(game.backPressed() == 1, "a step back in the pause did not say 1");
  CHECK(game.state == "drive", "the pause was not resumed (state %s)", game.state.c_str());
  CHECK(plat::native::backGuarded, "the resumed drive is not guarded");

  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("ok: the back button asks before it leaves the drive\n");
  return 0;
}
