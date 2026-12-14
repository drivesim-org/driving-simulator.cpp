// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (requests 4 and 14), in the game on the real map:
 *
 *  - a movie: a scene – a flight round the player's vehicle that looks at it, then the camera behind it, a title
 *    over the first second – rendered at 640 × 360 and 30 pictures a second: 30 PNG files of that size, each
 *    exactly one step of the scene's clock on; the pictures differ along the flight; the canvas, the camera and
 *    the world's clock are as before afterwards; rendered a second time, the pictures are the same;
 *  - a scene only played ends by itself and gives the camera back;
 *  - saved views: in the editor a view is saved, its picture taken (the world's picture, without the editor's
 *    screen, as a PNG file named after it); the camera moved elsewhere – the view's picture taken again is the
 *    same picture, a picture from elsewhere is another one.
 *
 * It needs the real map and an OpenGL ES context off screen (as tests/game_test.cpp).  The pictures go into the
 * system's temporary folder and are deleted again.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "editor/tools/scene.h"
#include "editor/tools/signal.h"
#include "game/c26.h"
#include "game/clock.h"
#include "game/game.h"
#include "game/lineride.h"
#include "game/movie.h"
#include "game/scenerun.h"
#include "game/spectate.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "platform/pngwrite.h"
#include "sim/signals.h"
#include "ui/editor/shell.h"
#include "ui/editor/views.h"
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

const int GRID_W = 16, GRID_H = 9;

/** a picture as 16 × 9 mean brightnesses */
std::vector<double> signature(const uint8_t* px, int w, int h, int channels) {
  std::vector<double> sum(GRID_W * GRID_H, 0), n(GRID_W * GRID_H, 0);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * static_cast<size_t>(channels);
      const size_t cell = static_cast<size_t>((y * GRID_H / h) * GRID_W + x * GRID_W / w);
      sum[cell] += (px[i] + px[i + 1] + px[i + 2]) / 3.0;
      n[cell] += 1;
    }
  for (size_t i = 0; i < sum.size(); i++) sum[i] /= std::max(1.0, n[i]);
  return sum;
}

double meanDiff(const std::vector<double>& a, const std::vector<double>& b) {
  if (a.size() != b.size() || a.empty()) return 999;
  double d = 0;
  for (size_t i = 0; i < a.size(); i++) d += std::abs(a[i] - b[i]);
  return d / static_cast<double>(a.size());
}

