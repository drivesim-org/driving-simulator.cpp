// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 13: "replays do not show effects from wheels (which are seenable in game)"):
 *
 *   a free drive on the real map: up to speed, then the parking brake pulled with the wheel turned – the rear tyres
 *   slide and lay skid marks; the drive paused, its replay played from the start:
 *   the marks the drive laid are gone when the replay starts and are laid again as it plays – about as many
 *   pieces, where the drive laid them; the wheels turn on between the recorded frames (they stepped ten times a
 *   second); a jump on the timeline takes the marks away again.
 *
 * It needs the real map and an OpenGL ES context off screen (as tests/game_test.cpp).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <set>
#include <string>

#include "game/c26.h"
#include "game/game.h"
#include "game/replay.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/skidmarks.h"
#include "render/wheelfx.h"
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
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_replay_fx_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&traffic=0&quality=high")));
  // (a dry road, whatever the season of the day the test runs on)
  game.settings.weather = "off";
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
  for (int i = 0; i < 60; i++) picture();

  // up to speed
  game.input->press("KeyW", true);
  double top = 0;
  // (until it is fast enough to slide – the start place is a car park: not into its far end)
  for (int i = 0; i < 60 * 7 && game.vehicle->speed < 9; i++) {
    picture();
    top = std::max(top, game.vehicle->speed);
  }
  game.input->press("KeyW", false);
  // the parking brake pulled, the wheel turned: the rear tyres slide (the arcade pedals would let the brake go again)
  game.settings.arcadeDrive = false;
  game.input->press("KeyA", true);
  double worst = 0;
  int smoked = 0;
  for (int i = 0; i < 60 * 4; i++) {
    game.input->c.handbrake = 1;
    game.input->c.throttle = 0;
    picture();
    for (const WheelState& w : game.vehicle->wheels) worst = std::max(worst, SkidMarks::strength(w, game.vehicle->spec.slipRatioPeak, game.vehicle->speed));
    if (game.c26 && game.c26->wheelFx) smoked = std::max(smoked, game.c26->wheelFx->count());
  }
  game.input->press("KeyA", false);
  for (int i = 0; i < 30; i++) picture();
  const int laid = game.skidMarks ? game.skidMarks->count() : 0;
  std::printf("the drive: %.1f m/s, then a slide (strength up to %.2f): %d pieces of skid marks, up to %d puffs in the air\n", top, worst, laid, smoked);
  CHECK(top > 6, "the car did not get up to speed (%.1f m/s)", top);
  CHECK(laid >= 8, "the slide laid only %d pieces of skid marks – nothing to play again", laid);
  int withWheels = 0;
  for (const ReplayFrame& f : game.recorder.frames) withWheels += f.fx ? 1 : 0;
  CHECK(withWheels == static_cast<int>(game.recorder.frames.size()) && withWheels > 60, "%d of %zu frames have the wheels", withWheels, game.recorder.frames.size());

  // the replay, from the start
  game.pause();
  CHECK(game.state == "pause", "state %s", game.state.c_str());
  game.startReplay();
  CHECK(game.state == "replay" && game.replay, "the replay does not start (%s)", game.state.c_str());
  if (!game.replay) return 1;
  game.replay->seek(game.replay->start());
  game.replay->playing = true;
  picture();
  CHECK(game.skidMarks->count() == 0, "%d pieces lie on the road as the replay starts", game.skidMarks->count());
  std::set<long> spins;
  int frames = 0, replaySmoke = 0, between = 0;
  for (int i = 0; i < 60 * 40 && game.replay && game.replay->playing; i++) {
    picture();
    frames++;
    // (while it rolls: the front wheel's turn in every picture, not only ten times a second)
    if (game.c26->fx && std::abs(game.c26->fx->speed) > 4) {
      between++;
      spins.insert(std::lround(game.visual.wheelSpin[0] * 1000));
    }
    replaySmoke = std::max(replaySmoke, game.c26->wheelFx->count());
  }
  const int again = game.skidMarks->count();
  std::printf("the replay: %d pictures, %d pieces of skid marks, up to %d puffs; %zu wheel turns in %d pictures at speed\n", frames, again, replaySmoke, spins.size(), between);
  CHECK(game.replay && !game.replay->playing, "the replay did not reach its end");
  CHECK(again >= laid * 0.7 && again <= laid * 1.3 + 4, "the replay laid %d pieces of skid marks, the drive %d", again, laid);
  CHECK(between > 60 && static_cast<int>(spins.size()) > between * 0.8, "the wheels step: %zu turns in %d pictures", spins.size(), between);
  if (smoked > 0) CHECK(replaySmoke > 0, "the drive had smoke (%d puffs), its replay none", smoked);
  // a jump on the timeline: what was laid goes
  game.replay->seek(game.replay->start() + 1);
  picture();
  CHECK(game.skidMarks->count() == 0, "%d pieces stay after a jump", game.skidMarks->count());
  game.endReplay();
  CHECK(game.state == "pause", "back in %s", game.state.c_str());

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_replay_fx: ok\n");
  return 0;
}
