// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The camera on a tram of the timetables (2.1.3's playtest, issue #3):
 *
 *   item 7 – "I attached the camera to a tram.  It dives.  I moved the camera to view the tram's side (90°) while
 *            it drives – the camera shakes."
 *   item 8 – "The camera can teleport on its own between trams, and after that the camera attaches to a fixed point,
 *            and a few tens of seconds later a tram appears next to the camera."
 *
 *   a free drive on the real map at 11 o'clock of a weekday; "Attach camera" to the nearest tram under way (the big
 *   map's – startWatch, game/spectate.ts), pictures of uneven length (a busy browser: 1/60 s and 1/30 s by turns);
 *   for two minutes, each picture: one tram runs the trip watched, the camera stays with that one (the same vehicle –
 *   its id), what it looks at never jumps further than the tram runs, and nothing is watched where no tram is;
 *   then the trams of the traffic are freed and made anew (the clock jumped: RailTraffic::resync – the game set
 *   aside a while, a busy device): the camera stays with the tram of its trip, and does not wait at a fixed point;
 *   then looking at the tram from its side (90°) while it runs: the tram stays still in the picture (no shaking), the
 *   camera keeps its height (no diving).
 *
 * Found (2.2): the tram watched went when the trams were made anew (a clock jump of more than 30 s: the game paused
 * or the map open meanwhile) – the camera waited at the timetable's place of the trip until another vehicle of it
 * was made there (13 m off here; longer where the place had to load first); from the side its picture moved to and
 * fro by 2.4 px a picture (it looked at where the tram was a step before, and eased its place in the world).  The
 * camera's height stayed (10.9 m) – "it dives" is not reproduced here.
 *
 * It needs the real map and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "game/clock.h"
