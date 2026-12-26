// SPDX-License-Identifier: AGPL-3.0-only
/**
 * G4 (docs/EDITOR.md 3.7 "As built (G4)"): a patch of the server's review queue looked at in the game, on the
 * real map – what the admin panel's "Look on the map" asks of the game (Game::reviewPatch, game_editor.cpp):
 *
 *  - from the pause menu (where the admin's panels are): a patch of another map is refused with a reason;
 *  - a patch of this map: the drive goes on, the editor opens where the patch acts, the patch is applied as a
 *    copy of the queue (the world shows it), "My patches" opens with it – "from the review queue", the
 *    applier's sums, no "Send" although a server is set;
 *  - decided (Game::reviewDone): the copy goes and the world is the map's again; the player's own patch of
 *    the same id is never replaced or removed by the queue.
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
  if (!plat::gl::createContext("game_review_test", 800, 450)) {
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
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
    if (game.state != "drive") return 1;
    for (int i = 0; i < 600 && !game.app.tiles->settled(); i++) picture();
    game.vehicle->getModelPosition(game.mpos.data());
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2];
    game.settings.editorSave = "device";
    game.settings.editorUseMine = true;
    game.settings.editorLicenceOk = true;
    // (a server is set – nothing was sent, so nothing is asked of it – and a review copy is still never offered for sending)
    game.settings.server = "http://127.0.0.1:9";

    // a patch made in the editor: a sign of a loaded tile gets another plate (the queue's patch is made of it)
    game.enterEditor(carX, carY, carZ);
    CHECK(game.state == "edit" && game.editor && game.editorShell && game.editorPatches, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 30; i++) picture();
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
    const std::string tileKey = tile->key;
    const SignPost sign = tile->header.signs[signAt];
    const std::string before = sign.s.empty() ? "" : sign.s[0];
    const std::string plate = before == "274-30" ? "274-20" : "274-30";
    const auto plateNow = [&]() -> std::string {
      const auto found = game.app.tiles->tiles.find(tileKey);
      if (found == game.app.tiles->tiles.end()) return "(tile gone)";
      for (const SignPost& s : found->second->header.signs)
        if (std::hypot(s.x - sign.x, s.z - sign.z) < 0.05) return s.s.empty() ? "" : s.s[0];
      return "(sign gone)";
    };
    game.editor->select(ed::signThing(*tile, signAt, game.app.patches.get()));
    Json plates = Json::makeArray();
    plates.push(Json(plate));
    CHECK(game.editor->set("s", plates) && plateNow() == plate, "the sign's plate changed");
    game.editorShell->doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    CHECK(dialog, "Done asks");
    if (!dialog) return 1;
    dialog.querySelector("input").value("Tempo at the start");
    dialog.querySelector(".ed-btn.ed-done").click();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "kept on the device");
    if (game.patchStore->list.size() != 1) return 1;
    const std::string own = game.patchStore->list[0].id;
    std::shared_ptr<patch::PatchDoc> doc = game.patchStore->get(own);
    CHECK(doc && game.editor->deletePatch(own) && game.patchStore->list.empty(), "… and taken away again: it is somebody else's now");
    for (int i = 0; i < 10; i++) picture();
    CHECK(plateNow() == before, "the map's sign again (%s)", plateNow().c_str());
    if (!doc) return 1;
    doc->id = "p-g4queue00000000001";
    const Bytes file = patch::patchFile(*doc);

    // from the pause menu: another map's patch is refused, with the reason the panel shows
    game.pause();
    CHECK(game.state == "pause", "paused");
    CHECK(game.reviewPatch(game.app.regionId + "-elsewhere", file, true, sign.x, sign.z) == "net.pq.lookOtherMap" && game.state == "pause", "another map: not looked at");
    const std::string junk = "{\"no\": 1}";
    CHECK(game.reviewPatch(game.app.regionId, Bytes(junk.begin(), junk.end()), false, 0, 0) == "net.pq.notPatch", "no patch: not looked at");

    // this map's: the editor where it acts, the patch applied as the queue's copy, the manager with it
    CHECK(game.reviewPatch(game.app.regionId, file, true, sign.x, sign.z).empty(), "looked at");
    CHECK(game.state == "edit", "the editor is open (%s)", game.state.c_str());
    for (int i = 0; i < 30; i++) picture();
    const patch::StoredPatch* copy = game.patchStore->byId(doc->id);
    CHECK(copy && copy->review && copy->on && !copy->sent, "kept as a copy of the queue");
    CHECK(plateNow() == plate, "the world shows the patch (%s)", plateNow().c_str());
    const std::array<double, 2> look = game.editorFocus();
    CHECK(std::hypot(look[0] - sign.x, look[1] - sign.z) < 60, "the editor looks where the patch acts (%.0f m away)", std::hypot(look[0] - sign.x, look[1] - sign.z));
    ed::PatchesPanel& panel = *game.editorPatches;
    const dom::El card = panel.box.querySelector(".ed-card[data-patch=\"" + doc->id + "\"]");
    CHECK(panel.shown() && card, "My patches shows it");
    if (card) {
      CHECK(card.querySelector(".ed-card-facts").textContent().find("from the review queue") != std::string::npos, "marked: %s", card.querySelector(".ed-card-facts").textContent().c_str());
      CHECK(card.querySelector(".ed-sums") && card.querySelector(".ed-sums").textContent() == "Applied: 1", "the applier's word");
      CHECK(!card.querySelector(".ed-send"), "a copy of the queue is not sent from here");
      CHECK(card.querySelector(".ed-report-lines"), "its report is open");
    }

    // decided: the copy goes, the map's sign is back
    game.reviewDone(doc->id);
    for (int i = 0; i < 10; i++) picture();
    CHECK(!game.patchStore->byId(doc->id), "the copy is gone");
    CHECK(plateNow() == before, "the map's sign again (%s)", plateNow().c_str());
    CHECK(!panel.box.querySelector(".ed-card[data-patch=\"" + doc->id + "\"]"), "and off the list");

    // the player's own patch of that id: looked at as it is, never taken away by a decision
    doc->id = "p-g4mine000000000001";
    CHECK(game.patchStore->put(*doc, game.app.regionId), "an own patch");
    CHECK(game.reviewPatch(game.app.regionId, patch::patchFile(*doc), true, sign.x, sign.z).empty() && !game.patchStore->byId(doc->id)->review, "looked at, still the player's own");
    game.reviewDone(doc->id);
    CHECK(game.patchStore->byId(doc->id), "kept: it is the player's");
    if (game.editorPatches) game.editorPatches->close();
    game.editorShell->leaveBtn.click();
    CHECK(game.state == "drive", "left (state %s)", game.state.c_str());
    game.settings.server = "";
    game.settings.editorSave = "download+server";
    game.settings.editorLicenceOk = false;
    saveSettings(game.settings);
  }
  forgetDevice();
  if (failures) {
    std::printf("game_review_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_review_test: ok");
  return 0;
}
