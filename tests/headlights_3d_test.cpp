// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.7.0: Native GLES3 verification for true 3D automotive headlights (render/headlights.h):
 *  - dual left/right asymmetric ECE R112 spotlights illuminating BOTH horizontal asphalt (grazing micro-roughness)
 *    AND vertical 3D objects (curbs, posts, obstacles, road signs) without any flat 2D ground pancake;
 *  - right-side dipped verge illumination reaches further than left-side oncoming lane cut-off;
 *  - high beam dramatically increases far-range illumination;
 *  - 3D Fresnel volumetric headlight cones & glowing headlamp coronas intensify realistically in fog/rain;
 *  - zero spotlights left in the scene by day (preserving daytime shader cost).
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "render/headlights.h"

using namespace fs;

namespace {

int failures = 0;

#define CHECK(cond, ...)                \
  do {                                  \
    if (!(cond)) {                      \
      failures++;                       \
      std::printf("FAIL " #cond ": ");  \
      std::printf(__VA_ARGS__);         \
      std::printf("\n");                \
    }                                   \
  } while (0)

double meanRegion(const std::vector<uint8_t>& px, int W, int H, int x0, int y0, int x1, int y1) {
  double sum = 0;
  size_t n = 0;
  for (int y = std::max(0, y0); y < std::min(H, y1); y++)
    for (int x = std::max(0, x0); x < std::min(W, x1); x++) {
      const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(W) + static_cast<size_t>(x)) * 4;
      sum += 0.2126 * px[i] + 0.7152 * px[i + 1] + 0.0722 * px[i + 2];
      n++;
    }
  return n ? sum / static_cast<double>(n) : 0.0;
}

}  // namespace

