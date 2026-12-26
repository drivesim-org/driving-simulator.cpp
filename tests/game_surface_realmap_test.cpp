// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t, request 5) in the game on the real map: "I want asphalt to have a texture from polyhaven".
 *
 * The editor opened where the car stands; a picture kept in the library (the brick of tests/fixtures/assets – own
 * work, CC0 – with a normal and an ARM map, as a Poly Haven texture brings them); the road under the car selected and
 * its **carriageway given the picture**.  Looked at in what is drawn: the triangles of the tiles' own baked ground that
 * are carriageway inside the road's footprint are out of the ground's mesh (masked – the stock asphalt does not show
 * under or beside the picture) and drawn in a mesh of the picture instead, as many as went; the picture's material is
 * the detailed one (its normal and ARM maps drawn).  A picture of it is written into `out/` (CI's artifact
 * `realmap-logs-N`): before, and with the picture.  "Done"; then the game **started again** with nothing in memory –
 * the patch kept on the device puts the picture on the road again while driving, the editor never opened.  Last the
 * patch is **baked** into a part (docs/BAKE.md) and proven: the map with the part is the map with the patch.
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
#include "editor/bake.h"
#include "editor/editor.h"
#include "editor/tools/asset.h"
#include "editor/tools/surface.h"
#include "game/game.h"
#include "patch/assets.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/assetmodels.h"
#include "engine/skinmat.h"
#include "physics/vehicle/index.h"
#include "ui/editor/shell.h"
#include "render/tiles.h"
#include "spatial/grid.h"
#include "world/mapfiles.h"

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

bool carriageway(int mat) {
  uint32_t mats = 0;
  bool terrain = false;
  patch::surfacePart("road", mats, terrain);
  return mat >= 0 && mat < 32 && ((mats >> mat) & 1u);
}

