// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Issue #10 in the game on the real map: Poly Haven's roller shutter – a metal, white on polyhaven.com – stands
 * before the camera of a game being driven, under the game's own sky, sun, fog and shadows.  With the detailed
 * materials on (render/skinmat.h) it was black: a metal shows what it reflects, and the game has no environment map;
 * it now reflects the sky's light.  On, it is about as bright as with them off (the plain material), and far from
 * black.  Pictures of it go into `out/` (CI's artifact `realmap-logs-N`).
 *
 * The model is imported the game's way from recorded answers (tests/polyhaven_shutter.h).  The map is not part of
 * the repository: without it (realMapDir()) the test is skipped.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "engine/renderer.h"
#include "game/game.h"
#include "patch/assets.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/assetmodels.h"
#include "render/skinmat.h"
#include "render/tiles.h"
#include "game_realmap.h"
#include "polyhaven_shutter.h"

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

const int W = 800, H = 450;

/** the mean brightness (0 … 255) of a part of the picture on the screen (shares of it, y from the top) */
double brightness(Renderer& r, double x0, double x1, double y0, double y1) {
  std::vector<uint8_t> px(static_cast<size_t>(W * H * 4));
  r.readPixels(0, 0, W, H, px.data());
  double sum = 0;
  int n = 0;
  for (int y = std::max(0, static_cast<int>(y0 * H)); y < std::min(H, static_cast<int>(y1 * H)); y++)
    for (int x = std::max(0, static_cast<int>(x0 * W)); x < std::min(W, static_cast<int>(x1 * W)); x++) {
      const size_t i = (static_cast<size_t>(H - 1 - y) * W + static_cast<size_t>(x)) * 4;
      sum += (px[i] + px[i + 1] + px[i + 2]) / 3.0;
      n++;
    }
  return n ? sum / n : 0;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string mapDir = realMapDir();
  if (mapDir.empty()) {
    std::printf("SKIP: no map\n");
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(W, H, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_metal_realmap_test", W, H)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::localStorage().removeItem(patch::LIMITS_KEY);
  patch::Assets::get().clear();
  patch::resetImportLimits();
  skinmat::setPhone(false);
  skinmat::setDetailed(true);
  const bool shots = std::filesystem::is_directory("out");

  const shutter::Imported got = shutter::import();
  CHECK(got.kept.has_value(), "the shutter imported from (recorded) Poly Haven and kept: %s", got.set.main.why.c_str());
  if (!got.kept) return 1;
  gltf::Model model;
  gltf::parseGlb(got.set.main.bytes, model);

  const dom::El canvas = dom::el("canvas");
  const dom::El ui = dom::el("div");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, W, H});
  dom::native::setRect(ui, {0, 0, W, H});
  Game game(canvas, ui);
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car")));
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
  for (int i = 0; i < 900 && !game.app.tiles->settled(); i++) picture();
  for (int i = 0; i < 60; i++) picture();

  // the shutter 7 m before the camera, at its height, facing it (its own middle on that place)
  Vector3 ahead, eye;
  game.app.camera->getWorldDirection(ahead);
  eye.setFromMatrixPosition(game.app.camera->matrixWorld);
  ahead.y = 0;
  if (ahead.length() < 1e-6) ahead.set(0, 0, -1);
  ahead.normalize();
  const Vector3 at(eye.x + ahead.x * 7, eye.y + 0.3, eye.z + ahead.z * 7);
  auto holder = make<Group>();
  holder->name = "issue10 shutter";
  holder->position.copy(at);
  holder->rotation.y = std::atan2(-ahead.x, -ahead.z);
  const ObjectPtr thing = AssetModels::get().instance(got.kept->id);
  thing->position.set(-(model.box[0] + model.box[3]) / 2, -(model.box[1] + model.box[4]) / 2, -(model.box[2] + model.box[5]) / 2);
  holder->add(thing);
  game.app.scene->add(holder);
  for (int i = 0; i < 30; i++) picture();

  // where its two shutters are on the screen (the plain one round x 0 of the model, the one with graffiti round x 3 –
  // between them is a gap): round the middle of each, the mean of both
  const auto measure = [&](const char* name) {
    picture();
    double sum = 0;
    for (const double x : {0.0, 3.0}) {
      Vector3 p(x + thing->position.x, 0.9 + thing->position.y, 0.15 + thing->position.z);
      p.applyMatrix4(holder->matrixWorld);
      project(p, *game.app.camera);
      const double sx = (p.x + 1) / 2, sy = (1 - p.y) / 2;
      const double v = brightness(game.app.renderer, sx - 0.04, sx + 0.04, sy - 0.04, sy + 0.04);
      std::printf("%s: a shutter at %.2f, %.2f of the screen: %.1f\n", name, sx, sy, v);
      sum += v;
    }
    if (shots) plat::gl::savePng(std::string("out/game_metal_realmap_test-") + name + ".png", W, H);
    return sum / 2;
  };
  skinmat::setDetailed(true);
  const double on = measure("detailed");
  skinmat::setDetailed(false);
  const double off = measure("plain");
  skinmat::setDetailed(true);
  CHECK(off > 40, "drawn plain, it is lit (%.1f)", off);
  CHECK(on > off * 0.7 && on > 50, "with the detailed materials it is not black: about as bright as plain (%.1f, plain %.1f)", on, off);
  game.app.scene->remove(holder);
  if (failures) {
    std::printf("game_metal_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_metal_realmap_test: ok");
  return 0;
}
