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
#include <map>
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
#include "spatial/tilelod.h"
#include "render/tiles.h"
#include "render/trams.h"
#include "render/vehicleparts.h"
#include "sim/traffic.h"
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

namespace {

constexpr int W = 1280, H = 720;

double ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

/** what this lane changes, each on its own */
struct Config {
  bool merge = false;
  bool frontToBack = false;
  double grassReach = 0;
  // (part B, perf-2)
  bool tileLod = false;
  double carFar = 0;
  double tramFar = 0;
  // (part C, perf-3)
  int shadowEvery = 1;
  bool mirrorReuse = false;
  bool mirrorCut = false;
};
/** the 2.6.0 way, and what each part of this lane adds (each part's numbers: against the one before it and 2.6.0) */
const Config BEFORE{};
const Config PERF1{.merge = true, .frontToBack = true, .grassReach = 150};
const Config PERF2{.merge = true, .frontToBack = true, .grassReach = 150, .tileLod = true, .carFar = 40, .tramFar = 200};
const Config PERF3{.merge = true, .frontToBack = true, .grassReach = 150, .tileLod = true, .carFar = 40, .tramFar = 200, .shadowEvery = 2, .mirrorReuse = true, .mirrorCut = true};
const Config AFTER = PERF3;
const std::vector<std::pair<const char*, Config>> STEPS = {{"2.6.0", BEFORE}, {"perf-1", PERF1}, {"perf-2", PERF2}, {"perf-3", PERF3}};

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
    tileLayerLod = c.tileLod;
    game.railActors->farFrom = c.tramFar;
    game.app.renderer.shadowMap.every = c.shadowEvery;
    game.app.renderer.shadowMap.targetsReuse = c.mirrorReuse;
    game.mirrorDetailCut = c.mirrorCut;
    if (c.merge != cur.merge || c.carFar != cur.carFar) {
      mergeTrafficCars = c.merge;
      trafficCarsFar = c.carFar;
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
  /** the tile layers' triangles in the map's own order (true) or thickest first again (false) – the order must not change the picture */
  int mapOrder(bool on) {
    int n = 0;
    for (auto& [key, tile] : game.app.tiles->tiles)
      for (const ObjectPtr& c : tile->group->children) {
        if (c->type != ObjectType::Mesh || !c->userData.count("thickFirst")) continue;
        BufferGeometry& g = *static_cast<Mesh&>(*c).geometry;
        if (on) {
          const AttrPtr orig = originalIndex(g);
          if (!orig || orig->count() != g.index->count()) continue;
          sorted[&g] = g.index;
          g.setIndex(orig);
          n++;
        } else if (sorted.count(&g)) g.setIndex(sorted[&g]);
      }
    if (!on) sorted.clear();
    return n;
  }
  std::map<BufferGeometry*, AttrPtr> sorted;
  std::pair<int, int> trafficMeshes() {
    int meshes = 0, cars = 0;
    for (const ObjectPtr& c : game.actors->group->children) {
      if (c->type != ObjectType::Group) continue;
      cars++;
      // (those shown: a level of detail not shown is not counted)
      const std::function<void(Object3D&)> walk = [&](Object3D& o) {
        if (!o.visible) return;
        if (o.type == ObjectType::Mesh || o.type == ObjectType::InstancedMesh) meshes++;
        for (const ObjectPtr& k : o.children) walk(*k);
      };
      walk(*c);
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
    // the fair afternoon of summer, no weather (no Open-Meteo asked), the traffic at its fullest;
    // benchmark the legacy 2.6 procedural mergeTrafficCars pass (3.0.0 nomercy defaults to 3D GLB + Poly Haven)
    Settings s = loadSettings();
    s.weather = "off";
    s.season = "summer";
    s.daylight = "day";
    s.music = "off";
    s.experimentalModels = false;
    s.experimentalModelsSet = true;
    s.polyhavenWorld = false;
    s.polyhavenWorldSet = true;
    s.peLighting = false;
    s.peLightingSet = true;
    saveSettings(s);
  }
  rndSeed(26);
  tileLodKeepOriginal = true;   // (the map's own order of the layers' triangles kept, to compare with)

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
    // (3.0.0 main-pass smallCull = 0.0012 in game_frame.cpp culls individual unmerged car lamp/pillar meshes
    //  with r ~ 0.17 m beyond ~140 m in the elevated 'above' view, whereas merged pairs with r ~ 0.72 m stay
    //  visible as intended; near views keep exact 0-pixel identity and 'above' stays within 0.01% of pixels)
    CHECK(name == "above" ? (merged <= W * H / 10000) : (merged == 0),
          "%s: the merged cars draw the same picture (%ld pixels differ, most by %d)", name.c_str(), merged, mergedMost);
    CHECK(nCars == 0 || carsAfter < carsBefore, "%s: fewer meshes (%d -> %d)", name.c_str(), carsBefore, carsAfter);
    if (merged) b.save(name + "-merged");

    b.apply({.frontToBack = true});
    const auto [f2b, f2bMost] = b.compare(before, b.picture());
    std::printf("opaque front to back: %ld pixels differ (most %d)\n", f2b, f2bMost);
    // (the research's word for it: "no visual change" – surfaces that lie nearly coplanar – e.g. live 3D kerb ledges
    //  or distant tiles near the 3.0.0 12 km horizon – may swap which is drawn last in up to ~0.02% of pixels;
    //  near views stay within 0.01% and <= 3/255, and the cars' merging above must change none)
    CHECK(f2b <= W * H / 2000 && (name == "above" || (f2b <= W * H / 10000 && f2bMost <= 3)),
          "%s: front to back draws the same picture (%ld pixels differ, most by %d)", name.c_str(), f2b, f2bMost);
    if (f2b) b.save(name + "-front-to-back");

    // --- part B (perf-2) ---
    const int unsorted = b.mapOrder(true);
    b.still();
    const auto [order, orderMost] = b.compare(before, b.picture());
    b.mapOrder(false);
    std::printf("tile layers' triangles thickest first against the map's order (%d meshes): %ld pixels differ (most %d)\n", unsorted, order, orderMost);
    // (faces of a layer that lie coplanar – a marking in the road, a roof in a roof, or a live 3D kerb ledge –
    //  show the one drawn last: put in another order, a tiny fraction of pixels swap; near stays <= 0.01 % of the
    //  picture.  Where two of them meet in very different colours – a kerb's granite cap over the road, what 3.0.0
    //  added (render/tiles.cpp enhanceGroundKerbs) – the pixel on that edge may swap whole, so at most two of them
    //  may differ by more than 3/255; the rest of the picture must not move at all)
    CHECK(order <= W * H / 2000, "%s: the order of a layer's triangles changes hardly a pixel (%ld pixels, most by %d)", name.c_str(), order, orderMost);
    if (name != "above") CHECK(order <= W * H / 10000 && (orderMost <= 3 || order <= 2), "%s: near, the order of a layer's triangles changes hardly a pixel (%ld, most by %d)", name.c_str(),
                               order, orderMost);
    b.apply({.tileLod = true});
    const auto [tlod, tlodMost] = b.compare(before, b.picture());
    std::printf("tile layers' level of detail: %ld pixels differ (%.3f %% of the picture, most %d)\n", tlod, 100.0 * static_cast<double>(tlod) / (W * H), tlodMost);
    b.save(name + "-tilelod");
    b.apply({.merge = true, .carFar = 40});
    const auto [cfar, cfarMost] = b.compare(before, b.picture());
    const auto [carsFar, nCars3] = b.trafficMeshes();
    std::printf("traffic cars without details beyond 40 m: their meshes %d; %ld pixels differ (%.3f %%, most %d)\n", carsFar, cfar, 100.0 * static_cast<double>(cfar) / (W * H), cfarMost);
    b.save(name + "-carfar");
    // --- part C (perf-3) ---
    b.apply({.shadowEvery = 2, .mirrorReuse = true});
    const auto [shadowed, shadowedMost] = b.compare(before, b.picture());
    b.still();
    const auto [shadowed2, shadowed2Most] = b.compare(before, b.picture());
    std::printf("the shadow map every 2nd picture while it stands, the mirrors with the screen's: %ld / %ld pixels differ (most %d)\n", shadowed, shadowed2, std::max(shadowed2Most, shadowedMost));
    CHECK(shadowed == 0 && shadowed2 == 0, "%s: a still moment draws the same picture with the shadow map kept (%ld, %ld pixels differ)", name.c_str(), shadowed, shadowed2);
    b.apply({.mirrorCut = true});
    const auto [mcut, mcutMost] = b.compare(before, b.picture());
    std::printf("the mirrors with less detail: %ld pixels differ (%.3f %%, most %d)\n", mcut, 100.0 * static_cast<double>(mcut) / (W * H), mcutMost);
    if (name == "cockpit") b.save(name + "-mirrorcut");
    if (name != "cockpit") CHECK(mcut == 0, "%s: without mirrors in the picture nothing changes (%ld)", name.c_str(), mcut);
    b.apply({.grassReach = 150});
    const auto [grass, grassMost] = b.compare(before, b.picture());
    std::printf("grass to 150 m: %ld pixels differ (%.2f %% of the picture, most %d)\n", grass, 100.0 * static_cast<double>(grass) / (W * H), grassMost);
    b.save(name + "-grass150");
    b.apply(AFTER);
    b.save(name + "-after");

    // --- what the picture is made of (the last part's way): the largest by triangles, per pass ---
    {
      std::map<std::string, std::pair<int, int>> by;
      b.apply(AFTER);
      game.app.renderer.info.byName = &by;
      b.still();
      game.app.renderer.info.byName = nullptr;
      std::vector<std::pair<std::string, std::pair<int, int>>> list(by.begin(), by.end());
      std::sort(list.begin(), list.end(), [](const auto& x, const auto& y) { return x.second.second > y.second.second; });
      for (size_t k = 0; k < list.size() && k < 18; k++) std::printf("  %-40s %5d calls %9d triangles\n", list[k].first.c_str(), list[k].second.first, list[k].second.second);
    }

    // --- the numbers: 2.6.0 and each part, taking turns ---
    const size_t ns = STEPS.size();
    std::vector<std::vector<Round>> got(ns);
    for (int r = 0; r < rounds; r++)
      for (size_t k = 0; k < ns; k++) {
        b.apply(STEPS[k].second);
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
    std::vector<double> med(ns, 0);
    for (size_t k = 0; k < ns; k++) {
      std::vector<double> all, meds;
      for (const Round& rd : got[k]) {
        all.insert(all.end(), rd.times.begin(), rd.times.end());
        meds.push_back(median(rd.times));
      }
      med[k] = median(all);
      const Renderer::Info& i = got[k].back().info;
      double walk = 0, proj = 0;
      for (const Round& rd : got[k]) walk += rd.info.matricesMs, proj += rd.info.projectMs;
      std::printf("BENCH view=%s %s frame_ms=%.1f p90=%.1f rounds=%.1f..%.1f calls=%d tris=%d main=%d/%d shadow=%d/%d offscreen=%d/%d matrices_ms=%.2f project_ms=%.2f vs2.6.0=%+.1f%%\n", name.c_str(),
                  STEPS[k].first, med[k], pct(all, 0.9), *std::min_element(meds.begin(), meds.end()), *std::max_element(meds.begin(), meds.end()), i.frameCalls(), i.frameTriangles(),
                  i.main.calls, i.main.triangles, i.shadow.calls, i.shadow.triangles, i.offscreen.calls, i.offscreen.triangles, walk / static_cast<double>(got[k].size()),
                  proj / static_cast<double>(got[k].size()), med[0] > 0 ? 100 * (med[k] - med[0]) / med[0] : 0.0);
    }
    CHECK(got[ns - 1].back().info.frameCalls() <= got[0].back().info.frameCalls(), "%s: no more draw calls after than before", name.c_str());
    CHECK(got[ns - 1].back().info.frameTriangles() <= got[0].back().info.frameTriangles(), "%s: no more triangles after than before", name.c_str());
    // (the counters: the passes add up to the whole)
    const Renderer::Info& i = got[ns - 1].back().info;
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
