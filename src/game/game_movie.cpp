// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 14: "making movie at specific resolution"): a scene rendered as a movie – game/movie.h.
 *
 * While a movie renders, the frame's time is the movie's: each picture is exactly 1000 / fps milliseconds after
 * the one before (Game::frameStep asks movieFrameTime), the world's clock is its own and goes on by what was
 * simulated, the canvas has the size chosen at a pixel ratio of 1.  After each picture it is kept
 * (movieAfterPicture): a PNG file natively, a frame for the page's encoder in the browser.  With MediaRecorder
 * (no WebCodecs) the time is the real one – the recorder stamps the pictures itself.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#ifndef __EMSCRIPTEN__
#include <filesystem>
#endif

#include "editor/tools/scene.h"
#include "game/c26.h"
#include "game/clock.h"
#include "game/game.h"
#include "game/movie.h"
#include "game/scenerun.h"
#include "i18n/index.h"
#include "platform/glhost.h"
#include "platform/json.h"
#include "platform/movie.h"
#include "platform/plat.h"
#include "platform/pngwrite.h"
#include "sim/vehicle/vehicle.h"
#include "ui/hud.h"

namespace fs {

namespace {

/** the canvas and the clock as they were; the scene ended */
void movieOver(Game& game, bool ok, const std::string& what) {
  Game::C26& lc = *game.c26;
  Game::C26::Movie& m = lc.movie;
  m.on = false;
  // (the size the page gives the canvas again)
  game.app.resize();
  if (lc.sceneClockReal && !gameClock.real()) {
    gameClock.reset();
    game.clockJumped();
  }
  const std::function<void(bool, const std::string&)> finished = m.job.finished;
  game.stopScene();
  if (finished) finished(ok, what);
}

}  // namespace

bool Game::renderMovie(const MovieJob& job, std::string* why) {
  const auto no = [why](const std::string& w) {
    if (why) *why = w;
    return false;
  };
  if (c26 && c26->movie.on) return no("a movie is being rendered already");
  // (the scene's own size and rate, where the job says none)
  Json doc;
  ed::Scene scene;
  std::vector<ed::SavedView> views;
  std::vector<ed::CamPath> paths;
  std::string bad;
  if (!Json::parse(job.scene, doc) || !ed::readSceneDocument(doc, scene, views, paths, &bad)) return no(bad.empty() ? "the scene is not JSON" : bad);
  C26& lc = laneC();
  C26::Movie m;
  m.job = job;
  if (m.job.width <= 0 || m.job.height <= 0) {
    m.job.width = scene.width;
    m.job.height = scene.height;
  }
  if (m.job.fps <= 0) m.job.fps = scene.fps;
  m.job.width = std::clamp(m.job.width - m.job.width % 2, 160, MOVIE_MAX_W);
  m.job.height = std::clamp(m.job.height - m.job.height % 2, 90, MOVIE_MAX_H);
  // (a picture larger than the graphics device draws: it would be drawn smaller, or not at all)
  if (const int most = app.renderer.maxTextureSize(); most > 0 && std::max(m.job.width, m.job.height) > most)
    return no(tr("movie.tooLarge", settings.lang, {{"w", static_cast<double>(m.job.width)}, {"h", static_cast<double>(m.job.height)}, {"max", static_cast<double>(most)}}));
  m.job.fps = std::clamp(m.job.fps, 1.0, 120.0);
  m.total = movieFrames(ed::sceneDuration(scene), m.job.fps);
  if (m.job.maxFrames > 0) m.total = std::min(m.total, m.job.maxFrames);
  if (m.total <= 0) return no("the scene has no length");
  const std::string enc = plat::movie::encoder();
#ifdef __EMSCRIPTEN__
  if (enc.empty()) return no(tr("movie.noEncoder", settings.lang));
  m.how = enc;
#else
  m.how = "png";
  if (!m.job.out.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(m.job.out, ec);
    if (ec) return no("the folder " + m.job.out + " cannot be made");
  }
#endif
  if (!playScene(job.scene, why)) return false;
  m.wasW = app.renderer.bufferWidth();
  m.wasH = app.renderer.bufferHeight();
  m.wasRatio = app.renderer.getPixelRatio();
  app.renderer.setPixelRatio(1);
  app.renderer.setSize(m.job.width, m.job.height);
  app.camera->aspect = static_cast<double>(m.job.width) / m.job.height;
  app.camera->updateProjectionMatrix();
  if (m.how != "png" && !plat::movie::begin(m.job.width, m.job.height, m.job.fps)) {
    app.resize();
    stopScene();
    return no(tr("movie.noEncoder", settings.lang));
  }
  // the world's clock is its own from here: it goes on by what is simulated, not by how long the pictures take
  m.keepsSun = gameClock.real() && settings.daylight != "clock";
  if (gameClock.real()) gameClock.set(gameNow());
  m.clock = last;
  m.worldMs = gameNow();
  m.began = plat::dateMs();
  m.on = true;
  lc.movie = std::move(m);
  sceneBarDraw(*this);
  return true;
}

void Game::cancelMovie() {
  if (!c26 || !c26->movie.on) return;
  plat::movie::cancel();
  movieOver(*this, false, "cancelled");
}

double movieFrameTime(Game& game, double now, bool& skip) {
  Game::C26::Movie& m = game.c26->movie;
  skip = false;
  if (m.how == "recorder") return now;
  // (the encoder has pictures waiting: this picture waits – nothing moves meanwhile)
  if (m.how == "webcodecs" && plat::movie::pending() > 2) {
    skip = true;
    return now;
  }
  m.clock += 1000.0 / m.job.fps;
  return m.clock;
}

void movieAfterPicture(Game& game, double dt) {
  if (!game.c26 || !game.c26->movie.on) return;
  Game::C26& lc = *game.c26;
  Game::C26::Movie& m = lc.movie;
  // (a picture of the movie is one of the scene running: not of a pause in between)
  if (!lc.scene || lc.sceneAt < 0 || !(game.state == "drive" || game.state == "replay")) return;
  // (the page gave the canvas another size meanwhile – a window resized: the movie's again)
  if (game.app.renderer.bufferWidth() != m.job.width || game.app.renderer.bufferHeight() != m.job.height) {
    game.app.renderer.setPixelRatio(1);
    game.app.renderer.setSize(m.job.width, m.job.height);
    game.app.camera->aspect = static_cast<double>(m.job.width) / m.job.height;
    game.app.camera->updateProjectionMatrix();
    return;
  }
  if (m.how == "png") {
    if (!m.job.out.empty()) {
      const std::string file = m.job.out + "/" + movieFrameName(m.frame);
      bool ok = plat::gl::savePng(file, m.job.width, m.job.height);
      if (!ok) {
        // (a build without libpng: the game's own writer)
        std::vector<uint8_t> px(static_cast<size_t>(m.job.width) * static_cast<size_t>(m.job.height) * 4);
        game.app.renderer.readPixels(0, 0, m.job.width, m.job.height, px.data());
        const std::vector<uint8_t> png = encodePng(px.data(), m.job.width, m.job.height, true, 3);
        std::ofstream f(file, std::ios::binary);
        if (f && !png.empty()) {
          f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
          ok = static_cast<bool>(f);
        }
      }
      if (!ok) {
        movieOver(game, false, "the picture " + file + " could not be written");
        return;
      }
      m.written++;
    }
  } else plat::movie::frame(m.frame, m.job.fps);
  m.frame++;
  if (m.job.progress) m.job.progress(m.frame, m.total);
  if (m.frame < m.total) return;
  if (m.how == "png") {
    movieOver(game, true, m.job.out);
    return;
  }
  // the browser: the file is made and handed out; the game says so
  const std::string file = m.job.file;
  Game* g = &game;
  const std::function<void(bool, const std::string&)> finished = m.job.finished;
  m.job.finished = nullptr;
  movieOver(game, true, file);
  plat::movie::end(file, [g, finished, file](bool ok, double bytes) {
    const std::string lang = g->settings.lang;
    g->hud->message(ok ? tr("movie.saved", lang, {{"mb", std::max(0.1, std::round(bytes / 1e5) / 10)}}) : tr("movie.failed", lang));
    if (finished) finished(ok, file);
  });
}

}  // namespace fs

