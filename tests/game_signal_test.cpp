// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Traffic lights in the editor, in the game (lane C, S4 – src/game/game_editor.cpp, docs/EDITOR.md 5.6), on the
 * real map:
 *
 *  - a junction with lights near the start is selected in the editor: the inspector is its programme;
 *  - a phase is made longer on the screen: the world's record and the running lights have the new cycle;
 *    "Let the lights run": the programme goes on while the editor is open;
 *  - "very often out of order": the lights flash, the junction is put together anew and is ruled by its signs;
 *    undone: it has its lights again;
 *  - Done, and the game started again: the map loads with the programme of the patch.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

#include "editor/editor.h"
#include "editor/tools/signal.h"
#include "game/game.h"
#include "input/input.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/signals.h"
#include "physics/vehicle/index.h"
#include "ui/editor/programme.h"
#include "ui/editor/shell.h"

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

void forgetDevice() {
  plat::localStorage().removeItem(ed::SESSION_KEY);
  patch::PatchStore store;
  while (!store.list.empty()) store.remove(store.list[0].id);
}

}  // namespace

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_signal_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  forgetDevice();
  plat::native::savedFiles.clear();

  int lights = -1;
  double green = 0;
  {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    dom::native::setRect(ui, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car")));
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
    for (int i = 0; i < 600 && !game.app.tiles->settled(); i++) picture();
    game.settings.editorSave = "device";
    game.vehicle->getModelPosition(game.mpos.data());
    World& world = *game.app.world;

    // the junction with lights nearest to the car, among those that are loaded
    const Node* at = nullptr;
    double best = 1e18;
    for (const Node* n : world.nodes) {
      if (!n || n->sc < 0 || n->stub || !world.signals[n->sc] || world.signals[n->sc]->ped || n->dark) continue;
      const double d = std::hypot(n->x - game.mpos[0], n->z - game.mpos[2]);
      if (d < best) {
        best = d;
        at = n;
      }
    }
    if (!at) {
      std::printf("SKIP: no junction with lights is loaded round the start\n");
      return 0;
    }
    lights = at->sc;
    const double jx = at->x, jy = at->y, jz = at->z;
    std::printf("the lights %d at %.0f, %.0f (%.0f m from the car), %zu phases\n", lights, jx, jz, best, world.signals[lights]->phases.size());

    game.enterEditor(jx, jy, jz);
    CHECK(game.state == "edit" && game.editor && game.editorProgramme, "the editor is open, the programme's screen is made");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 60; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    CHECK(ed.selectSignalNear(jx, jz, 20) && ed.selected->kind == "signal" && ed.selected->ref.n == lights, "the lights selected");
    CHECK(!ed.selected->label.empty(), "named by the roads that meet there: %s", ed.selected->label.c_str());
    const size_t rows = shell.inspector.querySelectorAll(".ed-sig-rows .ed-sig-row").size();
    const int groups = world.signals[lights]->groups;
    CHECK(static_cast<int>(rows) == groups && shell.inspector.textContent().find("Traffic lights") == 0, "the inspector is the programme: %zu rows for %d groups", rows, groups);
    CHECK(!shell.inspector.querySelector(".ed-finding"), "nothing wrong with the map's programme: %s", shell.inspector.querySelector(".ed-finding") ? shell.inspector.querySelector(".ed-finding").textContent().c_str() : "");
    picture();
    CHECK(!game.editorProgramme->cursor.hidden(), "the mark of now is on the timeline");

    // the first main phase three seconds longer, on the screen
    const double cycle0 = ed::viewProgramme(ed.selected->record).cycle;
    green = world.signals[lights]->phases[0].d;
    for (int k = 0; k < 3; k++) {
      shell.inspector.querySelector(".ed-sig-phase .ed-more").click();
      for (int i = 0; i < 400 && ed.netBusy > 0; i++) picture();
      plat::native::wait(ed.settled());
    }
    CHECK(world.signals[lights]->phases[0].d == green + 3, "the world's record: %.0f s (was %.0f)", world.signals[lights]->phases[0].d, green);
    CHECK(shell.inspector.querySelector(".ed-sig-cycle").textContent() == "Cycle: " + jsNumberText(cycle0 + 3) + " s", "the screen: %s", shell.inspector.querySelector(".ed-sig-cycle").textContent().c_str());
    // the running lights have the new cycle: the first group changes when the longer programme says
    {
      double sum = 0;
      for (const SignalPhaseJson& p : world.signals[lights]->phases) sum += p.d;
      CHECK(sum == cycle0 + 3 && game.signals->cycleTime(lights) < sum, "the lights' cycle is the record's");
    }
    // the lights stand while one edits – and run when let
    const double stood = game.signals->cycleTime(lights);
    for (int i = 0; i < 30; i++) picture();
    CHECK(game.signals->cycleTime(lights) == stood, "the lights stand still in the editor");
    shell.inspector.querySelector(".ed-sig-run-btn").click();
    CHECK(game.editorRun && shell.inspector.querySelector(".ed-sig-run-btn").getAttribute("aria-pressed") == "true", "let the lights run");
    const double t0 = plat::nowMs();
    while (plat::nowMs() - t0 < 400) picture();
    CHECK(game.signals->cycleTime(lights) != stood, "they run: %.2f → %.2f", stood, game.signals->cycleTime(lights));

    // very often out of order: flashing, the junction ruled by its signs; undone: lights again
    const auto nodeOf = [&]() -> const Node* {
      for (const Node* n : world.nodes)
        if (n && n->sc == lights && !n->stub) return n;
      return nullptr;
    };
    CHECK(nodeOf() && !nodeOf()->dark && !game.signals->isDark(lights), "the lights work");
    CHECK(ed.set("out", Json(100000)), "out of order, always");
    for (int i = 0; i < 400 && ed.netBusy > 0; i++) picture();
    plat::native::wait(ed.settled());
    CHECK(game.signals->isDark(lights) && game.signals->get(lights, 0) == SIG_FLASH, "flashing amber");
    CHECK(nodeOf() && nodeOf()->dark, "the junction knows: it is ruled by its signs now");
    {
      bool anyGroup = false;
      for (const Arm* a : nodeOf()->arms) anyGroup = anyGroup || a->sg >= 0;
      CHECK(!anyGroup, "no approach is ruled by a light");
    }
    CHECK(ed.undo(), "undone");
    for (int i = 0; i < 400 && ed.netBusy > 0; i++) picture();
    plat::native::wait(ed.settled());
    CHECK(!game.signals->isDark(lights) && nodeOf() && !nodeOf()->dark, "the lights work again");
    {
      bool anyGroup = false;
      for (const Arm* a : nodeOf()->arms) anyGroup = anyGroup || a->sg >= 0;
      CHECK(anyGroup, "the approaches are ruled by the lights again");
    }

    // a road near it offers "Traffic lights here"
    {
      const Node* n = nodeOf();
      const Edge* road = n && !n->arms.empty() ? n->arms[0]->edge : nullptr;
      if (road) {
        ed.select(ed::edgeThing(*road, n->x + n->arms[0]->dx * 25, n->y, n->z + n->arms[0]->dz * 25));
        const dom::El here = shell.inspector.querySelector(".ed-sig-here");
        CHECK(here && here.textContent() == "Traffic lights here", "the road's inspector offers the lights");
        if (here) here.click();
        CHECK(ed.selected && ed.selected->kind == "signal" && ed.selected->ref.n == lights, "pressed: the lights are selected");
      }
    }

    // Done
    shell.doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    if (dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1 && !game.editorRun, "saved, back in the drive");
    for (int i = 0; i < 60; i++) picture();
    CHECK(world.signals[lights] && world.signals[lights]->phases[0].d == green + 3, "the programme stays in the drive");
  }

  // the game started again: the map loads with the patch
  if (!failures && lights >= 0) {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 60;
      game.frame(now);
    };
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    for (int i = 0; i < 2000 && !game.app.world->signals[lights]; i++) picture();
    const SignalControllerJson* c = game.app.world->signals[lights];
    CHECK(c && c->phases[0].d == green + 3, "loaded again: %.0f s", c ? c->phases[0].d : -1);
    std::printf("%s", game.app.patches->reportText().c_str());
    CHECK(game.app.patches->count(patch::OpState::Applied) == 1 && game.app.patches->count(patch::OpState::Orphaned) == 0, "the patch's one operation applied");
    game.settings.editorSave = "download+server";
  }
  forgetDevice();
  if (failures) {
    std::printf("game_signal_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_signal_test: ok");
  return 0;
}