int main() {
  constexpr int W = 640, H = 360;
  if (!plat::gl::createContext("", W, H)) {
    std::puts("headlights_3d_test: no GL context (skipped)");
    return 0;
  }
  Renderer renderer;
  if (!renderer.init()) {
    std::puts("headlights_3d_test: renderer init failed");
    return 1;
  }
  renderer.setSize(W, H);
  renderer.toneMapping = true;
  renderer.toneMappingExposure = 0.88;

  auto scene = make<Scene>();
  scene->background = Color(0.015, 0.02, 0.04);
  // Subtle moonlit ambient so silhouettes are just barely visible when headlights are off.
  scene->add(hemisphereLight(Color(0.12, 0.16, 0.26), Color(0.04, 0.04, 0.05), 0.25));

  // Road surface (horizontal dark asphalt + white lane markings) extending 120 m ahead along -Z.
  auto road = make<Mesh>(planeGeometry(12, 130), lambert({.color = Color(0.16, 0.17, 0.19)}));
  road->rotation.x = -PI / 2;
  road->position.set(0, 0, -55);
  scene->add(road);

  // Dashed center line & solid edge lines on the 3D road mesh.
  const MaterialPtr paint = lambert({.color = Color(0.88, 0.88, 0.86)});
  for (int i = 0; i < 20; i++) {
    auto dash = make<Mesh>(planeGeometry(0.16, 3.0), paint);
    dash->rotation.x = -PI / 2;
    dash->position.set(0, 0.015, -4.0 - i * 6.0);
    scene->add(dash);
  }
  for (double sx : {-4.2, 4.2}) {
    auto edge = make<Mesh>(planeGeometry(0.18, 120), paint);
    edge->rotation.x = -PI / 2;
    edge->position.set(sx, 0.015, -55);
    scene->add(edge);
  }

  // Symmetric vertical guide posts along left (-4.8 m) and right (+4.8 m) verges to verify 3D vertical + asymmetric lighting.
  const MaterialPtr postMat = lambert({.color = Color(0.85, 0.85, 0.82)});
  for (int i = 1; i <= 7; i++) {
    const double z = -i * 12.0;
    for (double sx : {-4.8, 4.8}) {
      auto post = make<Mesh>(boxGeometry(0.28, 1.3, 0.28), postMat);
      post->position.set(sx, 0.65, z);
      scene->add(post);
    }
  }
  // Distant vertical sign board at 58 m ahead (tests high-beam throw!).
  auto farSign = make<Mesh>(boxGeometry(3.2, 1.6, 0.2), lambert({.color = Color(0.90, 0.85, 0.22)}));
  farSign->position.set(0.5, 2.2, -58);
  scene->add(farSign);

  // Player vehicle proxy at origin facing -Z.
  auto car = make<Group>();
  auto body = make<Mesh>(boxGeometry(1.78, 1.0, 4.5), lambert({.color = Color(0.75, 0.78, 0.82)}));
  body->position.set(0, 0.72, 0);
  car->add(body);
  scene->add(car);

  PlayerLights lights(scene);

  // Chase camera slightly behind and above car looking forward down the night road.
  auto cam = perspectiveCamera(52, static_cast<double>(W) / H, 0.3, 400);
  cam->position.set(0.0, 2.35, 6.2);
  cam->lookAt(0.0, 0.7, -30.0);

  auto renderAndRead = [&](const char* pngName) {
    renderer.render(*scene, *cam);
    std::vector<uint8_t> px(static_cast<size_t>(W) * H * 4);
    renderer.readPixels(0, 0, W, H, px.data());
    if (const char* dir = std::getenv("FS_TEST_PNG")) {
      std::filesystem::create_directories(dir);
      plat::gl::savePng(std::string(dir) + "/" + pngName, W, H);
    }
    return px;
  };

  auto setLights = [&](double dark, bool low, bool high, double visibility) {
    PlayerLightState s;
    s.dark = dark;
    s.root = car.get();
    s.front = 2.25;
    s.height = 0.68;
    s.halfWidth = 0.65;
    s.low = low;
    s.high = high;
    s.visibility = visibility;
    s.volumetric = true;
    s.cheap = false;
    lights.update(s);
  };

  // 1. Lights OFF at night
  setLights(1.0, false, false, 10000.0);
  const auto pxOff = renderAndRead("headlights_01_off.png");
  const double roadOff = meanRegion(pxOff, W, H, 180, 90, 460, 180);

  // 2. Dipped beam ON (clear night)
  setLights(1.0, true, false, 10000.0);
  const auto pxLow = renderAndRead("headlights_02_dipped.png");
  const double roadLow = meanRegion(pxLow, W, H, 180, 90, 460, 180);
  const double leftVergeLow = meanRegion(pxLow, W, H, 80, 130, 250, 210);
  const double rightVergeLow = meanRegion(pxLow, W, H, 390, 130, 560, 210);
  const double farLow = meanRegion(pxLow, W, H, 290, 175, 360, 225);

  // 3. High beam ON (clear night)
  setLights(1.0, true, true, 10000.0);
  const auto pxHigh = renderAndRead("headlights_03_high.png");
  const double farHigh = meanRegion(pxHigh, W, H, 290, 175, 360, 225);

  // 4. Dipped beam ON in heavy fog/rain (visibility = 70 m -> visible atmospheric 3D beam cones)
  setLights(1.0, true, false, 70.0);
  const auto pxFog = renderAndRead("headlights_04_fog.png");
  const double midFog = meanRegion(pxFog, W, H, 160, 110, 480, 210);
  const double midClear = meanRegion(pxLow, W, H, 160, 110, 480, 210);

  // 5. Front-3/4 view showing both glowing 3D headlamp lenses & paired 3D Fresnel volumetric cones (clear vs fog)
  cam->position.set(4.5, 1.85, -10.5);
  cam->lookAt(0.0, 0.75, -1.5);
  setLights(1.0, true, false, 10000.0);
  const auto pxFrontClear = renderAndRead("headlights_05_front34_clear.png");
  setLights(1.0, true, false, 70.0);
  const auto pxFrontFog = renderAndRead("headlights_05_front34_volumetric.png");
  // Sample mid-air volumetric beam region between the headlamps and the ground reflection.
  const double beamClear = meanRegion(pxFrontClear, W, H, 320, 130, 560, 210);
  const double beamFog = meanRegion(pxFrontFog, W, H, 320, 130, 560, 210);

  // 6. Daytime check: lights cleanly removed from scene so zero SpotLights stay active by day
  setLights(0.0, true, true, 10000.0);
  int spotsByDay = 0;
  scene->traverse([&](Object3D& o) {
    if (o.type == ObjectType::Light && static_cast<Light&>(o).lightType == LightType::Spot) spotsByDay++;
  });

  std::printf("3D headlights luminance: road off=%.1f dipped=%.1f | verge L=%.1f R=%.1f | far dipped=%.1f high=%.1f | chase fog=%.1f clear=%.1f | air beam clear=%.1f fog=%.1f | spotsByDay=%d\n",
              roadOff, roadLow, leftVergeLow, rightVergeLow, farLow, farHigh, midFog, midClear, beamClear, beamFog, spotsByDay);

  CHECK(roadLow > roadOff + 18.0, "3D spotlights genuinely illuminate asphalt road (off=%.1f -> dipped=%.1f)", roadOff, roadLow);
  CHECK(rightVergeLow > leftVergeLow + 1.5, "ECE R112 asymmetric dipped beam lights right verge brighter than left (L=%.1f R=%.1f)", leftVergeLow, rightVergeLow);
  CHECK(farHigh > farLow + 12.0, "high beam illuminates distant objects strongly (dipped=%.1f -> high=%.1f)", farLow, farHigh);
  CHECK(beamFog > beamClear + 6.0 && midFog > midClear + 0.5, "3D volumetric headlight beams intensify in fog/rain (air %.1f -> %.1f, chase %.1f -> %.1f)",
        beamClear, beamFog, midClear, midFog);
  CHECK(spotsByDay == 0, "zero spotlights left in scene by day (%d)", spotsByDay);

  if (failures) {
    std::printf("headlights_3d_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("headlights_3d_test: ok");
  return 0;
}