#include "game/game.h"
#include "game/spectate.h"
#include "game/transitsource.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/trams.h"
#include "sim/levelcrossing.h"
#include "sim/rail.h"
#include "ui/transitmap.h"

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
  if (!plat::gl::createContext("game_watchtram_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  // (eleven in the morning of a weekday: the trams of the timetables are under way)
  {
    double ms = plat::dateMs();
    DateFields f = plat::localFields(ms);
    while (f.day == 0 || f.day == 6) {
      ms += 86400000.0;
      f = plat::localFields(ms);
    }
    ms += ((11 - f.hours) * 3600.0 - f.minutes * 60.0 - f.seconds) * 1000;
    gameClock.set(ms);
  }
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?start=free&traffic=60")));
  game.looping = false;
  double now = plat::nowMs();
  int n = 0;
  // (pictures of uneven length, as in a busy browser)
  const auto picture = [&]() {
    plat::native::pump();
    now += (n++ % 2) ? 1000.0 / 30 : 1000.0 / 60;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive") return 1;

  TransitSource* src = game.transitData();
  for (int i = 0; i < 60 * 60 && !(src && src->timetable()); i++) {
    picture();
    src = game.transitData();
  }
  if (!src || !src->timetable()) {
    std::printf("SKIP: no timetables on this map\n");
    return 0;
  }
  // the tram under way nearest the player, running (not standing at a stop)
  std::optional<WatchRequest> req;
  {
    double best = 8000;
    const std::vector<MapVehicle> all = vehiclesAt(*src, *src->timetable(), src->now(), [](const TransitKind&, int, const std::string&, const std::string&) { return std::string("#000"); });
    for (const MapVehicle& v : all) {
      const double d = std::hypot(v.x - game.mpos[0], v.z - game.mpos[2]);
      // (running, and long enough under way still for all that is watched here)
      const TimetablePattern& pt = *v.run.pattern;
      if (v.run.kind != "tram" || v.run.standing || d > best || v.run.t0 + pt.arr.back() - src->now().s < 8 * 60) continue;
      best = d;
      req = WatchRequest{v.run.kind, v.run.line, v.run.ref, v.colour, v.run.dest, v.run.pattern, v.run.t0, v.trip};
    }
  }
  CHECK(req.has_value(), "no tram of the timetables under way within 8 km");
  if (!req) return 1;
  const std::string trip = req->trip;
  std::printf("attached to the tram %s → %s (%s)\n", req->ref.c_str(), req->dest.c_str(), trip.c_str());
  game.startWatch(*req);
  CHECK(game.watcher != nullptr, "the tram is not watched");
  if (!game.watcher) return 1;

  /** the vehicles running the trip watched */
  const auto ofTrip = [&]() {
    std::vector<const RailVehicle*> out;
    for (const auto& v : game.rail->vehicles)
      if (v->trip == trip) out.push_back(v.get());
    return out;
  };
  /** the vehicle the camera is with: whose middle car is where the watcher is (null: none – a place of the timetable) */
  const auto followed = [&]() -> const RailVehicle* {
    const WatchAt& a = game.watcher->at;
    const RailVehicle* best = nullptr;
    double bd = 3;
    for (const auto& v : game.rail->vehicles) {
      const RailCar& c = v->cars[(v->cars.size() - 1) / 2];
      const double d = std::hypot(c.x - a.x, c.z - a.z);
      if (d < bd) {
        bd = d;
        best = v.get();
      }
    }
    return best;
  };

  /** what the tram stands for (RailVehicle::blockedKind), with what is known of it */
  const auto blocker = [&](const RailVehicle& f) {
    char buf[900];
    if (!f.blocked) return std::string("nothing");
    const char* kinds[] = {"?", "the player", "a car", "a person", "a rail vehicle"};
    int w = std::snprintf(buf, sizeof buf, "%s %.1f m ahead at %.1f, %.1f", kinds[std::clamp(f.blockedKind, 0, 4)], f.blockedIn, f.blockedX, f.blockedZ);
    if (f.blockedKind == 2) {
      const TrafficCar* best = nullptr;
      double bd = 2;
      for (const TrafficCar* c : game.traffic->cars)
        if (std::hypot(c->x - f.blockedX, c->z - f.blockedZ) < bd) {
          bd = std::hypot(c->x - f.blockedX, c->z - f.blockedZ);
          best = c;
        }
      if (best)
        std::snprintf(buf + w, sizeof buf - static_cast<size_t>(w), " (car %lld, %.1f m/s, lane %d at %.1f of %.1f, waited %.0f s, at the line %d, stuck %.0f s%s, held by '%s')",
                      static_cast<long long>(best->id), best->v, best->lane ? best->lane->id : -1, best->s, best->lane ? best->lane->len : 0.0, best->waited,
                      best->stoppedAtLine, best->stuck, best->bus ? ", a bus" : "", best->held);
      else std::snprintf(buf + w, sizeof buf - static_cast<size_t>(w), " (no car there: a march?)");
      // (and what it waits for at the end of its lane: the junction's control, its arm's role and light, the turn)
      if (best && best->lane && best->lane->to && best->lane->armTo) {
        const Lane& l = *best->lane;
        const int light = l.to->sc >= 0 && l.armTo->sg >= 0 ? game.signals->get(l.to->sc, l.armTo->sg) : -1;
        int tram = 0;
        for (const CrossingJson& x : l.edge->xings) tram += x.k == XING_TRAM || x.k == XING_RAIL;
        const size_t used = std::strlen(buf);
        std::snprintf(buf + used, sizeof buf - used, " [junction ctrl %d, role %d, light %d, turn %d, %zu conflicts, %d level crossings on its road, yielding %.0f s, merge %d]",
                      l.to->ctrl, l.armTo->role, light, best->next ? best->next->turn : -1, best->next ? best->next->conflicts.size() : 0, tram, best->yieldWait,
                      best->merge != nullptr);
        // (where the tracks are on its lane: LevelCrossings::tracksOn – and the installations on its road, by station)
        if (LevelCrossings* lx = game.traffic->levelCrossings) {
          const std::optional<LevelCrossings::TracksOn> t = lx->tracksOn(l);
          std::string at;
          if (const std::vector<LevelCrossing*>* on = lx->on(*l.edge))
            for (const LevelCrossing* c : *on) at += " " + toFixed(c->s0, 1) + "…" + toFixed(c->s1, 1);
          const size_t u2 = std::strlen(buf);
          std::snprintf(buf + u2, sizeof buf - u2, " [lane from station %.1f dir %d, %.1f long; tracks on it: %s; installations at%s]", l.s0, l.dir, l.len,
                        t ? (toFixed(t->stop, 1) + " … " + toFixed(t->end, 1)).c_str() : "none", at.c_str());
        }
      }
    } else if (f.blockedKind == 3 && game.traffic->crowd) {
      for (const Walker* q : game.traffic->crowd->people())
        if (std::hypot(q->x - f.blockedX, q->z - f.blockedZ) < 0.01) {
          std::snprintf(buf + w, sizeof buf - static_cast<size_t>(w), " (%s)", game.traffic->crowd->describe(*q).c_str());
          break;
        }
    } else if (f.blockedKind == 4) {
      const RailVehicle* o = game.rail->byId(f.blockedId);
      if (o)
        std::snprintf(buf + w, sizeof buf - static_cast<size_t>(w), " (tram %d piece %d at %.1f dir %d, %.1f m/s, dwell %.0f, blocked %d)", o->id, o->path, o->s, o->dir,
                      o->speed, o->dwell, o->blocked);
    }
    return std::string(buf);
  };
  /** how long the tram watched has stood for something in its way (s), and the longest such stand */
  double standing = 0, longestStand = 0;
  std::string longestWhy;
  /** (for a failure's log: where the tram watched is and why it stands – every ten seconds, and when it has stood five) */
  const auto note = [&](const char* phase, int i) {
    const RailVehicle* f = followed();
    const double dt = (n % 2) ? 1.0 / 60 : 1.0 / 30;
    if (f && f->blocked && f->speed < 0.3 && f->dwell <= 0) {
      standing += dt;
      if (standing > longestStand) {
        longestStand = standing;
        longestWhy = blocker(*f);
      }
      if (std::fmod(standing, 10) < dt && standing > 5) {
        std::printf("  %s %3d s: standing %.0f s for %s\n", phase, i / 45, standing, blocker(*f).c_str());
        // (the cars round what it stands for: where each is, and what holds it)
        if (f->blockedKind == 2)
          for (const TrafficCar* c : game.traffic->cars) {
            if (std::hypot(c->x - f->blockedX, c->z - f->blockedZ) > 40) continue;
            std::printf("      car %lld at %.1f, %.1f: %s %d (%d→%d) at %.1f of %.1f, %.1f m/s, held by '%s', waited %.0f, line %d, stuck %.0f, yielding %.0f, next %d→%d turn %d\n",
                        static_cast<long long>(c->id), c->x, c->z, c->conn ? "path" : "lane", c->conn ? c->conn->id : c->lane ? c->lane->id : -1,
                        c->conn ? c->conn->from->id : -1, c->conn ? c->conn->to->id : -1, c->s,
                        c->conn ? c->conn->len : c->lane ? c->lane->len : 0.0, c->v, c->held, c->waited, c->stoppedAtLine, c->stuck, c->yieldWait,
                        c->next ? c->next->from->id : -1, c->next ? c->next->to->id : -1, c->next ? c->next->turn : -1);
          }
      }
    } else {
      standing = 0;
    }
    if (i % 450) return;
    if (!f) {
      std::printf("  %s %3d s: no tram\n", phase, i / 45);
      return;
    }
    std::printf("  %s %3d s: tram %d piece %d at %.1f dir %d, %.1f m/s, dwell %.0f, nose to nose %.0f s, line %d:%d, way %zu pieces, retire %d; in its way: %s\n",
                phase, i / 45, f->id, f->path, f->s, f->dir, f->speed, f->dwell, f->headOnT, f->line ? f->line->index : -1, f->line ? f->line->k : -1,
                f->route ? f->route->size() : 0, f->retire, blocker(*f).c_str());
  };

  // ---- watching: the same tram all along, no jumps, no waiting at a place where no tram is
  struct Run {
    int pictures = 0, twins = 0, nobody = 0, switched = 0, jumps = 0;
    double worstJump = 0;
    int firstId = 0;
    /** how high the camera is above the tram watched (m), at least and at most */
    double lowCam = 1e9, highCam = -1e9;
  };
  const auto watchFor = [&](double seconds, Run& r, int settle) {
    int lastId = 0;
    double lx = JS_NAN, lz = JS_NAN;
    for (int i = 0; game.watcher && i < seconds * 45; i++) {
      picture();
      note("watching", i);
      r.pictures++;
      const std::vector<const RailVehicle*> mine = ofTrip();
      if (mine.size() > 1) r.twins++;
      const RailVehicle* f = followed();
      const WatchAt& a = game.watcher->at;
      if (i >= settle) {
        if (f) {
          r.lowCam = std::min(r.lowCam, game.app.camera->position.y - a.y);
          r.highCam = std::max(r.highCam, game.app.camera->position.y - a.y);
        }
        if (!f) r.nobody++;
        else if (lastId && f->id != lastId) {
          r.switched++;
          std::printf("  picture %d: the camera went from tram %d to tram %d (%s)\n", r.pictures, lastId, f->id, f->trip.c_str());
        }
        if (std::isfinite(lx)) {
          const double jump = std::hypot(a.x - lx, a.z - lz) - (f ? std::abs(f->speed) : 20) / 30 - 0.5;
          if (jump > 0) {
            r.jumps++;
            r.worstJump = std::max(r.worstJump, jump);
          }
        }
      }
      if (f) {
        lastId = f->id;
        if (!r.firstId) r.firstId = f->id;
      }
      lx = a.x;
      lz = a.z;
    }
  };
  {
    Run r;
    watchFor(120, r, 45 * 8);
    std::printf("two minutes: %d pictures, %d with two trams on the trip, %d with the camera at no tram, %d switches, %d jumps (worst %.1f m)\n", r.pictures, r.twins,
                r.nobody, r.switched, r.jumps, r.worstJump);
    CHECK(game.watcher != nullptr, "the watching ended");
    CHECK(r.twins == 0, "two trams ran the trip watched in %d pictures", r.twins);
    CHECK(r.nobody == 0, "the camera was at no tram in %d pictures", r.nobody);
    CHECK(r.switched == 0, "the camera went to another tram %d times", r.switched);
    CHECK(r.jumps == 0, "the camera jumped %d times, by up to %.1f m", r.jumps, r.worstJump);
    std::printf("the camera %.1f … %.1f m above the tram\n", r.lowCam, r.highCam);
    CHECK(r.highCam - r.lowCam < 1.5 && r.lowCam > 1, "the camera dived: %.1f … %.1f m above the tram", r.lowCam, r.highCam);
  }

  // ---- the trams freed and made anew (the clock jumped): the camera stays with its tram's trip, and with a tram
  if (game.watcher) {
    const RailVehicle* before = followed();
    const int beforeId = before ? before->id : -1;
    const double bx = game.watcher->at.x, bz = game.watcher->at.z;
    game.clockJumped();
    Run r;
    watchFor(40, r, 0);
    const RailVehicle* after = followed();
    std::printf("after the trams were made anew: %d pictures, %d with two trams on the trip, %d at no tram, %d jumps (worst %.1f m); %s\n", r.pictures, r.twins,
                r.nobody, r.jumps, r.worstJump, after ? after->trip.c_str() : "no tram");
    CHECK(before != nullptr, "no tram followed before");
    CHECK(r.jumps == 0, "the camera jumped %d times, by up to %.1f m", r.jumps, r.worstJump);
    CHECK(after && after->id == beforeId, "the camera is with another tram (%d, before %d)", after ? after->id : 0, beforeId);
    CHECK(r.twins == 0, "two trams ran the trip watched in %d pictures", r.twins);
    CHECK(r.nobody < 45 * 3, "the camera waited at a place without a tram for %d pictures", r.nobody);
    CHECK(after && after->trip == trip, "the camera is not with the tram of the trip watched");
    CHECK(std::hypot(game.watcher->at.x - bx, game.watcher->at.z - bz) < 40 * 20, "the camera went %.0f m in 40 s", std::hypot(game.watcher->at.x - bx, game.watcher->at.z - bz));
  }

  // ---- seen from the side while it runs: no shaking, no diving
  if (game.watcher) {
    game.debugLook = std::array<double, 2>{M_PI / 2, 0};
    // (the camera comes round first)
    for (int i = 0; i < 45 * 4; i++) picture();
    // (a tram waits now and then – at a stop, a red light, behind a car turning across its track: the look from the
    //  side begins when it runs, within a minute, and lasts until it has run 15 s, two minutes at most)
    for (int i = 0; i < 45 * 60 && game.watcher; i++) {
      const RailVehicle* f = followed();
      if (f && std::abs(f->speed) > 3) break;
      picture();
      note("side (waiting)", i);
    }
    double worstShake = 0, sumShake = 0, minUp = 1e9, maxUp = -1e9;
    int frames = 0, moving = 0;
    std::optional<double> lastX, lastDx;
    const Camera& cam = *game.app.camera;
    for (int i = 0; i < 45 * 120 && moving < 45 * 15 && game.watcher; i++) {
      picture();
      note("side", i);
      const RailVehicle* f = followed();
      if (!f) {
        lastX = std::nullopt;
        continue;
      }
      // the drawn middle car on the picture: where it is across it (−1 … 1)
      const RailCar& c = f->cars[(f->cars.size() - 1) / 2];
      Vector3 p(c.x, c.y + 2.4, c.z);
      project(p, cam);
      const double up = cam.position.y - c.y;
      minUp = std::min(minUp, up);
      maxUp = std::max(maxUp, up);
      frames++;
      if (std::abs(f->speed) > 3) {
        moving++;
        if (lastX) {
          // (in pixels of the 640 wide picture: how its move from one picture to the next changes – a steady drift
          //  across the picture is no shaking, a to and fro is)
          const double dx = (p.x - *lastX) * 320;
          if (lastDx) {
            const double shake = std::abs(dx - *lastDx);
            worstShake = std::max(worstShake, shake);
            sumShake += shake;
          }
          lastDx = dx;
        }
        lastX = p.x;
      } else lastX = lastDx = std::nullopt;
    }
    game.debugLook = std::nullopt;
    std::printf("from the side: %d pictures, %d of them running; its move across the picture changed by %.2f px a picture on average, %.2f at worst; the camera "
                "%.1f … %.1f m above it\n",
                frames, moving, moving ? sumShake / moving : 0, worstShake, minUp, maxUp);
    CHECK(moving > 45 * 5, "the tram hardly ran (%d pictures)", moving);
    CHECK(worstShake < 0.5, "the tram shook in the picture by up to %.2f px a picture", worstShake);
    CHECK(maxUp - minUp < 1.5 && minUp > 1, "the camera dived: %.1f … %.1f m above the tram", minUp, maxUp);
  }

  // a tram does not stand long for something in its way (a car queued on its track, a person, another tram)
  std::printf("the longest the tram watched stood for something in its way: %.0f s (%s)\n", longestStand, longestWhy.c_str());
  CHECK(longestStand < 60, "the tram stood %.0f s for %s", longestStand, longestWhy.c_str());

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_watchtram: ok\n");
  return 0;
}
