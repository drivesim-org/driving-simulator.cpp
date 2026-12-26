// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2.2's playtest (issue #6), items 2, 3, 5 and 8 – the game's part, on the real map (the HUD's and the watch bar's
 * parts alone: playtest6b_test).  None of them is in 1.7.7.
 *
 *   2  A free drive of a few seconds: the HUD's score says how long it has taken, and a click on it pauses the drive
 *      and plays its replay; back from the replay, the pause menu.
 *   3  Watching a car of the traffic: the camera key (V, Game::onAction "view" – before: ignored while watching)
 *      goes through the seat, behind and the free camera; in the seat the camera is in the car, in the free camera
 *      it goes along with it.
 *   5  Somebody on foot of the crowd: a tap may choose them (pickBoxes has a box for each), the camera goes with them
 *      (through their eyes with the camera key); the big map offers them near a place; when the crowd lets them go,
 *      the watching says so – and does not go on with whoever gets their id.
 *   8  A sign of the HUD and a sign tapped in the picture: the card's "Show on the map" opens the big map centred on
 *      the post, its marker there.
 *
 * It needs the real map and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>

#include "game/clock.h"
#include "game/game.h"
#include "game/pointwatch.h"
#include "game/takeover.h"
#include "i18n/index.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/tiles.h"
#include "sim/pedestrians.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "ui/bigmap.h"
#include "ui/hud.h"
#include "ui/signinfo.h"
#include "world/tilefmt.h"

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
  if (!plat::gl::createContext("game_playtest6b_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  // (eleven in the morning of a weekday: people about in the town)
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
  plat::native::wait(game.boot(URLSearchParams("?start=free&traffic=60&lang=en")));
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

  // ---- item 2: the score – the drive's time, and its replay on a click
  {
    for (int i = 0; i < 60 * 8; i++) picture();
    const dom::El score = game.ui.querySelector(".hud .score");
    CHECK(score, "no score in the HUD");
    const std::string more = score ? dom::native::text(score.querySelector(".score-more")) : "";
    std::printf("score: %s | %s\n", score ? dom::native::text(score.querySelector(".score-now")).c_str() : "", more.c_str());
    const std::string time = tr("score.time", "en", {{"time", Hud::driveTimeText(game.time - game.startTime)}});
    CHECK(more.find(time.substr(0, time.size() - 1)) != std::string::npos, "the score's time: %s, not %s", more.c_str(), time.c_str());
    CHECK(game.hud->onScoreReplay != nullptr, "no replay offered after 8 s of driving (%zu frames recorded)", game.recorder.frames.size());
    CHECK(more.find(tr("score.replay", "en")) != std::string::npos, "the score does not say a click plays the replay: %s", more.c_str());
    // (with a finger the first tap opens the line: a second plays the replay)
    if (score) score.click();
    if (score && game.state == "drive" && score.hasClass("open")) score.click();
    CHECK(game.state == "replay", "a click on the score: state %s", game.state.c_str());
    for (int i = 0; i < 30; i++) picture();
    game.endReplay();
    CHECK(game.state == "pause", "back from the replay: state %s", game.state.c_str());
    const dom::El ps = game.ui.querySelector(".pause-score");
    CHECK(ps && dom::native::text(ps).find(tr("score.replay", "en")) != std::string::npos, "the pause panel's score: %s", ps ? dom::native::text(ps).c_str() : "none");
    if (ps) ps.click();
    if (ps && game.state == "pause" && ps.hasClass("open")) ps.click();
    CHECK(game.state == "replay", "a click on the pause panel's score: state %s", game.state.c_str());
    game.endReplay();
    game.resume();
    for (int i = 0; i < 10; i++) picture();
    CHECK(game.state == "drive", "after the replays: state %s", game.state.c_str());
  }

  // ---- item 3: the camera key while watching a car
  {
    TrafficCar* chosen = nullptr;
    for (int i = 0; i < 60 * 120 && !chosen; i++) {
      picture();
      if (i % 30) continue;
      for (TrafficCar* c : game.traffic->cars)
        if (!c->bus && !c->em && c->v > 2 && std::hypot(c->x - game.mpos[0], c->z - game.mpos[2]) < 400) {
          chosen = c;
          break;
        }
    }
    CHECK(chosen != nullptr, "no car of the traffic came near");
    if (chosen) {
      const int64_t id = chosen->id;
      game.startPointWatch(Game::WatchWhat{.kind = "car", .id = static_cast<int>(id), .ev = std::nullopt});
      CHECK(game.watcher != nullptr, "the car is not watched");
      const auto car = [&]() -> const TrafficCar* {
        for (const TrafficCar* t : game.traffic->cars)
          if (t->id == id) return t;
        return nullptr;
      };
      for (int i = 0; i < 60; i++) picture();
      std::string seen;
      for (int k = 0; k < 3 && game.watcher; k++) {
        game.onAction("view");
        for (int i = 0; i < 30; i++) picture();
        const TrafficCar* c = car();
        if (!c || !game.watcher) break;
        const std::string v = game.watcher->view;
        seen += v + " ";
        const Vector3& p = game.app.camera->position;
        const double d = std::hypot(p.x - (c->drawn ? c->drawn->x : c->x), p.z - (c->drawn ? c->drawn->z : c->z));
        std::printf("  view %s: the camera %.1f m from the car, %.1f m up\n", v.c_str(), d, p.y - c->y);
        if (v == "cockpit") CHECK(d < c->length / 2 + 0.5 && p.y - c->y > 0.8 && p.y - c->y < 2.5, "in the seat the camera is %.1f m from the car", d);
        else CHECK(d > 2 && d < 60, "%s: the camera %.1f m from the car", v.c_str(), d);
        const dom::El cam = game.ui.querySelector(".watchbar .wb-cam");
        const std::string name = tr(v == "cockpit" ? "viewCockpit" : v == "free" ? "viewFree" : "viewChase", "en");
        CHECK(cam && cam.get("title").find(name) != std::string::npos, "the bar's camera button: %s, not %s", cam ? cam.get("title").c_str() : "none", name.c_str());
      }
      std::printf("  the camera key went through: %s\n", seen.c_str());
      CHECK(seen == "free cockpit chase ", "the modes: %s", seen.c_str());
      game.endWatch();
      for (int i = 0; i < 30; i++) picture();
    }
  }

  // ---- item 5: somebody on foot
  {
    const Walker* p = nullptr;
    for (int i = 0; i < 60 * 120 && !p; i++) {
      picture();
      if (i % 30 || !game.traffic->crowd) continue;
      for (const Walker* q : game.traffic->crowd->people())
        if (q->state == "walk" && std::hypot(q->x - game.mpos[0], q->z - game.mpos[2]) < 250) {
          p = q;
          break;
        }
    }
    CHECK(p != nullptr, "nobody on foot came near");
    if (p) {
      const int id = p->id;
      std::printf("somebody on foot: %d at (%.0f, %.0f)\n", id, p->x, p->z);
      // a tap may choose them: a box among those of the vehicles (standing in the car, seen from outside)
      game.cameraMode = "chase";
      game.vehicle->speed = 0;
      const std::optional<std::vector<PickBox>> boxes = game.pickBoxes();
      bool boxed = false;
      if (boxes)
        for (const PickBox& b : *boxes) boxed = boxed || (b.what.kind == "ped" && b.what.id == id);
      CHECK(boxed, "no box to tap for them (%zu boxes)", boxes ? boxes->size() : 0);
      // the big map offers them near where they are
      CHECK(game.personNear(p->x + 5, p->z, 60) != 0, "the big map would offer nobody near them");
      game.picked(PickTarget{.kind = "ped", .id = id, .i = -1});
      CHECK(game.watcher != nullptr, "they are not watched");
      int far = 0, frames = 0, lost = 0;
      for (int i = 0; i < 60 * 15 && game.watcher; i++) {
        picture();
        frames++;
        const Walker* q = nullptr;
        for (const Walker* w : game.traffic->crowd->people())
          if (w->id == id) q = w;
        if (!q) {
          lost++;
          continue;
        }
        const Vector3& c = game.app.camera->position;
        if (i > 30 && std::hypot(c.x - q->x, c.z - q->z) > 10) far++;
      }
      std::printf("  %d pictures behind them: %d too far, %d without them\n", frames, far, lost);
      CHECK(far == 0, "the camera was more than 10 m from them in %d pictures", far);
      // through their eyes: the camera key, twice (behind → free → their eyes)
      game.onAction("view");
      game.onAction("view");
      for (int i = 0; i < 10; i++) picture();
      CHECK(game.watcher && game.watcher->view == "cockpit", "not through their eyes: %s", game.watcher ? game.watcher->view.c_str() : "none");
      for (const Walker* q : game.traffic->crowd->people())
        if (q->id == id) {
          const Vector3& c = game.app.camera->position;
          std::printf("  their eyes: %.2f m from them, %.2f m up\n", std::hypot(c.x - q->x, c.z - q->z), c.y - q->y);
          CHECK(std::hypot(c.x - q->x, c.z - q->z) < 0.5 && c.y - q->y > 1.3 && c.y - q->y < 1.9, "the eyes are not theirs");
        }
      // freed: the crowd lets everybody go (a new part of the world) – the watching says so, no crash, nobody else
      auto* pw = dynamic_cast<PointWatcher*>(game.watcher.get());
      CHECK(pw != nullptr, "not a PointWatcher");
      game.traffic->crowd->clear();
      for (int i = 0; i < 120 && game.watcher; i++) picture();
      CHECK(game.watcher != nullptr && pw && pw->gone(), "after the crowd let them go: %s", game.watcher ? "still watched as there" : "the watching ended");
      const dom::El bar = game.ui.querySelector(".watchbar");
      CHECK(bar && dom::native::text(bar).find(tr("watchPersonGone", "en")) != std::string::npos, "the bar says: %s", bar ? dom::native::text(bar).c_str() : "none");
      game.endWatch();
      for (int i = 0; i < 30; i++) picture();
    }
  }

  // ---- item 8: "Show me where this sign is on the map"
  {
    const SignPost* post = nullptr;
    for (const auto& [key, tile] : game.app.tiles->tiles)
      for (const SignPost& p : tile->header.signs)
        if (!post && !p.s.empty() && std::hypot(p.x - game.mpos[0], p.z - game.mpos[2]) < 300) post = &p;
    CHECK(post != nullptr, "no sign post near the car");
    if (post) {
      const std::string code = post->s.back();
      const double px = post->x, pz = post->z;
      // a sign of the HUD: the post with it nearest to the car
      const std::optional<std::array<double, 2>> near = game.signPostNear(code, game.mpos[0], game.mpos[2]);
      CHECK(near.has_value(), "no post with %s found near the car", code.c_str());
      // a sign tapped in the picture: from 20 m before it
      const double fx = -std::sin(post->yaw), fz = -std::cos(post->yaw);
      const double ox = px + fx * 20, oz = pz + fz * 20, oy = post->y + post->h + 0.3;
      const std::optional<Game::SignHit> hit = game.signPostAlong(ox, oy, oz, px - ox, 0, pz - oz);
      CHECK(hit && hit->x == px && hit->z == pz, "the tap found its post at (%.1f, %.1f), not (%.1f, %.1f)", hit ? hit->x : NAN, hit ? hit->z : NAN, px, pz);
      game.showSignInfo(code, std::array<double, 2>{px, pz}).detach();
      for (int i = 0; i < 20 && !game.hud->signCard->shown(); i++) picture();
      CHECK(game.hud->signCard->shown(), "no card for the sign %s", code.c_str());
      const dom::El go = game.hud->signCard->node.querySelector(".sign-info-map");
      CHECK(go, "the card has no button to the map");
      if (go) go.click();
      for (int i = 0; i < 10; i++) picture();
      CHECK(game.state == "map", "the button: state %s", game.state.c_str());
      CHECK(game.bigMap->signMark && (*game.bigMap->signMark)[0] == px && (*game.bigMap->signMark)[1] == pz, "the map's marker is not at the post");
      game.closeMap();
      for (int i = 0; i < 10; i++) picture();
      CHECK(game.state == "drive" && !game.bigMap->signMark, "after closing the map: state %s", game.state.c_str());
      // the HUD's sign: its card leads to the map too
      game.hud->onSignInfo(code);
      for (int i = 0; i < 20 && !game.hud->signCard->shown(); i++) picture();
      CHECK(game.hud->signCard->shown() && game.hud->signCard->node.querySelector(".sign-info-map"), "the HUD's sign card has no button to the map");
      game.hud->signCard->hide();
    }
  }

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_playtest6b_test: ok\n");
  return 0;
}
