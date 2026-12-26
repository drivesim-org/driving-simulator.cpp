// SPDX-License-Identifier: AGPL-3.0-only
/**
 * "Fill this garage" in the game on the real map (2.6, lane g – docs/EDITOR.md 5.8.2; editor/tools/scatter.h,
 * patch/fillset.h): the editor opened before the car, the crate of tests/fixtures/assets (own work, CC0) kept in the
 * library as a model that came from Poly Haven, a double garage put down on the road ahead and filled with forty of
 * them, sized at random, stacked: one step of one operation; forty models in the tiles' lists, each drawn, none
 * through a wall of the garage, the wall between its bays, its floor or its ceiling, none in another; in the
 * collisions (who walks into one is stopped).  "Done"; the patch baked and proven.  Then the game started again with
 * nothing of the assets in memory: the same forty things at the same places, drawn.
 *
 * The map is not part of the repository: without it (the original's public/map) the test is skipped.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "editor/bake.h"
#include "editor/editor.h"
#include "editor/tools/asset.h"
#include "editor/tools/garage.h"
#include "editor/tools/place3d.h"
#include "editor/tools/scatter.h"
#include "game/game.h"
#include "patch/assets.h"
#include "patch/fillset.h"
#include "patch/garage.h"
#include "patch/object3d.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/collision.h"
#include "world/assets.h"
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

/** the things of fillings in the loaded tiles, in the order of their places */
std::vector<TileObject> filled(Game& game) {
  std::vector<TileObject> out;
  for (auto& entry : game.app.tiles->tiles)
    for (const TileObject& o : entry.second->header.objects)
      if (o.f) out.push_back(o);
  std::sort(out.begin(), out.end(), [](const TileObject& a, const TileObject& b) { return a.x != b.x ? a.x < b.x : a.z < b.z; });
  return out;
}

