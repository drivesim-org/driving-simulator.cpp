// LINK: render engine sim world game core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The "No mercy" grass is drawn (2.1.2's playtest, issue #2 – found while looking at item 2: "the vertex shader …
 * does not compile: 'color' : redefinition").  With vertex colours on, three.js declares `attribute vec3 color`
 * in the shader's prefix; render/grass.ts declared it a second time, so the shader never compiled – in 1.7.7 as
 * in the port, the grass was never seen.
 *
 *   a tile of grass cover on flat ground, its blades enlarged; the camera looks down on it off screen;
 *   the picture's middle is not the background (the blades are drawn), and it is green-yellow – the blades'
 *   own colours (setColorAt), not white.
 */
#include <cmath>
#include <cstdio>
#include <vector>

#include "engine/engine.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "render/grass.h"
#include "render/tiles.h"
#include "world/cover.h"

using namespace fs;

namespace {
int fails = 0;
#define CHECK(cond, ...)                               \
  do {                                                 \
    if (!(cond)) {                                     \
      std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
      std::printf(__VA_ARGS__);                        \
      std::printf("\n");                               \
      fails++;                                         \
    }                                                  \
  } while (0)
}  // namespace

int main() {
  const int W = 320, H = 240;
  if (!plat::gl::createContext("render_grass_test", W, H)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  Renderer renderer;
  renderer.init();
  renderer.setSize(W, H);
  auto scene = make<Scene>();
  scene->background = Color(0x000000);
  auto camera = perspectiveCamera(50, static_cast<double>(W) / H, 0.1, 1000);

  // a tile of 40 m all grass, on flat ground at 0
  LoadedTile tile;
  tile.key = "0_0";
  tile.header.cx = 0;
  tile.header.cz = 0;
  tile.header.size = 40;
  tile.header.terrainN = 5;
  tile.header.coverN = 64;
  tile.heights.assign(25, 0.0F);
  tile.cover.assign(64 * 64, static_cast<uint8_t>(COVER_GRASS));
  tile.group = make<Group>();
  scene->add(tile.group);
  GrassRenderer grass;
  grass.setEnabled(true);
  grass.add(tile);
  grass.update(0, 0, 0.1);
  const InstancedMesh* mesh = grass.meshOf("0_0");
  CHECK(mesh && mesh->count > 0, "no blades");
  // (blades ten times as large, so that they cover the picture seen from above)
  tile.group->scale.set(1, 10, 1);
  tile.group->updateMatrixWorld(true);
  camera->position.set(0.3, 12, 6);
  camera->lookAt(0, 0, 0);
  camera->updateMatrixWorld();
  renderer.render(*scene, *camera);
  std::vector<uint8_t> px(static_cast<size_t>(W * H * 4));
  renderer.readPixels(0, 0, W, H, px.data());
  int drawn = 0;
  double r = 0, g = 0, b = 0;
  for (size_t i = 0; i < px.size(); i += 4) {
    if (px[i] + px[i + 1] + px[i + 2] < 30) continue;
    drawn++;
    r += px[i];
    g += px[i + 1];
    b += px[i + 2];
  }
  if (drawn) r /= drawn, g /= drawn, b /= drawn;
  std::printf("grass: %d of %d pixels drawn, mean colour %.0f %.0f %.0f\n", drawn, W * H, r, g, b);
  CHECK(drawn > 100, "the grass is not drawn (%d pixels)", drawn);
  CHECK(drawn == 0 || (g > b * 1.3 && r > b), "the blades are not green-yellow (%.0f %.0f %.0f)", r, g, b);
  if (fails) {
    std::printf("%d failed\n", fails);
    return 1;
  }
  std::printf("render_grass: ok\n");
  return 0;
}
