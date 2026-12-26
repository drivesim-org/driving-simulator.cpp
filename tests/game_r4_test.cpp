// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Slice R4 in the game (lane B – src/game/game_editor.cpp, ui/editor/ground.h; docs/EDITOR.md 5.5, 5.7, 5.8), on the
 * real map:
 *
 *  - More → Parking → "New parking area": four corners tapped beside the car, finished – the area is selected, cars
 *    stand in its bays (the tiles' lists), its lines are painted (the overlay "pmark"), the ground is asphalt;
 *  - a path the map's build drew into the ground near the car: tapped and selected, deleted by its inspector's
 *    button (its triangles masked), undone; made a footway one can change – it is a road of the world, a person on
 *    foot can be put on it;
 *  - More → Ground → "Paint with a finger": a stroke dragged – the cover raster under it is bare earth;
 *  - Done, and the game started again: the cars of the parking area stand, the path's triangles are masked, the
 *    footway is there, nothing of the patch is lost.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/footpath.h"
#include "game/game.h"
#include "patch/parking.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/pedestrians.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "ui/editor/shell.h"
#include "world/cover.h"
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

void forgetDevice() {
  plat::localStorage().removeItem(ed::SESSION_KEY);
  patch::PatchStore store;
  while (!store.list.empty()) store.remove(store.list[0].id);
}

/** the cars of the loaded tiles that stand in a box (x0, z0, x1, z1) */
size_t carsIn(TileManager& tiles, double x0, double z0, double x1, double z1) {
  size_t n = 0;
  for (auto& e : tiles.tiles)
    for (const ParkedCar& c : e.second->data.parkedCars()) n += c.x >= x0 && c.x <= x1 && c.z >= z0 && c.z <= z1 ? 1 : 0;
  return n;
}

size_t overlayTris(TileManager& tiles, const std::string& layer) {
  size_t n = 0;
  for (auto& e : tiles.tiles)
    for (const auto& o : e.second->overlays)
      if (o.first == layer && o.second->geometry && o.second->geometry->index) n += o.second->geometry->index->length() / 3;
  return n;
}

/** how many triangles of the tiles' own ground meshes are drawn */
size_t groundTris(TileManager& tiles) {
  size_t n = 0;
  for (auto& e : tiles.tiles) {
    LoadedTile& t = *e.second;
    for (const ObjectPtr& c : t.group->children) {
      if (c->name != "ground") continue;
      bool overlay = false;
      for (const auto& o : t.overlays) overlay = overlay || o.second.get() == c.get();
      const auto m = std::dynamic_pointer_cast<Mesh>(c);
      if (!overlay && m && m->geometry && m->geometry->index) n += m->geometry->index->length() / 3;
    }
  }
  return n;
}

/** places on the ground of the loaded tiles (within `r` of x, z) whose triangle is of a path's material – where a path may be */
std::vector<std::array<double, 2>> pathCandidates(TileManager& tiles, double x, double z, double r) {
  std::vector<std::array<double, 2>> out;
  for (auto& e : tiles.tiles) {
    LoadedTile& t = *e.second;
    for (const ObjectPtr& c : t.group->children) {
      if (c->name != "ground") continue;
      bool overlay = false;
      for (const auto& o : t.overlays) overlay = overlay || o.second.get() == c.get();
      const auto m = std::dynamic_pointer_cast<Mesh>(c);
      if (overlay || !m || !m->geometry || !m->geometry->index) continue;
      const BufferGeometry& g = *m->geometry;
      const AttrPtr mat = g.getAttribute("amat");
      if (!mat) continue;
      const BufferAttribute& p = *g.position();
      for (size_t i = 0; i + 2 < g.index->length(); i += 3) {
        const size_t a = static_cast<size_t>(g.index->at(i)), b = static_cast<size_t>(g.index->at(i + 1)), cc = static_cast<size_t>(g.index->at(i + 2));
        if (static_cast<int>(mat->at(a)) != GM_PATH) continue;
        const double mx = t.header.cx + (p.at(a * 3) + p.at(b * 3) + p.at(cc * 3)) / 3 * POS_XZ_SCALE, mz = t.header.cz + (p.at(a * 3 + 2) + p.at(b * 3 + 2) + p.at(cc * 3 + 2)) / 3 * POS_XZ_SCALE;
        if (std::hypot(mx - x, mz - z) < r) out.push_back({mx, mz});
      }
    }
  }
  std::sort(out.begin(), out.end(), [&](const auto& a, const auto& b) { return std::hypot(a[0] - x, a[1] - z) < std::hypot(b[0] - x, b[1] - z); });
  return out;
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
  if (!plat::gl::createContext("game_r4_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  forgetDevice();
  plat::native::savedFiles.clear();

  std::vector<double> field;
  size_t carsBefore = 0, carsMade = 0;
  double pathX = JS_NAN, pathZ = JS_NAN;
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
    TileManager& tiles = *game.app.tiles;

    game.enterEditor(carX, carY, carZ);
    CHECK(game.state == "edit", "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 30; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    const ed::ShellHost& host = shell.hostOf();
    const auto more = [&](const std::string& key) {
      shell.moreBtn.click();
      dom::El entry;
      for (const dom::El& e : shell.panel.querySelectorAll(".ed-more-entry"))
        if (e.dataset("more") == key) entry = e;
      CHECK(entry, "More offers %s", key.c_str());
      if (entry) entry.click();
      return static_cast<bool>(entry);
    };

    // --- a parking area beside the car ---
    if (more("ed.park.title")) {
      shell.panel.querySelector(".ed-park-new").click();
      CHECK(!shell.tool.hidden(), "drawing its outline");
      field = {carX + 30, carZ + 30, carX + 70, carZ + 30, carX + 70, carZ + 55, carX + 30, carZ + 55};
      carsBefore = carsIn(tiles, carX + 30, carZ + 30, carX + 70, carZ + 55);
      for (size_t i = 0; i + 1 < field.size(); i += 2) host.placeTap(field[i], carY, field[i + 1]);
      shell.tool.querySelector(".ed-tool-finish").click();
      CHECK(ed.selected && ed.selected->kind == "area" && patch::isParking(ed.selected->record.at("rule")), "the parking area is selected");
      CHECK(shell.inspector.querySelector(".ed-park-facts") && shell.inspector.querySelector(".ed-park-facts").textContent().find("Bays: ") == 0, "its inspector counts its bays");
      carsMade = carsIn(tiles, carX + 30, carZ + 30, carX + 70, carZ + 55);
      CHECK(carsMade > carsBefore + 10, "cars stand in its bays: %zu → %zu", carsBefore, carsMade);
      CHECK(overlayTris(tiles, "pmark") > 200, "its lines are painted: %zu", overlayTris(tiles, "pmark"));
      CHECK(tiles.coverAt(carX + 50, carZ + 42) == COVER_ASPHALT, "the ground is asphalt: %d", tiles.coverAt(carX + 50, carZ + 42));
    }

    // --- a path of the ground near the car ---
    {
      const std::vector<std::array<double, 2>> near = pathCandidates(tiles, carX, carZ, 700);
      std::printf("%zu triangles of paths' ground near the car\n", near.size());
      for (size_t i = 0; i < near.size() && i < 400 && !(ed.selected && ed.selected->kind == "path"); i += 7) {
        if (ed.selectPathAt(near[i][0], near[i][1])) {
          pathX = near[i][0];
          pathZ = near[i][1];
        }
      }
      CHECK(ed.selected && ed.selected->kind == "path", "a path of the ground selected");
      if (ed.selected && ed.selected->kind == "path") {
        std::printf("a path at %.1f, %.1f: %.1f m wide, %.0f m long\n", pathX, pathZ, ed.selected->record.at("w").asNum(), ed.selected->record.at("len").asNum());
        picture();
        CHECK(shell.inspector.querySelector(".ed-path-delete") && shell.inspector.querySelector(".ed-path-replace"), "its inspector: delete, make it a footway");
        const size_t all = groundTris(tiles);
        shell.inspector.querySelector(".ed-path-delete").click();
        const size_t without = groundTris(tiles);
        CHECK(without < all, "deleted: its triangles masked (%zu → %zu)", all, without);
        CHECK(!ed.selectPathAt(pathX, pathZ), "not found any more");
        CHECK(ed.undo() && groundTris(tiles) == all, "back with undo");
        CHECK(ed.selectPathAt(pathX, pathZ), "selected again");
        picture();
        shell.inspector.querySelector(".ed-path-replace").click();
        for (int i = 0; i < 3000 && ed.netBusy > 0; i++) picture();
        plat::native::wait(ed.settled());
        const Edge* way = nullptr;
        game.app.world->edgesInBox(pathX - 5, pathZ - 5, pathX + 5, pathZ + 5, [&](const Edge& e) {
          if (ed::isFootpath(e)) way = &e;
        });
        CHECK(way != nullptr, "a footway of the world where the path was");
        CHECK(groundTris(tiles) < all, "the strip masked");
        if (way && game.traffic) {
          Crowd* crowd = game.traffic->crowd.get();
          if (crowd) CHECK(crowd->add(*const_cast<Edge*>(way), 1, way->len / 2, 1) != nullptr, "somebody on foot put on it");
        }
      }
    }

    // --- the ground painted with a finger ---
    if (more("ed.ground.title")) {
      shell.panel.querySelector(".ed-ground-paint").click();
      const double gx = carX - 60, gz = carZ - 60;
      CHECK(host.placeDrag(0, gx, carY, gz) && host.placeDrag(1, gx + 10, carY, gz) && host.placeDrag(1, gx + 20, carY, gz + 3), "the drag is the brush's");
      host.placeDrag(2, gx + 25, carY, gz + 5);
      CHECK(tiles.coverAt(gx + 10, gz) == COVER_BARE, "bare earth under the stroke: %d", tiles.coverAt(gx + 10, gz));
      shell.tool.querySelector(".ed-tool-finish").click();
    }

    // Done
    shell.doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    if (dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "saved, back in the drive");
    for (int i = 0; i < 120; i++) picture();
  }

  // the game started again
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
    for (int i = 0; i < 600 && !game.app.tiles->settled(); i++) picture();
    for (int i = 0; i < 300; i++) picture();
    TileManager& tiles = *game.app.tiles;
    if (field.size() == 8) {
      CHECK(carsIn(tiles, field[0], field[1], field[4], field[5]) == carsMade, "the parking area's cars stand: %zu", carsIn(tiles, field[0], field[1], field[4], field[5]));
      CHECK(overlayTris(tiles, "pmark") > 200, "its lines are painted");
    }
    if (pathX == pathX) {
      bool way = false;
      game.app.world->edgesInBox(pathX - 5, pathZ - 5, pathX + 5, pathZ + 5, [&](const Edge& e) { way = way || ed::isFootpath(e); });
      CHECK(way, "the footway is there");
      CHECK(!ed::bakedPathAt(tiles, game.app.world, pathX, pathZ), "the path of the ground is not");
    }
    std::printf("%s", game.app.patches->reportText().c_str());
    CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "nothing of the patch is lost");
    game.settings.editorSave = "download+server";
  }
  forgetDevice();
  if (failures) {
    std::printf("game_r4_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_r4_test: ok");
  return 0;
}
