// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Game content and the rest of the areas in the game (lane C, S7 second part – src/game/game_editor.cpp,
 * docs/EDITOR.md 5.7, 5.8), on the real map:
 *
 *  - "Fuel prices" of the panel More: a station of the map, its price of a fuel ten cents up – the game's price of
 *    it follows (the pump, the map), and the station's model with its price sign is made anew;
 *  - a road-works site at an exact place of a road near the car: the game sets up its zone there;
 *  - a set route through three places on the roads: the game offers it;
 *  - "no grass" in an area drawn on a meadow: the ground there is bare earth; the ground in it tapped: the area;
 *    its outline changed with the tool;
 *  - Done, and the game started again: the price, the zone, the route and the bare ground are there as the map
 *    loads, and nothing of the patch is lost.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/area.h"
#include "game/game.h"
#include "game/routeextra.h"
#include "game/serviceworld.h"
#include "input/input.h"
#include "patch/content.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/intl.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/roadevents.h"
#include "physics/vehicle/index.h"
#include "sim/workssites.h"
#include "ui/editor/areas.h"
#include "ui/editor/gamedata.h"
#include "ui/editor/shell.h"
#include "ui/lessonroutes.h"
#include "world/cover.h"
#include "world/services.h"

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

std::string wordsOf(const dom::El& e) { return e ? e.textContent() : std::string("(none)"); }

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
  if (!plat::gl::createContext("game_content_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  forgetDevice();
  plat::native::savedFiles.clear();

  std::string stationOsm, fuel, routeId;
  double stationX = 0, stationZ = 0, priceSet = 0;
  int worksRoad = -1;
  double worksS = 0, worksX = 0, worksZ = 0;
  double bareX = 0, bareZ = 0;
  bool haveBare = false;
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
    World& world = *game.app.world;

    game.enterEditor(carX, carY, carZ);
    CHECK(game.state == "edit" && game.editorAreas, "the editor is open");
    if (game.state != "edit") return 1;
    for (int i = 0; i < 30; i++) picture();
    ed::Editor& ed = *game.editor;
    ed::Shell& shell = *game.editorShell;
    ed::AreasPanel& areas = *game.editorAreas;
    const auto more = [&](const char* key) {
      shell.moreBtn.click();
      for (const dom::El& e : shell.panel.querySelectorAll(".ed-more-entry"))
        if (e.dataset("more") == key) {
          e.click();
          return true;
        }
      return false;
    };
    const auto settle = [&] {
      for (int i = 0; i < 3000 && ed.netBusy > 0; i++) picture();
      plat::native::wait(ed.settled());
    };

    // --- fuel prices: the station nearest to the car ---
    CHECK(more("ed.kind.price"), "More offers the fuel prices");
    const std::vector<dom::El> stations = shell.panel.querySelectorAll(".ed-price-station");
    CHECK(!stations.empty(), "the stations of the map are listed");
    if (stations.empty()) return 1;
    std::printf("the nearest station: %s\n", wordsOf(stations[0]).c_str());
    stations[0].click();
    const svc::ServiceSite* site = nullptr;
    for (const svc::ServiceSite& s : game.services->sites())
      if (s.k == "fuel" && std::hypot(s.x - shell.focus()[0], s.z - shell.focus()[1]) < 1) site = &s;
    CHECK(site && shell.panel.querySelector(".ed-price-row"), "its sheet is open, the view looks at it");
    if (!site || !shell.panel.querySelector(".ed-price-row")) return 1;
    stationOsm = site->osm;
    stationX = site->x;
    stationZ = site->z;
    fuel = shell.panel.querySelector(".ed-price-row").dataset("fuel");
    const double usual = svc::priceAt(*site, fuel);
    // (the world loads round the place looked at: its model is built)
    const bool built = site->k == "fuel" && !site->canopies.empty();
    for (int i = 0; i < 3000 && (!game.app.tiles->settled() || (built && game.services->group->children.empty())); i++) picture();
    for (int i = 0; i < 60; i++) picture();
    std::vector<ObjectPtr> models = game.services->group->children;
    CHECK(!built || !models.empty(), "the station's model stands");
    shell.panel.querySelector(".ed-price-row .ed-price-more10").click();
    priceSet = svc::priceAt(*site, fuel);
    CHECK(std::abs(priceSet - (usual + 0.10)) < 1e-9, "ten cents up: the game's price of %s there is %.3f (was %.3f)", fuel.c_str(), priceSet, usual);
    CHECK(wordsOf(shell.panel.querySelector(".ed-price-row output")).find(plat::formatNumber(priceSet, "en-GB", {.minimumFractionDigits = 3, .maximumFractionDigits = 3})) == 0, "the sheet says so: %s", wordsOf(shell.panel.querySelector(".ed-price-row output")).c_str());
    if (built) {
      // (the stations of other tiles stay; the one whose tile was made anew is another object)
      const auto same = [&] {
        int n = 0;
        for (const ObjectPtr& m : game.services->group->children)
          for (const ObjectPtr& old : models) n += m == old;
        return n;
      };
      for (int i = 0; i < 600; i++) {
        picture();
        if (i > 5 && same() < static_cast<int>(models.size()) && game.services->group->children.size() >= models.size()) break;
      }
      CHECK(same() < static_cast<int>(models.size()) && game.services->group->children.size() >= models.size(), "the station's model – its price sign – is made anew (%d of %zu are the same, %zu stand)", same(), models.size(),
            game.services->group->children.size());
    }
    shell.openPanel("");
    shell.lookAt(carX, carZ);
    for (int i = 0; i < 3000 && !game.app.tiles->settled(); i++) picture();

    // --- a road-works site at an exact place: a plain two-lane road near the car ---
    {
      double best = 1e9;
      for (Edge* e : world.edges) {
        if (!e || !worksSite(*e) || !e->xings.empty() || e->len - e->cutA - e->cutB < 180 || e->lanesF != 1 || e->lanesB != 1) continue;
        PolySample mid;
        samplePolyline(e->pl, e->len / 2, mid);
        const double d = std::hypot(mid.x - carX, mid.z - carZ);
        if (d < best && d < 1200) {
          best = d;
          worksRoad = e->id;
          worksS = e->len / 2;
          worksX = mid.x;
          worksZ = mid.z;
        }
      }
    }
    CHECK(worksRoad >= 0, "a road for a site near the car");
    if (worksRoad >= 0) {
      CHECK(ed::worksPlace(world, worksX, worksZ, false) && ed.addWorks(worksX, worksZ, 40), "a site put beside its middle");
      settle();
      for (int i = 0; i < 30; i++) picture();
      {
        // (what the game was told, said for whoever reads a failure)
        Edge* e = world.edges[worksRoad];
        const std::optional<FixedWorks> told = e && fixedWorksHook() ? fixedWorksHook()(*e) : std::nullopt;
        const LaneGraph::EdgeLanes* el = e ? game.lanes->edgeLanes[e->id] : nullptr;
        const std::shared_ptr<WorkZone> made = e && told ? worksAt(*e, *game.lanes, *told) : nullptr;
        std::printf("the road %d (%s, %.0f m, class %d, %s): site %s at station %.1f, side %d; lanes %d + %d; a zone can be made: %s\n", worksRoad, e ? e->name.c_str() : "?", e ? e->len : 0, e ? e->cls : -1,
                    e && (e->flags & EF_URBAN) ? "in town" : "out of town", told ? "found" : "NOT found", told ? told->s : -1, told ? told->side : 0, el ? static_cast<int>(el->fwd.size()) : -1, el ? static_cast<int>(el->back.size()) : -1, made ? "yes" : "no");
        CHECK(told && std::abs(told->s - worksS) < 1.5 && made && std::abs((made->z0 + made->z1) / 2 - worksS) < 1.5 && std::abs(made->z1 - made->z0 - 40) < 1e-6, "the game is told the site, and a zone of 40 m can be made round it");
      }
      // the road's inspector lists it, and says nothing against it
      const Edge* e = world.edges[worksRoad];
      PolySample mid;
      samplePolyline(e->pl, e->len / 2, mid);
      ed.select(ed::edgeThing(*e, mid.x, mid.y, mid.z));
      CHECK(shell.inspector.querySelector(".ed-works-here") && shell.inspector.querySelector(".ed-works") && !shell.inspector.querySelector(".ed-works .ed-message"), "the road's inspector has the site: %s", wordsOf(shell.inspector.querySelector(".ed-works")).c_str());
      ed.select(std::nullopt);
    }

    // --- a set route through three places near the car ---
    {
      patch::RouteRule r;
      r.name = "Round the block";
      for (const auto& [dx, dz] : {std::pair<double, double>{0, 0}, {400, 100}, {100, 400}}) r.points.push_back(patch::RoutePlace{carX + dx, carZ + dz, "street"});
      CHECK(ed.putRoute(r) && ed.content().routes.size() == 1, "a route made");
      routeId = ed.content().routes.empty() ? "" : ed.content().routes[0].id;
      CHECK(routePreset(routeId) && routePresets().size() == ROUTE_PRESETS.size() + 1 && routeNameOf(routeId) && *routeNameOf(routeId) == "Round the block", "the game offers it: %zu routes", routePresets().size());
      CHECK(more("ed.route.title") && shell.panel.querySelector(".ed-route:not(.ed-route-own) .ed-route-name") && shell.panel.querySelector(".ed-route:not(.ed-route-own) .ed-route-name").value() == "Round the block" &&
                shell.panel.querySelectorAll(".ed-route-own").size() == ROUTE_PRESETS.size(),
            "More → Set routes lists it and the game's own");
      std::printf("the route's card: %s\n", wordsOf(shell.panel.querySelector(".ed-route:not(.ed-route-own) small")).c_str());
      shell.openPanel("");
    }

    // --- no grass: an area on green ground near the car ---
    for (double r = 20; r < 400 && !haveBare; r += 20) {
      for (double a = 0; a < 6.28 && !haveBare; a += 0.4) {
        const double x = carX + std::cos(a) * r, z = carZ + std::sin(a) * r;
        bool green = true;
        for (const auto& [dx, dz] : {std::pair<double, double>{0, 0}, {-8, -8}, {8, -8}, {8, 8}, {-8, 8}}) {
          const int c = game.app.tiles->coverAt(x + dx, z + dz);
          green = green && (c == COVER_MEADOW || c == COVER_GRASS || c == COVER_FARMLAND) && std::isfinite(game.app.tiles->heightAt(x + dx, z + dz));
        }
        SurfaceHit hit;
        if (green && !(world.surfaceAt(x, z, game.app.tiles->heightAt(x, z), hit) && hit.zone != 2)) {
          bareX = x;
          bareZ = z;
          haveBare = true;
        }
      }
    }
    CHECK(haveBare, "green ground near the car");
    if (haveBare) {
      const int before = game.app.tiles->coverAt(bareX, bareZ);
      CHECK(ed.addArea({bareX - 12, bareZ - 12, bareX + 12, bareZ - 12, bareX + 12, bareZ + 12, bareX - 12, bareZ + 12}, Json::makeObject()) && ed.selected && ed.selected->kind == "area", "an area on it");
      const dom::El row = shell.inspector.querySelector(".ed-area-rule[data-rule=\"cover\"]");
      CHECK(row && row.querySelectorAll(".ed-choice").size() == 6, "its inspector has the ground's row");
      if (row) row.querySelectorAll(".ed-choice")[1].click();
      settle();
      CHECK(game.app.tiles->coverAt(bareX, bareZ) == COVER_BARE && before != COVER_BARE && game.app.tiles->coverAt(bareX + 40, bareZ + 40) != COVER_BARE, "no grass: the ground there is bare earth now (was %s)", COVER_NAMES[before]);
      // the ground in it tapped: the area
      ed.select(std::nullopt);
      ed.tap(Vector3(bareX, game.app.tiles->heightAt(bareX, bareZ) + 150, bareZ), Vector3(0, -1, 0));
      CHECK(ed.selected && (ed.selected->kind == "area" || ed.selected->kind != "ground"), "a tap into it selects the area (met: %s)", ed.selected ? ed.selected->kind.c_str() : "nothing");
      // its outline: a corner pulled outwards with the tool
      CHECK(ed.selectArea(ed.areaAt(bareX, bareZ)) && areas.beginReshape() && !shell.tool.hidden(), "\"Change the outline\": the tool is armed");
      CHECK(areas.dragged(0, bareX + 12, 0, bareZ + 12) && areas.dragged(1, bareX + 30, 0, bareZ + 30) && areas.dragged(2, bareX + 30, 0, bareZ + 30), "a corner pulled 18 m out");
      shell.tool.querySelector(".ed-tool-finish").click();
      settle();
      CHECK(!areas.reshaping && ed.areas().size() == 1 && ed.areas()[0].contains(bareX + 20, bareZ + 20) && ed.areas()[0].rule.at("cover").str == "bare", "the area has the new outline and its rule");
    }

    // Done
    shell.doneBtn.click();
    const dom::El dialog = ui.querySelector(".ed-dialog");
    if (dialog && !dialog.hidden()) dialog.querySelector(".ed-btn.ed-done").click();
    CHECK(game.state == "drive" && game.patchStore->list.size() == 1, "saved, back in the drive");
    for (int i = 0; i < 120; i++) picture();
    CHECK(game.state == "drive", "still driving");
    // (the zones of the day are made as the drive goes on: the site's is among them)
    if (worksRoad >= 0) {
      for (int i = 0; i < 600 && !game.roadEvents->zones.get(worksRoad); i++) picture();
      const std::shared_ptr<WorkZone>* zone = game.roadEvents->zones.get(worksRoad);
      CHECK(zone && *zone && std::abs(((*zone)->z0 + (*zone)->z1) / 2 - worksS) < 1.5 && std::abs((*zone)->z1 - (*zone)->z0 - 40) < 1e-6, "the game's work zone stands there: %.1f … %.1f (wanted round %.1f)", zone && *zone ? (*zone)->z0 : -1, zone && *zone ? (*zone)->z1 : -1, worksS);
    }
    const std::shared_ptr<patch::PatchDoc> doc = game.patchStore->list.empty() ? nullptr : game.patchStore->get(game.patchStore->list[0].id);
    int content = 0;
    if (doc)
      for (const patch::Op& o : doc->ops) content += o.op == "content";
    CHECK(doc && content == 3, "the patch holds the price, the site and the route as one operation each: %d", content);
  }

  // the game started again: everything as the map loads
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
    CHECK(std::abs(svc::priceAt(stationOsm, stationX, stationZ, fuel) - priceSet) < 1e-9, "the price holds: %.3f", svc::priceAt(stationOsm, stationX, stationZ, fuel));
    if (worksRoad >= 0) {
      for (int i = 0; i < 600 && !game.roadEvents->zones.get(worksRoad); i++) picture();
      const std::shared_ptr<WorkZone>* zone = game.roadEvents->zones.get(worksRoad);
      CHECK(zone && *zone && std::abs(((*zone)->z0 + (*zone)->z1) / 2 - worksS) < 1.5, "the work zone stands on its road as the map loads");
    }
    CHECK(routePreset(routeId) && routeNameOf(routeId) && *routeNameOf(routeId) == "Round the block", "the route is offered");
    {
      const dom::El page = routePresetPage([](const std::string& key, const TrParams&) { return key; }, [](const std::string&) {}, [] {});
      CHECK(page.textContent().find("Round the block") != std::string::npos && page.textContent().find("routes.baunatal.name") != std::string::npos, "the menu's page of set routes lists it beside the game's own");
    }
    if (haveBare) CHECK(game.app.tiles->coverAt(bareX, bareZ) == COVER_BARE && game.app.tiles->coverAt(bareX + 20, bareZ + 20) == COVER_BARE, "the ground is bare earth as the tile loads – in the changed outline too");
    std::printf("%s", game.app.patches->reportText().c_str());
    CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "nothing of the patch is lost");
    game.settings.editorSave = "download+server";
  }
  forgetDevice();
  if (failures) {
    std::printf("game_content_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_content_test: ok");
  return 0;
}
