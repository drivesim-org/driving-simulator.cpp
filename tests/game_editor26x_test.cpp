// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor lane of 2.6.x on the real map (docs/EDITOR.md "as built (2.6.x, editor)"):
 *
 *  - the aerial picture "On the ground": the grid hung into the game's scene lies on the map's terrain (its points a
 *    hand's width over `TileManager::heightAt` round the place looked at), from the side view too;
 *  - a set route drawn with one finger along a real road (the shell's drag → the line laid onto the roads by the
 *    game's own matching) – its places on the road, the route planned through them; a lesson's own route found by
 *    the game's lesson by its id;
 *  - the price sign of the nearest fuel station moved: drawn there (the station's model in the scene);
 *  - a painted garage of the map (a building whose walls are a garage's) made a real one: a door that opens in the
 *    game stands there (the game's things that open), opened by a script and seen open;
 *  - a bay for the disabled made with "Parking": the rule monitor knows it, and who parks in it is told off.
 *
 * Needs an OpenGL ES context off screen and the original's map (else it skips, as game_test does).
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "core/geom.h"
#include "editor/editor.h"
#include "editor/tools/content26.h"
#include "editor/tools/garage.h"
#include "game/game.h"
#include "game/game_openables.h"
#include "game/routeextra.h"
#include "game/serviceworld.h"
#include "patch/content.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/rules.h"
#include "physics/vehicle/vehicle.h"
#include "ui/editor/aerial.h"
#include "ui/editor/shell.h"
#include "world/fixedprices.h"
#include "world/services.h"
#include "world/world.h"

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
  plat::localStorage().removeItem(ed::AERIAL_KEY);
  patch::PatchStore store;
  while (!store.list.empty()) store.remove(store.list[0].id);
}

Object3D* named(Object3D& root, const std::string& name) {
  Object3D* found = nullptr;
  root.traverse([&](Object3D& o) {
    if (!found && o.name == name) found = &o;
  });
  return found;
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
  if (!plat::gl::createContext("game_editor26x_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  forgetDevice();
  plat::native::savedFiles.clear();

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
  CHECK(game.state == "edit", "the editor is open");
  if (game.state != "edit") return 1;
  for (int i = 0; i < 30; i++) picture();
  ed::Editor& ed = *game.editor;
  ed::Shell& shell = *game.editorShell;
  const ed::ShellHost& sh = shell.hostOf();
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

  // --- the aerial picture on the ground ---
  {
    std::printf("  the aerial picture on the ground\n");
    shell.lookAt(carX, carZ);
    CHECK(more("ed.aerial.title"), "More → Picture from the air");
    const dom::El ground = q(".ed-aerial-mode [data-mode=\"ground\"]");
    CHECK(ground, "the mode \"On the ground\" is offered");
    if (ground) ground.click();
    if (const dom::El on = q(".ed-aerial-on")) on.click();
    // (the view from the side: a picture flat on the screen could not be true there)
    shell.view.setTop(false);
    for (int i = 0; i < 90; i++) picture();
    Object3D* drape = named(*game.app.scene, "aerial picture on the ground");
    CHECK(drape && drape->visible, "a grid hung into the scene and shown");
    if (drape) {
      Object3D* mesh = named(*drape, "aerialDrape");
      const Mesh* m = mesh ? dynamic_cast<Mesh*>(mesh) : nullptr;
      int checked = 0, onGround = 0;
      if (m && m->geometry) {
        const AttrPtr pos = m->geometry->getAttribute("position");
        for (size_t i = 0; i < pos->count(); i += 37) {
          const double x = pos->getX(i), y = pos->getY(i), z = pos->getZ(i);
          if (std::hypot(x - carX, z - carZ) > 120) continue;
          const double h = game.app.tiles->heightAt(x, z);
          if (!std::isfinite(h)) continue;
          checked++;
          onGround += std::abs(y - h - 0.12) < 0.05 ? 1 : 0;
        }
      }
      CHECK(checked > 10 && onGround == checked, "its points lie on the terrain: %d of %d", onGround, checked);
    }
    shell.view.setTop(true);
  }

  // --- a route drawn with one finger along a real road ---
  std::vector<patch::RoutePlace> drawnPlaces;
  {
    std::printf("  a route drawn with the finger\n");
    // the longest driven road near the car: its course is the finger's line (2 m beside its middle)
    const Edge* road = nullptr;
    world.edgesInBox(carX - 400, carZ - 400, carX + 400, carZ + 400, [&](const Edge& e) {
      if (e.lanesF + e.lanesB > 0 && e.cls != MOTORWAY && e.len > 80 && (!road || e.len > road->len)) road = &e;
    });
    CHECK(road, "a road near the car");
    CHECK(more("ed.route.title") && q(".ed-route-new"), "More → Set routes");
    q(".ed-route-new").click();
    // (the pen of the route's bar: one finger draws)
    const dom::El pen = shell.tool.querySelector(".ed-tool-stroke");
    CHECK(pen, "the route's bar has the pen");
    if (pen) pen.click();
    CHECK(sh.placeDrag, "the shell's drag reaches the tools");
    if (road && sh.placeDrag) {
      const std::vector<double>& p = road->pl.pts;
      bool first = true;
      for (size_t i = 0; i + 2 < p.size(); i += 3) {
        if (first) {
          CHECK(sh.placeDrag(0, p[i], p[i + 1], p[i + 2]), "the finger down on the road: the route's");
          first = false;
        } else
          sh.placeDrag(1, p[i], p[i + 1], p[i + 2]);
      }
      sh.placeDrag(2, p[p.size() - 3], p[p.size() - 2], p[p.size() - 1]);
      for (int i = 0; i < 5; i++) picture();
      const dom::El finish = shell.tool.querySelector(".ed-tool-finish");
      CHECK(finish && !finish.disabled(), "laid onto the roads: places enough to finish");
      if (finish) finish.click();
      const patch::Content& c = ed.content();
      CHECK(c.routes.size() == 1 && c.routes[0].points.size() >= 2, "a set route through the places drawn (%zu)", c.routes.empty() ? 0 : c.routes[0].points.size());
      if (!c.routes.empty()) {
        drawnPlaces = c.routes[0].points;
        int onRoad = 0;
        for (const patch::RoutePlace& pl : drawnPlaces) {
          PolyProjection pr;
          projectOnPolyline(road->pl, pl.x, pl.z, pr);
          onRoad += pr.d2 < 15 * 15 ? 1 : 0;
        }
        CHECK(onRoad == static_cast<int>(drawnPlaces.size()), "each place on the road drawn along (%d of %zu)", onRoad, drawnPlaces.size());
        CHECK(routePreset(c.routes[0].id) && routePreset(c.routes[0].id)->points.size() == drawnPlaces.size(), "the game offers it");
      }
    }
    // a lesson's own route: found by the game's lesson by its id
    if (drawnPlaces.size() >= 2) {
      patch::LessonRule l;
      l.kind = "route";
      l.title = "Along the drawn way";
      l.targets = {"home"};
      l.way = drawnPlaces;
      CHECK(ed.putLesson(l), "a lesson with its own route");
      const patch::LessonRule* kept = nullptr;
      for (const patch::LessonRule& r : ed.content().lessons)
        if (r.title == "Along the drawn way") kept = &r;
      CHECK(kept && routePreset(lessonRouteId(kept->id)) && routePreset(lessonRouteId(kept->id))->points.size() == drawnPlaces.size(), "the game finds its route by the lesson");
    }
  }

  // --- the price sign moved ---
  if (game.services) {
    std::printf("  the price sign moved\n");
    const svc::ServiceSite* station = nullptr;
    for (const svc::ServiceSite& s : game.services->sites())
      if (s.k == "fuel" && s.sign && (!station || std::hypot(s.x - carX, s.z - carZ) < std::hypot(station->x - carX, station->z - carZ))) station = &s;
    CHECK(station, "a fuel station with a price sign on the map");
    if (station) {
      shell.lookAt(station->x, station->z);
      for (int i = 0; i < 120; i++) picture();
      const std::array<double, 3> to{station->x + 8, station->z + 6, (*station->sign)[2] + 0.5};
      CHECK(ed::setStationSign(ed, station->osm, station->x, station->z, to), "the sign moved 10 m");
      for (int i = 0; i < 120; i++) picture();
      bool drawn = false;
      game.app.scene->traverse([&](Object3D& o) {
        if (o.name.rfind("fuel station", 0) != 0 || std::abs(o.position.x - station->x) > 0.01 || std::abs(o.position.z - station->z) > 0.01) return;
        for (const auto& c : o.children) drawn = drawn || (std::abs(c->position.x - 8) < 0.02 && std::abs(c->position.z - 6) < 0.02);
      });
      CHECK(drawn, "the station's model has its sign where it was put");
      CHECK(svc::signAt(station->osm, station->x, station->z, station->sign) && std::abs((*svc::signAt(station->osm, station->x, station->z, station->sign))[0] - to[0]) < 0.01, "the game asks: there");
    }
  }

  // --- a painted garage made a real one ---
  {
    std::printf("  a painted garage of the map made a real one\n");
    bool found = false;
    double gx = 0, gz = 0;
    for (double r = 10; r < 400 && !found; r += 6)
      for (double a = 0; a < 6.283 && !found; a += 6 / r) {
        const double x = carX + r * std::cos(a), z = carZ + r * std::sin(a);
        if (!std::isfinite(game.app.tiles->heightAt(x, z))) continue;
        ed.tap(Vector3(x, 400, z), Vector3(0, -1, 0));
        if (ed::paintedGarage(ed)) {
          found = true;
          gx = x;
          gz = z;
        }
      }
    CHECK(found, "a painted garage near the car");
    if (found) {
      shell.lookAt(gx, gz);
      for (int i = 0; i < 30; i++) picture();
      CHECK(ed::makeGarageReal(ed) && ed.selected && ed::garageThing(*ed.selected), "made a real one: the garage is selected");
      const double x = ed.selected ? ed.selected->x : gx, z = ed.selected ? ed.selected->z : gz;
      for (int i = 0; i < 120; i++) picture();
      bool door = false;
      for (const Openable& d : game.openables ? game.openables->all.list : std::vector<Openable>())
        door = door || (d.garage() && std::hypot(d.at[0] - x, d.at[2] - z) < 12);
      CHECK(door, "its doors are things that open");
      CHECK(openablesToggleAt(game, x, z, true), "opened");
      for (int i = 0; i < 240; i++) picture();
      bool open = false;
      for (const Openable& d : game.openables->all.list) open = open || (d.garage() && std::hypot(d.at[0] - x, d.at[2] - z) < 12 && d.v > 0.99);
      CHECK(open, "seen open");
    }
  }

  // --- a bay for the disabled ---
  {
    std::printf("  a bay for the disabled\n");
    const double bx = carX + 30, bz = carZ + 30;
    Json rule = Json::makeObject();
    Json parking = Json::makeObject();
    parking.set("kind", Json("disabled"));
    parking.set("one", Json(true));
    rule.set("parking", std::move(parking));
    CHECK(ed.addArea({bx - 1.75, bz - 2.5, bx + 1.75, bz - 2.5, bx + 1.75, bz + 2.5, bx - 1.75, bz + 2.5}, rule), "a single bay for the disabled");
    for (int i = 0; i < 120; i++) picture();
    CHECK(game.rules && game.rules->disabledBayAt && game.rules->disabledBayAt(bx, bz) && !game.rules->disabledBayAt(bx + 6, bz), "the rule monitor knows the bay");
    if (game.rules && game.rules->disabledBayAt) {
      game.rules->log.clear();
      PlayerSnapshot snap;
      snap.x = bx;
      snap.y = game.app.tiles->heightAt(bx, bz);
      snap.z = bz;
      snap.seatbelt = true;
      snap.handbrake = 1;
      snap.length = 4.3;
      for (double t = 0; t < RuleMonitor::DISABLED_STAND / 4 + 2; t += 1.0 / 30) game.rules->update(1.0 / 30, snap, {});
      bool told = false;
      for (const Violation& v : game.rules->log) told = told || v.id == "disabledBay";
      CHECK(told, "parked in it: told off");
    }
  }

  if (failures) {
    std::printf("game_editor26x_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_editor26x_test: ok");
  return 0;
}
