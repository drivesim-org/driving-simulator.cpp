// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4.0 (lane B, B1 and B2) on the real map: the editor opened at the car's place, a house of the map standing alone
 * selected by a tap; in its inspector "Mansard" pressed and the eaves twice "+" (half a metre out over the walls); in
 * the wall view the brush "Door" chosen and the drawing tapped in the middle of the wall near its foot – a door there;
 * the roof's top above the eaves, the facade's details drawn, "Done".  Then **in play** (the editor left, driving): the
 * house as it was made – the overlay, the door's details, its walls in the collisions.  Then the game started again:
 * the patch kept on the device makes the same house, nothing of it orphaned.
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
#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/facade.h"
#include "game/game.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "physics/collision.h"
#include "ui/editor/library.h"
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

size_t overlayIndex(LoadedTile& t, const char* layer) {
  for (const auto& o : t.overlays)
    if (o.first == layer && o.second->geometry && o.second->geometry->index) return o.second->geometry->index->count();
  return 0;
}

/** the highest corner of the buildings made anew (world metres) */
double madeTop(LoadedTile& t) {
  double top = -1e300;
  for (const auto& o : t.overlays) {
    if (o.first != "bldg" || !o.second->geometry) continue;
    const BufferAttribute& p = *o.second->geometry->position();
    for (size_t i = 0; i < p.length() / 3; i++) top = std::max(top, t.header.yBase + p.at(i * 3 + 1) * POS_Y_SCALE);
  }
  return top;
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

/** a button of the building's inspector: in a row or set of `act`, the one whose data `key` is `value` ('' : the last step button of the row) */
dom::El button(Game& game, const std::string& act, const std::string& key, const std::string& value) {
  for (const dom::El& set : game.editorShell->inspector.querySelectorAll("[data-act]")) {
    if (set.dataset("act") != act) continue;
    if (key.empty()) {
      const std::vector<dom::El> steps = set.querySelectorAll(".ed-step");
      if (!steps.empty()) return steps.back();
      continue;
    }
    for (const dom::El& b : set.querySelectorAll("[data-" + key + "]"))
      if (b.dataset(key) == value) return b;
  }
  return dom::El();
}

struct Made {
  std::string tile;
  int ring = -1;
  std::vector<double> p;
  size_t made = 0, detail = 0;
  double top = 0;
};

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
  if (!plat::gl::createContext("game_editor_roofs_walls_test", 800, 450)) {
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
    if (run == 0) made.tile = tileKey(gridIndex(carX, TILE), gridIndex(carZ, TILE));
    const size_t bar = made.tile.find('_');
    const double tx = gridStart(std::atoi(made.tile.substr(0, bar).c_str()), TILE) + TILE / 2, tz = gridStart(std::atoi(made.tile.substr(bar + 1).c_str()), TILE) + TILE / 2;

    if (run == 0) {
      game.enterEditor(tx, carY, tz);
      CHECK(game.state == "edit" && game.editor, "the editor is open");
      if (game.state != "edit") return 1;
      for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(made.tile) && game.app.tiles->settled()); i++) picture();
      for (int i = 0; i < 120; i++) picture();
      const auto found = game.app.tiles->tiles.find(made.tile);
      CHECK(found != game.app.tiles->tiles.end(), "the car's tile is loaded");
      if (found == game.app.tiles->tiles.end()) return 1;
      LoadedTile& tile = *found->second;
      ed::Editor& ed = *game.editor;
      const ed::PickWorld w = ed.world();
      // a house of four corners and some size, standing alone
      double hx = 0, hz = 0;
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
          for (size_t c = 0; c + 1 < other.size() && alone; c += 2) alone = std::hypot(other[c] - cx, other[c + 1] - cz) > 18;
        }
        if (!alone) continue;
        made.ring = static_cast<int>(i);
        hx = cx;
        hz = cz;
      }
      CHECK(made.ring >= 0, "the tile has a house standing alone (%zu outlines)", ed::buildingCount(tile));
      if (made.ring < 0) return 1;
      const double gy = game.app.tiles->heightAt(hx, hz);
      const std::optional<ed::Thing> met = ed::pickThing(Vector3(hx, gy + 200, hz), Vector3(0, -1, 0), w);
      CHECK(met && met->kind == "building" && met->ref.n == made.ring, "a tap on it: the house");
      if (!met || met->kind != "building") return 1;
      ed.select(met);
      const std::optional<ed::BuildingSpec> was = ed::buildingNow(ed);
      if (!was) return 1;
      std::printf("the house %d at %.1f, %.1f: %.2f m to the eaves, roof %s\n", made.ring, hx, hz, was->h, was->roof.c_str());
      // the inspector: "Mansard"
      game.editorShell->refresh();
      dom::El mansard = button(game, "roofForm", "form", "mansard");
      CHECK(mansard, "the inspector offers a mansard roof");
      if (mansard) mansard.click();
      std::optional<ed::BuildingSpec> s = ed::buildingNow(ed);
      CHECK(s && s->roof == "mansard" && s->r > 0.4 && overlayIndex(tile, "bldg") > 0, "a mansard roof, made anew (%s)", s ? s->roof.c_str() : "");
      // the eaves: twice "+"
      for (int k = 0; k < 2; k++) {
        game.editorShell->refresh();
        dom::El more = button(game, "overhang", "", "");
        CHECK(more, "the eaves' row");
        if (more) more.click();
      }
      s = ed::buildingNow(ed);
      CHECK(s && std::abs(s->ov - 0.5) < 1e-9, "eaves half a metre out (%.2f)", s ? s->ov : -1);
      // the wall view: the brush "Door", a tap in the middle of the drawing near its foot
      game.editorShell->refresh();
      dom::El door = button(game, "wallBrush", "brush", "door");
      CHECK(door, "the wall view's brushes");
      if (door) door.click();
      game.editorShell->refresh();
      const dom::El drawing = game.editorShell->inspector.querySelector(".ed-wallview");
      CHECK(drawing, "the wall drawn");
      const std::optional<ed::WallView> view = ed::wallView(ed, static_cast<size_t>(std::max(0L, game.editorShell->things->wall)));
      CHECK(view && view->length > 2, "the wall view of the first wall");
      if (drawing && view) {
        double roofTop = 0;
        for (const auto& t : view->top) roofTop = std::max(roofTop, t[1]);
        const double top = view->height + roofTop + 0.3;
        dom::native::setRect(drawing, {100, 100, 300, 300 * top / view->length});
        dom::Event e;
        e.type = "click";
        e.clientX = 100 + 150;
        e.clientY = 100 + 300 * top / view->length * (1 - 1.0 / top);
        dom::native::dispatch(drawing, e);
        const std::optional<ed::WallView> after = ed::wallView(ed, view->wall);
        CHECK(after && after->facade.doors.size() == 1 && std::abs(after->facade.doors[0][0] - view->length / 2) < 0.05, "a door in the middle of the wall (%zu)", after ? after->facade.doors.size() : 0);
      }
      // (v24-fix3) a phone's finger: the drawing never smaller than 18 px a metre, in a frame of its own that scrolls
      // (a 49 m wall had been squeezed to 348 px, its windows 4 px); "+" makes it bigger, a tap still finds its place
      if (view) {
        game.editorShell->refresh();
        const dom::El frameBox = game.editorShell->inspector.querySelector(".ed-wallscroll");
        CHECK(frameBox && frameBox.querySelector(".ed-wallview"), "the drawing in its scrolling frame");
        const std::string least = toFixed(view->length * 18, 0) + "px";
        dom::El d = game.editorShell->inspector.querySelector(".ed-wallview");
        CHECK(d && d.style("min-width") == least && d.style("width").find("max(" + least) == 0, "at least 18 px a metre: %s / %s", d ? d.style("width").c_str() : "", least.c_str());
        dom::El bigger = button(game, "wallZoom", "", "");
        CHECK(bigger, "the drawing's size: − and +");
        if (bigger) bigger.click();
        CHECK(std::abs(game.editorShell->things->wallZoom - 1.5) < 1e-9, "\"+\": half as big again (%.2f)", game.editorShell->things->wallZoom);
        game.editorShell->refresh();
        d = game.editorShell->inspector.querySelector(".ed-wallview");
        const std::string wider = toFixed(view->length * 18 * 1.5, 0) + "px";
        CHECK(d && d.style("min-width") == wider, "%s wide at 150 %% (%s)", wider.c_str(), d ? d.style("min-width").c_str() : "");
        // a tap on the drawing scrolled sideways: what is under the finger is meant – the door in the middle, taken away
        if (d) {
          const double Wd = view->length * 18 * 1.5;
          double roofTop2 = 0;
          for (const auto& t : view->top) roofTop2 = std::max(roofTop2, t[1]);
          const double top2 = view->height + roofTop2 + 0.3, Hd = Wd * top2 / view->length;
          dom::native::setRect(d, {-200, 100, Wd, Hd});  // (scrolled 200 px to the right)
          game.editorShell->things->wallBrush = "erase";
          dom::Event e;
          e.type = "click";
          e.clientX = -200 + Wd / 2;
          e.clientY = 100 + Hd * (1 - 1.0 / top2);
          dom::native::dispatch(d, e);
          const std::optional<ed::WallView> now = ed::wallView(ed, view->wall);
          CHECK(now && now->facade.doors.empty(), "the door under the finger taken away (%zu doors)", now ? now->facade.doors.size() : 0);
          // (and put on again for what follows)
          CHECK(ed::tapWall(ed, view->wall, "door", view->length / 2, 1), "the door again");
          game.editorShell->things->wallBrush = "door";
        }
        game.editorShell->things->wallZoom = 1;
      }
      for (int i = 0; i < 10; i++) picture();
      made.made = overlayIndex(tile, "bldg");
      made.detail = overlayIndex(tile, "fdet");
      made.top = madeTop(tile);
      s = ed::buildingNow(ed);
      if (s) made.p = s->p;
      const double eaves = gy + (s ? s->h : 0);
      CHECK(made.detail > 0 && made.top > eaves + 0.3, "its door drawn (%zu), its roof above the eaves (%.2f, eaves about %.2f)", made.detail, made.top, eaves);
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
      CHECK(ed.finish("a mansard roof and a door", false).has_value(), "Done");
      game.leaveEditor("");
    }
    // --- in play: the house as it was made ---
    for (int i = 0; i < 6000 && !(game.app.tiles->tiles.count(made.tile) && game.app.tiles->settled()); i++) picture();
    for (int i = 0; i < 60; i++) picture();
    CHECK(game.state == "drive", "driving (%s)", game.state.c_str());
    const auto there = game.app.tiles->tiles.find(made.tile);
    CHECK(there != game.app.tiles->tiles.end(), "the tile is there in play");
    if (there == game.app.tiles->tiles.end()) return 1;
    LoadedTile& tile = *there->second;
    CHECK(overlayIndex(tile, "bldg") == made.made && overlayIndex(tile, "fdet") == made.detail && std::abs(madeTop(tile) - made.top) < 0.05, "run %d, in play: the same house (%zu / %zu, top %.2f; were %zu / %zu, %.2f)", run, overlayIndex(tile, "bldg"),
          overlayIndex(tile, "fdet"), madeTop(tile), made.made, made.detail, made.top);
    CHECK(made.p.size() == 8 && wallsInTheWay(game, made.p) == 4, "its walls in the collisions (%zu of 4)", made.p.size() == 8 ? wallsInTheWay(game, made.p) : 0);
    CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0 && game.app.patches->count(patch::OpState::Applied) >= 1, "%s", game.app.patches->reportText().c_str());
    for (int i = 0; i < 5; i++) picture();
  }
  if (failures) {
    std::printf("game_editor_roofs_walls_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_editor_roofs_walls_test: ok");
  return 0;
}
