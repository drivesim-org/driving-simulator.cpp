// SPDX-License-Identifier: AGPL-3.0-only
/**
 * v24-fix3 (2.4.0's phone check): the place of a photo to upload picked on the big map – from the MAIN MENU, no
 * drive running.  The wasm build fell over there ("memory access out of bounds"): the game's pick cleared
 * itself (extraLayers.pick) while it ran, which destroyed its own closure – `this` and the panel's callback –
 * before it closed the map and handed the place on; from the menu, closeMap() builds the menu anew in that
 * freed memory.  The game fell back to the menu and the upload form was gone.
 *
 * The page as a player has it: the game in the main menu, "Upload a photo or 360° panorama" open (the panel of
 * the account settings), a picture chosen, "Pick on the map", a tap on the map: the map closes, the game is in
 * the menu again – and the upload form is back, with the place picked there.  Then the same once more (the
 * second pick must work as the first).
 *
 * It needs the real map (MAP_DIR) and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <cmath>
#include <cstdio>
#include <string>

#include "game/game.h"
#include "net/images.h"
#include "net/online.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "tests/game_realmap.h"
#include "ui/bigmap.h"
#include "ui/maplayers.h"
#include "ui/netpanels.h"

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

namespace {

/** a JPEG of w × h made by the native canvas */
Bytes jpeg(int w, int h) {
  Canvas c(w, h);
  Ctx2D g = c.getContext2D();
  g.fillStyle("#3a7bd5");
  g.fillRect(0, 0, w, h);
  return net::dataUrlBytes(c.toDataURL("image/jpeg", 0.9));
}

void pointer(const dom::El& c, const std::string& type, double x, double y) {
  dom::Event e;
  e.type = type;
  e.clientX = x;
  e.clientY = y;
  e.pointerId = 1;
  e.pointerType = "touch";
  dom::native::dispatch(c, e);
}

dom::El buttonSaying(const dom::El& root, const std::string& text) {
  for (const dom::El& b : root.querySelectorAll(".net-panel .btn"))
    if (b.textContent() == text) return b;
  return dom::El();
}

}  // namespace

int main() {
  const std::string mapDir = realMapDir();
  if (mapDir.empty()) {
    std::printf("SKIP: no map (MAP_DIR, public/map or the original's public/map)\n");
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(390, 844, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_photopick_test", 390, 844)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }

  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?lang=en&traffic=0&quality=low")));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "menu"; i++) picture();
  CHECK(game.state == "menu", "state %s after booting", game.state.c_str());
  if (game.state != "menu" || !game.online) return 1;
  for (int i = 0; i < 30; i++) picture();
  net::Online& on = *game.online;
  CHECK(static_cast<bool>(on.host.pickOnMap), "the game offers no pick on the map");

  // the upload panel as the account panel opens it (its "back": the menu)
  bool backed = false;
  net::showUpload(on, [&backed] { backed = true; });
  for (int i = 0; i < 5; i++) picture();
  CHECK(static_cast<bool>(game.ui.querySelector(".net-panel")), "no upload panel");
  plat::native::filesToPick.push_back({"Rathaus.jpg", jpeg(64, 32)});
  if (dom::El file = game.ui.querySelector(".net-panel .net-file")) file.click();
  for (int i = 0; i < 600 && !buttonSaying(game.ui, on.t("net.placeMap")); i++) picture();

  for (int round = 1; round <= 2; round++) {
    dom::El pick = buttonSaying(game.ui, on.t("net.placeMap"));
    CHECK(static_cast<bool>(pick), "round %d: no \"Pick on the map\" in the upload panel", round);
    if (!pick) break;
    pick.click();
    CHECK(game.state == "map", "round %d: the map did not open from the menu (state %s)", round, game.state.c_str());
    CHECK(static_cast<bool>(extraLayers.pick), "round %d: nothing waits for the place", round);
    for (int i = 0; i < 20; i++) picture();
    dom::El c = game.ui.querySelector(".bigmap canvas");
    CHECK(static_cast<bool>(c), "round %d: no map on the page", round);
    if (!c) break;
    dom::native::setRect(c, {0, 0, 390, 844});
    // a tap a little off the middle (the middle: where the map opened round)
    pointer(c, "pointerdown", 195 + 40.0 * round, 422);
    pointer(c, "pointerup", 195 + 40.0 * round, 422);
    for (int i = 0; i < 30; i++) picture();
    CHECK(game.state == "menu", "round %d: state %s after the tap – back in the menu expected", round, game.state.c_str());
    CHECK(!extraLayers.pick, "round %d: the pick is still waiting", round);
    CHECK(!game.bigMap->isOpen(), "round %d: the map is still open", round);
    const dom::El panel = game.ui.querySelector(".net-panel");
    CHECK(static_cast<bool>(panel), "round %d: the upload form is gone after the pick", round);
    if (!panel) break;
    const std::string text = panel.textContent();
    CHECK(text.find(on.t("net.from.map")) != std::string::npos, "round %d: the place is not the one picked: %s", round, text.c_str());
    CHECK(text.find("Rathaus.jpg") != std::string::npos, "round %d: the chosen picture is gone", round);
  }
  CHECK(!backed, "the panel was left");

  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("ok: a place picked on the map from the main menu, the upload form kept\n");
  return 0;
}
