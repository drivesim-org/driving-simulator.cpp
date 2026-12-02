// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Buildings made anew in the game on the real map (docs/EDITOR.md 4.8, slice B1): the editor opened at the
 * car's place, a house of the map selected by a tap, measured from its baked triangles; its inspector's
 * "turn" pressed, the house moved 12 m by the editor's move and given another storey – the baked house out
 * of the picture, the one made by the map's mesher in, its new outline in the collisions (somebody on foot
 * is stopped where it stands now and not where it stood); "Done".  Then the game started again: the patch
 * kept on the device makes the same house in the same place, nothing of it orphaned.
 *
 * The map is not part of the repository: without it (the original's public/map) the test is skipped.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

#include "core/geom.h"
#include "editor/editor.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "game/game.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/collision.h"
#include "ui/editor/shell.h"
#include "world/grid.h"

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

size_t madeIndex(LoadedTile& t) {
  for (const auto& o : t.overlays)
    if (o.first == "bldg" && o.second->geometry && o.second->geometry->index) return o.second->geometry->index->count();
  return 0;
}

size_t bakedIndex(LoadedTile& t) {
  for (const ObjectPtr& o : t.group->children) {
    if (o->name != "bldg" || o->type != ObjectType::Mesh) continue;
    bool overlay = false;
    for (const auto& v : t.overlays) overlay = overlay || v.second.get() == o.get();
    if (overlay) continue;
    const Mesh& m = static_cast<Mesh&>(*o);
    return m.geometry && m.geometry->index ? m.geometry->index->count() : 0;
  }
  return 0;
}

void middle(const std::vector<double>& p, double& x, double& z) {
  x = z = 0;
  const size_t n = p.size() / 2;
  for (size_t i = 0; i < n; i++) {
    x += p[i * 2] / static_cast<double>(n);
    z += p[i * 2 + 1] / static_cast<double>(n);
  }
}

/** how many of the middles of an outline's walls stop somebody on foot (a building collides by its outline) */
size_t wallsInTheWay(Game& game, const std::vector<double>& p) {
  size_t n = 0;
  for (size_t i = 0; i + 1 < p.size(); i += 2) {
    const size_t j = (i + 2) % p.size();
    const double x = (p[i] + p[j]) / 2, z = (p[i + 1] + p[j + 1]) / 2;
    n += game.collider->circleBlocked(x, game.app.tiles->heightAt(x, z), z, 0.3) ? 1 : 0;
  }
  return n;
}

struct Made {
  std::string tile;
  int ring = -1;
  double oldX = 0, oldZ = 0, newX = 0, newZ = 0, h = 0;
  std::vector<double> oldP, newP;
  size_t made = 0, baked = 0;
};

}  // namespace

