// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The aeroplane sent to a place, and the map on its panel (2.1.2's playtest, issue #2 item 7: "the map on the
 * panel should match reality; the autopilot does not really fly to the place selected"):
 *
 *   boot with ?vehicle=plane&start=free – on the runway; in the cockpit the moving map on the panel is the map of
 *   the place (the HUD draws it there, showing more of the land than the car's screen), not a made-up picture;
 *   "fly there" for a place 3 km off (the big map's, startTrip): the autopilot takes off, flies there, says so once
 *   it is over it, and circles the place itself – never further than FLY_ORBIT + 150 m from it – at least 300 m
 *   above the ground; the place is marked on the maps on the way, its distance said;
 *   the same asked for standing on the ground away from a runway: it says why it cannot, and does not engage.
 *
 * It needs the real map and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include "game/game.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/canvas_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/navscreen.h"
#include "render/plane.h"
#include "sim/autopilot.h"
#include "physics/flight.h"
#include "ui/hud.h"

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
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_planefly_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  dom::El ui = dom::el("div");
  Game game(dom::el("canvas"), ui);
  plat::native::wait(game.boot(URLSearchParams("?vehicle=plane&start=free&lang=en")));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive" && game.aircraft, "state %s after placing", game.state.c_str());
  if (game.state != "drive" || !game.aircraft) return 1;
  Aircraft& a = *game.aircraft;

  // ---- the moving map on the panel: the map of the place
  game.cameraMode = "cockpit";
  game.settings.mapOnScreen = true;
  for (int i = 0; i < 30; i++) picture();
  VehicleScreen* map = game.planeModel ? game.planeModel->panelMap() : nullptr;
  CHECK(map != nullptr, "the panel has no map screen");
  CHECK(game.hud->screen && game.hud->screen->canvas == (map ? map->canvas : Canvas()), "the HUD does not draw into the panel's map");
  CHECK(game.hud->screen && game.hud->screen->zoom == Game::PLANE_MAP_ZOOM, "the panel's map is drawn at the car's scale");
  const long drawn = map ? canvasNative::calls(map->canvas.getContext2D()) : 0;
  std::printf("the panel's map: %ld drawing calls\n", drawn);
  CHECK(drawn > 20, "nothing drawn on the panel's map (%ld calls)", drawn);

  // ---- "fly there", 3 km ahead and a little to the side
  const double hx = -std::sin(a.yaw()), hz = -std::cos(a.yaw());
  const double tx = a.pos.x + hx * 3000 + hz * 800, tz = a.pos.z + hz * 3000 - hx * 800;
  SpawnJson place;
  place.name = "Test";
  place.x = tx;
  place.z = tz;
  game.startTrip({place}, false, nullptr);
  CHECK(game.flightAuto->engaged(), "the autopilot did not engage");
  CHECK(game.flyingTo.has_value(), "the place is not kept");
  double arrived = -1, far = 0, low = 1e9, t = 0;
  bool shownOnWay = false, saidArrival = false;
  for (int i = 0; i < 60 * 420 && !a.crashed && game.flightAuto->engaged(); i++) {
    picture();
    t += 1.0 / 60;
    const std::string phase = game.flightAuto->state.phase;
    if (phase == "enroute" && game.hud->lastState() && game.hud->lastState()->flyTarget && game.hud->lastState()->navSub.find("to go") != std::string::npos) shownOnWay = true;
    if (arrived < 0 && phase == "orbit") arrived = t;
    // (what is said is shown for a few seconds)
    if (arrived >= 0 && t < arrived + 4 && i % 10 == 0 && ui.textContent().find("Over the place chosen") != std::string::npos) saidArrival = true;
    if (arrived >= 0 && t > arrived + 20) {
      far = std::max(far, std::hypot(a.pos.x - tx, a.pos.z - tz));
      low = std::min(low, a.altitude() - game.groundHeight(a.pos.x, a.pos.z));
    }
    if (arrived >= 0 && t > arrived + 100) break;
  }
  std::printf("over the place after %.0f s; then at most %.0f m from it, at least %.0f m above the ground; %s\n", arrived, far, low,
              a.crashed ? crashKindName(*a.crashed) : "whole");
  CHECK(!a.crashed, "crashed");
  CHECK(arrived > 0, "never arrived (phase %s)", game.flightAuto->state.phase.c_str());
  CHECK(shownOnWay, "the place and its distance were not shown on the way");
  CHECK(far < Game::FLY_ORBIT + 150, "circled up to %.0f m from the place", far);
  CHECK(low > 250, "down to %.0f m above the ground", low);
  CHECK(saidArrival, "the arrival was not said");

  // ---- on the ground away from a runway: it says why, and does not engage
  game.flightAuto->off();
  game.flyingTo.reset();
  a.placeOnGround(tx, tz, 0, game.flightGround(), false);
  for (int i = 0; i < 10; i++) picture();
  CHECK(a.onGround(), "not on the ground");
  game.startTrip({place}, false, nullptr);
  bool saidWhy = false;
  for (int i = 0; i < 60 && !saidWhy; i++) {
    picture();
    saidWhy = ui.textContent().find("end of a runway") != std::string::npos;
  }
  CHECK(!game.flightAuto->engaged(), "the autopilot engaged on the ground away from a runway");
  CHECK(saidWhy, "it did not say why");

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_planefly: ok\n");
  return 0;
}
