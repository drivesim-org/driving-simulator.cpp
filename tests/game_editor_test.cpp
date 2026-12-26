// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world editor in the game (2.2, not in 1.7.7 – src/game/game_editor.cpp), on the real map:
 *
 *  - a tap on the picture offers "Edit" beside "Teleport here" – not with the setting off;
 *  - "Edit" opens the editor: the state `edit`, the HUD away, the editor's camera, the world
 *    loading round the place it looks at; the vehicle stands where it stood;
 *  - a sign of the tile is selected and changed: the tile's sign is another one at once;
 *    a tree is planted; a lamp is deleted; undo;
 *  - a road's limit is changed: the road of the world has it;
 *  - "Done": the patch is a file for the player and kept on the device; the drive goes on, and
 *    the vehicle is in a lane of the road as it is now;
 *  - the game started again: the map loads with the patch – the sign, the tree, the limit.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

#include "editor/editor.h"
#include "game/game.h"
#include "input/input.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/vehicle/index.h"
#include "ui/editor/shell.h"
#include "ui/worldtap.h"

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

/** what is to be found again after the game was started anew */
struct Made {
  std::string tile;
  double signX = 0, signZ = 0;
  std::string plate;
  double treeX = 0, treeZ = 0;
  int road = -1;
  double limit = 0;
};

size_t treesOf(LoadedTile& t) {
  const SectionArray* a = t.data.get("trees");
  return a ? a->f32.size() / 5 : 0;
}

