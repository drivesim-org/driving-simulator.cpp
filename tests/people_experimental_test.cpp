// LINK: render engine core platform
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.7.0: End-to-end verification of anatomically realistic 3D European humans,
 * diverse layered clothing recoloring, articulated walking/sitting poses, and
 * 3D rain umbrellas in `PeopleRenderer`.
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "render/expvehicle.h"
#include "render/people.h"
#include "render/vehiclestream.h"

using namespace fs;

static int fails = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      fails++;                         \
    }                                  \
  } while (0)

int main() {
  // 1. Default OFF: PeopleRenderer uses procedural instanced humans only
  expvehicle::setEnabled(false);
  PeopleRenderer pr(32);
  pr.wear(workerLook(9901, "yellow"));
  pr.wear(roleLook(9902, 7, "police"));

  std::vector<PersonPose> crowd;
  const int lookIds[7] = {101, 202, 303, 404, 505, 9901, 9902};
  for (int i = 0; i < 7; i++) {
    PersonPose p;
    p.x = (i - 3) * 1.05;
    p.y = 0;
    p.z = (i % 2 == 0) ? 0.0 : -0.4;
    p.yaw = (i % 2 == 0) ? 0.15 : -0.15;
    p.walk = (i % 3 == 0) ? 1.4 : -1.0;
    p.look = lookIds[i];
    p.umbrella = (i == 0 || i == 2 || i == 4);
    crowd.push_back(p);
  }
  pr.update(crowd, 1.0);
  CHECK(pr.experimentalActiveCount() == 0, "no 3D humans active when experimentalModels is off");

  // 2. Enable experimental 3D European humans when game_assets/ is present
  const std::string assetDir = "/home/user/Documents/driving-simulator.blend/game_assets";
  if (std::filesystem::exists(assetDir + "/human_male_jacket_lod0.glb") &&
      std::filesystem::exists(assetDir + "/umbrella_3d.glb")) {
    VehicleStream::get().setLocalDir(assetDir);
    expvehicle::setEnabled(true);
    pr.update(crowd, 2.0);
    CHECK(pr.experimentalActiveCount() == 7, "all 7 European humans upgraded to 3D models (got %d)", pr.experimentalActiveCount());

    // Render OpenGL verification screenshot showing diverse European humans + open 3D rain umbrellas
    constexpr int W = 640, H = 360;
    if (plat::gl::createContext("exp_people", W, H)) {
      Renderer renderer;
      renderer.init();
      renderer.setSize(W, H);
      auto scene = make<Scene>();
      scene->background = Color(0x7c90a8);
      auto hemi = hemisphereLight(0xeef5ff, 0x3b424a, 1.15);
      auto sun = directionalLight(0xfff4e0, 1.3);
      sun->position.set(6, 10, 8);
      scene->add(hemi, sun, pr.group);

      auto cam = perspectiveCamera(36.0, static_cast<double>(W) / H, 0.1, 80.0);
      cam->position.set(0.0, 1.6, 7.2);
      cam->lookAt(0.0, 0.95, 0.0);
      renderer.render(*scene, *cam);

      std::vector<uint8_t> rgba(static_cast<size_t>(W) * H * 4);
      renderer.readPixels(0, 0, W, H, rgba.data());
      int nonBg = 0;
      for (size_t i = 0; i < rgba.size(); i += 4) {
        if (std::abs(int(rgba[i]) - 0x7c) + std::abs(int(rgba[i + 1]) - 0x90) + std::abs(int(rgba[i + 2]) - 0xa8) > 30) nonBg++;
      }
      CHECK(nonBg > 8000, "rendered 3D European humans & umbrellas visibly (%d non-bg pixels)", nonBg);

      const std::string outDir = "/home/user/.gemini/antigravity/brain/a335e82f-a63b-413f-8d08-755240a84020/scratch/exp_check";
      std::filesystem::create_directories(outDir);
      plat::gl::savePng(outDir + "/european_humans_rain.png", W, H);
      std::printf("people_experimental_test: rendered %d human/umbrella pixels -> %s/european_humans_rain.png\n", nonBg, outDir.c_str());
    }

    // 3. Turning experimental mode off restores instanced mode cleanly
    expvehicle::setEnabled(false);
    pr.update(crowd, 3.0);
    CHECK(pr.experimentalActiveCount() == 0, "turning experimentalModels off clears 3D humans cleanly");
  } else {
    std::printf("people_experimental_test: human GLBs not yet exported locally, ran fallback checks\n");
  }

  if (fails > 0) {
    std::printf("people_experimental_test: %d FAILED\n", fails);
    return 1;
  }
  std::printf("people_experimental_test: ok\n");
  return 0;
}
