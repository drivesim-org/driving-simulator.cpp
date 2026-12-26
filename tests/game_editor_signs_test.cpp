// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world editor's signs in the game (slice S1 – docs/EDITOR.md 5.6), on the real map:
 *
 *  - the signs the game adds from signs.json.gz are in the tiles with a number of their own and
 *    stand on the ground; one is selected and given another height;
 *  - a sign beside a road gets a speed limit as its plate: the rule is offered for that road, and
 *    taken – the road of the world has the limit at once, the editor's screen offers it no more;
 *  - a back side; a traffic mirror placed: it is drawn, and a car cannot stand in it;
 *  - "Done", and the game started again: the plates, the game's post, the mirror and the limit
 *    are there, nothing of the patch is orphaned.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

#include "editor/editor.h"
#include "editor/tools/sign.h"
#include "game/game.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/collision.h"
#include "ui/editor/shell.h"
#include "ui/editor/signs.h"
#include "world/extrasigns.h"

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

struct Made {
  std::string tile;
  int32_t sign = -1;
  int road = -1;
  bool forward = true;
  std::string extraTile;
  int32_t extra = -1;
  double mirrorX = 0, mirrorZ = 0;
};

const SignPost* signOf(LoadedTile& t, int32_t id) {
  for (const SignPost& s : t.header.signs)
    if (s.ed == id) return &s;
  return nullptr;
}

}  // namespace

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::mount(plat::locationBase() + "signs/", "web/signs");
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_editor_signs_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::native::savedFiles.clear();

  Made made;
  for (int run = 0; run < 2 && !failures; run++) {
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

    if (run == 1) {
      // --- the game started again: the map loads with the patch ---
      for (int i = 0; i < 2000 && !game.app.tiles->tiles.count(made.tile); i++) picture();
      const auto found = game.app.tiles->tiles.find(made.tile);
      CHECK(found != game.app.tiles->tiles.end(), "the tile is loaded again");
      if (found != game.app.tiles->tiles.end()) {
        const SignPost* s = signOf(*found->second, made.sign);
        CHECK(s && s->s.size() == 1 && s->s[0] == "274-30" && s->b && s->b->size() == 1, "the sign has its plate and its back side");
      }
      if (made.extra >= 0) {
        const auto tile = game.app.tiles->tiles.find(made.extraTile);
        const SignPost* s = tile != game.app.tiles->tiles.end() ? signOf(*tile->second, made.extra) : nullptr;
        CHECK(s && std::abs(s->h - 3.1) < 1e-9, "the game's own post has the height it was given");
      }
      const Edge* road = game.app.world->edges[made.road];
      CHECK(road && (made.forward ? road->maxF : road->maxB) == 30, "the road has its limit");
      CHECK(game.collider->circleBlocked(made.mirrorX, game.app.tiles->heightAt(made.mirrorX, made.mirrorZ), made.mirrorZ, 0.2), "the mirror stands in the way");
      std::printf("%s", game.app.patches->reportText().c_str());
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0 && game.app.patches->count(patch::OpState::Conflict) == 0, "nothing of the patch is lost");
      break;
    }

    game.enterEditor(carX, carY, carZ);
    CHECK(game.state == "edit" && game.editor && game.editorShell, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 30; i++) picture();
    ed::Editor& ed = *game.editor;

    // --- the game's own posts ---
    CHECK(game.extraSigns && game.app.patches->gameSigns, "the map has signs of the game's own");
    size_t extras = 0;
    for (auto& entry : game.app.tiles->tiles) {
      LoadedTile& t = *entry.second;
      for (size_t i = 0; i < t.header.signs.size(); i++) {
        const SignPost& s = t.header.signs[i];
        if (s.ed < ED_EXTRA_SIGN) continue;
        extras++;
        if (made.extra >= 0) continue;
        made.extra = s.ed;
        made.extraTile = t.key;
        ed.select(ed::signThing(t, i, game.app.patches.get()));
        CHECK(ed.selected && ed.selected->editable() && ed.selected->ref.n == s.ed, "a post of the game's own can be changed");
        const double y = s.y;
        CHECK(ed.set("h", Json(3.1)), "its height set");
        const SignPost* after = signOf(t, made.extra);
        CHECK(after && after->h == 3.1 && std::abs(after->y - y) < 0.05, "it has it, and stands where it stood");
      }
    }
    std::printf("%zu posts of the game's own in the loaded tiles\n", extras);
    if (!extras) std::printf("  (none near the start: the game's own posts are not looked at here)\n");

    // --- a sign beside a road: a limit as its plate, the rule offered and taken ---
    LoadedTile* tile = nullptr;
    for (auto& entry : game.app.tiles->tiles) {
      LoadedTile& t = *entry.second;
      for (size_t i = 0; i < t.header.signs.size() && !tile; i++) {
        const SignPost& s = t.header.signs[i];
        if (s.ed < 0 || s.ed >= ED_EXTRA_SIGN) continue;
        ed.select(ed::signThing(t, i, game.app.patches.get()));
        Json plates = Json::makeArray();
        plates.push(Json("274-30"));
        if (s.s.size() == 1 && s.s[0] == "274-30") continue;
        // (one whose road does not say 30 yet)
        const SignPost before = s;
        if (!ed.set("s", plates)) continue;
        if (ed::signRuleOffer(ed)) {
          tile = &t;
          made.tile = t.key;
          made.sign = before.ed;
        } else {
          ed.undo();
        }
      }
    }
    CHECK(tile != nullptr, "a sign beside a road that is not limited to 30");
    if (!tile) return 1;
    for (int i = 0; i < 5; i++) picture();
    const std::optional<ed::SignRule> rule = ed::signRuleOffer(ed);
    CHECK(rule && rule->kind == "limit" && rule->number == 30, "the rule is offered");
    if (!rule) return 1;
    made.road = rule->road.n;
    made.forward = rule->v.has("mf");
    std::printf("the sign in tile %s tells road %d (%s) 30 km/h %s\n", made.tile.c_str(), made.road, rule->roadName.c_str(), made.forward ? "forwards" : "backwards");
    // (on the screen: the button with the rule in words)
    const dom::El button = game.editorShell->inspector.querySelector(".ed-rule-apply");
    CHECK(button && button.textContent().find("30 km/h") != std::string::npos, "the screen offers it: %s", button ? button.textContent().c_str() : "no button");
    if (button) button.click();
    for (int i = 0; i < 2000 && (ed.netBusy > 0 || (made.forward ? game.app.world->edges[made.road]->maxF : game.app.world->edges[made.road]->maxB) != 30); i++) picture();
    plat::native::wait(ed.settled());
    {
      const Edge* road = game.app.world->edges[made.road];
      CHECK(road && (made.forward ? road->maxF : road->maxB) == 30, "the road of the world has the limit");
      CHECK(game.editorNetChanged && !ed::signRuleOffer(ed), "the game knows; nothing left to offer");
      picture();
      CHECK(!game.editorShell->inspector.querySelector(".ed-rule-apply"), "the button is gone");
    }
    // a back side, and the catalogue with the map's graphics
    CHECK(ed::signTwoSided(ed, true) && signOf(*tile, made.sign) && signOf(*tile, made.sign)->b, "a back side");
    game.editorShell->inspector.querySelector(".ed-plate-add").click();
    for (int i = 0; i < 200 && game.editorShell->signs->catalogue.entries.size() < 400; i++) picture();
    CHECK(game.editorShell->signs->catalogue.find("205") && game.editorShell->signs->catalogue.find("205")->picture, "the catalogue has the graphics of the page");
    game.editorShell->signs->close();
    game.editorShell->refresh();
    for (int i = 0; i < 5; i++) picture();

    // --- a mirror ---
    const SignPost* at = signOf(*tile, made.sign);
    made.mirrorX = std::round((at->x + 2.5) * 100) / 100;
    made.mirrorZ = std::round((at->z + 2.5) * 100) / 100;
    Json mirror = Json::makeObject();
    mirror.set("k", Json("mirror"));
    const bool blockedBefore = game.collider->circleBlocked(made.mirrorX, at->y, made.mirrorZ, 0.02);
    CHECK(ed.add("object", made.mirrorX, made.mirrorZ, mirror) && ed.selected && ed.selected->label == "mirror", "a mirror placed");
    {
      bool drawn = false;
      const auto tileOf = game.app.tiles->tiles.find(ed.selected->tile);
      if (tileOf != game.app.tiles->tiles.end())
        for (const ObjectPtr& part : tileOf->second->group->children)
          for (const ObjectPtr& sub : part->children) drawn = drawn || sub->name == "objects:mirror";
      CHECK(drawn, "it is drawn");
      CHECK(blockedBefore || game.collider->circleBlocked(made.mirrorX, ed.selected->y, made.mirrorZ, 0.02), "and stands in the way");
    }
    for (int i = 0; i < 5; i++) picture();

    // --- Done ---
    game.editorShell->doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    if (dialog && !dialog.hidden()) dialog.querySelectorAll(".ed-btn")[1].click();
    CHECK(game.state == "drive" && game.patchStore && game.patchStore->list.size() == 1, "saved: the drive goes on");
    if (!plat::native::savedFiles.empty()) std::printf("%s", std::string(plat::native::savedFiles[0].bytes.begin(), plat::native::savedFiles[0].bytes.end()).c_str());
    for (int i = 0; i < 60; i++) picture();
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  {
    patch::PatchStore store;
    while (!store.list.empty()) store.remove(store.list[0].id);
  }
  if (failures) {
    std::printf("game_editor_signs_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_editor_signs_test: ok");
  return 0;
}
