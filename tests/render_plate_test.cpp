// LINK: render engine sim world game core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The number plates as they are drawn (issue #1, 2.1.1: "the plate is usually black; only from some
 * camera angles does it look right"): the car is drawn off screen, near and far, straight and at
 * an angle, and the middle of its rear plate must be the plate's white, not black – the plain model's plate
 * and the finer model's (render/cardetail: in a holder of gloss black, whose material is drawn pulled towards
 * the eye, and which covered the plate), at the world's origin and far from it.
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "render/car.h"

using namespace fs;

namespace {
int fails = 0;
#define CHECK(cond, ...)                         \
  do {                                           \
    if (!(cond)) {                               \
      std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
      std::printf(__VA_ARGS__);                  \
      std::printf("\n");                         \
      fails++;                                   \
    }                                            \
  } while (0)
}  // namespace

int main() {
  const int W = 640, H = 360;
  if (!plat::gl::createContext("render_plate_test", W, H)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  Renderer renderer;
  renderer.init();
  renderer.setSize(W, H);
  auto scene = make<Scene>();
  scene->background = Color(0x808080);
  scene->add(hemisphereLight(Color(0xffffff), Color(0x444444), 1.0));
  auto camera = perspectiveCamera(60, static_cast<double>(W) / H, 0.08, 4500);
  // the plate's middle: white with black letters; a few pixels round the centre, the brightest counts
  const auto look = [&](const char* what, Object3D& root, double zPlate, double ox, double oz) {
    root.position.set(ox, 0, oz);
    root.updateMatrixWorld(true);
    for (const double dist : {1.0, 2.5, 5.0, 8.0, 15.0, 30.0}) {
      for (const double angle : {0.0, 0.5, 1.0, 1.3}) {
        for (const double tilt : {0.0, 0.35}) {
          camera->position.set(ox + std::sin(angle) * std::cos(tilt) * dist, 0.66 + std::sin(tilt) * dist, oz + zPlate + std::cos(angle) * std::cos(tilt) * dist);
          camera->lookAt(ox + 0.18, 0.66, oz + zPlate);
          camera->updateMatrixWorld();
          renderer.render(*scene, *camera);
          std::vector<uint8_t> px(9 * 9 * 4);
          renderer.readPixels(W / 2 - 4, H / 2 - 4, 9, 9, px.data());
          int best = 0;
          for (size_t i = 0; i < px.size(); i += 4) best = std::max(best, (px[i] + px[i + 1] + px[i + 2]) / 3);
          if (best <= 150) std::printf("%s at %.0f, %.0f: dist %4.1f angle %.1f tilt %.2f: brightest %d\n", what, ox, oz, dist, angle, tilt, best);
          CHECK(best > 150, "%s: the plate is dark (%d) at %.1f m, %.1f rad, tilt %.2f", what, best, dist, angle, tilt);
        }
      }
    }
  };
  {
    // the plain model's plates (the traffic's cars, the player's without the finer model)
    CarExteriorOptions o;
    o.plate = "KS FS 2026";
    CarExterior car(0x3060c0, o);
    scene->add(car.group);
    look("plain", *car.group, car.shell.zRear + 0.012, 0, 0);
    look("plain", *car.group, car.shell.zRear + 0.012, 3200, -2700);
    scene->remove(car.group);
  }
  {
    // the player's car with the finer model: its plates in their holders
    PlayerCar car;
    car.setDetail(true);
    scene->add(car.root);
    const double zp = car.exterior.shell.zRear + 0.017 + 0.0025;
    look("finer", *car.root, zp, 0, 0);
    look("finer", *car.root, zp, 3200, -2700);
    scene->remove(car.root);
  }
  if (fails) std::printf("%d FAILED\n", fails);
  else std::printf("render_plate_test: ok\n");
  return fails ? 1 : 0;
}
