// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Imported assets in the game on the real map (docs/EDITOR.md 5.4, slice B4; lane G): the editor opened at the
 * car's place, the crate of tests/fixtures/assets (own work, CC0) and a brick picture kept in the library; the
 * crate put down twice as large beside the car – in the tile's list, drawn with its meshes, in the collisions as
 * its box; a house of the map with the brick on its walls (the picture's mesh over the house made anew); the
 * library's panel; "Done" – the file handed out carries the crate's and the brick's bytes.  Then the game started
 * again with nothing of the assets in memory: the library read from the device, the patch kept there puts the crate
 * and the picture where they were, drawn and colliding.
 *
 * The map is not part of the repository: without it (the original's public/map) the test is skipped.
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#include "core/geom.h"
#include "editor/editor.h"
#include "editor/tools/asset.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "game/game.h"
#include "patch/assets.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/collision.h"
#include "ui/editor/shell.h"
#include "spatial/grid.h"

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

Bytes read(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

/** the things drawn with a model in a tile's picture, and how many of them are drawn with their meshes (not the stand-in) */
void drawnModels(LoadedTile& t, size_t& all, size_t& meshes) {
  all = meshes = 0;
  std::function<void(const ObjectPtr&)> walk = [&](const ObjectPtr& o) {
    if (o->name == "objects:model") {
      all++;
      if (!o->children.empty() && o->children[0]->name == "asset") meshes++;
      return;
    }
    for (const ObjectPtr& c : o->children) walk(c);
  };
  walk(t.group);
}

bool skinned(LoadedTile& t, const std::string& id) {
  for (const auto& o : t.overlays)
    if (o.first == "skin:" + id && o.second->geometry && o.second->geometry->uv()) return true;
  return false;
}

long modelIn(LoadedTile& t, const std::string& id) {
  for (size_t i = 0; i < t.header.objects.size(); i++)
    if (t.header.objects[i].k == "model" && t.header.objects[i].a == id) return static_cast<long>(i);
  return -1;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_assets_realmap_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::native::savedFiles.clear();

  std::string tileKeyOf, crate, brick;
  double px = 0, pz = 0, hx = 0, hz = 0;
  for (int run = 0; run < 2 && !failures; run++) {
    // (the second start has nothing of the assets in memory: what it has comes from the device)
    if (run == 1) patch::Assets::get().clear();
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
    if (run == 0) tileKeyOf = tileKey(gridIndex(carX, TILE), gridIndex(carZ, TILE));
    const size_t bar = tileKeyOf.find('_');
    const double tx = gridStart(std::atoi(tileKeyOf.substr(0, bar).c_str()), TILE) + TILE / 2, tz = gridStart(std::atoi(tileKeyOf.substr(bar + 1).c_str()), TILE) + TILE / 2;
    game.enterEditor(tx, carY, tz);
    CHECK(game.state == "edit" && game.editor, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(tileKeyOf) && game.app.tiles->settled()); i++) picture();
    for (int i = 0; i < 120; i++) picture();
    const auto found = game.app.tiles->tiles.find(tileKeyOf);
    CHECK(found != game.app.tiles->tiles.end(), "the car's tile is loaded");
    if (found == game.app.tiles->tiles.end()) return 1;
    LoadedTile& tile = *found->second;
    ed::Editor& ed = *game.editor;
    std::printf("run %d: the editor open at %s\n", run, tileKeyOf.c_str());

    if (run == 0) {
      // --- the library: the crate and the brick kept ---
      patch::AssetMeta m;
      m.kind = "model";
      m.name = "crate";
      m.mime = "model/gltf-binary";
      const Bytes glb = read("tests/fixtures/assets/crate.glb");
      const ed::Imported im = ed::importModel("crate.glb", glb, true);
      CHECK(im.ok(), "the crate read");
      m = im.meta;
      m.licence.spdx = "CC0-1.0";
      m.licence.own = true;
      m.licence.author = "tests";
      const std::optional<patch::AssetMeta> kc = patch::Assets::get().keep(m, glb, true);
      const ed::Imported pic = plat::native::wait(ed::readImport("brick.png", read("tests/fixtures/assets/brick.png"), true));
      patch::AssetMeta b = pic.meta;
      b.licence.spdx = "CC-BY-4.0";
      b.licence.author = "A. Mason";
      b.licence.source = "https://example.org/brick";
      const std::optional<patch::AssetMeta> kb = patch::Assets::get().keep(b, pic.bytes, true);
      CHECK(kc && kb, "kept");
      if (!kc || !kb) return 1;
      crate = kc->id;
      brick = kb->id;
      // --- the crate, twice as large, 8 m beside the car where the ground is ---
      px = carX + 8;
      pz = carZ + 8;
      CHECK(ed::placeModel(ed, crate, px, pz, 0.3, 2), "put down at %.1f, %.1f", px, pz);
      for (int i = 0; i < 30; i++) picture();
      const long k = modelIn(tile, crate);
      CHECK(k >= 0, "in the tile's list");
      size_t all = 0, meshes = 0;
      drawnModels(tile, all, meshes);
      CHECK(all == 1 && meshes == 1, "drawn with its meshes (%zu, %zu)", all, meshes);
      const double gy = game.app.tiles->heightAt(px, pz);
      // (its box's sides are walls: the middle of its eastern side, 1 m from its middle, turned with it)
      CHECK(game.collider->circleBlocked(px + std::cos(0.3), gy, pz - std::sin(0.3), 0.3), "it stands in the way");
      // --- the library's panel ---
      game.editorShell->openPanel("assets");
      game.editorShell->refresh();
      const std::string words = game.editorShell->panel.textContent();
      CHECK(words.find("Assets") != std::string::npos && words.find("crate") != std::string::npos && words.find("Import a file") != std::string::npos, "the panel: %s", words.substr(0, 300).c_str());
      game.editorShell->openPanel("");
      // --- a house of the map with the brick on its walls ---
      const ed::PickWorld w = ed.world();
      bool done = false;
      for (size_t i = 0; i < ed::buildingCount(tile) && !done; i++) {
        const std::vector<double> ring = ed::plainRing(ed::buildingRing(tile, i));
        if (ring.size() != 8 || std::abs(ringArea(ring)) < 60) continue;
        double cx = 0, cz = 0;
        for (size_t c = 0; c < 8; c += 2) {
          cx += ring[c] / 4;
          cz += ring[c + 1] / 4;
        }
        const double y = game.app.tiles->heightAt(cx, cz);
        const std::optional<ed::Thing> met = ed::pickThing(Vector3(cx, y + 200, cz), Vector3(0, -1, 0), w);
        if (!met || met->kind != "building") continue;
        ed.select(met);
        done = ed::setBuildingPicture(ed, false, brick);
        hx = cx;
        hz = cz;
      }
      CHECK(done && skinned(tile, brick), "the brick on a house's walls");
      for (int i = 0; i < 10; i++) picture();
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
      // --- Done: the file carries both ---
      const std::optional<ed::Finished> f = ed.finish("assets", true);
      CHECK(f && f->saved, "Done");
      patch::PatchDoc doc;
      CHECK(f && patch::readPatch(f->file, doc) && doc.sections.size() == 2, "the file carries the crate's and the brick's bytes");
      std::printf("the crate at %.1f, %.1f; the brick on the house at %.1f, %.1f; the file %zu bytes\n", px, pz, hx, hz, f ? f->file.size() : 0);
    } else {
      // --- the game started again: the library from the device, the patch kept there ---
      for (int i = 0; i < 120; i++) picture();
      CHECK(patch::Assets::get().mine().size() == 2 && patch::Assets::get().bytes(crate), "the library read from the device");
      CHECK(modelIn(tile, crate) >= 0, "the crate in its tile");
      size_t all = 0, meshes = 0;
      drawnModels(tile, all, meshes);
      CHECK(all == 1 && meshes == 1, "drawn with its meshes once its bytes came (%zu, %zu)", all, meshes);
      const double gy = game.app.tiles->heightAt(px, pz);
      CHECK(game.collider->circleBlocked(px + std::cos(0.3), gy, pz - std::sin(0.3), 0.3), "it stands in the way");
      CHECK(skinned(tile, brick), "the brick on the house's walls");
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
    }
    game.leaveEditor("");
    for (int i = 0; i < 5; i++) picture();
  }
  if (failures) {
    std::printf("game_assets_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_assets_realmap_test: ok");
  return 0;
}
