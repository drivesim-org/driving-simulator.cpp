// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A picture of the game without a browser: boots it on the original's map with the given
 * query (as the browser's address), lets it run some seconds of play and writes a PNG.
 *
 *   tools/t.sh game_shot out.png '?start=free&vehicle=car&at=X,Z,YAW&cam=X,Y,Z,YAW,PITCH' [seconds] [WxH] [--people [DX DZ]]
 *
 * --people: at the end the camera is put above the busiest spot of people on foot, DX, DZ metres off (default −10, 10).
 *
 * Prints the people on foot around the camera (where they are, what they do) once it is written.
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "game/clock.h"
#include "game/game.h"
#include "render/transit.h"
#include "input/input.h"
#include "render/props.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "sim/pedestrians.h"
#include "sim/traffic.h"

using namespace fs;

int main(int argc, char** argv) {
  const std::string out = argc > 1 ? argv[1] : "shot.png";
  const std::string query = argc > 2 ? argv[2] : "?start=free&vehicle=car";
  const double seconds = argc > 3 ? std::atof(argv[3]) : 20;
  int W = 1280, H = 720;
  if (argc > 4) std::sscanf(argv[4], "%dx%d", &W, &H);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(W, H, 1);
  plat::native::setLanguages({"de"});
  if (!plat::gl::createContext("game_shot", W, H)) {
    std::fprintf(stderr, "no OpenGL ES here\n");
    return 1;
  }
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams(query)));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 30;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  std::printf("state %s\n", game.state.c_str());
  // (2.2.3: FS_SHOT_HOUR=23 – the world at that hour (UTC) of 1 Dec 2026, the daylight by the clock;
  //  FS_SHOT_WEATHER=rain – that weather; FS_SHOT_LIGHTS=1/2 – dipped/main beam on)
  // (FS_SHOT_QUALITY=high|ultra: that graphics preset – the hand-made landmarks and the Blender models come with High)
  if (const char* q = std::getenv("FS_SHOT_QUALITY")) {
    game.settings.quality = q;
    game.settings.experimentalModels = true;
    game.settings.experimentalModelsSet = true;
    game.applySettings();
  }
  if (const char* h = std::getenv("FS_SHOT_HOUR")) {
    game.settings.daylight = "clock";
    gameClock.set(1796083200000.0 + std::atof(h) * 3600000.0);
    game.clockJumped();
  }
  if (const char* w = std::getenv("FS_SHOT_WEATHER")) {
    game.settings.weather = w;
    game.applySettings();
  }
  if (const char* l = std::getenv("FS_SHOT_LIGHTS")) {
    game.input->c.lowBeam = std::atoi(l) >= 1;
    game.input->c.highBeam = std::atoi(l) >= 2;
  }
  for (int i = 0; i < seconds * 30; i++) picture();
  // (--people: the camera over the busiest spot of people walking, looking down at them from 14 m off and 9 m up)
  if (argc > 5 && std::string(argv[5]) == "--people" && game.traffic && game.traffic->crowd) {
    const std::vector<Walker*> all = game.traffic->crowd->people();
    const Walker* best = nullptr;
    int most = 0;
    for (const Walker* a : all) {
      int n = 0;
      for (const Walker* b : all)
        if (std::hypot(a->x - b->x, a->z - b->z) < 15) n++;
      if (n > most) {
        most = n;
        best = a;
      }
    }
    if (best) {
      const double ox = argc > 6 ? std::atof(argv[6]) : -10, oz = argc > 7 ? std::atof(argv[7]) : 10;
      game.cameraMode = "dev";
      game.free.pos.set(best->x + ox, best->y + 9, best->z + oz);
      game.free.yaw = std::atan2(ox, oz);
      game.free.pitch = -std::atan2(9.0, std::hypot(ox, oz));
      std::printf("looking at %d people round %.1f, %.1f\n", most, best->x, best->z);
      for (int i = 0; i < 4; i++) picture();
    }
  }
  // (FS_SHOT_BOARD=1: the camera before the departure display nearest the player's vehicle, 7 m off)
  if (std::getenv("FS_SHOT_BOARD") && game.transit) {
    if (const auto b = game.transit->boardNear(game.mpos[0], game.mpos[2], 200)) {
      const double a = std::getenv("FS_SHOT_BOARD_YAW") ? std::atof(std::getenv("FS_SHOT_BOARD_YAW")) * 3.14159265 / 180 : 0;
      game.cameraMode = "dev";
      game.free.pos.set((*b)[0] + std::sin(a) * 7, game.mpos[1] + 3.2, (*b)[1] + std::cos(a) * 7);
      game.free.yaw = std::atan2(std::sin(a), std::cos(a));
      game.free.pitch = 0;
      std::printf("a board at %.1f, %.1f\n", (*b)[0], (*b)[1]);
      for (int i = 0; i < 6; i++) picture();
    } else std::printf("no board near\n");
  }
  // (FS_SHOT_LAMPS=1: the street lamps loaded nearest the camera – a place to look at them at night)
  if (std::getenv("FS_SHOT_LAMPS")) {
    const Vector3& c = game.app.camera->position;
    for (const Vector3& h : game.props->lampsNear(c.x, c.z, 8, 3000)) std::printf("  lamp head at %.1f, %.1f, %.1f\n", h.x, h.y, h.z);
  }
  std::printf("%s: %s\n", out.c_str(), plat::gl::savePng(out, game.app.renderer.bufferWidth(), game.app.renderer.bufferHeight()) ? "written" : "NOT written");
  if (game.traffic && game.traffic->crowd) {
    const Vector3& c = game.app.camera->position;
    for (const Walker* w : game.traffic->crowd->near(c.x, c.z, 60))
      std::printf("  %d %s at %.1f, %.1f\n", w->id, w->state.c_str(), w->x, w->z);
  }
  return 0;
}
