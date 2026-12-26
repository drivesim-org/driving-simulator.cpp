// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The wheels after a teleport (2.1.3's playtest, issue #3 item 4: "After teleporting, a wheel is sometimes slightly
 * under the ground"):
 *
 *   a free drive in a car on the real map; teleported to lanes of the roads round the start – by the map or the
 *   pause menu (teleportSpot: the car is put down once the tiles there are in) and by a tap on the picture
 *   (teleportHere: at once; also far off, where the roads are not loaded yet) –; after two seconds of standing there,
 *   each wheel's lowest point against what is drawn under it (a ray down through the tiles' meshes as they are shown:
 *   the ground, the roads, the kerbs) and against the ground the wheels roll on (WorldGround).  None is under either.
 *
 * Not reproduced as a fault of the teleport (2.2): every wheel stands on the ground within 4 mm.  The one wheel found
 * in the ground (Altenritter Straße, 951, −651) stands where the map's terrain lies 0.26 m above the road's surface
 * – the land is drawn over the road there, as it is to anyone driving through; that is the map's, told apart here.
 *
 * It needs the real map and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "game/game.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/ground.h"
#include "physics/vehicle/vehicle.h"
#include "world/lanes.h"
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

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"de"});
  if (!plat::gl::createContext("game_teleportwheels_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?start=free&traffic=0&vehicle=car")));
  game.looping = false;
  game.settings.startOutside = false;
  game.settings.teleportTap = true;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive") return 1;
  for (int i = 0; i < 120; i++) picture();

  // places: the middle of the right-hand lane of roads round the start, one every so often
  struct Place {
    double x, z, yaw;
  };
  std::vector<Place> places;
  {
    const double x0 = game.mpos[0], z0 = game.mpos[2];
    PolySample smp = newPolySample();
    int k = 0;
    game.app.world->edgesInBox(x0 - 450, z0 - 450, x0 + 450, z0 + 450, [&](Edge& e) {
      if (!LaneGraph::drivable(e, false) || (k++ % 7) != 0 || places.size() >= 24) return;
      const LaneGraph::EdgeLanes* el = game.lanes->edgeLanes[e.id];
      if (!el || el->fwd.empty() || el->fwd[0]->len < 20) return;
      lanePoint(*el->fwd[0], el->fwd[0]->len / 2, smp);
      places.push_back(Place{smp.x, smp.z, std::atan2(-smp.tx, -smp.tz)});
    });
  }
  // and taps far off (on the picture's horizon: where the roads are not loaded yet – teleportHere finds the nearest road
  // of the whole map there)
  const size_t near = places.size();
  for (int k = 0; k < 8; k++) {
    const double a = k * M_PI / 4;
    places.push_back(Place{game.mpos[0] + std::sin(a) * 1600, game.mpos[2] + std::cos(a) * 1600, a});
  }
  std::printf("%zu places near, %zu far\n", near, places.size() - near);
  CHECK(near >= 10, "only %zu places", near);

  const double radius = game.vehicle->spec.wheelRadius;
  Raycaster ray;
  GroundSample gs;
  double worstDrawn = 0, worstGround = 0;
  int under = 0, cases = 0;
  std::array<double, 2> lastPos{game.vehicle->pos[0], game.vehicle->pos[2]};
  for (size_t i = 0; i < places.size(); i++) {
    const Place& p = places[i];
    const bool byTap = i % 2 == 1 || i >= near;
    if (byTap) {
      const double gy = game.app.tiles->heightAt(p.x, p.z);
      game.teleportHere(p.x, std::isnan(gy) ? 0 : gy, p.z, p.yaw);
    } else {
      game.pause();
      game.teleportSpot(SpawnJson{.name = "", .x = p.x, .z = p.z, .yaw = p.yaw, .kind = "street", .rough = false, .g = ""});
    }
    for (int k = 0; k < 6000 && game.state != "drive"; k++) picture();
    for (int k = 0; k < 120; k++) picture();
    if (game.state != "drive") {
      CHECK(false, "place %zu: state %s", i, game.state.c_str());
      continue;
    }
    const Vehicle& v = *game.vehicle;
    // (a tap where no road is near enough leaves the vehicle where it was – it says so)
    if (std::hypot(v.pos[0] - lastPos[0], v.pos[2] - lastPos[1]) < 1) {
      std::printf("  %2zu %-4s (%.0f, %.0f): not moved (no road near)\n", i, byTap ? "tap" : "map", p.x, p.z);
      continue;
    }
    lastPos = {v.pos[0], v.pos[2]};
    cases++;
    bool mapsOwn = false;
    double drawnHere = 0, groundHere = 0;
    for (int w = 0; w < 4; w++) {
      const WheelState& wh = v.wheels[static_cast<size_t>(w)];
      const double bottom = wh.hy - radius;
      ray.set(Vector3(wh.hx, wh.hy + 0.6, wh.hz), Vector3(0, -1, 0));
      ray.far = 3;
      std::vector<Intersection> hits = ray.intersectObject(*game.app.tiles->group, true);
      // (only what is drawn: shown, and of a LOD the level it shows now – the camera is close by)
      std::erase_if(hits, [](const Intersection& h) {
        for (const Object3D* q = h.object; q; q = q->parent) {
          if (!q->visible) return true;
          if (q->parent && q->parent->type == ObjectType::LOD) {
            const LOD& lod = static_cast<const LOD&>(*q->parent);
            const int k = lod.getCurrentLevel();
            if (k < 0 || static_cast<size_t>(k) >= lod.levels.size() || lod.levels[static_cast<size_t>(k)].object.get() != q) return true;
          }
        }
        return false;
      });
      game.ground->sample(wh.hx, wh.hz, wh.hy, gs);
      if (!hits.empty() && hits[0].point.y - bottom > 0.04) {
        // (the map's own: where its terrain lies above the road's surface, the land is drawn over the road – the
        //  wheels are in it wherever one drives there, teleported or not)
        const double terrain = game.app.tiles->heightAt(wh.hx, wh.hz);
        if (terrain > gs.y + 0.04 && std::abs(hits[0].point.y - terrain) < 0.05) {
          std::printf("    wheel %d at (%.1f, %.1f): the map's terrain (%.2f) lies %.2f m above the road's surface there\n", w, wh.hx, wh.hz, terrain, terrain - gs.y);
          mapsOwn = true;
          continue;
        }
      }
      if (!hits.empty()) drawnHere = std::max(drawnHere, hits[0].point.y - bottom);
      groundHere = std::max(groundHere, gs.y - bottom);
    }
    std::printf("  %2zu %-4s (%.0f, %.0f): lowest wheel point under the drawn ground by %.3f m, under the ground it rolls on by %.3f m%s\n", i, byTap ? "tap" : "map", p.x,
                p.z, drawnHere, groundHere, mapsOwn ? " (and a wheel on the map's terrain over the road)" : "");
    if (drawnHere > 0.04 || groundHere > 0.04) under++;
    worstDrawn = std::max(worstDrawn, drawnHere);
    worstGround = std::max(worstGround, groundHere);
  }
  std::printf("%d places: a wheel under the ground at %d (worst: %.3f m under what is drawn, %.3f m under the ground it rolls on)\n", cases, under, worstDrawn, worstGround);
  CHECK(under == 0, "a wheel stood under the ground at %d of %d places (up to %.3f m under what is drawn, %.3f m under the ground)", under, cases, worstDrawn, worstGround);

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_teleportwheels: ok\n");
  return 0;
}
