// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's leftovers of 2.6.0, lane x, in the game on the real map (src/game/game_editor.cpp):
 *
 *  - while the editor is open the world stands still: the lights' clock does not run, no car moves;
 *  - **"The world runs"** of the panel More: the lights' clock runs, the cars of the traffic drive (round the place
 *    the editor looks at), the player's own vehicle stays where it stands; switched off: still again; leaving the
 *    editor switches it off;
 *  - **a corner of a collision box pulled** through the shell's drag (Game's `placeDrag` chain): a barrier put down,
 *    its corner pulled out – the game's own collider stops a circle where the box's side is now;
 *  - **one change taken back** from the list "Changes": the barrier's putting down is taken back with the change
 *    that built on it – nothing stands in the way there any more;
 *  - the box of what is selected is drawn in three dimensions over the picture.
 *
 * Needs an OpenGL ES context off screen and the original's map (public/map; else it skips, as game_test does).
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/collision.h"
#include "game/game.h"
#include "input/input.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/collision.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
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
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_editor_leftovers26_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  forgetDevice();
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
    /** pictures for so long (the editor's own steps go by the real clock) */
    const auto pictures = [&](double ms) {
      const double t0 = plat::nowMs();
      while (plat::nowMs() - t0 < ms) picture();
    };
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
    if (game.state != "drive") return 1;
    for (int i = 0; i < 600 && !game.app.tiles->settled(); i++) picture();
    // (some traffic to look at: the drive runs a little)
    for (int i = 0; i < 600; i++) picture();
    game.settings.editorSave = "device";
    game.vehicle->getModelPosition(game.mpos.data());
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2];

    game.enterEditor(carX, carY, carZ);
    CHECK(game.state == "edit" && game.editorShell, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 30; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;

    // --- the world stands still ---
    const auto places = [&] {
      std::map<int, std::pair<double, double>> at;
      for (const TrafficCar* c : game.traffic->cars) at[c->id] = {c->x, c->z};
      return at;
    };
    const auto moved = [&](const std::map<int, std::pair<double, double>>& before) {
      int n = 0;
      for (const TrafficCar* c : game.traffic->cars) {
        const auto it = before.find(c->id);
        if (it != before.end() && std::hypot(c->x - it->second.first, c->z - it->second.second) > 1) n++;
      }
      return n;
    };
    std::printf("%zu cars of the traffic when the editor opens\n", game.traffic->cars.size());
    {
      const auto before = places();
      const double lights = game.signals->time;
      pictures(1500);
      CHECK(moved(before) == 0 && game.signals->time == lights && !game.editorWorldRuns, "the editor is open: the world stands still (%d cars moved)", moved(before));
    }

    // --- "The world runs" ---
    shell.moreBtn.click();
    dom::El sw = shell.panel.querySelector(".ed-world-runs");
    CHECK(sw && sw.getAttribute("aria-pressed") == "false", "More has the switch \"The world runs\", off");
    if (!sw) return 1;
    sw.click();
    CHECK(game.editorWorldRuns, "switched on");
    sw = shell.panel.querySelector(".ed-world-runs");
    CHECK(sw && sw.getAttribute("aria-pressed") == "true", "the switch shows it");
    shell.moreBtn.click();
    {
      /** pictures until the lights' clock went on by so many seconds (a slow machine steps the world a tenth of a second a picture) */
      const auto worldFor = [&](double seconds) {
        const double from = game.signals->time, t0 = plat::nowMs();
        while (game.signals->time < from + seconds && plat::nowMs() - t0 < 120000) picture();
        return game.signals->time - from;
      };
      // (the traffic fills up round the place looked at, then drives)
      const double filled = worldFor(4);
      CHECK(filled >= 4, "the lights' clock runs (%.2f s)", filled);
      const auto before = places();
      worldFor(4);
      std::printf("%zu cars, %d of them moved in 4 s of the world\n", game.traffic->cars.size(), moved(before));
      CHECK(!game.traffic->cars.empty() && moved(before) >= 1, "the traffic drives (%d of %zu cars moved)", moved(before), game.traffic->cars.size());
      CHECK(game.state == "edit", "still editing");
      double at[3];
      game.vehicle->getModelPosition(at);
      CHECK(std::hypot(at[0] - carX, at[2] - carZ) < 0.05, "the player's own vehicle stands where it stood (%.2f m)", std::hypot(at[0] - carX, at[2] - carZ));
    }
    // off again: still
    shell.moreBtn.click();
    sw = shell.panel.querySelector(".ed-world-runs");
    if (sw) sw.click();
    shell.moreBtn.click();
    CHECK(!game.editorWorldRuns, "switched off");
    {
      pictures(300);
      const auto before = places();
      const double lights = game.signals->time;
      pictures(1500);
      CHECK(moved(before) == 0 && game.signals->time == lights, "still again (%d cars moved)", moved(before));
    }

    // --- a barrier put down beside the car, a corner pulled out: the game's own collider has its side there ---
    // (a free place near the car: nothing of the world collides where the box and its sides will be)
    double bx = carX + 14, bz = carZ + 9;
    {
      const double offsets[][2] = {{14, 9}, {-14, 9}, {20, -12}, {-18, -15}, {9, 24}, {-9, -24}, {30, 4}, {-30, -6}, {40, 40}, {-40, 40}};
      for (const auto& o : offsets) {
        const double x = carX + o[0], z = carZ + o[1], y = game.app.tiles->heightAt(x, z);
        bool free = y == y;
        for (double dx = -2; dx <= 4 && free; dx += 0.5)
          for (double dz = -3.5; dz <= 2.5 && free; dz += 0.5) free = !game.collider->circleBlocked(x + dx, y + 0.5, z + dz, 0.3);
        if (!free) continue;
        bx = x;
        bz = z;
        break;
      }
    }
    ed.showLayer("collision", true);
    patch::CollShape s;
    s.x = bx;
    s.z = bz;
    s.y = JS_NAN;
    s.w = 2;
    s.l = 3;
    s.h = 1.6;
    const size_t steps = ed.session.cursor;
    CHECK(ed::addShape(ed, s) && ed.selected && ed.selected->kind == "collider", "a barrier put down");
    for (int i = 0; i < 20; i++) picture();
    const double by = ed.selected ? ed.selected->y : carY;
    // (its length runs along z, its width along x: the side at +x is 1 m from its middle)
    CHECK(game.collider->circleBlocked(bx + 1, by + 0.5, bz, 0.15) && !game.collider->circleBlocked(bx + 3, by + 0.5, bz, 0.15), "it stands in the way at its side, not 3 m from its middle");
    // (seen from above, looking at it: every corner lies in front of the camera)
    shell.lookAt(bx, bz);
    shell.view.setTop(true);
    for (int i = 0; i < 4; i++) picture();
    CHECK(shell.hostOf().placeDrag && shell.hostOf().placeDrag(0, bx + 1, by, bz - 1.5), "a drag from its corner is taken");
    shell.hostOf().placeDrag(1, bx + 2.5, by, bz - 2);
    picture();
    CHECK(shell.outlineLayer.get("innerHTML").find("pull") != std::string::npos, "while it is pulled the picture shows the shape as it would be");
    CHECK(shell.hostOf().placeDrag(2, bx + 3, by, bz - 2.5), "lifted");
    for (int i = 0; i < 20; i++) picture();
    CHECK(ed.session.cursor == steps + 2 && ed.selected && std::abs(ed.selected->record.at("w").asNum() - 4) < 0.011 && std::abs(ed.selected->record.at("l").asNum() - 4) < 0.011, "one step: 4 m × 4 m (%g × %g)",
          ed.selected ? ed.selected->record.at("l").asNum() : 0, ed.selected ? ed.selected->record.at("w").asNum() : 0);
    CHECK(game.collider->circleBlocked(bx + 3, by + 0.5, bz, 0.15), "the game's collider: its side stands 3 m from where its middle was");

    // --- what is selected, in three dimensions ---
    picture();
    CHECK(shell.outlineLayer.get("innerHTML").find("class='sel3d'") != std::string::npos && shell.selBox && std::abs(shell.selBox->y1 - shell.selBox->y0 - 1.6) < 0.01, "the selected shape's box is drawn, 1.6 m high");

    // --- the list "Changes": the putting down taken back – the pull that built on it goes with it ---
    shell.changesBtn.click();
    dom::El row;
    for (const dom::El& r : shell.panel.querySelectorAll(".ed-steps li.ed-step"))
      if (r.dataset("step") == std::to_string(steps)) row = r;
    CHECK(row && row.querySelector(".ed-step-revert"), "the list has the change with its \"Take back\"");
    if (row) {
      row.querySelector(".ed-step-revert").click();
      CHECK(ed.session.cursor == steps + 2, "the pull builds on it: asked once more");
      for (const dom::El& r : shell.panel.querySelectorAll(".ed-steps li.ed-step"))
        if (r.dataset("step") == std::to_string(steps)) r.querySelector(".ed-step-revert").click();
    }
    for (int i = 0; i < 20; i++) picture();
    CHECK(ed.session.cursor == steps && ed.session.canRedo(), "both taken back, to be done again by Redo");
    CHECK(!game.collider->circleBlocked(bx + 3, by + 0.5, bz, 0.15) && !game.collider->circleBlocked(bx + 1, by + 0.5, bz, 0.15), "nothing stands in the way there any more");
    shell.changesBtn.click();

    // --- leaving switches the world's running off ---
    game.editorWorldRuns = true;
    game.leaveEditor("");
    CHECK(game.state == "drive" && !game.editorWorldRuns, "left: the drive, and the switch is off for the next time");
    for (int i = 0; i < 120; i++) picture();
    CHECK(game.state == "drive", "still driving");
  }
  forgetDevice();
  if (failures) {
    std::printf("game_editor_leftovers26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("game_editor_leftovers26_test: ok\n");
  return 0;
}
