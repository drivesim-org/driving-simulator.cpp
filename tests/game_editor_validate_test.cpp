// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Validation in the game, on the real map (slice R6 of docs/EDITOR.md 4.8): the editor is opened where the car stands,
 * and
 *
 *  - the findings of the loaded map pieces are found (how many of each kind, and how long a full look takes is
 *    printed) – there are some;
 *  - the bar's button shows their number once the screen has had a few pictures to look;
 *  - one of them with a sure fix is fixed through its card in the panel: one step, the finding is gone, the world
 *    has the change; undo brings it back;
 *  - a second look after nothing changed finds nothing new and takes a fraction of the first.
 *
 * It needs every layer of the game (no "LINK" line) and a graphics context.  The map:
 * /home/user/driving-simulator/public/map – without it, nothing to test.
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/validate.h"
#include "game/game.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "physics/vehicle/index.h"
#include "ui/editor/shell.h"
#include "world/gonecheck.h"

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
  plat::native::mount(plat::locationBase(), "web/");
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_editor_validate_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  goneUnusable = true;
  {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    dom::native::setRect(ui, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&lang=en&quality=low&traffic=1")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 20;
      game.frame(now);
    };
    for (int i = 0; i < 40000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
    if (game.state != "drive") return 1;
    for (int i = 0; i < 100; i++) picture();
    game.vehicle->getModelPosition(game.mpos.data());
    const double px = game.mpos[0], pz = game.mpos[2];
    game.enterEditor(game.mpos[0], game.mpos[1], game.mpos[2]);
    CHECK(game.state == "edit", "the editor is open (state %s)", game.state.c_str());
    if (game.state != "edit") return 1;
    for (int i = 0; i < 60; i++) picture();
    ed::Editor& ed = *game.editor;
    const auto settle = [&] {
      for (int i = 0; i < 3000 && ed.netBusy > 0; i++) picture();
      plat::native::wait(ed.settled());
      for (int i = 0; i < 5; i++) picture();
    };

    // --- every finding of what is loaded ---
    ed::Validator v(ed);
    const double t0 = plat::nowMs();
    v.update();
    const double full = plat::nowMs() - t0;
    std::map<std::string, int> kinds;
    int sure = 0;
    for (const ed::Finding& f : v.all()) {
      kinds[f.kind]++;
      if (f.sure) sure++;
    }
    std::printf("%zu roads, %zu junctions, %zu tiles loaded: %zu findings (%d with a sure fix) in %.0f ms\n", game.app.world->allEdges.size(), game.app.world->allNodes.size(), game.app.tiles->tiles.size(), v.all().size(), sure, full);
    for (const auto& [k, n] : kinds) std::printf("  %-16s %d\n", k.c_str(), n);
    CHECK(!v.all().empty(), "the real map has findings");
    {
      const uint64_t before = v.version();
      const double t1 = plat::nowMs();
      v.update();
      const double again = plat::nowMs() - t1;
      std::printf("a second look with nothing changed: %.0f ms\n", again);
      CHECK(v.version() == before, "nothing changed: nothing new");
      CHECK(again < full / 2 + 50, "and much cheaper than the first (%.0f / %.0f ms)", again, full);
    }

    // --- the bar's button counts them (the screen looks a little every picture) ---
    for (int i = 0; i < 400; i++) picture();
    {
      const dom::El badge = ui.querySelector(".ed-findings .ed-badge");
      CHECK(badge, "the bar's button has a number");
      if (badge) std::printf("the bar says %s\n", badge.textContent().c_str());
      // (a tap opens the panel, a second tap shuts it – as the bar's other buttons do)
      dom::El btn = ui.querySelector(".ed-findings");
      CHECK(btn, "the bar's Findings button");
      if (btn) btn.click();
      for (int i = 0; i < 3; i++) picture();
      CHECK(game.editorShell->openedPanel() == "findings", "a tap opens the findings");
      btn = ui.querySelector(".ed-findings");
      if (btn) btn.click();
      for (int i = 0; i < 3; i++) picture();
      CHECK(game.editorShell->openedPanel().empty(), "a second tap shuts them");
    }

    // --- one finding near the car, with a sure fix of a road's or a sign's – fixed through its card ---
    const ed::Finding* pick = nullptr;
    {
      double best = 1e300;
      for (const ed::Finding& f : v.all()) {
        if (!f.sure || f.fixes.empty()) continue;
        const std::string& fix = f.fixes[0];
        // (what changes a record or a sign – not the network's structure)
        if (fix == "delRoad" || fix == "weld" || fix == "joinRoad") continue;
        const double d = std::hypot(f.x - px, f.z - pz);
        if (d < best) {
          best = d;
          pick = &f;
        }
      }
    }
    CHECK(pick != nullptr, "a finding with a sure fix");
    if (!pick) return 1;
    const ed::Finding f = *pick;
    std::printf("fixing %s (%s) at %.0f %.0f by %s\n", f.kind.c_str(), f.road.c_str(), f.x, f.z, f.fixes[0].c_str());
    game.editorShell->lookAt(f.x, f.z);
    for (int i = 0; i < 60; i++) picture();
    game.editorShell->openPanel("findings");
    for (int i = 0; i < 5; i++) picture();
    const size_t steps = ed.session.cursor;
    {
      const dom::El card = ui.querySelector(".ed-finding[data-finding='" + f.id + "'] .ed-finding-fix");
      CHECK(card, "its card in the panel");
      if (card) card.click();
      else ed::fixFinding(ed, f);
    }
    settle();
    CHECK(ed.session.cursor == steps + 1, "one step");
    v.update();
    CHECK(!v.find(f.id), "the finding is gone");
    if (f.thing.empty() && f.edge >= 0 && (f.kind == "walkOverRoad" || f.kind == "walkGap")) {
      const Edge* e = game.app.world->edges[f.edge];
      CHECK(e && std::abs((f.side > 0 ? e->swL : e->swR) - (f.fixes[0] == "dropWalk" ? 0 : f.kind == "walkGap" ? f.n : f.m)) < 0.05, "the world's road has the new pavement");
    }
    ed.undo();
    settle();
    v.update();
    CHECK(v.find(f.id), "undone: the finding is back");

    game.editorShell->leaveBtn.click();
    if (const dom::El dialog = ui.querySelector(".ed-dialog"); dialog && !dialog.hidden()) dialog.querySelectorAll(".ed-btn")[1].click();
    for (int i = 0; i < 20; i++) picture();
  }
  if (failures) {
    std::printf("%d failures\n", failures);
    return 1;
  }
  std::printf("game_editor_validate_test: all passed\n");
  return 0;
}