/** the models drawn in the loaded tiles' pictures */
size_t drawnModels(Game& game) {
  size_t n = 0;
  std::function<void(const ObjectPtr&)> walk = [&](const ObjectPtr& o) {
    if (o->name == "objects:model") {
      n++;
      return;
    }
    for (const ObjectPtr& c : o->children) walk(c);
  };
  for (auto& entry : game.app.tiles->tiles)
    if (entry.second->group) walk(entry.second->group);
  return n;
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
  if (!plat::gl::createContext("game_scatter_realmap_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::native::savedFiles.clear();

  patch::GarageSpec spec;
  spec.n = 2;
  TileObject garage;
  std::string key, crate;
  std::vector<TileObject> first;
  double carX = 0, carY = 0, carZ = 0, carYaw = 0;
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
    if (run == 0) {
      game.vehicle->getModelPosition(game.mpos.data());
      carX = game.mpos[0];
      carY = game.mpos[1];
      carZ = game.mpos[2];
      carYaw = game.vehicle->yaw;
      const double fx = -std::sin(carYaw), fz = -std::cos(carYaw);
      // a free stretch of the road ahead, wide enough for a double garage
      double ahead = 0;
      for (const double d : {18.0, 26.0, 34.0, 46.0, 60.0}) {
        bool free = true;
        for (double s = d - 5; s <= d + 5 && free; s += 0.5)
          for (const double side : {-2.0, 0.0, 2.0}) free = free && !game.collider->blocked(carX + fx * s - fz * side, carY, carZ + fz * s + fx * side, carYaw, 0.4);
        if (free) {
          ahead = d;
          break;
        }
      }
      CHECK(ahead > 0, "a free stretch ahead of the car");
      if (ahead <= 0) return 1;
      const double gx = std::round((carX + fx * ahead) * 100) / 100, gz = std::round((carZ + fz * ahead) * 100) / 100;
      key = tileKey(gridIndex(gx, TILE), gridIndex(gz, TILE));
      game.enterEditor(gx, carY, gz);
      CHECK(game.state == "edit" && game.editor, "the editor is open");
      if (game.state != "edit") return 1;
      for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(key) && game.app.tiles->settled()); i++) picture();
      for (int i = 0; i < 60; i++) picture();
      ed::Editor& ed = *game.editor;

      // --- the library: the crate, as a model that came from Poly Haven ---
      const Bytes glb = read("tests/fixtures/assets/crate.glb");
      const ed::Imported im = ed::importModel("crate.glb", glb, true);
      CHECK(im.ok(), "the model read");
      patch::AssetMeta m = im.meta;
      m.licence.spdx = "CC0-1.0";
      m.licence.author = "Poly Haven";
      m.licence.source = "https://polyhaven.com/a/wooden_crate_01";
      m.from = "polyhaven:wooden_crate_01";
      const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(m, glb, true);
      CHECK(kept.has_value(), "kept");
      if (!kept) return 1;
      crate = kept->id;
      const std::vector<std::string> poly = ed::libraryModels(true);
      CHECK(std::find(poly.begin(), poly.end(), crate) != poly.end(), "the library knows it as Poly Haven's");

      // --- a double garage ahead; "fill this garage": forty, stacked ---
      CHECK(ed::placeGarage(ed, spec, true, gx, gz, carYaw + 3.14159265358979323846) && ed.selected && ed::garageThing(*ed.selected), "a double garage put down %.0f m ahead", ahead);
      for (int i = 0; i < 20; i++) picture();
      if (!ed.selected) return 1;
      const ed::Thing thing = *ed.selected;
      garage = ed::objectOf(thing);
      ed::ScatterChoice c;
      c.models = {{crate, 1}};
      c.count = 40;
      c.sizeFrom = 0.3;
      c.sizeTo = 0.5;
      c.on = "stack";
      const size_t cursor = ed.session.cursor;
      const int n = ed::fillGarage(ed, thing, c);
      CHECK(n == 40 && ed.session.cursor == cursor + 1 && ed.session.steps[cursor].ops.size() == 1 && ed.session.steps[cursor].ops[0].op == "fill", "filled: forty things, one step of one operation (%d)", n);
      for (int i = 0; i < 30; i++) picture();
      first = filled(game);
      CHECK(first.size() == 40, "forty things of the filling in the tiles' lists (%zu)", first.size());
      // none through a wall, the wall between the bays, the floor or the ceiling; none in another
      {
        const std::array<double, 6> in = patch::garageInside(spec);
        const std::array<patch::Vec3, 3> ax = patch::objectAxes(garage.yaw.value_or(0));
        int through = 0, overlapping = 0;
        std::vector<patch::ObjectBox> boxes;
        for (const TileObject& o : first) boxes.push_back(patch::objectBox(o));
        for (size_t i = 0; i < boxes.size(); i++) {
          const patch::ObjectBox& b = boxes[i];
          bool out = false;
          for (const double sx : {-1.0, 1.0})
            for (const double sy : {-1.0, 1.0})
              for (const double sz : {-1.0, 1.0}) {
                patch::Vec3 q = b.c;
                for (size_t k = 0; k < 3; k++) q[k] += b.axis[0][k] * b.h[0] * sx + b.axis[1][k] * b.h[1] * sy + b.axis[2][k] * b.h[2] * sz;
                const double dx = q[0] - garage.x, dz = q[2] - garage.z;
                const double x = dx * ax[0][0] + dz * ax[0][2], z = dx * ax[2][0] + dz * ax[2][2], y = q[1] - objectY(garage);
                out = out || x < in[0] - 0.006 || x > in[3] + 0.006 || z < in[2] - 0.006 || z > in[5] + 0.006 || y < in[1] - 0.011 || y > in[4] + 0.001;
                const double wall = patch::garageDoorX(spec, 1) - spec.w / 2 - patch::GARAGE_WALL;
                out = out || (x > wall + 0.006 && x < wall + patch::GARAGE_WALL - 0.006);
              }
          through += out ? 1 : 0;
          for (size_t j = i + 1; j < boxes.size(); j++) overlapping += patch::boxesTooNear(boxes[i], boxes[j]) ? 1 : 0;
        }
        CHECK(through == 0, "none sticks through a wall, the floor or the ceiling (%d)", through);
        CHECK(overlapping == 0, "none sticks in another (%d pairs)", overlapping);
      }
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
    } else {
      // (the second start: the car is put before the garage – wherever the game began, its tile comes)
      const double fx = -std::sin(carYaw), fz = -std::cos(carYaw);
      game.vehicle->teleport(garage.x - fx * 12, objectY(garage), garage.z - fz * 12, carYaw);
      for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(key) && game.app.tiles->settled()); i++) picture();
      for (int i = 0; i < 180; i++) picture();
      const std::vector<TileObject> again = filled(game);
      bool same = again.size() == first.size();
      for (size_t i = 0; same && i < again.size(); i++)
        same = std::abs(again[i].x - first[i].x) < 1e-6 && std::abs(again[i].z - first[i].z) < 1e-6 && std::abs(objectY(again[i]) - objectY(first[i])) < 1e-6 &&
               std::abs(again[i].yaw.value_or(0) - first[i].yaw.value_or(0)) < 1e-6 && std::abs(again[i].s.value_or(1) - first[i].s.value_or(1)) < 1e-6;
      CHECK(same && !first.empty(), "started again: the same forty things at the same places (%zu)", again.size());
      CHECK(patch::Assets::get().meta(crate) != nullptr, "the library is read from the device");
    }
    // drawn, and in the collisions
    for (int i = 0; i < 60; i++) picture();
    CHECK(drawnModels(game) == first.size(), "each of them drawn (%zu of %zu)", drawnModels(game), first.size());
    {
      size_t stopped = 0, asked = 0;
      for (const TileObject& o : filled(game)) {
        if (o.dy.value_or(0) > 0.05) continue;
        const patch::ObjectBox b = patch::objectBox(o);
        asked++;
        stopped += game.collider->circleBlocked(b.c[0], objectY(garage), b.c[2], 0.35) ? 1 : 0;
      }
      CHECK(asked > 5 && stopped == asked, "who walks into one of those on the floor is stopped (%zu of %zu)", stopped, asked);
    }
    if (run == 0) {
      ed::Editor& ed = *game.editor;
      // --- Done; the bake ---
      const std::optional<ed::Finished> f = ed.finish("filled garage", true);
      CHECK(f && f->saved && f->doc, "Done");
      if (f && f->doc) {
        size_t fills = 0;
        for (const patch::Op& o : f->doc->ops) fills += o.op == "fill" ? 1 : 0;
        CHECK(fills == 1 && f->doc->ops.size() == 2, "the patch: the garage and one fill (%zu operations)", f->doc->ops.size());
        std::printf("the bake …\n");
        std::shared_ptr<MapFiles> files = diskFiles(mapDir);
        std::vector<std::shared_ptr<const patch::PatchDoc>> patches{f->doc};
        ed::BakeOptions options;
        options.n = 1;
        const ed::BakeResult r = plat::native::wait(ed::bake(files, patches, options));
        CHECK(r.ok, "baked (%s)", r.error.c_str());
        for (const ed::BakeOp& op : r.left) std::printf("  left op %zu %s: %s\n", op.op, op.what.c_str(), op.why.c_str());
        CHECK(r.ok && r.left.empty(), "the filled garage baked (%zu operations left)", r.left.size());
        size_t shots = 0;
        const std::string diff = plat::native::wait(ed::proveBake(files, patches, r, &shots));
        CHECK(diff.empty() && shots > 0, "the map with the part is the map with the patch (%zu tiles):\n%s", shots, diff.c_str());
      }
      game.leaveEditor("");
      for (int i = 0; i < 5; i++) picture();
    }
  }
  if (failures) {
    std::printf("game_scatter_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_scatter_realmap_test: ok");
  return 0;
}
