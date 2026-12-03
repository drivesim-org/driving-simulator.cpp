// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The camera on a vehicle of the traffic (2.1.2's playtest, issue #2 item 1: "I attached the camera to a bus – its
 * model was hidden, it did not drive smoothly (it kept teleporting), and it was not properly on the road"):
 *
 *   a free drive on the real map at 11 o'clock of a weekday; "Attach camera" to the nearest bus of the
 *   timetables under way (the big map's – startWatch, game/spectate.ts); then a bus of the traffic and a car
 *   tapped (startPointWatch – game/takeover.ts);
 *   for half a minute of each watching, each picture: it is still the same vehicle of the traffic, its model is drawn
 *   (shown, where it is, in front of the camera), the model moves on smoothly (no jump longer than its speed
 *   allows), and it stands on the road (its height that of the surface under it).
 *
 * Not reproduced (2.1.3): natively all three pass – also with the map over a slow network (--slow) and with
 * slow pictures (--step 300: the wall clock and the timetables 0.3 s a picture, the world 0.1 s); the browser
 * build of 520d50f showed the same.  Kept as the check of what the playtest saw.
 *
 * It needs the real map and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <thread>

#include "game/clock.h"
#include "game/game.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/actors.h"
#include "game/transitsource.h"
#include "sim/traffic.h"
#include "ui/transitmap.h"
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

/** the model the traffic's drawing shows nearest to a place (null: none within 3 m) */
Object3D* modelAt(Game& game, double x, double z) {
  Object3D* best = nullptr;
  double bestD = 3;
  for (const ObjectPtr& g : game.actors->group->children) {
    const double d = std::hypot(g->position.x - x, g->position.z - z);
    if (d < bestD) {
      bestD = d;
      best = g.get();
    }
  }
  return best;
}

bool shown(const Object3D* o) {
  for (; o; o = o->parent)
    if (!o->visible) return false;
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  // --slow: the map comes over a slow network (a quarter of a second for each file), as in the browser
  const bool slow = argc > 1 && std::string(argv[1]) == "--slow";
  // --step MS: each picture is MS milliseconds of the wall clock (a slow device: the world's step is held to 0.1 s)
  const double step = argc > 2 && std::string(argv[1]) == "--step" ? std::atof(argv[2]) : 1000.0 / 60;
  if (slow) {
    plat::native::mount(plat::locationBase() + "map/", "http://slow.test/map/");
    plat::native::useNetwork(true);
    plat::native::setNetwork([mapDir](const plat::Request& r) {
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
      plat::Response res;
      std::string path = r.url.substr(std::string("http://slow.test/map/").size());
      const size_t q = path.find_first_of("?#");
      if (q != std::string::npos) path = path.substr(0, q);
      res.status = plat::native::readFile(mapDir + path, res.body) ? 200 : 404;
      return res;
    });
  } else plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"de"});
  if (!plat::gl::createContext("game_watchcar_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  // (the world at eleven in the morning of a weekday: the buses of the timetables are under way)
  {
    double ms = plat::dateMs();
    DateFields f = plat::localFields(ms);
    while (f.day == 0 || f.day == 6) {
      ms += 86400000.0;
      f = plat::localFields(ms);
    }
    ms += ((11 - f.hours) * 3600.0 - f.minutes * 60.0 - f.seconds) * 1000;
    // (a slow device: the wall clock – and the timetables' – runs on by `step` a picture)
    if (step > 50) plat::native::manualClock(true, ms);
    else gameClock.set(ms);
  }
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?start=free&traffic=60")));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    if (step > 50) plat::native::advance(step);
    now += step;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive") return 1;

  // Each picture of half a minute of watching: the vehicle (as `find` finds it in the traffic), its model, the camera.
  const auto watch = [&](const char* what, const std::function<TrafficCar*()>& find) {
    double lastX = JS_NAN, lastZ = JS_NAN, worstJump = 0, worstHeight = 0;
    int missing = 0, hidden = 0, behind = 0, frames = 0, jumps = 0;
    for (int i = 0; i < 60 * 30 && game.watcher; i++) {
      picture();
      frames++;
      TrafficCar* c = find();
      // (the first seconds a timetable's bus may still be on its way into the traffic)
      if (!c) {
        if (i > 60 * 3) missing++;
        lastX = JS_NAN;
        continue;
      }
      const double x = c->drawn ? c->drawn->x : c->x, z = c->drawn ? c->drawn->z : c->z;
      Object3D* m = modelAt(game, x, z);
      if (!m || !shown(m)) {
        hidden++;
        continue;
      }
      // (in front of the camera)
      Vector3 look;
      game.app.camera->getWorldDirection(look);
      const Vector3& cp = game.app.camera->position;
      const double dx = m->position.x - cp.x, dy = m->position.y + 1 - cp.y, dz = m->position.z - cp.z;
      if (i > 60 && (dx * look.x + dy * look.y + dz * look.z) / std::max(1e-6, std::hypot(dx, dy, dz)) < 0.85) behind++;
      // (smoothly: no more than its speed for a picture – and a margin)
      if (std::isfinite(lastX)) {
        const double jump = std::hypot(m->position.x - lastX, m->position.z - lastZ) - (c->v + 2) * std::min(0.1, step / 1000);
        if (jump > 0.5) jumps++;
        worstJump = std::max(worstJump, jump);
      }
      lastX = m->position.x;
      lastZ = m->position.z;
      // (on the road: the model's foot where the surface is under it)
      SurfaceHit hit;
      if (game.app.world->surfaceAt(m->position.x, m->position.z, m->position.y + 3, hit)) worstHeight = std::max(worstHeight, std::abs(m->position.y - hit.y));
    }
    std::printf("  %d pictures: missing %d, hidden %d, off the picture %d, %d jumps (worst %.2f m), worst height %.2f m\n", frames, missing, hidden, behind, jumps, worstJump,
                worstHeight);
    CHECK(frames >= 60 * 30, "the watching of the %s ended after %d pictures", what, frames);
    CHECK(missing == 0, "the %s was not in the traffic in %d pictures", what, missing);
    CHECK(hidden == 0, "the %s's model was not drawn in %d pictures", what, hidden);
    CHECK(behind == 0, "the %s was off the picture in %d pictures", what, behind);
    CHECK(jumps == 0, "the %s jumped %d times, by up to %.2f m", what, jumps, worstJump);
    CHECK(worstHeight < 0.25, "the %s stood %.2f m off the road", what, worstHeight);
    game.endWatch();
    for (int i = 0; i < 30; i++) picture();
  };

  // ---- "Attach camera" to a bus of the timetables on the big map (game/spectate.ts)
  {
    TransitSource* src = game.transitData();
    for (int i = 0; i < 60 * 60 && !(src && src->timetable() && src->busLines()); i++) {
      picture();
      src = game.transitData();
    }
    std::optional<WatchRequest> req;
    if (src && src->timetable()) {
      double best = 4000;
      const std::vector<MapVehicle> all = vehiclesAt(*src, *src->timetable(), src->now(), [](const TransitKind&, int, const std::string&, const std::string&) { return std::string("#000"); });
      int buses = 0;
      for (const MapVehicle& v : all) buses += v.run.kind == "bus" ? 1 : 0;
      std::printf("timetables: %zu vehicles under way, %d buses\n", all.size(), buses);
      for (const MapVehicle& v : all) {
        const double d = std::hypot(v.x - game.mpos[0], v.z - game.mpos[2]);
        if (v.run.kind != "bus" || v.run.standing || d > best) continue;
        best = d;
        req = WatchRequest{v.run.kind, v.run.line, v.run.ref, v.colour, v.run.dest, v.run.pattern, v.run.t0, v.trip};
      }
    }
    if (!src || !src->timetable()) std::printf("(no timetables on this map: \"Attach camera\" not tried)\n");
    else CHECK(req.has_value(), "no bus of the timetables under way within 4 km");
    if (req) {
      std::printf("attached to the bus %s → %s (%s)\n", req->ref.c_str(), req->dest.c_str(), req->trip.c_str());
      const std::string trip = req->trip;
      game.startWatch(*req);
      CHECK(game.watcher != nullptr, "the bus is not watched");
      watch("timetable's bus", [&]() -> TrafficCar* {
        for (TrafficCar* c : game.traffic->cars)
          if (c->bus && c->bus->trip == trip) return c;
        return nullptr;
      });
    }
  }

  // ---- a bus, and a car, of the traffic tapped (game/takeover.ts)
  for (const bool bus : {true, false}) {
    const char* what = bus ? "bus" : "car";
    // one of them near by, driving
    TrafficCar* chosen = nullptr;
    for (int i = 0; i < 60 * 240 && !chosen; i++) {
      picture();
      if (i % 30) continue;
      for (TrafficCar* c : game.traffic->cars)
        if (static_cast<bool>(c->bus) == bus && !c->em && c->v > 3 && std::hypot(c->x - game.mpos[0], c->z - game.mpos[2]) < 400) {
          chosen = c;
          break;
        }
    }
    if (!chosen) {
      std::printf("(no %s of the traffic came near: not watched)\n", what);
      continue;
    }
    const int64_t id = chosen->id;
    std::printf("watching the %s %lld (%.0f, %.0f) at %.1f m/s\n", what, static_cast<long long>(id), chosen->x, chosen->z, chosen->v);
    game.startPointWatch(Game::WatchWhat{.kind = "car", .id = static_cast<int>(id)});
    CHECK(game.watcher != nullptr, "the %s is not watched", what);
    watch(what, [&]() -> TrafficCar* {
      for (TrafficCar* t : game.traffic->cars)
        if (t->id == id) return t;
      return nullptr;
    });
  }

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_watchcar: ok\n");
  return 0;
}
