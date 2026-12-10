// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A tram and somebody waiting at a kerb its track runs over (2.6): CI's game_watchtram_test now and then
 * (build run 48460661500 on main): "the tram stood 216 s for a person 2.5 m ahead at 3200.4, -2951.6 (person 332:
 * wait, mode 1 …, on edge 115332 side 1 at 5.3)" – somebody waiting at the corner of edge 115332 to cross it (no
 * crossing, a gap in the traffic), on the track where it leaves the road; the tram stood before them (they were in its
 * way), its nose on their way over – and they waited for it to go (a vehicle on their way over).
 *
 *   the real map; somebody put to wait at that kerb (Crowd::waitToCross, as the one of the run), a tram put on the
 *   track nearest that place, 30 m before it, running towards it; for two and a half minutes: the tram does not
 *   stand long for them (it went on within 30 s), it passes the place, and they cross after it.
 *
 * Before the fix (2.6) they stood each for the other for good.  It needs the real map and an OpenGL ES context off
 * screen (as tests/game_test.cpp).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include "core/geom.h"
#include "game/game.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "sim/pedestrians.h"
#include "sim/rail.h"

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
  if (!std::filesystem::exists(mapDir + "map.json") || !std::filesystem::exists(mapDir + "rails.json.gz")) {
    std::printf("SKIP: no map with tracks at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"de"});
  if (!plat::gl::createContext("game_tramkerb_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  // where the one of the run waited (x, z), and the road
  const double PX = 3200.4, PZ = -2951.6;
  const int EDGE = 115332;

  Game game(dom::el("canvas"), dom::el("div"));
  // (the car 150 m off, out of the way of the tram and of them; no traffic, no crowd of its own)
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&traffic=0&at=3200,-2800,0")));
  game.looping = false;
  double now = plat::nowMs();
  int n = 0;
  const auto picture = [&]() {
    plat::native::pump();
    now += (n++ % 2) ? 1000.0 / 30 : 1000.0 / 60;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive") return 1;
  // (the road there and the tracks loaded)
  Edge* e = nullptr;
  for (int i = 0; i < 60 * 60; i++) {
    e = game.app.world->edges[EDGE];
    if (e && game.rail && !game.rail->net.paths.empty() && game.traffic && game.traffic->crowd) break;
    picture();
  }
  std::printf("the car at %.1f, %.1f\n", game.mpos[0], game.mpos[2]);
  CHECK(e != nullptr, "no road %d on the map", EDGE);
  CHECK(game.rail && !game.rail->net.paths.empty(), "no tracks");
  if (!e || !game.rail || game.rail->net.paths.empty() || !game.traffic || !game.traffic->crowd) return 1;

  // which end of the road (its kerb on side 1) the place is at
  int end = 1;
  {
    double best = 1e9;
    PolySample at;
    for (const int k : {1, -1}) {
      const double s = k > 0 ? std::max(e->len - e->cutB, e->len / 2) : std::min(e->cutA, e->len / 2);
      samplePolyline(e->pl, s, at);
      const double lat = e->width / 2 + 0.45;
      const double d = std::hypot(at.x + at.tz * lat - PX, at.z - at.tx * lat - PZ);
      std::printf("road %d (%.1f m long, %.1f m wide): its kerb at end %d (station %.1f) %.1f m from the place\n", EDGE, e->len, e->width, k, s, d);
      if (d < best) {
        best = d;
        end = k;
      }
    }
  }
  // the track nearest the place
  RailTraffic& rail = *game.rail;
  int path = -1;
  double sn = 0, dn = 1e9;
  for (size_t k = 0; k < rail.net.paths.size(); k++) {
    const RailPath& p = rail.net.paths[k];
    for (size_t j = 0; j + 1 < p.cum.size(); j++) {
      const double ax = p.pts[j * 3], az = p.pts[j * 3 + 2], bx = p.pts[j * 3 + 3], bz = p.pts[j * 3 + 5];
      const double l2 = (bx - ax) * (bx - ax) + (bz - az) * (bz - az);
      const double t = l2 > 0 ? std::clamp(((PX - ax) * (bx - ax) + (PZ - az) * (bz - az)) / l2, 0.0, 1.0) : 0;
      const double d = std::hypot(ax + (bx - ax) * t - PX, az + (bz - az) * t - PZ);
      if (d < dn) {
        dn = d;
        path = static_cast<int>(k);
        sn = p.cum[j] + (p.cum[j + 1] - p.cum[j]) * t;
      }
    }
  }
  CHECK(path >= 0 && dn < 3, "no track within 3 m of the place (%.1f m)", dn);
  if (path < 0) return 1;
  const double plen = rail.net.paths[static_cast<size_t>(path)].len;
  std::printf("the track nearest: piece %d at %.1f (of %.1f), %.1f m from the place\n", path, sn, plen, dn);

  // the person: to the kerb there, to cross the road (a gap: no crossing)
  WalkerOptions o;
  o.look = 7;
  o.age = AGE::ADULT;
  o.bold = false;
  o.pace = 1.3;
  o.margin = 1.8;
  o.idle = 0;
  o.goal = WalkerOptions::Goal{e, -1, e->len / 2, ""};
  Crowd& crowd = *game.traffic->crowd;
  Walker* w = crowd.waitToCross(*e, 1, end, o);
  CHECK(w != nullptr, "nobody waits at the end %d of road %d", end, EDGE);
  if (!w) return 1;
  const int wid = w->id;
  // the tram: 30 m before the place, running towards it (the way of the run first – piece 38, direction 1 – else
  // the way there is room for)
  RailVehicle* tram = nullptr;
  int dir = 0;
  for (const int k : {1, -1})
    for (const double back : {30.0, 22.0, 15.0}) {
      if (tram) break;
      const double s0 = sn - k * back;
      if (s0 < 0 || s0 > plen) continue;
      tram = rail.spawnAt(path, s0, k, 0);
      if (tram) dir = k;
    }
  CHECK(tram != nullptr, "no room for a tram before the place");
  if (!tram) return 1;
  const int tid = tram->id;
  std::printf("the tram %d on piece %d at %.1f, direction %d\n", tid, tram->path, tram->s, dir);

  /** the person (null: gone) */
  const auto person = [&]() -> const Walker* {
    for (const Walker* q : crowd.people())
      if (q->id == wid) return q;
    return nullptr;
  };
  double standing = 0, longest = 0, stoodInAll = 0, nearest = 1e9;
  bool passed = false, crossed = false, atKerb = false;
  for (int i = 0; i < 45 * 150 && !(passed && crossed); i++) {
    picture();
    const Walker* q = person();
    const RailVehicle* v = rail.byId(tid);
    if (q) {
      if (crowd.modeOf(*q) == "kerb") atKerb = true;
      // (over the road after the tram: one who stepped out before it came went back to the kerb – CI showed it)
      if (q->state == "cross" && passed) crossed = true;
      nearest = std::min(nearest, std::hypot(q->x - PX, q->z - PZ));
    }
    if (v && !passed) passed = v->path != path || (v->s - sn) * v->dir > 5;
    const double dt = (n % 2) ? 1.0 / 60 : 1.0 / 30;
    if (v && v->blocked && v->blockedKind == 3 && v->speed < 0.3 && v->dwell <= 0) {
      standing += dt;
      stoodInAll += dt;
      longest = std::max(longest, standing);
    } else standing = 0;
    if (i % 225 == 0 || (standing > 0 && std::fmod(standing, 10) < dt))
      std::printf("  %3d s: tram %s; %s\n", i / 45,
                  v ? ("piece " + std::to_string(v->path) + " at " + toFixed(v->s, 1) + ", " + toFixed(v->speed, 1) + " m/s" +
                       (v->blocked ? ", stands for kind " + std::to_string(v->blockedKind) + " " + toFixed(v->blockedIn, 1) + " m ahead" : ""))
                          .c_str()
                    : "gone",
                  q ? (crowd.describe(*q) + " at " + toFixed(q->x, 1) + ", " + toFixed(q->z, 1)).c_str() : "the person gone");
  }
  std::printf("the tram stood %.1f s in all for the person, %.1f s at the longest; it passed: %d; they waited at the kerb: %d, crossed: %d; came "
              "within %.1f m of the place of the run\n",
              stoodInAll, longest, passed, atKerb, crossed, nearest);
  CHECK(atKerb, "they never waited at the kerb");
  CHECK(nearest < 1.5, "they waited %.1f m from the place of the run", nearest);
  CHECK(stoodInAll > 0, "the tram never stood for them (the case of the run did not come about)");
  CHECK(longest < 30, "the tram stood %.0f s for them", longest);
  CHECK(passed, "the tram did not pass the place");
  CHECK(crossed, "they did not cross after the tram");

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_tramkerb: ok\n");
  return 0;
}
