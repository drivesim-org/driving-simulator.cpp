// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 14): a scene rendered as a movie without a browser – the game boots on a map, the scene
 * (a scene document: the editor's "Export" of the panel "Scenes and movies") is played with a fixed step, and
 * every picture is written as a PNG file; the ffmpeg line that makes the movie of them is printed.
 *
 *   tools/t.sh fs_movie --scene=FILE|demo --out=DIR [--size=WxH] [--fps=N] [--frames=N] [--seconds=S]
 *                       [--map=DIR] [--query='?start=free&vehicle=car'] [--settle=S]
 *
 *   --scene=demo   a scene made here: a flight round the vehicle, then the camera behind it (--seconds long, 6)
 *   --size, --fps  another size and rate than the scene's own
 *   --frames       at most that many pictures
 *   --settle       seconds of play before the scene begins (the world loads; 5)
 *
 * Every picture is 1 / fps of the scene's and the world's time, whatever the machine: two runs give the same
 * pictures where the world is the same (the traffic is the game's own: `?traffic=0` for exactly equal ones).
 */
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include "game/c26.h"
#include "game/game.h"
#include "game/movie.h"
#include "game/scenerun.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"

using namespace fs;

int main(int argc, char** argv) {
  std::string sceneFile, out, query = "?start=free&vehicle=car", mapDir;
  int W = 0, H = 0, frames = 0;
  double fps = 0, settle = 5, seconds = 6;
  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    const size_t eq = a.find('=');
    const std::string name = a.substr(0, eq), value = eq == std::string::npos ? "" : a.substr(eq + 1);
    if (name == "--scene") sceneFile = value;
    else if (name == "--out") out = value;
    else if (name == "--size") std::sscanf(value.c_str(), "%dx%d", &W, &H);
    else if (name == "--fps") fps = std::atof(value.c_str());
    else if (name == "--frames") frames = std::atoi(value.c_str());
    else if (name == "--seconds") seconds = std::atof(value.c_str());
    else if (name == "--settle") settle = std::atof(value.c_str());
    else if (name == "--map") mapDir = value;
    else if (name == "--query") query = value;
    else {
      std::fprintf(stderr, "fs_movie --scene=FILE|demo --out=DIR [--size=WxH] [--fps=N] [--frames=N] [--seconds=S] [--map=DIR] [--query=?…] [--settle=S]\n");
      return 2;
    }
  }
  if (sceneFile.empty() || out.empty()) {
    std::fprintf(stderr, "fs_movie: --scene=FILE|demo and --out=DIR are needed\n");
    return 2;
  }
  if (mapDir.empty()) {
    const char* env = std::getenv("MAP_DIR");
    mapDir = env ? env : "/home/user/driving-simulator/public/map/";
  }
  if (mapDir.back() != '/') mapDir += '/';
  std::string scene;
  if (sceneFile != "demo") {
    std::ifstream f(sceneFile, std::ios::binary);
    std::stringstream text;
    text << f.rdbuf();
    scene = text.str();
    if (!f || scene.empty()) {
      std::fprintf(stderr, "fs_movie: %s cannot be read\n", sceneFile.c_str());
      return 1;
    }
  }
  const int bootW = W > 0 ? W : 1280, bootH = H > 0 ? H : 720;
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(bootW, bootH, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("fs_movie", bootW, bootH)) {
    std::fprintf(stderr, "fs_movie: no OpenGL ES here\n");
    return 1;
  }
  // (the clock is the tool's: every picture a step, whatever the machine)
  plat::native::manualClock(true, plat::dateMs());
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams(query)));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&](double ms) {
    plat::native::pump();
    plat::native::advance(ms);
    now += ms;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture(1000.0 / 30);
  if (game.state != "drive") {
    std::fprintf(stderr, "fs_movie: the game did not get to a drive (%s)\n", game.state.c_str());
    return 1;
  }
  for (int i = 0; i < settle * 30; i++) picture(1000.0 / 30);
  if (sceneFile == "demo") scene = movieDemoScene(game, seconds, W > 0 ? W : 1280, H > 0 ? H : 720, fps > 0 ? fps : 30);
  MovieJob job;
  job.scene = scene;
  job.width = W;
  job.height = H;
  job.fps = fps;
  job.out = out;
  job.maxFrames = frames;
  bool over = false, ok = false;
  std::string what;
  int total = 0;
  job.progress = [&total](int done, int of) {
    total = of;
    if (done % 30 == 0 || done == of) std::printf("fs_movie: %d of %d pictures\n", done, of);
  };
  job.finished = [&](bool good, const std::string& w) {
    over = true;
    ok = good;
    what = w;
  };
  std::string why;
  if (!game.renderMovie(job, &why)) {
    std::fprintf(stderr, "fs_movie: %s\n", why.c_str());
    return 1;
  }
  const double rate = game.c26->movie.job.fps;
  for (int i = 0; i < 400000 && !over; i++) picture(1000.0 / rate);
  if (!over || !ok) {
    std::fprintf(stderr, "fs_movie: %s\n", over ? what.c_str() : "the scene never ended");
    return 1;
  }
  std::printf("fs_movie: %d pictures in %s\n%s\n", total, out.c_str(), ffmpegLine(out, rate).c_str());
  return 0;
}