bool treeAt(LoadedTile& t, double x, double z) {
  const SectionArray* a = t.data.get("trees");
  if (!a) return false;
  for (size_t i = 0; i + 4 < a->f32.size(); i += 5)
    if (std::hypot(a->f32[i] - x, a->f32[i + 2] - z) < 0.2) return true;
  return false;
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
  if (!plat::gl::createContext("game_editor_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  // (nothing of an earlier run)
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::native::savedFiles.clear();

  Made made;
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
    const double carX = game.mpos[0], carZ = game.mpos[2];

    // --- the offer on a tap ---
    CHECK(game.settings.editor && game.canEdit(), "the editor is on by default and may be opened in a free drive");
    const auto tapAt = [&](double x, double y) {
      for (const char* type : {"pointerdown", "pointerup"}) {
        dom::Event e;
        e.type = type;
        e.clientX = x;
        e.clientY = y;
        e.pointerId = 3;
        e.pointerType = "touch";
        dom::native::dispatch(canvas, e);
      }
    };
    // (the camera behind the car, looking down a little: the lower part of the picture is ground)
    game.cameraMode = "chase";
    for (int i = 0; i < 30; i++) picture();
    tapAt(400, 380);
    picture();
    const dom::El bar = ui.querySelector(".world-tap");
    CHECK(bar && bar.style("display") == "flex", "a tap on the ground: the bar shows");
    dom::El editBtn;
    if (bar)
      for (const dom::El& b : bar.children())
        if (b.dataset("key") == "editHere") editBtn = b;
    CHECK(editBtn && editBtn.style("display") == "flex" && editBtn.textContent().find("Edit") != std::string::npos, "with \"Edit\" on it");
    game.settings.editor = false;
    picture();
    CHECK(!game.canEdit() && editBtn && editBtn.style("display") == "none", "the setting off: no \"Edit\"");
    game.settings.editor = true;
    picture();
    if (!editBtn) return 1;

    // --- into the editor ---
    editBtn.click();
    CHECK(game.state == "edit" && game.editor && game.editorShell && game.editorShell->shown(), "\"Edit\": the editor is open (state %s)", game.state.c_str());
    if (game.state != "edit") return 1;
    CHECK(!game.input->enabled && ui.querySelector(".ed-root") && !ui.querySelector(".ed-root").hidden(), "the drive's hands are off, the editor's screen is there");
    CHECK(game.editor->selected.has_value(), "what was tapped is selected: %s", game.editor->selected ? game.editor->selected->kind.c_str() : "nothing");
    for (int i = 0; i < 30; i++) picture();
    {
      const std::array<double, 2> f = game.focus();
      CHECK(std::hypot(f[0] - game.editorShell->view.x, f[1] - game.editorShell->view.z) < 1e-6, "the world loads round where the editor looks");
      game.vehicle->getModelPosition(game.mpos.data());
      CHECK(std::hypot(game.mpos[0] - carX, game.mpos[2] - carZ) < 0.05, "the car stands where it stood");
      CHECK(game.app.camera->position.distanceTo(Vector3(game.editorShell->view.x, game.editorShell->view.y, game.editorShell->view.z)) > 5, "the camera is the editor's");
    }
    ed::Editor& ed = *game.editor;

    // --- a sign of a loaded tile: its plates changed ---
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
    made.tile = tile->key;
    const SignPost sign = tile->header.signs[signAt];
    std::printf("the sign %s at %.1f, %.1f in tile %s\n", sign.s.empty() ? "?" : sign.s[0].c_str(), sign.x, sign.z, tile->key.c_str());
    ed.select(ed::signThing(*tile, signAt, game.app.patches.get()));
    CHECK(ed.selected && ed.selected->editable() && ed.selected->ref.n == sign.ed, "the sign selected");
    Json plates = Json::makeArray();
    made.plate = !sign.s.empty() && sign.s[0] == "274-30" ? "274-20" : "274-30";
    plates.push(Json(made.plate));
    const size_t groupsBefore = tile->group->children.size();
    CHECK(ed.set("s", plates), "its plates set");
    const auto signOf = [&](LoadedTile& t, int32_t id) -> const SignPost* {
      for (const SignPost& s : t.header.signs)
        if (s.ed == id) return &s;
      return nullptr;
    };
    {
      const SignPost* s = signOf(*tile, sign.ed);
      CHECK(s && s->s.size() == 1 && s->s[0] == made.plate, "the tile's sign is the new one");
      CHECK(tile->group->children.size() == groupsBefore, "the tile's picture has as many parts as before (%zu, %zu): made anew, not twice", tile->group->children.size(), groupsBefore);
      made.signX = s ? s->x : 0;
      made.signZ = s ? s->z : 0;
    }
    for (int i = 0; i < 5; i++) picture();

    // --- a tree planted beside it, a lamp deleted and brought back ---
    const size_t trees = treesOf(*tile);
    made.treeX = std::round((tile->header.cx + 3.5) * 100) / 100;
    made.treeZ = std::round((tile->header.cz + 2.5) * 100) / 100;
    CHECK(ed.add("tree", made.treeX, made.treeZ), "a tree planted");
    CHECK(treesOf(*tile) == trees + 1 && treeAt(*tile, made.treeX, made.treeZ), "it stands in the tile");
    // … and is the first of its kind to be drawn (only a share of a tile's trees is, on the lower graphics levels)
    {
      std::shared_ptr<InstancedMesh> first;
      for (const ObjectPtr& part : tile->group->children)
        for (const ObjectPtr& sub : part->children)
          if (sub->name == "trees0") first = std::dynamic_pointer_cast<InstancedMesh>(sub);
      CHECK(first != nullptr, "the tile has trees of the first kind");
      if (first) {
        Matrix4 m;
        first->getMatrixAt(0, m);
        const double wx = m.elements[12] + first->position.x;
        const double wz = m.elements[14] + first->position.z;
        CHECK(std::hypot(wx - made.treeX, wz - made.treeZ) < 0.2, "the planted tree is drawn first: %.1f, %.1f", wx, wz);
      }
    }
    {
      LoadedTile* withLamp = nullptr;
      for (auto& entry : game.app.tiles->tiles)
        if (!withLamp && !entry.second->header.objects.empty() && entry.second->header.objects[0].ed >= 0) withLamp = entry.second.get();
      if (withLamp) {
        const size_t lamps = withLamp->header.objects.size();
        ed.select(ed::objectThing(*withLamp, 0, game.app.patches.get()));
        CHECK(ed.remove() && withLamp->header.objects.size() == lamps - 1, "a lamp deleted");
        CHECK(ed.undo() && withLamp->header.objects.size() == lamps, "and back again");
      } else {
        std::printf("  (no lamp in the loaded tiles)\n");
      }
    }
    for (int i = 0; i < 5; i++) picture();

    // --- the road under the car: its limit ---
    {
      SurfaceHit hit;
      const bool on = game.app.world->locate(carX, carZ, game.mpos[1], 15, hit) && hit.edge;
      CHECK(on, "the car stands on a road");
      if (on) {
        made.road = hit.edge->id;
        made.limit = hit.edge->maxF == 30 ? 20 : 30;
        ed.select(ed::edgeThing(*hit.edge, carX, game.mpos[1], carZ));
        CHECK(ed.set("mf", Json(made.limit)), "the road's limit set");
        for (int i = 0; i < 2000 && (ed.netBusy > 0 || game.app.world->edges[made.road]->maxF != made.limit); i++) picture();
        plat::native::wait(ed.settled());
        const Edge* road = game.app.world->edges[made.road];
        CHECK(road && road->maxF == made.limit, "the road of the world has it: %.0f", road ? road->maxF : -1);
        CHECK(game.editorNetChanged, "the game knows that roads changed");
      }
    }
    for (int i = 0; i < 10; i++) picture();

    // --- Done ---
    CHECK(!game.editorShell->doneBtn.disabled(), "there is something to save");
    game.editorShell->doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    CHECK(dialog && !dialog.hidden(), "Done asks");
    if (dialog && !dialog.hidden()) dialog.querySelectorAll(".ed-btn")[1].click();
    CHECK(game.state == "drive" && game.input->enabled && !game.editorShell->shown(), "saved: the drive goes on (state %s)", game.state.c_str());
    CHECK(plat::native::savedFiles.size() == 1 && plat::native::savedFiles[0].name.find(".fspatch.json") != std::string::npos, "the patch was handed out as a file");
    CHECK(game.patchStore && game.patchStore->list.size() == 1 && game.patchStore->list[0].ops >= 3, "and is kept on the device");
    CHECK(game.tipText.find("Saved: fahrsim-") == 0, "the tip says so: %s", game.tipText.c_str());
    if (!plat::native::savedFiles.empty()) std::printf("%s", std::string(plat::native::savedFiles[0].bytes.begin(), plat::native::savedFiles[0].bytes.end()).c_str());
    // the drive goes on: the car is where it was (put into its lane anew), and it drives
    for (int i = 0; i < 120; i++) picture();
    game.vehicle->getModelPosition(game.mpos.data());
    CHECK(std::hypot(game.mpos[0] - carX, game.mpos[2] - carZ) < 30 && std::isfinite(game.mpos[1]), "the car is on its road still");
    CHECK(game.state == "drive", "still driving");
    // the Escape key leaves the editor too
    game.enterEditor(carX, game.mpos[1], carZ);
    CHECK(game.state == "edit", "opened again");
    picture();
    game.input->press("Escape", true);
    picture();
    game.input->press("Escape", false);
    picture();
    CHECK(game.state == "drive", "Escape: back in the drive (state %s)", game.state.c_str());
  }

  // --- the game started again: the map loads with the patch ---
  if (!failures && made.road >= 0) {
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
    for (int i = 0; i < 2000 && !game.app.tiles->tiles.count(made.tile); i++) picture();
    CHECK(game.state == "drive" && game.app.patches && game.app.patches->patches.size() == 1 && game.app.patches->patches[0].mine, "the player's patch is one of the map's");
    const auto found = game.app.tiles->tiles.find(made.tile);
    CHECK(found != game.app.tiles->tiles.end(), "the tile is loaded again");
    if (found != game.app.tiles->tiles.end()) {
      LoadedTile& t = *found->second;
      bool sign = false;
      for (const SignPost& s : t.header.signs) sign = sign || (std::hypot(s.x - made.signX, s.z - made.signZ) < 1.5 && !s.s.empty() && s.s[0] == made.plate);
      CHECK(sign, "the sign has the plate it was given");
      CHECK(treeAt(t, made.treeX, made.treeZ), "the tree stands where it was planted");
    }
    const Edge* road = game.app.world->edges[made.road];
    CHECK(road && road->maxF == made.limit, "the road has its limit: %.0f", road ? road->maxF : -1);
    std::printf("%s", game.app.patches->reportText().c_str());
    CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "nothing of the patch is lost");
  }
  // (the device is left as it was found)
  plat::localStorage().removeItem(ed::SESSION_KEY);
  {
    patch::PatchStore store;
    while (!store.list.empty()) store.remove(store.list[0].id);
  }
  if (failures) {
    std::printf("game_editor_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_editor_test: ok");
  return 0;
}
