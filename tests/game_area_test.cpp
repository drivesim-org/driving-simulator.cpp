// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Areas with rules in the game (lane C, S7 – src/game/game_editor.cpp, docs/EDITOR.md 5.7), on the real map:
 *
 *  - "Areas and rules" of the panel More; an area drawn round the car by taps on the tool's corners;
 *  - zone 30 chosen in its inspector: the roads of the world inside it are a zone 30 with that limit;
 *  - "no traffic": no car comes into being inside the area (2.6: the density inside it, not the whole world's by
 *    where the car stands), the count round the car is smaller; undone: as set again;
 *  - the zone's signs put up where roads cross its edge: they stand in the tiles;
 *  - (S6) a note put where the view looks, through the panel "Notes"; its pin;
 *  - Done, and the game started again: the roads are a zone 30 as the map loads, the signs stand, the note is there.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/area.h"
#include "game/game.h"
#include "input/input.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "ui/editor/areas.h"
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
  if (!plat::gl::createContext("game_area_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  forgetDevice();
  plat::native::savedFiles.clear();

  std::vector<int> roads;
  double signX = 0, signZ = 0;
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
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2];
    World& world = *game.app.world;
    const int usual = game.traffic ? game.traffic->targetCount : -1;

    game.enterEditor(carX, carY, carZ);
    CHECK(game.state == "edit" && game.editorAreas, "the editor is open, the areas' screen is made");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 30; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    ed::AreasPanel& areas = *game.editorAreas;

    // More → Areas and rules → New area; its corners: a square of 500 m round the car
    shell.moreBtn.click();
    dom::El entry;
    for (const dom::El& e : shell.panel.querySelectorAll(".ed-more-entry"))
      if (e.dataset("more") == "ed.area.title") entry = e;
    CHECK(entry, "More offers the areas");
    if (!entry) return 1;
    entry.click();
    shell.panel.querySelector(".ed-area-new").click();
    CHECK(areas.drawing && !shell.tool.hidden(), "drawing an outline");
    const std::vector<double> ring = {carX - 250, carZ - 250, carX + 250, carZ - 250, carX + 250, carZ + 250, carX - 250, carZ + 250};
    for (size_t i = 0; i + 1 < ring.size(); i += 2) areas.tapped(ring[i], carY, ring[i + 1]);
    // (seen from above: every corner lies in front of the camera)
    shell.view.setTop(true);
    picture();
    picture();
    CHECK(shell.outlineLayer.get("innerHTML").find("<polygon") != std::string::npos, "the outline is drawn over the picture");
    shell.tool.querySelector(".ed-tool-finish").click();
    CHECK(ed.selected && ed.selected->kind == "area", "finished: the area is selected");
    if (!ed.selected) return 1;
    roads = ed::roadsIn(world, ring);
    std::printf("%zu loaded roads have their middle in the area\n", roads.size());
    CHECK(!roads.empty(), "roads lie in it");

    // zone 30
    const auto rule = [&](const char* name) { return shell.inspector.querySelector(std::string(".ed-area-rule[data-rule=\"") + name + "\"]"); };
    rule("zone").querySelectorAll(".ed-choice")[1].click();
    for (int i = 0; i < 3000 && ed.netBusy > 0; i++) picture();
    plat::native::wait(ed.settled());
    {
      int zone = 0;
      for (const int id : roads) {
        const Edge* e = world.edges[id];
        if (e && e->zone == 30 && e->maxF == 30) zone++;
      }
      CHECK(zone == static_cast<int>(roads.size()), "the roads inside are a zone 30: %d of %zu", zone, roads.size());
    }
    CHECK(game.editorNetChanged, "the game knows that roads changed");

    // no traffic where the car stands; undone: as set
    rule("traffic").querySelectorAll(".ed-choice")[1].click();
    {
      const double t0 = plat::nowMs();
      while (plat::nowMs() - t0 < 1300) picture();
    }
    // (2.6 lane x: the density inside the area – no car comes into being in it; round it, beyond its edge 250 m away,
    // the traffic is as set, so the count round the car is smaller, not nought)
    CHECK(game.traffic && game.traffic->density && game.traffic->density(carX, carZ) == 0 && game.traffic->density(carX + 320, carZ) == 1, "no traffic in the area, as set outside it");
    CHECK(game.traffic && game.traffic->targetCount < usual && game.areaTraffic < 1 && game.areaTraffic > 0, "fewer round the car: target %d of %d (mean %g)",
          game.traffic ? game.traffic->targetCount : -1, usual, game.areaTraffic);
    CHECK(ed.undo(), "undone");
    {
      const double t0 = plat::nowMs();
      while (plat::nowMs() - t0 < 1300) picture();
    }
    CHECK(game.traffic && game.traffic->targetCount == usual && usual > 0, "as set again: %d (usually %d)", game.traffic ? game.traffic->targetCount : -1, usual);
    plat::native::wait(ed.settled());

    // the zone's signs
    CHECK(ed.selectArea(ed.areas()[0].p), "the area again");
    shell.inspector.querySelector(".ed-area-signs").click();
    const std::string said = shell.inspector.querySelector(".ed-message") ? shell.inspector.querySelector(".ed-message").textContent() : "";
    std::printf("%s\n", said.c_str());
    CHECK(said.find("Signs put up: ") == 0, "signs were put up: %s", said.c_str());
    for (const patch::Op& o : ed.session.steps.back().ops) {
      if (o.op != "add" || o.k != "sign" || !o.v.at("s").isArray() || o.v.at("s").array.empty() || o.v.at("s").array[0].asStr() != "274.1") continue;
      // one that stands in a loaded tile
      for (auto& tile : game.app.tiles->tiles)
        for (const SignPost& s : tile.second->header.signs)
          if (std::hypot(s.x - o.v.at("x").number, s.z - o.v.at("z").number) < 0.1 && !s.s.empty() && s.s[0] == "274.1") {
            signX = s.x;
            signZ = s.z;
          }
    }
    CHECK(signX != 0 || signZ != 0, "a zone sign stands in a loaded tile");

    // (S6) a note at the car's place: through the panel "Notes"
    shell.moreBtn.click();
    for (const dom::El& e : shell.panel.querySelectorAll(".ed-more-entry"))
      if (e.dataset("more") == "ed.note.title") e.click();
    CHECK(shell.panel.querySelector(".ed-note-text"), "More offers the notes");
    if (shell.panel.querySelector(".ed-note-text")) {
      shell.lookAt(carX, carZ);
      shell.panel.querySelector(".ed-note-text").value("Check this corner");
      shell.panel.querySelector(".ed-note-add").click();
    }
    CHECK(ed.notes().size() == 1 && std::hypot(ed.notes()[0].x - carX, ed.notes()[0].z - carZ) < 0.01, "a note where the view looks");
    picture();
    CHECK(shell.outlineLayer.get("innerHTML").find("class='pin on'") != std::string::npos, "its pin is drawn");

    // Done
    shell.doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    if (dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "saved, back in the drive");
    for (int i = 0; i < 120; i++) picture();
    CHECK(game.state == "drive", "still driving");
  }

  // the game started again: the zone as the map loads
  if (!failures && !roads.empty()) {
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
    for (int i = 0; i < 600 && !game.app.tiles->settled(); i++) picture();
    int zone = 0, there = 0;
    for (const int id : roads) {
      const Edge* e = game.app.world->edges[id];
      if (!e) continue;
      there++;
      if (e->zone == 30 && e->maxF == 30) zone++;
    }
    CHECK(there > 0 && zone == there, "loaded again: %d of %d roads are a zone 30", zone, there);
    bool sign = false;
    for (auto& tile : game.app.tiles->tiles)
      for (const SignPost& s : tile.second->header.signs) sign = sign || (std::hypot(s.x - signX, s.z - signZ) < 0.1 && !s.s.empty() && s.s[0] == "274.1");
    CHECK(sign, "the zone's sign stands");
    CHECK(game.app.patches->notes().size() == 1 && game.app.patches->notes()[0].text == "Check this corner", "the note came along in the patch");
    std::printf("%s", game.app.patches->reportText().c_str());
    CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "nothing of the patch is lost");
    game.settings.editorSave = "download+server";
  }
  forgetDevice();
  if (failures) {
    std::printf("game_area_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_area_test: ok");
  return 0;
}