int main() {
  // (what is said before a crash is not lost)
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_editor_buildings_test", 800, 450)) {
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
    std::printf("run %d: driving\n", run);
    game.vehicle->getModelPosition(game.mpos.data());
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2];
    if (run == 0) made.tile = tileKey(gridIndex(carX, TILE), gridIndex(carZ, TILE));
    const size_t bar = made.tile.find('_');
    const double tx = gridStart(std::atoi(made.tile.substr(0, bar).c_str()), TILE) + TILE / 2, tz = gridStart(std::atoi(made.tile.substr(bar + 1).c_str()), TILE) + TILE / 2;
    game.enterEditor(tx, carY, tz);
    CHECK(game.state == "edit" && game.editor, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(made.tile) && game.app.tiles->settled()); i++) picture();
    for (int i = 0; i < 120; i++) picture();
    const auto found = game.app.tiles->tiles.find(made.tile);
    CHECK(found != game.app.tiles->tiles.end(), "the car's tile is loaded");
    if (found == game.app.tiles->tiles.end()) return 1;
    LoadedTile& tile = *found->second;
    std::printf("run %d: the editor open, the tile %s there\n", run, made.tile.c_str());
    ed::Editor& ed = *game.editor;
    const ed::PickWorld w = ed.world();

    if (run == 0) {
      // a house of some size, not in the middle of others: nothing within 25 m of where it goes
      for (size_t i = 0; i < ed::buildingCount(tile) && made.ring < 0; i++) {
        const std::vector<double> ring = ed::plainRing(ed::buildingRing(tile, i));
        if (ring.size() != 8) continue;
        const double area = std::abs(ringArea(ring));
        if (area < 80 || area > 300) continue;
        double cx = 0, cz = 0;
        middle(ring, cx, cz);
        if (std::abs(cx - tile.header.cx) > 200 || std::abs(cz - tile.header.cz) > 200) continue;
        bool alone = true;
        for (size_t k = 0; k < ed::buildingCount(tile) && alone; k++) {
          if (k == i) continue;
          const std::vector<double> other = ed::buildingRing(tile, k);
          for (size_t c = 0; c + 1 < other.size() && alone; c += 2) alone = std::hypot(other[c] - cx, other[c + 1] - (cz - 12)) > 25 && std::hypot(other[c] - cx, other[c + 1] - cz) > 18;
        }
        if (!alone) continue;
        made.ring = static_cast<int>(i);
        made.oldX = cx;
        made.oldZ = cz;
      }
      CHECK(made.ring >= 0, "the tile has a house standing alone (%zu outlines)", ed::buildingCount(tile));
      if (made.ring < 0) return 1;
      std::printf("the house %d at %.1f, %.1f\n", made.ring, made.oldX, made.oldZ);
      const double gy = game.app.tiles->heightAt(made.oldX, made.oldZ);
      const std::optional<ed::Thing> met = ed::pickThing(Vector3(made.oldX, gy + 200, made.oldZ), Vector3(0, -1, 0), w);
      CHECK(met && met->kind == "building" && met->ref.n == made.ring, "a tap on it: the house (%s)", met ? met->kind.c_str() : "nothing");
      if (!met || met->kind != "building") return 1;
      ed.select(met);
      const std::optional<ed::BuildingSpec> was = ed::buildingNow(ed);
      CHECK(was && was->p.size() == 8 && was->h > 2 && was->h < 30 && was->r >= 0 && was->r < 12, "measured: %zu corners, %.2f m to the eaves, the ridge %.2f m above, roof %s, walls %s (style %d), roof %s (style %d)", was ? was->p.size() / 2 : 0,
            was ? was->h : 0, was ? was->r : 0, was ? was->roof.c_str() : "", was ? was->wc.c_str() : "", was ? was->st : -1, was ? was->rc.c_str() : "", was ? was->rs : -1);
      const size_t whole = bakedIndex(tile);
      made.oldP = was->p;
      const size_t blockedBefore = wallsInTheWay(game, made.oldP);
      // its inspector: "turn" pressed (+15°)
      game.editorShell->refresh();
      dom::El more;
      for (const dom::El& row : game.editorShell->inspector.querySelectorAll(".ed-building .ed-line"))
        if (row.dataset("act") == "turn") {
          const std::vector<dom::El> steps = row.querySelectorAll(".ed-step");
          if (!steps.empty()) more = steps.back();
        }
      CHECK(more, "the building's inspector has a turn button");
      if (more) more.click();
      std::printf("turned\n");
      CHECK(ed.session.cursor == 1 && madeIndex(tile) > 0 && bakedIndex(tile) < whole, "turned: made anew (%zu), the baked house out (%zu of %zu)", madeIndex(tile), bakedIndex(tile), whole);
      // moved 12 m north and a storey higher
      CHECK(ed.selected && ed.moveTo(ed.selected->x, ed.selected->z - 12) && ed.session.cursor == 2, "moved 12 m");
      if (!was || !ed.selected) return 1;
      Json m = Json::makeObject();
      made.h = ed::storeysHeight(ed::storeysOf(was->h) + 1);
      m.set("h", Json(made.h));
      CHECK(ed::changeBuilding(ed, m, "ed.step.height") && ed.session.cursor == 3, "a storey more");
      const std::optional<ed::BuildingSpec> now = ed::buildingNow(ed);
      CHECK(now.has_value(), "the house is still selected");
      if (!now) return 1;
      middle(now->p, made.newX, made.newZ);
      made.newP = now->p;
      CHECK(std::abs(made.newZ - (made.oldZ - 12)) < 0.1 && std::abs(made.newX - made.oldX) < 0.1, "its middle 12 m north (%.2f, %.2f)", made.newX - made.oldX, made.newZ - made.oldZ);
      for (int i = 0; i < 20; i++) picture();
      made.made = madeIndex(tile);
      made.baked = bakedIndex(tile);
      const double ny = game.app.tiles->heightAt(made.newX, made.newZ);
      CHECK(wallsInTheWay(game, made.newP) == 4, "somebody on foot is stopped by its new walls (%zu of 4)", wallsInTheWay(game, made.newP));
      CHECK(blockedBefore >= 3 && wallsInTheWay(game, made.oldP) == 0, "and not where they stood (%zu of 4 before, %zu now)", blockedBefore, wallsInTheWay(game, made.oldP));
      const std::optional<ed::Thing> again = ed::pickThing(Vector3(made.newX, ny + 200, made.newZ), Vector3(0, -1, 0), w);
      CHECK(again && again->kind == "building" && again->ref.n == made.ring, "a tap on the new house finds it");
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
      CHECK(ed.finish("a house moved", false).has_value(), "Done");
      std::printf("the house %d of %s: made anew of %zu indices, the tile's own %zu (of %zu)\n", made.ring, made.tile.c_str(), made.made, made.baked, whole);
    } else {
      // --- the game started again: the house made anew from the patch on the device ---
      for (int i = 0; i < 20; i++) picture();
      CHECK(madeIndex(tile) == made.made && bakedIndex(tile) == made.baked, "the same house again: %zu / %zu indices (%zu / %zu)", madeIndex(tile), bakedIndex(tile), made.made, made.baked);
      CHECK(wallsInTheWay(game, made.newP) == 4 && wallsInTheWay(game, made.oldP) == 0, "in the collisions where it stands now, not where it stood (%zu, %zu)", wallsInTheWay(game, made.newP), wallsInTheWay(game, made.oldP));
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0 && game.app.patches->count(patch::OpState::Applied) >= 1, "%s", game.app.patches->reportText().c_str());
    }
    game.leaveEditor("");
    for (int i = 0; i < 5; i++) picture();
  }
  if (failures) {
    std::printf("game_editor_buildings_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_editor_buildings_test: ok");
  return 0;
}
