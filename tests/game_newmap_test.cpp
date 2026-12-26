// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A new map in the game (docs/EDITOR.md 7.3 G2; 2.5, lane nm):
 *
 *  - "New map" was made (2 km, flat meadow, the start in the middle): the game loads it – bare ground, no roads – and
 *    the editor opens at the start;
 *  - two roads are drawn across each other: a junction where they cross; a test place and a lesson on it; "Start
 *    here" in "This map" puts the start on the first road;
 *  - "Done": the work kept on the device under the map; back in the drive the car drives by itself over the first road,
 *    through the junction, onto the second – and the traffic drives the new roads too;
 *  - the map saved as a file, and baked (editor/bake.h – what `fs_bake --new-map` does): the part is the world the
 *    patches make;
 *  - the game started again: the map, its roads and junction, the lesson, the start where it was put.
 *
 * The map needs no files: this test needs no real map (not the original's public/map) – it is listed with the
 * real-map tests (docs/REALMAP-CI.md) for the OpenGL ES context that job has.  It needs every layer of the game.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "editor/bake.h"
#include "editor/editor.h"
#include "editor/mapshare.h"
#include "game/game.h"
#include "render/far.h"
#include "game/lessonextra.h"
#include "game/nav.h"
#include "patch/content.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/rules.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "ui/editor/shell.h"
#include "world/cover.h"
#include "world/newmap.h"
#include "world/routegraph.h"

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

/** the junction where (at least) four roads meet near a place, or null */
const Node* crossingNear(World& w, double x, double z) {
  const Node* best = nullptr;
  for (const Edge* e : w.allEdges)
    for (const Node* n : {e->a, e->b})
      if (n && n->arms.size() >= 4 && std::hypot(n->x - x, n->z - z) < 15) best = n;
  return best;
}

/** the road nearest a place, and where on it */
const Edge* roadAt(World& w, double x, double z, PolySample& at) {
  const Edge* best = nullptr;
  double d2 = 1e18;
  for (const Edge* e : w.allEdges) {
    PolyProjection p;
    projectOnPolyline(e->pl, x, z, p);
    if (p.d2 < d2) {
      d2 = p.d2;
      best = e;
      samplePolyline(e->pl, p.s, at);
    }
  }
  return d2 < 100 ? best : nullptr;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  plat::native::mount(plat::locationBase(), "web/");
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_newmap_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::localStorage().removeItem(NEW_MAPS_KEY);
  plat::native::savedFiles.clear();
  // "New map" of the menu (ui/newmap.h – editor_newmap_test taps it): kept, chosen, the editor to open after the load
  const NewMapSpec spec = makeNewMap("Testland", 2, "flat", "meadow", "middle");
  CHECK(saveNewMap(spec), "the map kept");
  setActiveNewMap(spec.id);
  setEditAfterLoad(true);
  const std::string region = newMapRegion(spec.id);
  std::string placeLesson;
  const double startX = -300, startZ = 0;

  {
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 450});
    dom::native::setRect(ui, {0, 0, 800, 450});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?vehicle=car&lang=en&quality=low&traffic=1")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 20;
      game.frame(now);
    };
    for (int i = 0; i < 20000 && game.state != "edit"; i++) picture();
    CHECK(game.app.regionId == region && game.app.map && game.app.map->emptyBase, "the new map is loaded (%s)", game.app.regionId.c_str());
    CHECK(game.state == "edit", "the editor opened at the start (state %s)", game.state.c_str());
    if (game.state != "edit" || !game.editor || !game.editorShell) return 1;
    World& w = *game.app.world;
    CHECK(w.allEdges.empty(), "no roads on it (%zu)", w.allEdges.size());
    // (2.5.0, lane z: its far view – the land round the square up to the horizon)
    for (int i = 0; i < 400 && !game.far->ready(); i++) picture();
    CHECK(game.far->ready(), "the far view is there");
    {
      const double g = game.app.tiles->heightAt(10, 10);
      CHECK(std::abs(g - NEW_MAP_GROUND) < 0.1, "its ground is there (%.2f m)", g);
      CHECK(game.app.tiles->coverAt(10, 10) == COVER_MEADOW, "under meadow");
    }
    game.settings.editorSave = "device";
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    const auto settle = [&] {
      for (int i = 0; i < 3000 && ed.netBusy > 0; i++) picture();
      plat::native::wait(ed.settled());
      for (int i = 0; i < 5; i++) picture();
    };
    const auto more = [&](const char* key) {
      shell.moreBtn.click();
      for (const dom::El& e : shell.panel.querySelectorAll(".ed-more-entry"))
        if (e.dataset("more") == key) {
          e.click();
          return true;
        }
      return false;
    };
    const auto q = [&](const std::string& sel) { return shell.panel.querySelector(sel); };

    // --- two roads, across each other ---
    std::string why;
    CHECK(ed.addRoad({-450, 0, 450, 0}, "main", &why), "a main road drawn (%s)", why.c_str());
    settle();
    CHECK(ed.addRoad({0, -450, 0, 450}, "street", &why), "a street across it (%s)", why.c_str());
    settle();
    const Node* junction = crossingNear(w, 0, 0);
    std::printf("%zu roads, the crossing: %s\n", w.allEdges.size(), junction ? std::to_string(junction->arms.size()).c_str() : "none");
    CHECK(w.allEdges.size() >= 4 && junction, "a junction where they cross (%zu roads)", w.allEdges.size());
    {
      int made = 0;
      for (const Edge* e : w.allEdges) made += e->id >= 0 && e->id < 64;
      CHECK(made == static_cast<int>(w.allEdges.size()), "numbered from 0, as roads of a map made from nothing");
    }
    // --- a test place beside the main road and a lesson on it (More → Lessons) ---
    CHECK(more("ed.les.title") && q(".ed-les-newplace"), "More → Lessons");
    shell.lookAt(200, 120);
    for (int i = 0; i < 10; i++) picture();
    q(".ed-les-newplace").click();
    CHECK(ed.content().places.size() == 1, "a test place");
    if (q(".ed-les-placelesson")) q(".ed-les-placelesson").click();
    CHECK(ed.content().lessons.size() == 1, "a lesson on it");
    if (!ed.content().lessons.empty()) placeLesson = ed.content().lessons[0].id;
    // --- More → This map: the start on the main road, facing east ---
    CHECK(more("ed.nm.title") && q(".ed-nm-start") && q(".ed-nm-save"), "More → This map");
    shell.lookAt(startX, startZ);
    shell.view.yaw = -M_PI / 2;
    for (int i = 0; i < 5; i++) picture();
    if (q(".ed-nm-start")) q(".ed-nm-start").click();
    const std::optional<NewMapSpec> moved = newMapById(spec.id);
    CHECK(moved && std::abs(moved->startX - startX) < 1 && std::abs(moved->startZ - startZ) < 1, "the start where the view looks (%.1f, %.1f)", moved ? moved->startX : 0.0, moved ? moved->startZ : 0.0);
    if (q(".ed-nm-save")) q(".ed-nm-save").click();
    CHECK(plat::native::savedFiles.size() == 1 && plat::native::savedFiles[0].name == "fahrsim-map-Testland.fspatch.json", "the map saved as a file");
    // --- Done ---
    shell.doneBtn.click();
    {
      const dom::El dialog = ui.querySelector(".ed-dialog");
      if (dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    }
    CHECK(game.state == "drive", "back in the drive (state %s)", game.state.c_str());
    CHECK(game.patchStore && game.patchStore->list.size() == 1 && game.patchStore->list[0].region == region, "the work kept on the device, under the map");
    // --- the planner's network has the roads ---
    game.wantNet();
    for (int i = 0; i < 4000 && !game.routeGraphNow(); i++) picture();
    CHECK(game.routeGraphNow() && game.routeOverlay, "the planner's network, with the new roads");
    if (!game.routeGraphNow()) return 1;
    for (const Edge* e : w.allEdges) {
      const size_t way = static_cast<size_t>(e->id) * 2;
      CHECK(way + 1 < static_cast<size_t>(game.routeGraphNow()->n) && (game.routeGraphNow()->len[way] > 0 || game.routeGraphNow()->len[way + 1] > 0), "road %d can be driven", e->id);
    }
    // --- the car on the main road, west of the junction; it drives itself onto the street, south of it ---
    PolySample from, goal;
    const Edge* main = roadAt(w, -300, 0, from);
    const Edge* street = roadAt(w, 0, 300, goal);
    CHECK(main && street && main != street, "the roads to drive");
    if (!main || !street) return 1;
    const int mainId = main->id, streetId = street->id;
    {
      // (facing east, the way to the junction)
      const double yaw = std::atan2(-1.0, 0.0);
      game.vehicle->teleport(from.x, from.y + 0.05, from.z, yaw);
      for (int i = 0; i < 40; i++) picture();
    }
    SpawnJson spot;
    spot.x = goal.x;
    spot.z = goal.z;
    spot.yaw = M_PI;  // (southwards, away from the junction)
    spot.kind = "street";
    game.startTrip({spot}, false, nullptr);
    CHECK(game.demo && game.demo->active && game.demo->driver, "the car drives there by itself");
    bool onMain = false, onStreet = false, arrived = false, throughJunction = false;
    std::set<int> trafficOn;
    double lowest = 1e9;
    for (int i = 0; i < 12000 && !arrived; i++) {
      picture();
      const Lane* l = game.rules->laneNow();
      const Edge* on = l ? l->edge : nullptr;
      game.vehicle->getModelPosition(game.mpos.data());
      if (on && on->id == mainId) onMain = true;
      if (on && on->id == streetId) onStreet = true;
      if (std::hypot(game.mpos[0], game.mpos[2]) < 12) throughJunction = true;
      lowest = std::min(lowest, game.mpos[1] - game.app.tiles->heightAt(game.mpos[0], game.mpos[2]));
      if (i % 20 == 0)
        for (const TrafficCar* car : game.traffic->cars)
          if (car->lane) trafficOn.insert(car->lane->edge->id);
      if (onStreet && std::hypot(game.mpos[0] - goal.x, game.mpos[2] - goal.z) < 40) arrived = true;
      if (i % 1000 == 0) std::printf("%5d: on %d, %.0f km/h, at (%.0f, %.0f), %.0f m to go\n", i, on ? on->id : -1, game.vehicle->speed * 3.6, game.mpos[0], game.mpos[2], std::hypot(game.mpos[0] - goal.x, game.mpos[2] - goal.z));
    }
    std::printf("main road %d, through the junction %d, street %d, arrived %d; traffic on %zu roads; the car at least %.2f m over the ground\n", onMain, throughJunction, onStreet, arrived, trafficOn.size(), lowest);
    CHECK(onMain && throughJunction && onStreet && arrived, "the car drove over the main road, through the junction, onto the street");
    CHECK(lowest > -0.5, "on the ground, not in it (%.2f)", lowest);
    CHECK(!trafficOn.empty(), "the traffic drives the new roads (%zu)", trafficOn.size());
    CHECK(std::isfinite(game.vehicle->speed), "the world goes on");

    // --- baked: what fs_bake --new-map does with the file ---
    if (!plat::native::savedFiles.empty()) {
      patch::PatchDoc shared;
      CHECK(patch::readPatch(plat::native::savedFiles[0].bytes, shared) && ed::newMapOf(shared), "the file carries the map");
      auto doc = std::make_shared<const patch::PatchDoc>(shared);
      ed::BakeOptions options;
      options.n = 1;
      options.file = "parts/1.tar";
      options.title = spec.name;
      const ed::BakeResult r = plat::native::wait(ed::bake(newMapFiles(spec), {doc}, options));
      std::printf("baked: %s; %zu tiles and %zu chunks written, %zu operations baked, %zu left\n", r.ok ? "ok" : r.error.c_str(), r.tilesWritten.size(), r.chunksWritten.size(), r.baked.size(), r.left.size());
      CHECK(r.ok && !r.chunksWritten.empty() && !r.tilesWritten.empty(), "baked into a part: its roads and tiles");
      if (r.ok) {
        const std::string diff = plat::native::wait(ed::proveBake(newMapFiles(spec), {doc}, r));
        CHECK(diff.empty(), "the part is the world the patches make: %s", diff.c_str());
      }
    }
  }

  // --- the game started again: the map as it was left ---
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
      now += 1000.0 / 20;
      game.frame(now);
    };
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive" && game.app.regionId == region, "the new map again, in a drive (%s)", game.state.c_str());
    for (int i = 0; i < 200; i++) picture();
    World& w = *game.app.world;
    CHECK(w.allEdges.size() >= 4 && crossingNear(w, 0, 0), "its roads and the junction (%zu roads)", w.allEdges.size());
    game.vehicle->getModelPosition(game.mpos.data());
    CHECK(std::hypot(game.mpos[0] - startX, game.mpos[2] - startZ) < 30, "the drive starts where the start was put (%.0f, %.0f)", game.mpos[0], game.mpos[2]);
    CHECK(!placeLesson.empty() && lessonById(placeLesson), "its lesson is offered");
    CHECK(game.patchStore && game.patchStore->list.size() == 1, "one patch of it on the device");
  }
  setActiveNewMap("");
  if (failures) {
    std::printf("game_newmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_newmap_test: ok");
  return 0;
}
