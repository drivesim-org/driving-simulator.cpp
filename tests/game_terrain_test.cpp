// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Slice R5 in the game (lane C – src/game/game_editor.cpp, ui/editor/terrain.h; docs/EDITOR.md 5.8 "Terrain"), on
 * the real map:
 *
 *  - Altenritter Straße at (951, -651), where the map's terrain lies some 0.26 m above the road: the validation finds
 *    it ('groundOverRoad'); the road's inspector "Sink the ground under this road" – the terrain lies below the road
 *    there now, the finding is gone, the physics' ground under the road follows; undone and done again;
 *  - More → Terrain → "Mountain here" and a tap 150 m off the road: a mountain stands, the roads near it keep their
 *    surface; a stroke of the raise brush dragged over the ground: one step;
 *  - Done, and the game started again: the ground under the road is still sunk, the mountain is there, a car put on
 *    its flank stands on it (the physics' ground is the patched terrain), nothing of the patch is lost.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/terrain.h"
#include "editor/validate.h"
#include "game/game.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/vehicle/index.h"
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

const double PX = 951, PZ = -651;

void forgetDevice() {
  plat::localStorage().removeItem(ed::SESSION_KEY);
  patch::PatchStore store;
  while (!store.list.empty()) store.remove(store.list[0].id);
}

/** Altenritter Straße near the place */
const Edge* street(const World& w) {
  const Edge* best = nullptr;
  double bd = 1e300;
  w.edgesInBox(PX - 40, PZ - 40, PX + 40, PZ + 40, [&](const Edge& e) {
    if (e.name != "Altenritter Straße") return;
    PolyProjection pr;
    projectOnPolyline(e.pl, PX, PZ, pr);
    if (pr.d2 < bd) {
      bd = pr.d2;
      best = &e;
    }
  });
  return best;
}

/** how far the terrain lies above the road at its worst place in the loaded tiles (≤ 0: nowhere) */
double above(TileManager& tiles, const World& w, const Edge& e) {
  double worst = 0;
  for (auto& kv : tiles.tiles) {
    double x = 0, z = 0;
    worst = std::max(worst, ed::groundAboveRoad(w, *kv.second, e, x, z));
  }
  return worst;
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
  if (!plat::gl::createContext("game_terrain_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  forgetDevice();
  plat::native::savedFiles.clear();

  double mx = JS_NAN, mz = JS_NAN, mountainTop = JS_NAN;
  {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    dom::native::setRect(ui, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&lang=en&quality=low")));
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
    game.settings.editorSave = "device";
    TileManager& tiles = *game.app.tiles;
    game.enterEditor(PX, 200, PZ);
    CHECK(game.state == "edit", "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 3000 && (!tiles.settled() || !tiles.tiles.count(tileKey(gridIndex(PX, TILE), gridIndex(PZ, TILE)))); i++) picture();
    for (int i = 0; i < 60; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    const ed::ShellHost& host = shell.hostOf();
    const World& w = *game.app.world;
    const Edge* e = street(w);
    CHECK(e != nullptr, "Altenritter Straße at %g, %g", PX, PZ);
    if (!e) return 1;
    const int id = e->id;
    const double before = above(tiles, w, *e);
    std::printf("the terrain lies %.2f m above Altenritter Straße (road %d)\n", before, id);
    CHECK(before >= ed::GROUND_OVER_ROAD, "the terrain above the road: %.2f m", before);

    // --- the validation finds it ---
    {
      ed::Validator v(ed);
      v.update();
      bool found = false;
      for (const ed::Finding& f : v.all()) found = found || (f.kind == "groundOverRoad" && f.edge == id);
      CHECK(found, "the validation finds the ground above the road");
    }

    // --- sunk from the road's inspector ---
    PolyProjection pr;
    projectOnPolyline(e->pl, PX, PZ, pr);
    PolySample at;
    samplePolyline(e->pl, pr.s, at);
    ed.select(ed::edgeThing(*e, at.x, at.y, at.z));
    picture();
    const dom::El sink = shell.inspector.querySelector(".ed-ter-sink");
    CHECK(sink && shell.inspector.querySelector(".ed-ter-layon"), "the road's inspector: sink, lay on");
    if (sink) {
      const size_t steps = ed.session.cursor;
      sink.click();
      for (int i = 0; i < 10; i++) picture();
      plat::native::wait(ed.settled());
      const Edge* now = w.edges[id];
      CHECK(ed.session.cursor == steps + 1, "one step");
      const double after = now ? above(tiles, w, *now) : 1;
      std::printf("after: %.2f m\n", after);
      CHECK(after < ed::GROUND_OVER_ROAD / 2, "the terrain lies below the road now: %.2f", after);
      const double road = now ? ed::roadSurfaceAt(w, *now, pr.s, 0) : JS_NAN;
      CHECK(tiles.heightAt(at.x, at.z) <= road, "the physics' ground under the road: %.2f below %.2f", tiles.heightAt(at.x, at.z), road);
      ed::Validator v(ed);
      v.update();
      bool found = false;
      for (const ed::Finding& f : v.all()) found = found || (f.kind == "groundOverRoad" && f.edge == id);
      CHECK(!found, "the finding is gone");
      CHECK(ed.undo() && above(tiles, w, *w.edges[id]) >= ed::GROUND_OVER_ROAD, "undone: above again");
      CHECK(ed.redo() && above(tiles, w, *w.edges[id]) < ed::GROUND_OVER_ROAD / 2, "done again");
    }
    ed.select(std::nullopt);

    // --- a mountain beside the road; a stroke of the brush ---
    const auto more = [&](const std::string& key) {
      shell.moreBtn.click();
      dom::El entry;
      for (const dom::El& el : shell.panel.querySelectorAll(".ed-more-entry"))
        if (el.dataset("more") == key) entry = el;
      CHECK(entry, "More offers %s", key.c_str());
      if (entry) entry.click();
      return static_cast<bool>(entry);
    };
    if (more("ed.ter.title")) {
      CHECK(shell.panel.querySelector(".ed-ter-mountain"), "the terrain's panel");
      // a place 150 m off: as far from any road as can be found round there
      double best = -1;
      for (double dx = -200; dx <= 200; dx += 25)
        for (double dz = -200; dz <= 200; dz += 25) {
          const double x = PX + dx, z = PZ + dz;
          if (std::hypot(dx, dz) < 120 || !(tiles.heightAt(x, z) == tiles.heightAt(x, z))) continue;
          SurfaceHit hit;
          double clear = 60;
          w.edgesInBox(x - 60, z - 60, x + 60, z + 60, [&](const Edge& r) {
            PolyProjection p;
            projectOnPolyline(r.pl, x, z, p);
            clear = std::min(clear, std::sqrt(p.d2));
          });
          if (clear > best) {
            best = clear;
            mx = x;
            mz = z;
          }
        }
      std::printf("the mountain at %.0f, %.0f, %.0f m from a road\n", mx, mz, best);
      // the road surfaces round it before
      std::vector<std::pair<int, double>> roads;
      w.edgesInBox(mx - 80, mz - 80, mx + 80, mz + 80, [&](const Edge& r) {
        if (r.pl.pts.size() >= 6) roads.emplace_back(r.id, r.pl.pts[1]);
      });
      const double ground = tiles.heightAt(mx, mz);
      shell.panel.querySelector(".ed-ter-mountain").click();
      CHECK(!shell.tool.hidden(), "a tap is awaited");
      const size_t steps = ed.session.cursor;
      host.placeTap(mx, ground, mz);
      for (int i = 0; i < 4; i++) picture();
      // (2.6 lane n: shown first – made from the tool's bar)
      CHECK(ed.session.cursor == steps && tiles.heightAt(mx, mz) > ground + 10 && shell.tool.querySelector(".ed-n26-ter-make"), "a mountain shown, not yet a step");
      if (dom::El make = shell.tool.querySelector(".ed-n26-ter-make")) make.click();
      for (int i = 0; i < 10; i++) picture();
      mountainTop = tiles.heightAt(mx, mz);
      CHECK(ed.session.cursor == steps + 1 && mountainTop > ground + 10, "a mountain: %.1f → %.1f", ground, mountainTop);
      for (const auto& [rid, y] : roads) {
        const Edge* r = w.edges[rid];
        CHECK(r && r->pl.pts.size() >= 6 && std::abs(r->pl.pts[1] - y) < 1e-6, "road %d keeps its height", rid);
      }
      // a stroke of the brush
      if (more("ed.ter.title")) {
        shell.panel.querySelector(".ed-ter-shape").click();
        const double sx = mx + 40, sz = mz - 40, sy = tiles.heightAt(sx, sz);
        CHECK(host.placeDrag(0, sx, sy, sz) && host.placeDrag(1, sx + 8, sy, sz) && host.placeDrag(1, sx + 16, sy, sz + 4), "the drag is the brush's");
        host.placeDrag(2, sx + 20, sy, sz + 6);
        CHECK(ed.session.cursor == steps + 2 && tiles.heightAt(sx + 8, sz) > sy + 0.1, "a stroke: one step, the ground raised");
        shell.tool.querySelector(".ed-tool-finish").click();
      }
    }

    shell.doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    if (dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "saved, back in the drive");
    for (int i = 0; i < 60; i++) picture();
  }

  // the game started again
  if (!failures) {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&lang=en&quality=low")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 60;
      game.frame(now);
    };
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    TileManager& tiles = *game.app.tiles;
    // (looked at from the editor: the tiles there load)
    game.enterEditor(PX, 200, PZ);
    for (int i = 0; i < 3000 && (!tiles.settled() || !tiles.tiles.count(tileKey(gridIndex(PX, TILE), gridIndex(PZ, TILE)))); i++) picture();
    const World& w = *game.app.world;
    const Edge* e = street(w);
    CHECK(e && above(tiles, w, *e) < ed::GROUND_OVER_ROAD / 2, "the ground under Altenritter Straße still sunk: %.2f", e ? above(tiles, w, *e) : -1.0);
    if (mx == mx) CHECK(std::abs(tiles.heightAt(mx, mz) - mountainTop) < 0.1, "the mountain is there: %.1f (%.1f)", tiles.heightAt(mx, mz), mountainTop);
    std::printf("%s", game.app.patches->reportText().c_str());
    CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "nothing of the patch is lost");
    game.leaveEditor("");
    for (int i = 0; i < 30; i++) picture();
    // a car put onto the mountain's flank stands on it
    if (mx == mx && game.state == "drive") {
      const double fx = mx + 25, fz = mz;
      game.putOnRoad(Game::Spot{.x = fx, .y = tiles.heightAt(fx, fz) + 1, .z = fz, .yaw = 0});
      for (int i = 0; i < 180; i++) picture();
      game.vehicle->getModelPosition(game.mpos.data());
      const double ground = tiles.heightAt(game.mpos[0], game.mpos[2]);
      std::printf("the car at %.1f m over ground %.1f m\n", game.mpos[1], ground);
      CHECK(std::abs(game.mpos[1] - ground) < 2.5, "the car stands on the mountain: %.1f over %.1f", game.mpos[1], ground);
    }
    game.settings.editorSave = "download+server";
  }
  forgetDevice();
  if (failures) {
    std::printf("game_terrain_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_terrain_test: ok");
  return 0;
}
