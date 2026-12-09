// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane perf): the fixed benchmark scene of docs/PERF-RESEARCH.md §5 – and the proof that what is said to change
 * no pixel changes none.
 *
 * The scene: the real map, the game's first start place, "No mercy" graphics, traffic at its fullest, the fair
 * afternoon (weather off, summer), 1280×720.  The world is let run until the tiles are loaded and the traffic is
 * there, then it is held still (each frame has the same moment: dt 0) and drawn again and again – from behind the
 * car ("street"), from the driver's seat with both outside mirrors drawn ("cockpit") and from 60 m above ("above").
 *
 * For each view:
 *  - the pictures: one setting changed at a time against the 2.6.0 way, read back whole and compared pixel by
 *    pixel – the traffic cars merged by material and the opaque draws front to back must give the same picture
 *    (no pixel different); the grass's reach changes the far grass, which is counted and saved for the eye;
 *  - the numbers: the 2.6.0 way ("before") and all of this lane's changes ("after"), in rounds that take turns
 *    (before, after, before, after …, so that a slower moment of the machine falls on both), each round a number of
 *    frames timed up to the picture being finished (a pixel read back); printed as `BENCH …` lines: the median
 *    frame time, the spread of the rounds' medians, draw calls and triangles per pass (the screen's draws, the
 *    shadow map, the mirrors).
 * FS_BENCH_ROUNDS / FS_BENCH_FRAMES: how many rounds and frames a round (default 4 × 10).
 *
 * Pictures go into `out/` (CI's artifact `realmap-logs-N`).  Without the map or OpenGL ES the test is skipped.
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "core/random.h"
#include "engine/renderer.h"
#include "game/game.h"
#include "game/settings.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/actors.h"
#include "render/grass.h"
#include "render/tiles.h"
#include "render/vehicleparts.h"
#include "sim/traffic.h"
#include "sim/vehicle/vehicle.h"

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

constexpr int W = 1280, H = 720;

double ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

/** what this lane changes, each on its own */
struct Config {
  bool merge = false;
  bool frontToBack = false;
  double grassReach = 0;
};
const Config BEFORE{};
const Config AFTER{.merge = true, .frontToBack = true, .grassReach = 150};

struct Bench {
  Game& game;
  double now;
  Config cur = AFTER;   // (the game's own settings)

  /** one picture of the same moment */
  void still() {
    plat::native::pump();
    game.frame(now);
  }
  void apply(const Config& c) {
    game.app.renderer.opaqueFrontToBack = c.frontToBack;
    if (c.merge != cur.merge) {
      mergeTrafficCars = c.merge;
      game.actors->forgetCars();
    }
    if (c.grassReach != cur.grassReach && game.grass) {
      game.grass->reach = c.grassReach;
      for (auto& [key, tile] : game.app.tiles->tiles) {
        game.grass->remove(key);
        game.grass->add(*tile);
      }
    }
    cur = c;
    // (the cars made anew, the grass counted, everything uploaded)
    for (int i = 0; i < 3; i++) still();
  }
  std::vector<uint8_t> picture() {
    std::vector<uint8_t> px(static_cast<size_t>(W) * H * 4);
    game.app.renderer.readPixels(0, 0, W, H, px.data());
    return px;
  }
  /** how many pixels differ, and by how much at most (0…255) */
  std::pair<long, int> compare(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    long n = 0;
    int most = 0;
    for (size_t i = 0; i + 3 < a.size(); i += 4) {
      int d = 0;
      for (size_t k = 0; k < 3; k++) d = std::max(d, std::abs(static_cast<int>(a[i + k]) - static_cast<int>(b[i + k])));
      if (d > 0) n++;
      most = std::max(most, d);
    }
    return {n, most};
  }
  void save(const std::string& name) {
    if (std::filesystem::is_directory("out")) plat::gl::savePng("out/perf_bench_realmap_test-" + name + ".png", W, H);
  }
  /** the meshes of the traffic's cars, and how many cars */
  std::pair<int, int> trafficMeshes() {
    int meshes = 0, cars = 0;
    for (const ObjectPtr& c : game.actors->group->children) {
      if (c->type != ObjectType::Group) continue;
      cars++;
      c->traverse([&](Object3D& o) {
        if (o.visible && (o.type == ObjectType::Mesh || o.type == ObjectType::InstancedMesh)) meshes++;
      });
    }
    return {meshes, cars};
  }
};

struct Round {
  std::vector<double> times;
  Renderer::Info info;
};

double median(std::vector<double> v) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  return v.size() % 2 ? v[v.size() / 2] : (v[v.size() / 2 - 1] + v[v.size() / 2]) / 2;
}

