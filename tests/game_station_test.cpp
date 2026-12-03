// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2.0 (issue #3 item 5): "the game didn't register that I drove into (hit) a Shell petrol station".  The station's
 * columns, pump islands and price sign stand in the collisions (game/serviceworld: SiteView rings and discs), and the
 * car stops at them – but on the station's ground the services told the rule monitor it stood on the practice yard
 * (rules.yard), where nothing is judged, the collisions neither: no fault, the result "No faults".  1.7.7 does the same
 * (serviceworld.ts: host.rules.yard).  Now the station sets rules.site: the road's rules rest, a hit is a fault.
 *
 *   a free drive on the real map, begun 12 m before a pump island of a Shell station, facing along it: full throttle
 *   into its column – on the station's ground (rules.site, not rules.yard), the hit is in the log (crashObject).
 *
 * It needs the real map and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include "game/game.h"
#include "game/serviceworld.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/rules.h"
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

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json") || !std::filesystem::exists(mapDir + "services.json.gz")) {
    std::printf("SKIP: no map with services at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_station_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  dom::El ui = dom::el("div");
  dom::body().append(ui);
  Game game(dom::el("canvas"), ui);
  plat::native::wait(game.boot(URLSearchParams("?lang=en")));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };
  for (int i = 0; i < 600 && game.services->sites().empty(); i++) picture();
  // the Shell station with a canopy nearest to the map's middle
  const svc::ServiceSite* shell = nullptr;
  for (const svc::ServiceSite& s : game.services->sites())
    if (s.brand == "Shell" && s.k == "fuel" && !s.canopies.empty() && !s.canopies[0].islands.empty() && (!shell || std::hypot(s.x, s.z) < std::hypot(shell->x, shell->z))) shell = &s;
  CHECK(shell != nullptr, "no Shell station with a canopy among %zu sites", game.services->sites().size());
  if (!shell) return 1;
  const svc::Island& is = shell->canopies[0].islands[0];
  const double sx = is.x - is.ux * (is.len / 2 + 12), sz = is.z - is.uz * (is.len / 2 + 12);
  std::printf("%s at %.1f, %.1f: island %.1f, %.1f (%.1f m), start %.1f, %.1f\n", shell->name.c_str(), shell->x, shell->z, is.x, is.z, is.len, sx, sz);

  game.begin("free", 0, true);
  game.spawn->x = sx;
  game.spawn->z = sz;
  game.spawn->yaw = std::atan2(-is.ux, -is.uz);
  game.spawn->kind = "parking";
  game.spawn->rough = false;
  for (int i = 0; i < 40000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s", game.state.c_str());
  if (game.state != "drive") return 1;
  // (the site is built one a frame once its tile is there) – then the car is put where the test wants it, on the
  // station's ground (the drive's own placing keeps to the roads)
  for (int i = 0; i < 300; i++) picture();
  const double yaw = std::atan2(-is.ux, -is.uz);
  game.putOnRoad(Game::Spot{.x = sx, .y = game.footGround(sx, sz, game.app.tiles->heightAt(sx, sz) + 3), .z = sz, .yaw = yaw});
  for (int i = 0; i < 30; i++) picture();
  std::printf("placed at %.1f, %.1f (%.1f m from the start)\n", game.mpos[0], game.mpos[2], std::hypot(game.mpos[0] - sx, game.mpos[2] - sz));
  game.rules->log.clear();
  game.input->press("KeyW", true);
  bool site = false, yard = false, hit = false;
  for (int i = 0; i < 60 * 12 && !hit; i++) {
    picture();
    site = site || game.rules->site;
    yard = yard || game.rules->yard;
    // (the hit on the station's ground: within the site's area or a few metres round it)
    for (const Violation& v : game.rules->log) hit = hit || (v.id == "crashObject" && svc::onSite(*shell, v.x, v.z, 4));
  }
  game.input->press("KeyW", false);
  std::printf("now at %.1f, %.1f; %zu faults:", game.mpos[0], game.mpos[2], game.rules->log.size());
  for (const Violation& v : game.rules->log) std::printf(" %s/%s at %.1f, %.1f", v.id.c_str(), v.severity.c_str(), v.x, v.z);
  std::printf("\n");
  CHECK(site, "never on the station's ground (rules.site)");
  CHECK(!yard, "the station's ground counted as the practice yard");
  CHECK(hit, "driving into the station's column is not in the log");

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_station: ok\n");
  return 0;
}
