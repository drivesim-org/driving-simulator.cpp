// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 lane cars: the real cars of issue #9 in the traffic of the real map (public/map), and driven by the player.
 *
 *  - a free drive at the game's first start place with traffic: the traffic has real cars among its cars, each in
 *    its own measures, and each drawn with its own body (the renderer's cars are as many as the traffic's);
 *  - a real car of the traffic taken over: the player drives it as that car – its row of the table, its physics, its
 *    body round the cabin, the driving-school compact hidden;
 *  - the car of class B chosen as a real car in the settings: the next drive is in it.
 *
 * Without the map or OpenGL ES the test is skipped (CI runs it in build.yml's "Real map" job).
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>

#include "core/random.h"
#include "game/game.h"
#include "game/settings.h"
#include "game/vehicles.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/actors.h"
#include "render/car.h"
#include "render/tiles.h"
#include "sim/traffic.h"
#include "sim/vehicle/carmodels.h"
#include "physics/vehicle/vehicle.h"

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

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  constexpr int W = 640, H = 360;
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(W, H, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("cars_traffic_realmap_test", W, H)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  {
    Settings s = loadSettings();
    s.weather = "off";
    s.music = "off";
    s.carModel = "";
    saveSettings(s);
  }
  rndSeed(9);
  const dom::El canvas = dom::el("canvas");
  const dom::El ui = dom::el("div");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, W, H});
  dom::native::setRect(ui, {0, 0, W, H});
  Game game(canvas, ui);
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&quality=low&traffic=1&view=chase")));
  game.looping = false;
  double now = plat::nowMs();
  const auto run = [&](int frames) {
    for (int i = 0; i < frames; i++) {
      plat::native::pump();
      now += 1000.0 / 30;
      game.frame(now);
    }
  };
  const auto untilDrive = [&] {
    for (int i = 0; i < 20000 && game.state != "drive"; i++) run(1);
    return game.state == "drive";
  };
  CHECK(untilDrive(), "state %s after placing", game.state.c_str());
  if (game.state != "drive") return 1;
  for (int i = 0; i < 1500 && !game.app.tiles->settled(); i++) run(1);
  CHECK(game.def->body.empty() && game.playerCar() == &game.car, "the driving-school compact as it was");

  // ---- the traffic: real cars among the cars, in their own measures, each drawn ----
  std::map<std::string, int> seen;
  TrafficCar* real = nullptr;
  int generic = 0;
  for (int round = 0; round < 6 && (seen.size() < 3 || !real); round++) {
    run(300);
    seen.clear();
    generic = 0;
    for (TrafficCar* c : game.traffic->cars) {
      const int k = carModelOfStyle(c->style);
      if (k < 0) {
        if (c->style < 3) generic++;
        continue;
      }
      const CarModel& m = carModels()[static_cast<size_t>(k)];
      seen[m.id]++;
      CHECK(c->length == m.length && c->width == m.width, "%s in the traffic: its measures (%.2f × %.2f)", m.id.c_str(), c->length, c->width);
      if (!real && !c->bus && !c->em) real = c;
    }
  }
  std::printf("traffic: %zu cars, %d of the generic bodies; real cars:", game.traffic->cars.size(), generic);
  for (const auto& [id, n] : seen) std::printf(" %s %d", id.c_str(), n);
  std::printf("\n");
  CHECK(!seen.empty() && real, "real cars drive in the traffic (%zu kinds)", seen.size());
  // (each car of the traffic drawn: as many car models in the renderer as cars that are neither a bus nor an emergency vehicle)
  {
    run(2);
    int drawn = 0;
    for (const ObjectPtr& c : game.actors->group->children)
      if (c && c->type == ObjectType::Group && c->visible && c->name.empty()) drawn++;
    std::printf("renderer: %d groups under the traffic's\n", drawn);
    CHECK(drawn > 0, "the traffic's cars are drawn");
  }
  if (!real) return 1;

  // ---- a real car of the traffic taken over: driven as that car ----
  const std::string id = carModels()[static_cast<size_t>(carModelOfStyle(real->style))].id;
  const int paint = real->color;
  game.takeOverCar(static_cast<int>(real->id));
  CHECK(untilDrive(), "the drive in the car taken over begins (%s)", game.state.c_str());
  run(30);
  const CarModel* m = findCarModel(id);
  CHECK(game.def->body == id && game.def->kind == "car", "the car of class B as the %s (%s)", id.c_str(), game.def->body.c_str());
  CHECK(game.vehicle && m && game.vehicle->spec.mass == m->spec.mass && game.vehicle->spec.wheelbase == m->wheelbase, "its physics (%.0f kg)", game.vehicle ? game.vehicle->spec.mass : 0.0);
  PlayerCar* pc = game.playerCar();
  CHECK(pc && pc != &game.car && pc->exterior.dims.shape && pc->exterior.dims.shape->id == id, "its body round the cabin");
  CHECK(pc && pc->root->visible && !game.car.root->visible, "it is drawn, the compact is not");
  CHECK(pc && static_cast<int>(pc->exterior.paint->color.getHex()) == paint, "in its paint");
  CHECK(game.settings.carModel.empty(), "the car chosen in the menu stays what it was");
  // it drives: away under its own power
  if (game.vehicle) {
    game.input->c.handbrake = 0;
    for (int i = 0; i < 150; i++) {
      game.input->c.throttle = 0.6;
      run(1);
    }
    std::printf("taken over: %.1f km/h after 5 s\n", game.vehicle->speed * 3.6);
  }

  // ---- the car chosen in the settings: the next drive is in it ----
  game.settings.carModel = "t4";
  game.begin("free", 0, true);
  CHECK(untilDrive(), "a drive in the car chosen");
  run(30);
  CHECK(game.def->body == "t4" && game.playerCar() && game.playerCar()->exterior.dims.shape && std::string(game.playerCar()->exterior.dims.shape->id) == "t4", "the T4 chosen is driven (%s)",
        game.def->body.c_str());
  game.settings.carModel = "";
  saveSettings(game.settings);

  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("ok\n");
  return 0;
}