double pct(std::vector<double> v, double p) {
  if (v.empty()) return 0;
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))];
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(W, H, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("perf_bench_realmap_test", W, H)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  std::printf("driver: %s\n", plat::gl::rendererName().c_str());
  const int rounds = std::getenv("FS_BENCH_ROUNDS") ? std::max(1, std::atoi(std::getenv("FS_BENCH_ROUNDS"))) : 4;
  const int perRound = std::getenv("FS_BENCH_FRAMES") ? std::max(1, std::atoi(std::getenv("FS_BENCH_FRAMES"))) : 10;
  {
    // the fair afternoon of summer, no weather (no Open-Meteo asked), the traffic at its fullest
    Settings s = loadSettings();
    s.weather = "off";
    s.season = "summer";
    s.daylight = "day";
    s.music = "off";
    saveSettings(s);
  }
  rndSeed(26);

  const dom::El canvas = dom::el("canvas");
  const dom::El ui = dom::el("div");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, W, H});
  dom::native::setRect(ui, {0, 0, W, H});
  Game game(canvas, ui);
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&quality=nomercy&traffic=1&mirrors=full&view=chase")));
  game.looping = false;
  game.settings.weather = "off";
  double now = plat::nowMs();
  const auto run = [&](int frames) {
    for (int i = 0; i < frames; i++) {
      plat::native::pump();
      now += 1000.0 / 60;
      game.frame(now);
    }
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) run(1);
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive") return 1;
  const double t0 = ms();
  for (int i = 0; i < 1500 && !game.app.tiles->settled(); i++) run(1);
  // (the traffic comes in around the car)
  run(300);
  std::printf("loaded: %zu tiles, %zu traffic cars, %.0f s\n", game.app.tiles->tiles.size(), game.traffic ? game.traffic->cars.size() : 0, (ms() - t0) / 1000);
  CHECK(game.traffic && game.traffic->cars.size() >= 5, "there is traffic (%zu cars)", game.traffic ? game.traffic->cars.size() : 0);

  Bench b{game, now};
  const auto views = std::vector<std::pair<std::string, std::function<void()>>>{
      {"street", [&] { game.cameraMode = "chase"; }},
      {"cockpit", [&] { game.cameraMode = "cockpit"; }},
      {"above",
       [&] {
         const double yaw = game.vehicle ? game.vehicle->yaw : 0;
         // (60 m over the car, looking the way it faces, a little down: many tiles, their buildings far off)
         game.devView(game.mpos[0], 60, game.mpos[2], 180 - yaw * 180 / M_PI, -18);
       }},
  };
  for (const auto& [name, enter] : views) {
    enter();
    b.apply(BEFORE);
    for (int i = 0; i < 5; i++) b.still();
    std::printf("\n== %s ==\n", name.c_str());

    // --- the pictures: each change on its own against the 2.6.0 way ---
    const std::vector<uint8_t> before = b.picture();
    b.save(name + "-before");
    b.still();
    const auto [same, sameMost] = b.compare(before, b.picture());
    std::printf("the same picture drawn again: %ld pixels differ (most %d)\n", same, sameMost);
    CHECK(same == 0, "%s: a still moment draws the same picture twice (%ld pixels differ)", name.c_str(), same);

    const auto [carsBefore, nCars] = b.trafficMeshes();
    b.apply({.merge = true});
    const auto [carsAfter, nCars2] = b.trafficMeshes();
    const auto [merged, mergedMost] = b.compare(before, b.picture());
    std::printf("traffic cars merged by material: %d cars, their meshes %d -> %d; %ld pixels differ (most %d)\n", nCars, carsBefore, carsAfter, merged, mergedMost);
    CHECK(merged == 0, "%s: the merged cars draw the same picture (%ld pixels differ, most by %d)", name.c_str(), merged, mergedMost);
    CHECK(nCars == 0 || carsAfter < carsBefore, "%s: fewer meshes (%d -> %d)", name.c_str(), carsBefore, carsAfter);
    if (merged) b.save(name + "-merged");

    b.apply({.frontToBack = true});
    const auto [f2b, f2bMost] = b.compare(before, b.picture());
    std::printf("opaque front to back: %ld pixels differ (most %d)\n", f2b, f2bMost);
    // (the research's word for it: "no visual change" – surfaces that lie exactly in one another may swap which is
    //  drawn last: a few pixels by a step or two of 255 at most; the cars' merging above must change none)
    CHECK(f2b <= W * H / 10000 && f2bMost <= 3, "%s: front to back draws the same picture (%ld pixels differ, most by %d)", name.c_str(), f2b, f2bMost);
    if (f2b) b.save(name + "-front-to-back");

    b.apply({.grassReach = 150});
    const auto [grass, grassMost] = b.compare(before, b.picture());
    std::printf("grass to 150 m: %ld pixels differ (%.2f %% of the picture, most %d)\n", grass, 100.0 * static_cast<double>(grass) / (W * H), grassMost);
    b.save(name + "-grass150");
    b.apply(AFTER);
    b.save(name + "-after");

    // --- the numbers: before and after, taking turns ---
    std::vector<Round> got[2];
    for (int r = 0; r < rounds; r++)
      for (int k = 0; k < 2; k++) {
        b.apply(k == 0 ? BEFORE : AFTER);
        Round rd;
        for (int i = 0; i < perRound; i++) {
          const double a = ms();
          b.still();
          uint8_t px[4];
          game.app.renderer.readPixels(0, 0, 1, 1, px);   // (the picture finished: the time is the frame's, not the queue's)
          rd.times.push_back(ms() - a);
        }
        rd.info = game.app.renderer.info;
        got[k].push_back(rd);
      }
    double med[2] = {0, 0};
    for (int k = 0; k < 2; k++) {
      std::vector<double> all, meds;
      for (const Round& rd : got[k]) {
        all.insert(all.end(), rd.times.begin(), rd.times.end());
        meds.push_back(median(rd.times));
      }
      med[k] = median(all);
      const Renderer::Info& i = got[k].back().info;
      std::printf("BENCH view=%s %s frame_ms=%.1f p90=%.1f rounds=%.1f..%.1f calls=%d tris=%d main=%d/%d shadow=%d/%d offscreen=%d/%d\n", name.c_str(), k == 0 ? "before" : "after",
                  med[k], pct(all, 0.9), *std::min_element(meds.begin(), meds.end()), *std::max_element(meds.begin(), meds.end()), i.frameCalls(), i.frameTriangles(), i.main.calls,
                  i.main.triangles, i.shadow.calls, i.shadow.triangles, i.offscreen.calls, i.offscreen.triangles);
    }
    std::printf("BENCH view=%s change=%+.1f%%\n", name.c_str(), med[0] > 0 ? 100 * (med[1] - med[0]) / med[0] : 0.0);
    CHECK(got[1].back().info.frameCalls() <= got[0].back().info.frameCalls(), "%s: no more draw calls after than before", name.c_str());
    // (the counters: the passes add up to the whole)
    const Renderer::Info& i = got[1].back().info;
    CHECK(i.main.calls + i.shadow.calls == i.calls && i.main.triangles + i.shadow.triangles == i.triangles, "%s: the screen's passes add up (%d + %d = %d)", name.c_str(), i.main.calls, i.shadow.calls,
          i.calls);
    if (name == "cockpit") CHECK(i.offscreen.calls > 0, "cockpit: the mirrors' draws are counted (%d)", i.offscreen.calls);
  }
  if (failures) {
    std::printf("perf_bench_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("perf_bench_realmap_test: ok");
  return 0;
}
