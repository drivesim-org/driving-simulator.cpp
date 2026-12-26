// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The patch manager in the game (lane C, S5 – src/game/game_editor.cpp, docs/EDITOR.md 3.7), on the real map:
 *
 *  - "Done" with the setting "only keep on this device": no file is handed out, the patch is kept;
 *  - bar → More → My patches: the patch is listed with what the applier said of it; its switch takes the
 *    change out of the world and puts it back; "Download" hands the file out; "Go there" of the report;
 *  - the settings of "Done" set in the manager are the game's settings;
 *  - the game started again with "Use my patches while playing" off: the map is the map's own.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

#include "editor/editor.h"
#include "game/game.h"
#include "game/mapreports.h"
#include "game/settings.h"
#include "input/input.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/vehicle/index.h"
#include "ui/editor/patches.h"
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
  if (!plat::gl::createContext("game_patches_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  forgetDevice();
  plat::native::savedFiles.clear();

  std::string tileKeyOf, plate, platedBefore;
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
    game.vehicle->getModelPosition(game.mpos.data());
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2];
    // (the settings as a new player has them, whatever this device kept)
    game.settings.editorSave = "device";
    game.settings.editorUseMine = true;
    game.settings.editorLicenceOk = false;
    game.settings.server = NO_SERVER;

    game.enterEditor(carX, carY, carZ);
    CHECK(game.state == "edit" && game.editor && game.editorShell && game.editorPatches, "the editor is open, the manager is made");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 30; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;

    // a sign of a loaded tile gets another plate
    LoadedTile* tile = nullptr;
    size_t signAt = 0;
    for (auto& entry : game.app.tiles->tiles) {
      LoadedTile& t = *entry.second;
      for (size_t i = 0; i < t.header.signs.size() && !tile; i++) {
        if (t.header.signs[i].ed < 0) continue;
        tile = &t;
        signAt = i;
      }
    }
    CHECK(tile != nullptr, "a tile with a sign of its own is loaded");
    if (!tile) return 1;
    tileKeyOf = tile->key;
    const SignPost sign = tile->header.signs[signAt];
    signX = sign.x;
    signZ = sign.z;
    platedBefore = sign.s.empty() ? "" : sign.s[0];
    plate = platedBefore == "274-30" ? "274-20" : "274-30";
    const auto plateNow = [&]() -> std::string {
      const auto found = game.app.tiles->tiles.find(tileKeyOf);
      if (found == game.app.tiles->tiles.end()) return "(tile gone)";
      for (const SignPost& s : found->second->header.signs)
        if (std::hypot(s.x - signX, s.z - signZ) < 0.05) return s.s.empty() ? "" : s.s[0];
      return "(sign gone)";
    };
    ed.select(ed::signThing(*tile, signAt, game.app.patches.get()));
    Json plates = Json::makeArray();
    plates.push(Json(plate));
    CHECK(ed.set("s", plates) && plateNow() == plate, "the sign's plate changed to %s", plate.c_str());
    CHECK(shell.count.textContent() == "Changes: 1", "the bar counts: %s", shell.count.textContent().c_str());

    // Done, only kept
    shell.doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    CHECK(dialog && !dialog.hidden() && dialog.textContent().find("downloaded") == std::string::npos, "Done asks, and says nothing of a download");
    dialog.querySelector("input").value("Sign at the start");
    dialog.querySelector(".ed-btn.ed-done").click();
    CHECK(game.state == "drive" && plat::native::savedFiles.empty() && game.patchStore->list.size() == 1 && game.tipText == "Saved on this device", "kept on the device only: %s", game.tipText.c_str());
    if (game.patchStore->list.size() != 1) return 1;
    const std::string id = game.patchStore->list[0].id;
    for (int i = 0; i < 20; i++) picture();
    CHECK(plateNow() == plate, "the patch applies in the drive");

    // the manager
    game.enterEditor(carX, carY, carZ);
    for (int i = 0; i < 10; i++) picture();
    shell.moreBtn.click();
    const dom::El entry = shell.panel.querySelector(".ed-more-patches");
    CHECK(entry, "More offers the patches");
    if (!entry) return 1;
    entry.click();
    ed::PatchesPanel& panel = *game.editorPatches;
    const auto card = [&]() { return panel.box.querySelector(".ed-card[data-patch=\"" + id + "\"]"); };
    CHECK(panel.shown() && card() && card().querySelector(".ed-card-title").textContent() == "Sign at the start", "the manager lists the patch");
    if (!card()) return 1;
    CHECK(card().querySelector(".ed-sums").textContent() == "Applied: 1", "the applier's word: %s", card().querySelector(".ed-sums").textContent().c_str());
    CHECK(!card().querySelector(".ed-send"), "no server is set: no sending offered");
    card().querySelector(".ed-switch").click();
    for (int i = 0; i < 5; i++) picture();
    CHECK(plateNow() == platedBefore && !game.patchStore->byId(id)->on, "switched off: the sign is the map's again (%s)", plateNow().c_str());
    card().querySelector(".ed-switch").click();
    for (int i = 0; i < 5; i++) picture();
    CHECK(plateNow() == plate, "switched on: changed again");
    card().querySelector(".ed-export").click();
    CHECK(plat::native::savedFiles.size() == 1 && plat::native::savedFiles[0].name.find("fahrsim-map-") == 0, "downloaded again");
    card().querySelector(".ed-report").click();
    CHECK(card().querySelector(".ed-report-lines").textContent() == "Every change was applied", "the report");
    // the settings of "Done" are the game's
    panel.box.querySelectorAll(".ed-save-settings .ed-choice")[1].click();
    panel.box.querySelector(".ed-use-mine").click();
    CHECK(game.settings.editorSave == "download" && !game.settings.editorUseMine, "set in the manager: %s", game.settings.editorSave.c_str());
    {
      const Settings kept = loadSettings();
      CHECK(kept.editorSave == "download" && !kept.editorUseMine, "and kept with the game's settings");
    }
    panel.box.querySelector(".ed-head .ed-btn").click();
    CHECK(!panel.shown(), "closed");
    shell.leaveBtn.click();
    CHECK(game.state == "drive", "left (state %s)", game.state.c_str());
  }

  // the game started again, "Use my patches while playing" off: the map's own sign
  if (!failures) {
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
    for (int i = 0; i < 2000 && !game.app.tiles->tiles.count(tileKeyOf); i++) picture();
    CHECK(game.state == "drive" && game.app.patches && game.app.patches->patches.empty(), "the player's patch is kept and not used");
    const auto found = game.app.tiles->tiles.find(tileKeyOf);
    CHECK(found != game.app.tiles->tiles.end(), "the tile is loaded again");
    if (found != game.app.tiles->tiles.end()) {
      std::string now_;
      for (const SignPost& s : found->second->header.signs)
        if (std::hypot(s.x - signX, s.z - signZ) < 0.05) now_ = s.s.empty() ? "" : s.s[0];
      CHECK(now_ == platedBefore, "the sign is the map's: %s", now_.c_str());
    }
    // (the device as a new player has it)
    game.settings.editorSave = "download+server";
    game.settings.editorUseMine = true;
    saveSettings(game.settings);
  }
  forgetDevice();
  if (failures) {
    std::printf("game_patches_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_patches_test: ok");
  return 0;
}