double worstDiff(const std::vector<double>& a, const std::vector<double>& b) {
  if (a.size() != b.size() || a.empty()) return 999;
  double d = 0;
  for (size_t i = 0; i < a.size(); i++) d = std::max(d, std::abs(a[i] - b[i]));
  return d;
}

}  // namespace

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(800, 450, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("movie_frames_test", 800, 450)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  // (the clock is the test's: every picture a step)
  plat::native::manualClock(true, 1796810400000.0);
  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&traffic=0&quality=medium")));
  game.settings.weather = "off";
  game.settings.editor = true;
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&](double ms = 1000.0 / 30) {
    plat::native::pump();
    plat::native::advance(ms);
    now += ms;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive") return 1;
  for (int i = 0; i < 150; i++) picture();

  const std::filesystem::path tmp = std::filesystem::temp_directory_path() / ("fs-movie-frames-" + std::to_string(static_cast<long long>(plat::dateMs())));
  const int wasW = game.app.renderer.bufferWidth(), wasH = game.app.renderer.bufferHeight();
  const std::string wasView = game.cameraMode;
  const bool wasReal = gameClock.real();

  // ---- the movie, twice
  std::vector<std::vector<std::vector<double>>> runs;
  // (three times: the first flight is the first look at the place – what is built when it is first seen comes into
  //  the picture as it goes; the second and the third see the same world)
  for (int round = 0; round < 3; round++) {
    const std::string out = (tmp / (round == 0 ? "a" : round == 1 ? "b" : "c")).string();
    MovieJob job;
    job.scene = movieDemoScene(game, 1.0, 640, 360, 30);
    job.out = out;
    // (the scene is a little longer – its steps last half a second at least: the first thirty pictures of it)
    job.maxFrames = 30;
    bool over = false, ok = false;
    std::string what;
    int sizesWrong = 0;
    std::vector<std::vector<double>> pictures;
    std::vector<double> clocks;
    job.progress = [&](int done, int total) {
      // (the picture just kept is still the drawing buffer's)
      const int w = game.app.renderer.bufferWidth(), h = game.app.renderer.bufferHeight();
      if (w != 640 || h != 360 || total != 30 || done != static_cast<int>(pictures.size()) + 1) sizesWrong++;
      std::vector<uint8_t> px(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
      game.app.renderer.readPixels(0, 0, w, h, px.data());
      pictures.push_back(signature(px.data(), w, h, 4));
      clocks.push_back(game.c26 && game.c26->scene ? game.c26->scene->t : -1);
    };
    job.finished = [&](bool good, const std::string& w) {
      over = true;
      ok = good;
      what = w;
    };
    std::string why;
    const bool begun = game.renderMovie(job, &why);
    CHECK(begun, "the movie does not begin: %s", why.c_str());
    if (!begun) break;
    CHECK(game.c26->movie.on && game.c26->movie.total == 30 && game.c26->scene && !gameClock.real(), "a movie of %d pictures renders", game.c26->movie.total);
    // (a slow machine, a fast one: the step of the wall clock does not matter – here 70 ms a picture)
    for (int i = 0; i < 400 && !over; i++) picture(70);
    CHECK(over && ok && what == out, "the movie ended: %s", what.c_str());
    CHECK(pictures.size() == 30 && sizesWrong == 0, "%zu pictures of 640 × 360 (%d not)", pictures.size(), sizesWrong);
    // every picture one thirtieth of a second of the scene on
    double worstClock = 0;
    for (size_t i = 0; i < clocks.size(); i++) worstClock = std::max(worstClock, std::abs(clocks[i] - static_cast<double>(i) / 30));
    CHECK(worstClock < 1e-6, "the scene's clock is %.4f s off its fixed step", worstClock);
    // the files
    int files = 0, wrongSize = 0;
    for (int i = 0; i < 30; i++) {
      std::ifstream f(out + "/" + movieFrameName(i), std::ios::binary);
      std::vector<uint8_t> head(33);
      if (!f.read(reinterpret_cast<char*>(head.data()), 33)) continue;
      files++;
      int w = 0, h = 0;
      if (!pngSize(head, w, h) || w != 640 || h != 360) wrongSize++;
    }
    CHECK(files == 30 && wrongSize == 0 && !std::filesystem::exists(out + "/" + movieFrameName(30)), "%d PNG files (%d of another size)", files, wrongSize);
    // afterwards: the canvas, the camera, the clock as before; no scene
    for (int i = 0; i < 5; i++) picture();
    CHECK(game.app.renderer.bufferWidth() == wasW && game.app.renderer.bufferHeight() == wasH, "the canvas is %d × %d afterwards (was %d × %d)", game.app.renderer.bufferWidth(), game.app.renderer.bufferHeight(), wasW, wasH);
    CHECK(game.state == "drive" && !game.c26->scene && !game.c26->movie.on && game.cameraMode == wasView && gameClock.real() == wasReal, "the game is as before (%s, camera %s)", game.state.c_str(), game.cameraMode.c_str());
    // the flight shows: the pictures differ along it, and are pictures of the world (not one colour)
    if (pictures.size() == 30) {
      const double along = meanDiff(pictures[0], pictures[17]);
      double low = 255, high = 0;
      for (const double v : pictures[10]) low = std::min(low, v), high = std::max(high, v);
      std::printf("round %d: the first and the eighteenth picture differ by %.1f; picture 11 spans %.0f … %.0f\n", round, along, low, high);
      CHECK(along > 1.5, "the camera does not fly: the pictures differ by %.2f only", along);
      CHECK(high - low > 20, "the pictures show nothing (%.0f … %.0f)", low, high);
    }
    runs.push_back(std::move(pictures));
  }
  if (runs.size() == 3 && runs[1].size() == 30 && runs[2].size() == 30) {
    double mean = 0, worst = 0;
    size_t at = 0;
    for (size_t i = 0; i < 30; i++) {
      if (meanDiff(runs[1][i], runs[2][i]) > mean) at = i;
      mean = std::max(mean, meanDiff(runs[1][i], runs[2][i]));
      worst = std::max(worst, worstDiff(runs[1][i], runs[2][i]));
    }
    std::printf("rendered again: the pictures differ by at most %.2f on average (picture %zu), %.2f in a field; the first flight from the second by %.2f at most\n", mean, at + 1, worst,
                [&] {
                  double m = 0;
                  for (size_t i = 0; i < 30 && runs[0].size() == 30; i++) m = std::max(m, meanDiff(runs[0][i], runs[1][i]));
                  return m;
                }());
    CHECK(mean < 1.5 && worst < 10, "the same scene rendered twice gives other pictures (%.2f on average in picture %zu, %.2f in a field)", mean, at + 1, worst);
  } else CHECK(false, "the movie was not rendered three times (%zu)", runs.size());
  // ---- the same movie drawn in parts: 3 × 2 windows of 214 × 180 (the last of a row reaches 2 pixels beyond the
  //      picture) put together are the picture drawn at once
  if (runs.size() == 3 && runs[2].size() == 30) {
    const MovieParts parts = movieParts(640, 360, 256);
    CHECK(parts.nx == 3 && parts.ny == 2 && parts.tw == 214 && parts.th == 180 && movieParts(3840, 2160, 4096).nx * movieParts(3840, 2160, 4096).ny == 1 && movieParts(7680, 4320, 4096).nx == 2 &&
              movieParts(7680, 4320, 4096).ny == 2 && movieParts(7680, 4320, 4096).tw == 3840,
          "the parts of a picture: %d × %d of %d × %d", parts.nx, parts.ny, parts.tw, parts.th);
    const std::string out = (tmp / "parts").string();
    MovieJob job;
    job.scene = movieDemoScene(game, 1.0, 640, 360, 30);
    job.out = out;
    job.maxFrames = 30;
    job.tile = 256;
    bool over = false, ok = false;
    int canvasWrong = 0;
    job.progress = [&](int, int) {
      if (game.app.renderer.bufferWidth() != 214 || game.app.renderer.bufferHeight() != 180 || game.app.camera->view.enabled) canvasWrong++;
    };
    job.finished = [&](bool good, const std::string&) {
      over = true;
      ok = good;
    };
    std::string why;
    CHECK(game.renderMovie(job, &why), "the movie in parts does not begin: %s", why.c_str());
    for (int i = 0; i < 400 && !over; i++) picture(70);
    CHECK(over && ok && canvasWrong == 0, "the movie in parts ended (the canvas not a part's in %d pictures)", canvasWrong);
    double mean = 0, worst = 0;
    int read = 0;
    for (int i = 0; i < 30; i++) {
      std::ifstream f(out + "/" + movieFrameName(i), std::ios::binary);
      const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      int w = 0, h = 0;
      std::vector<uint8_t> rgb;
      if (!decodeOwnPng(bytes, w, h, rgb) || w != 640 || h != 360) continue;
      read++;
      // (the pictures drawn at once were read from the bottom row up)
      std::vector<uint8_t> up(rgb.size());
      for (int y = 0; y < h; y++) std::copy_n(&rgb[static_cast<size_t>(y) * 640 * 3], 640 * 3, &up[static_cast<size_t>(h - 1 - y) * 640 * 3]);
      const std::vector<double> sig = signature(up.data(), w, h, 3);
      mean = std::max(mean, meanDiff(sig, runs[2][static_cast<size_t>(i)]));
      worst = std::max(worst, worstDiff(sig, runs[2][static_cast<size_t>(i)]));
    }
    std::printf("in parts: %d pictures of 640 × 360; from the pictures drawn at once %.2f on average at most, %.2f in a field\n", read, mean, worst);
    CHECK(read == 30 && mean < 2.0 && worst < 12, "the picture put together of parts is not the picture drawn at once (%d read; %.2f on average, %.2f in a field)", read, mean, worst);
    for (int i = 0; i < 5; i++) picture();
    CHECK(game.app.renderer.bufferWidth() == wasW && game.app.renderer.bufferHeight() == wasH && !game.app.camera->view.enabled && game.c26->movie.whole.empty(), "the canvas is not as before after the movie in parts");
  }
  std::error_code ec;
  std::filesystem::remove_all(tmp, ec);

  // ---- a scene only played: it ends by itself
  {
    std::string why;
    CHECK(game.playScene(movieDemoScene(game, 1.0), &why), "the scene does not play: %s", why.c_str());
    bool dev = false;
    int frames = 0;
    for (; frames < 200 && game.c26->scene; frames++) {
      picture();
      dev = dev || game.cameraMode == "dev";
    }
    CHECK(!game.c26->scene && frames >= 28 && frames <= 40 && dev && game.cameraMode == wasView && game.state == "drive", "played for %d pictures; the camera afterwards: %s", frames, game.cameraMode.c_str());
  }

  // ---- a saved view's picture, twice
  {
    plat::native::savedFiles.clear();
    game.enterEditor(game.mpos[0], game.mpos[1], game.mpos[2]);
    CHECK(game.state == "edit" && game.editorShell && game.c26->views, "the editor does not open (%s)", game.state.c_str());
    if (game.state == "edit" && game.c26->views) {
      for (int i = 0; i < 30; i++) picture();
      ed::ViewsUi& views = *game.c26->views;
      const std::string id = views.saveNew("Progress");
      CHECK(!id.empty(), "the view is not saved");
      const auto shoot = [&](const std::string& which) {
        CHECK(views.picture(which), "a picture is being made already");
        for (int i = 0; i < 3000 && views.busy; i++) picture();
        CHECK(!views.busy, "the picture was never made");
      };
      shoot(id);
      // elsewhere: turned away and moved
      game.editorShell->view.drag(0.3, -0.05, 1.7);
      game.editorShell->view.pan(0.3, 0.3);
      for (int i = 0; i < 20; i++) picture();
      shoot("");
      shoot(id);
      CHECK(plat::native::savedFiles.size() == 3 && plat::native::savedFiles[0].name == "view-Progress.png" && plat::native::savedFiles[2].name == "view-Progress.png" && plat::native::savedFiles[0].mime == "image/png",
            "%zu files (%s)", plat::native::savedFiles.size(), plat::native::savedFiles.empty() ? "" : plat::native::savedFiles[0].name.c_str());
      if (plat::native::savedFiles.size() == 3) {
        std::vector<std::vector<double>> sig;
        for (const plat::native::SavedFile& f : plat::native::savedFiles) {
          int w = 0, h = 0;
          std::vector<uint8_t> rgb;
          const bool read = decodeOwnPng(f.bytes, w, h, rgb);
          CHECK(read && w == wasW && h == wasH, "%s: a picture of %d × %d (the canvas: %d × %d)", f.name.c_str(), w, h, wasW, wasH);
          sig.push_back(read ? signature(rgb.data(), w, h, 3) : std::vector<double>());
        }
        const double same = meanDiff(sig[0], sig[2]), other = meanDiff(sig[0], sig[1]);
        std::printf("the view's picture twice: %.2f apart; from elsewhere: %.2f apart\n", same, other);
        CHECK(same < 1.0, "the same view gives another picture (%.2f apart)", same);
        CHECK(other > same + 1.5, "a picture from elsewhere is the same picture (%.2f apart)", other);
      }
      game.leaveEditor("");
      CHECK(game.state == "drive", "back in %s", game.state.c_str());
    }
  }

  // ---- the brief's movie: ten seconds at 1920 × 1080, 24 pictures a second – a flight, then a ride on a bus (a tram
  //      where the map's buses have no timetable), a title over the first seconds – written as PNG files
  {
    TransitSource* src = game.transitData();
    for (int i = 0; i < 30 * 120 && !(src && src->timetable()); i++) {
      picture();
      src = game.transitData();
    }
    const Timetable* tt = src ? src->timetable() : nullptr;
    CHECK(tt != nullptr, "this map has no timetables");
    std::string rideRef;
    if (src && tt)
      for (const char* want : {"bus", "tram"}) {
        for (const LineListEntry& e : lineList(*src, [](const TransitKind&, int, const std::string&, const std::string& own) { return own; }))
          if (e.kind == want && !e.ref.empty() && !ridePatterns(*tt, e.kind, e.variants).empty()) {
            rideRef = e.kind + ":" + e.ref;
            break;
          }
        if (!rideRef.empty()) break;
      }
    CHECK(!rideRef.empty(), "no line to ride in the movie");
    if (!rideRef.empty()) {
      std::printf("the movie of 10 s at 1920 × 1080: a flight, then a ride on %s\n", rideRef.c_str());
      const double x = game.mpos[0], y = game.mpos[1], z = game.mpos[2];
      ed::CamPath path;
      path.id = "c-hd";
      path.name = "Flight";
      path.look.k = "car";
      for (int i = 0; i < 5; i++) {
        const double a = 0.6 + i * 0.75;
        ed::CamKey k;
        k.t = i;
        k.pose.x = x + std::sin(a) * 16;
        k.pose.z = z + std::cos(a) * 16;
        k.pose.y = y + 4 + i * 1.5;
        k.pose.yaw = a;
        k.pose.pitch = -0.25;
        k.pose.fov = 55;
        path.keys.push_back(k);
      }
      ed::Scene scene;
      scene.id = "s-hd";
      scene.name = "HD";
      scene.width = 1920;
      scene.height = 1080;
      scene.fps = 24;
      ed::SceneStep fly;
      fly.k = "path";
      fly.ref = path.id;
      fly.d = 5;
      ed::SceneStep ride;
      ride.k = "ride";
      ride.ref = rideRef;
      ride.mode = "chase";
      ride.d = 5;
      ed::SceneStep title;
      title.k = "title";
      title.text = "DriveSim";
      title.sub = rideRef;
      title.t = 0;
      title.d = 3;
      scene.steps = {fly, ride, title};
      // … and the traffic light nearest the vehicle goes on to its next phase after a second
      int light = -1;
      double lightD = 2500;
      if (game.app.world)
        for (const Node* n : game.app.world->nodes)
          if (n && n->sc >= 0 && game.app.world->signals[n->sc] && std::hypot(n->x - x, n->z - z) < lightD && game.signals && std::isfinite(game.signals->cycleTime(n->sc))) {
            lightD = std::hypot(n->x - x, n->z - z);
            light = n->sc;
            ed::SceneStep st;
            st.k = "signal";
            st.t = 1;
            st.x = n->x;
            st.z = n->z;
            if (scene.steps.size() == 4) scene.steps.back() = st;
            else scene.steps.push_back(st);
          }
      std::printf("the light put forward: controller %d, %.0f m from the vehicle\n", light, lightD);
      ed::tidyScene(scene);
      const std::string out = (tmp / "hd").string();
      MovieJob job;
      job.scene = ed::sceneDocument(scene, {}, {path}).stringify();
      job.out = out;
      bool over = false, ok = false;
      int done = 0, sizesWrong = 0, riding = 0, rideFrames = 0, nearIt = 0;
      std::vector<double> clocks;
      std::vector<std::vector<double>> sig;
      double lightWas = NAN, lightJump = 0, lightCycle = 0;
      if (light >= 0 && game.app.world)
        if (const SignalControllerJson* c = game.app.world->signals[light])
          for (const SignalPhaseJson& p : c->phases) lightCycle += p.d;
      job.progress = [&](int n, int total) {
        const int w = game.app.renderer.bufferWidth(), h = game.app.renderer.bufferHeight();
        if (w != 1920 || h != 1080 || total != 240 || n != done + 1) sizesWrong++;
        done = n;
        const double t = game.c26 && game.c26->scene ? game.c26->scene->t : -1;
        clocks.push_back(t);
        if (light >= 0 && game.signals) {
          // (how far the light's programme went in this picture beyond the picture's own time: a phase put forward)
          const double c = game.signals->cycleTime(light);
          if (std::isfinite(c) && std::isfinite(lightWas) && lightCycle > 0) lightJump = std::max(lightJump, std::fmod(c - lightWas + 2 * lightCycle, lightCycle) - 1.0 / 24);
          lightWas = c;
        }
        if (t >= 5.2) {
          rideFrames++;
          if (game.c26->ride && game.watcher) {
            riding++;
            const Vector3& cam = game.app.camera->position;
            if (std::hypot(cam.x - game.watcher->at.x, cam.z - game.watcher->at.z) < 40) nearIt++;
          }
        }
        if (n == 60 || n == 120 || n == 200 || n == 239) {
          std::vector<uint8_t> px(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
          game.app.renderer.readPixels(0, 0, w, h, px.data());
          sig.push_back(signature(px.data(), w, h, 4));
        }
      };
      job.finished = [&](bool good, const std::string&) {
        over = true;
        ok = good;
      };
      std::string why;
      const bool begun = game.renderMovie(job, &why);
      CHECK(begun, "the HD movie does not begin: %s", why.c_str());
      for (int i = 0; begun && i < 2000 && !over; i++) picture(70);
      CHECK(over && ok && done == 240 && sizesWrong == 0, "the HD movie: %d pictures of 240 (%d of another size), %s", done, sizesWrong, ok ? "ended" : "not ended");
      double worstClock = 0;
      for (size_t i = 0; i < clocks.size(); i++) worstClock = std::max(worstClock, std::abs(clocks[i] - static_cast<double>(i) / 24));
      CHECK(worstClock < 1e-6, "the HD movie's clock is %.4f s off its fixed step", worstClock);
      std::printf("the ride: in %d of %d pictures of its half, the camera near its vehicle in %d\n", riding, rideFrames, nearIt);
      if (light >= 0) {
        std::printf("the light's programme jumped by %.1f s at most in one picture\n", lightJump);
        CHECK(lightJump > 1.0, "the scene's step \"next phase\" did not put the light forward (%.2f s)", lightJump);
      } else std::printf("no traffic light within 2.5 km: the step \"next phase\" not checked\n");
      CHECK(rideFrames > 100 && riding * 10 >= rideFrames * 9 && nearIt * 10 >= riding * 8, "the ride in the movie: %d of %d pictures, near its vehicle in %d", riding, rideFrames, nearIt);
      for (const std::vector<double>& g : sig) {
        double low = 255, high = 0;
        for (const double v : g) low = std::min(low, v), high = std::max(high, v);
        CHECK(high - low > 15, "a picture of the HD movie shows nothing (%.0f … %.0f)", low, high);
      }
      int files = 0, wrongSize = 0;
      for (int i = 0; i < 240; i++) {
        std::ifstream f(out + "/" + movieFrameName(i), std::ios::binary);
        std::vector<uint8_t> head(33);
        if (!f.read(reinterpret_cast<char*>(head.data()), 33)) continue;
        files++;
        int w = 0, h = 0;
        if (!pngSize(head, w, h) || w != 1920 || h != 1080) wrongSize++;
      }
      CHECK(files == 240 && wrongSize == 0, "%d PNG files of the HD movie (%d of another size)", files, wrongSize);
      for (int i = 0; i < 5; i++) picture();
      CHECK(game.state == "drive" && !game.c26->scene && !game.c26->ride && !game.watcher && gameClock.real() == wasReal && game.app.renderer.bufferWidth() == wasW, "the game is as before the HD movie (%s)", game.state.c_str());
      std::error_code gone;
      std::filesystem::remove_all(out, gone);
    }
  }

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("movie_frames: ok\n");
  return 0;
}
