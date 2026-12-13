// SPDX-License-Identifier: AGPL-3.0-only
/**
 * QA harness for the Poly Haven world at a graphics preset (headless EGL, no network): boots the game on the
 * original's map, lets the Poly Haven world settle (local pre-baked CC0 game_assets only), then for every view
 * puts the free camera there, writes a PNG and prints what the trees are drawn with, the frame time and the draw
 * calls.
 *
 *   trees_qa OUTDIR [quality] [view ...]
 *     view: name:x:z:heading[:height[:pitch]]   (heading in degrees as Game::devView, height above the ground)
 *     the view name "forest" with x/z "auto" picks the densest stand of map trees within 1.5 km of (x0, z0) of
 *     the first view (a forest or park edge, looked at from 70 m off).
 *
 * Environment: FS_QA_SECONDS (settle time, default 25), FS_QA_FRAMES (timed frames per view, default 20),
 * FS_QA_W / FS_QA_H (default 1920 x 1080).
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "editor/tools/phworld.h"
#include "engine/renderer.h"
#include "game/game.h"
#include "game/settings.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/props.h"
#include "render/tiles.h"

using namespace fs;

namespace {

double ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct QaView {
  std::string name;
  double x = 0, z = 0, heading = 0, height = 2.0, pitch = -2;
  bool autoForest = false;
};

std::vector<std::string> split(const std::string& s, char c) {
  std::vector<std::string> out;
  size_t a = 0;
  for (size_t b; (b = s.find(c, a)) != std::string::npos; a = b + 1) out.push_back(s.substr(a, b - a));
  out.push_back(s.substr(a));
  return out;
}

/** visible stock tree instances still drawn by the tile meshes ("trees0".."trees3") and the model renderer's stand-ins */
void countStock(const Object3D& root, size_t& tile, size_t& standIn) {
  if (!root.visible) return;
  if (root.type == ObjectType::InstancedMesh) {
    const auto& m = static_cast<const InstancedMesh&>(root);
    if (m.name.size() == 6 && m.name.compare(0, 5, "trees") == 0) tile += static_cast<size_t>(std::max(0, m.count));
    if (m.name == "trees:model:stock") standIn += static_cast<size_t>(std::max(0, m.count));
  }
  for (const ObjectPtr& c : root.children) countStock(*c, tile, standIn);
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 2) {
    std::printf("usage: trees_qa OUTDIR [quality] [name:x:z:heading[:h[:pitch]] ...]\n");
    return 2;
  }
  const std::string outDir = argv[1];
  const std::string quality = argc > 2 ? argv[2] : "nomercy";
  std::vector<QaView> views;
  for (int i = 3; i < argc; i++) {
    const std::vector<std::string> p = split(argv[i], ':');
    if (p.size() < 4) continue;
    QaView v;
    v.name = p[0];
    v.autoForest = p[1] == "auto";
    v.x = v.autoForest ? 0 : std::atof(p[1].c_str());
    v.z = v.autoForest ? 0 : std::atof(p[2].c_str());
    v.heading = std::atof(p[3].c_str());
    if (p.size() > 4) v.height = std::atof(p[4].c_str());
    if (p.size() > 5) v.pitch = std::atof(p[5].c_str());
    views.push_back(v);
  }
  if (views.empty()) views.push_back({"start", 0, 0, 0});
  std::filesystem::create_directories(outDir);
  const int W = std::getenv("FS_QA_W") ? std::atoi(std::getenv("FS_QA_W")) : 1920;
  const int H = std::getenv("FS_QA_H") ? std::atoi(std::getenv("FS_QA_H")) : 1080;
  const double settle = std::getenv("FS_QA_SECONDS") ? std::atof(std::getenv("FS_QA_SECONDS")) : 25;
  const int frames = std::getenv("FS_QA_FRAMES") ? std::atoi(std::getenv("FS_QA_FRAMES")) : 20;

  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(W, H, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("trees_qa", W, H)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  std::printf("driver: %s  quality=%s  %dx%d\n", plat::gl::rendererName().c_str(), quality.c_str(), W, H);
  {
    Settings s = loadSettings();
    s.weather = "off";
    s.season = "summer";
    s.daylight = "day";
    s.music = "off";
    saveSettings(s);
  }
  const dom::El canvas = dom::el("canvas");
  const dom::El ui = dom::el("div");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, W, H});
  dom::native::setRect(ui, {0, 0, W, H});
  Game game(canvas, ui);
  const QaView& v0 = views.front();
  char query[256];
  std::snprintf(query, sizeof query, "?start=free&vehicle=car&quality=%s&traffic=0&at=%.1f,%.1f,0", quality.c_str(), v0.autoForest ? 800.0 : v0.x, v0.autoForest ? 190.0 : v0.z);
  plat::native::wait(game.boot(URLSearchParams(query)));
  game.looping = false;
  game.settings.weather = "off";
  double now = plat::nowMs();
  const auto run = [&](int n) {
    for (int i = 0; i < n; i++) {
      plat::native::pump();
      now += 1000.0 / 30;
      game.frame(now);
    }
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) run(1);
  std::printf("state %s; effective tier %d radius %.0f\n", game.state.c_str(), static_cast<int>(effectivePolyHavenTier(game.settings)), effectivePolyHavenRadius(game.settings));

  for (QaView& v : views) {
    double fx = v.x, fz = v.z;
    if (v.autoForest) {
      fx = views.front().autoForest ? 800 : views.front().x;
      fz = views.front().autoForest ? 190 : views.front().z;
    }
    game.devView(fx, v.height, fz, v.heading, v.pitch);
    const double t0 = ms();
    for (int i = 0; i < 3000 && !game.app.tiles->settled(); i++) run(1);
    if (v.autoForest) {
      // the densest 60 m cell of map trees within 1.5 km, looked at from 70 m south-west of it
      std::map<std::pair<int, int>, int> cells;
      for (const auto& [key, tile] : game.app.tiles->tiles) {
        const SectionArray* t = tile->data.get("trees");
        if (!t) continue;
        for (size_t i = 0; i + 4 < t->f32.size(); i += 5) {
          const double x = t->f32[i], z = t->f32[i + 2];
          if (std::hypot(x - fx, z - fz) > 1500) continue;
          cells[{static_cast<int>(std::floor(x / 60)), static_cast<int>(std::floor(z / 60))}]++;
        }
      }
      std::pair<int, int> best{0, 0};
      int most = -1;
      for (const auto& [c, n] : cells)
        if (n > most) most = n, best = c;
      const double cx = best.first * 60 + 30, cz = best.second * 60 + 30;
      v.x = cx - 50, v.z = cz - 50;
      v.heading = std::atan2(cx - v.x, cz - v.z) * 180 / M_PI;  // facing the stand (heading as Game::devView)
      std::printf("forest: densest cell (%.0f, %.0f) with %d trees\n", cx, cz, most);
      game.devView(v.x, v.height, v.z, v.heading, v.pitch);
      for (int i = 0; i < 3000 && !game.app.tiles->settled(); i++) run(1);
    }
    // let the Poly Haven world settle: the fetch pass, the models built, their pictures baked
    run(static_cast<int>(settle * 30));
    for (int i = 0; i < 900 && ed::phWorldBusy(); i++) run(1);
    run(30);
    const ed::PhWorldStatus st = ed::phWorldStatus();
    // timed frames, each finished (a pixel read back)
    std::vector<double> times;
    for (int i = 0; i < frames; i++) {
      const double a = ms();
      plat::native::pump();
      now += 1000.0 / 30;
      game.frame(now);
      uint8_t px[4];
      game.app.renderer.readPixels(0, 0, 1, 1, px);
      times.push_back(ms() - a);
    }
    std::sort(times.begin(), times.end());
    const Renderer::Info info = game.app.renderer.info;
    size_t tileStock = 0, standIn = 0;
    countStock(*game.app.scene, tileStock, standIn);
    const TreeModelRenderer::Stats ts = game.props->treeModels.stats();
    const std::string png = outDir + "/" + v.name + ".png";
    const bool ok = plat::gl::savePng(png, game.app.renderer.bufferWidth(), game.app.renderer.bufferHeight());
    std::printf("VIEW %s at (%.0f, %.0f) heading %.0f: settled in %.0f s\n", v.name.c_str(), v.x, v.z, v.heading, (ms() - t0) / 1000);
    std::printf("  phworld: textures %zu/%zu models %zu/%zu busy=%d vram=%.0f MB\n", st.texturesHave, st.texturesTotal, st.modelsHave, st.modelsTotal, st.busy ? 1 : 0, st.vramMb);
    std::printf("  TREES model-trees=%zu full=%zu mid=%zu far=%zu stand-in=%zu models=%zu pictures=%zu tris=%.0f | tile stock trees drawn=%zu | routed=%zu\n", ts.trees, ts.full, ts.mid,
                ts.far, standIn, ts.models, ts.pictures, ts.triangles, tileStock, game.props->lookTreesActive());
    std::printf("  FRAME median=%.1f ms p90=%.1f ms calls=%d tris=%d (main %d/%d shadow %d/%d offscreen %d/%d)\n", times[times.size() / 2], times[std::min(times.size() - 1, times.size() * 9 / 10)],
                info.frameCalls(), info.frameTriangles(), info.main.calls, info.main.triangles, info.shadow.calls, info.shadow.triangles, info.offscreen.calls, info.offscreen.triangles);
    std::printf("  %s: %s\n", png.c_str(), ok ? "written" : "NOT written");
  }
  return 0;
}