namespace fs {

std::string movieDemoScene(Game& game, double seconds, int width, int height, double fps) {
  // a flight round the player's vehicle (looking at it), then the camera behind it; a title over the first seconds
  const double x = game.mpos[0], y = game.mpos[1], z = game.mpos[2];
  ed::CamPath path;
  path.id = "c-demo";
  path.name = "Demo";
  path.look.k = "car";
  path.ease = "inout";
  const double turn = game.vehicle ? game.vehicle->yaw : 0;
  for (int i = 0; i < 5; i++) {
    const double a = turn + 0.6 + i * 0.75;
    ed::CamKey k;
    k.t = i;
    k.pose.x = x + std::sin(a) * 14;
    k.pose.z = z + std::cos(a) * 14;
    k.pose.y = y + 3.5 + i * 0.8;
    k.pose.yaw = a;
    k.pose.pitch = -0.25;
    k.pose.fov = 55;
    path.keys.push_back(k);
  }
  ed::Scene scene;
  scene.id = "s-demo";
  scene.name = "Demo";
  scene.width = width;
  scene.height = height;
  scene.fps = fps;
  ed::SceneStep fly;
  fly.k = "path";
  fly.ref = path.id;
  fly.d = std::max(0.5, seconds * 0.6);
  ed::SceneStep behind;
  behind.k = "car";
  behind.mode = "chase";
  behind.d = std::max(0.5, seconds - fly.d);
  ed::SceneStep title;
  title.k = "title";
  title.text = "DriveSim";
  title.sub = "Your Streets";
  title.t = 0;
  title.d = std::min(3.0, seconds);
  scene.steps = {fly, behind, title};
  ed::tidyScene(scene);
  return ed::sceneDocument(scene, {}, {path}).stringify();
}

}  // namespace fs