/** what is drawn of the ground in the loaded tiles: the carriageway's triangles inside an outline that are (still) in the ground's meshes, and the triangles of a picture's meshes inside it */
struct Drawn {
  size_t stock = 0;
  size_t picture = 0;
  double pictureArea = 0;
  size_t tiles = 0;
  bool detailed = false;
};
Drawn drawn(TileManager& tiles, const std::vector<double>& ring, const std::string& asset) {
  Drawn d;
  for (auto& [key, tile] : tiles.tiles) {
    const TileHeader& h = tile->header;
    bool here = false;
    for (const ObjectPtr& c : tile->group->children) {
      const auto m = std::dynamic_pointer_cast<Mesh>(c);
      if (!m || !m->geometry || !m->geometry->index || !m->geometry->position()) continue;
      const bool ground = c->name == "ground", picture = c->name == "skin:" + asset;
      if (!ground && !picture) continue;
      const AttrPtr p = m->geometry->position(), amat = m->geometry->getAttribute("amat");
      for (size_t i = 0; i + 2 < m->geometry->index->length(); i += 3) {
        double x[3], z[3];
        for (size_t k = 0; k < 3; k++) {
          const size_t v = static_cast<size_t>(m->geometry->index->at(i + k));
          x[k] = h.cx + p->at(v * 3) * POS_XZ_SCALE;
          z[k] = h.cz + p->at(v * 3 + 2) * POS_XZ_SCALE;
        }
        if (!pointInRing((x[0] + x[1] + x[2]) / 3, (z[0] + z[1] + z[2]) / 3, ring)) continue;
        if (ground) {
          const int mat = amat ? static_cast<int>(amat->at(static_cast<size_t>(m->geometry->index->at(i)))) : -1;
          d.stock += carriageway(mat) ? 1 : 0;
        } else {
          d.picture++;
          d.pictureArea += std::abs((x[1] - x[0]) * (z[2] - z[0]) - (x[2] - x[0]) * (z[1] - z[0])) / 2;
          here = true;
          d.detailed = d.detailed || (m->material && skinmat::isDetailed(*m->material));
        }
      }
    }
    d.tiles += here ? 1 : 0;
  }
  return d;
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
  if (!plat::gl::createContext("game_surface_realmap_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::localStorage().removeItem(patch::LIMITS_KEY);
  skinmat::setDetailed(true);
  plat::native::savedFiles.clear();
  // (the pictures of it: into CI's artifact, where there is a folder for it)
  const bool shots = std::filesystem::is_directory("out");

  std::string brick;
  std::vector<double> ring;
  size_t went = 0;
  double area = 0;
  auto doc = std::make_shared<patch::PatchDoc>();
  for (int run = 0; run < 2 && !failures; run++) {
    // (the second start has nothing in memory: what it has comes from the device)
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

    if (run == 0) {
      game.enterEditor(carX, carY, carZ);
      CHECK(game.state == "edit" && game.editor, "the editor is open");
      if (game.state != "edit") return 1;
      for (int i = 0; i < 6000 && !game.app.tiles->settled(); i++) picture();
      for (int i = 0; i < 120; i++) picture();
      ed::Editor& ed = *game.editor;
      // --- the library: a picture with its normal and ARM maps ---
      const auto keep = [&](const std::string& file, const std::string& role, const std::string& nor, const std::string& arm) {
        ed::Imported im = plat::native::wait(ed::readImport(file, read("tests/fixtures/assets/" + file), false));
        im.meta.licence.spdx = "CC0-1.0";
        im.meta.licence.own = true;
        im.meta.licence.author = "tests";
        im.meta.role = role;
        im.meta.nor = nor;
        im.meta.arm = arm;
        im.meta.tile = 2;
        const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(im.meta, im.bytes, false);
        return kept ? kept->id : std::string();
      };
      const std::string nor = keep("textures/crate_nor.png", "nor", "", ""), arm = keep("textures/crate_diff.png", "arm", "", "");
      brick = keep("brick.png", "", nor, arm);
      CHECK(!brick.empty() && !nor.empty() && !arm.empty(), "the picture and its maps kept");
      if (brick.empty()) return 1;
      // --- the road under the car ---
      bool met = false;
      for (const auto& [dx, dz] : {std::pair{0.0, 0.0}, std::pair{1.5, 0.0}, std::pair{-1.5, 0.0}, std::pair{0.0, 1.5}, std::pair{0.0, -1.5}, std::pair{3.0, 3.0}, std::pair{-3.0, -3.0}}) {
        if (ed.tap(Vector3(carX + dx, carY + 80, carZ + dz), Vector3(0, -1, 0)) && ed.selected && ed.selected->kind == "edge") {
          met = true;
          break;
        }
      }
      CHECK(met, "the road under the car is met (%s)", ed.selected ? ed.selected->kind.c_str() : "nothing");
      if (!met) return 1;
      const ed::Thing road = *ed.selected;
      ring = ed::surfaceOutline(ed, road, "road");
      CHECK(ring.size() >= 8, "its footprint");
      const Drawn before = drawn(*game.app.tiles, ring, brick);
      std::printf("the road '%s': %zu triangles of stock carriageway in its footprint, no picture yet (%zu)\n", road.label.c_str(), before.stock, before.picture);
      CHECK(before.stock >= 2 && before.picture == 0, "the stock asphalt is drawn there (%zu)", before.stock);
      if (shots) plat::gl::savePng("out/game_surface_realmap_test-0-stock.png", 800, 450);
      // --- its carriageway gets the picture ---
      CHECK(ed::setSurface(ed, road, "road", brick), "a picture on the carriageway");
      for (int i = 0; i < 30; i++) picture();
      const Drawn with = drawn(*game.app.tiles, ring, brick);
      std::printf("with the picture: %zu triangles of stock carriageway left, %zu drawn with the picture (%.0f m², in %zu tiles)\n", with.stock, with.picture, with.pictureArea, with.tiles);
      CHECK(with.stock == 0, "no stock asphalt is drawn in the footprint any more (%zu)", with.stock);
      CHECK(with.picture == before.stock && with.pictureArea > 20, "each of those triangles is drawn with the picture instead (%zu of %zu)", with.picture, before.stock);
      CHECK(with.detailed, "with the picture's normal and ARM maps");
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
      went = with.picture;
      area = with.pictureArea;
      if (shots) plat::gl::savePng("out/game_surface_realmap_test-1-picture.png", 800, 450);
      // the inspector has its Surface box
      game.editorShell->refresh();
      const std::string words = ui.textContent();
      CHECK(words.find("Surface") != std::string::npos && words.find("Carriageway") != std::string::npos, "the inspector's Surface box is on the screen");
      // --- Done: kept on the device ---
      const std::optional<ed::Finished> f = ed.finish("a picture on a road", false);
      CHECK(f && f->doc && f->stored, "Done");
      if (f && f->doc) *doc = *f->doc;
      game.leaveEditor("");
      for (int i = 0; i < 5; i++) picture();
    } else {
      // --- the game started again, the editor never opened: the picture lies on the road while driving ---
      for (int i = 0; i < 240; i++) picture();
      CHECK(patch::Assets::get().bytes(brick), "the library read from the device");
      const Drawn again = drawn(*game.app.tiles, ring, brick);
      std::printf("started again: %zu triangles of stock carriageway, %zu with the picture (%.0f m²)\n", again.stock, again.picture, again.pictureArea);
      CHECK(again.stock == 0 && again.picture == went && std::abs(again.pictureArea - area) < 1, "as it was left: %zu of %zu with the picture, %zu stock", again.picture, went, again.stock);
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
      if (shots) plat::gl::savePng("out/game_surface_realmap_test-2-driving.png", 800, 450);
    }
  }
  // --- baked into a part, and proven ---
  if (!failures && !doc->ops.empty()) {
    patch::describe(*doc);
    patch::bundleAssets(*doc);
    CHECK(doc->sections.size() == 3, "the patch carries the picture and its maps (%zu)", doc->sections.size());
    std::shared_ptr<MapFiles> files = diskFiles(mapDir);
    ed::BakeOptions o;
    o.n = 90;
    const ed::BakeResult r = plat::native::wait(ed::bake(files, {doc}, o));
    CHECK(r.ok && !r.tilesWritten.empty() && r.rest.empty(), "baked: %zu tiles written, %zu operations left (%s)", r.tilesWritten.size(), r.left.size(), r.error.c_str());
    if (r.ok) {
      const std::string diff = plat::native::wait(ed::proveBake(files, {doc}, r));
      CHECK(diff.empty(), "the map with the part is the map with the patch:\n%s", diff.substr(0, 2000).c_str());
    }
  }
  skinmat::forgetDetailed();
  if (failures) {
    std::printf("game_surface_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_surface_realmap_test: ok");
  return 0;
}
