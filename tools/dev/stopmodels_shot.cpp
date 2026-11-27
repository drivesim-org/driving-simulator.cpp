// SPDX-License-Identifier: AGPL-3.0-only
// LINK: render engine platform core
/**
 * What the stop models look like: the bench, the litter bin, the Sh 7 board and the two
 * pantograph signs, standing on a ground under the sun, drawn off screen into a PNG.
 *
 *   tools/t.sh stopmodels_shot out.png [front]
 */
#include <cmath>
#include <cstdio>
#include <string>

#include "engine/engine.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "probe_scene.h"
#include "render/stopmodels.h"

using namespace fs;

int main(int argc, char** argv) {
  const int W = 960, H = 540;
  if (!plat::gl::createContext("view", W, H)) return 1;
  std::printf("driver: %s\n", plat::gl::rendererName().c_str());
  Renderer renderer;
  renderer.init();
  renderer.setSize(W, H);
  renderer.toneMapping = true;
  renderer.toneMappingExposure = 0.9;
  renderer.shadowMap.enabled = true;

  auto scene = make<Scene>();
  scene->fog = std::make_shared<Fog>(Color(0xc4d4e4), 40, 260);
  scene->background = Color(0xc4d4e4);
  auto camera = perspectiveCamera(50, static_cast<double>(W) / H, 0.05, 600);
  camera->position.set(7.5, 3.4, 9.5);
  camera->lookAt(0, 1.0, 0);
  if (argc > 2 && std::string(argv[2]) == "front") {
    camera->position.set(0.0, 1.6, 8.0);
    camera->lookAt(0, 1.0, 0);
  }

  LightPtr sun = directionalLight(Color(0xfff4e0), 3.0);
  sun->position.set(40, 90, 30);
  sun->castShadow = true;
  Camera& sc = *sun->shadow.camera;
  sc.left = -20;
  sc.right = 20;
  sc.top = 20;
  sc.bottom = -20;
  sc.near = 10;
  sc.far = 200;
  sc.updateProjectionMatrix();
  sun->shadow.mapSize.set(2048, 2048);
  sun->shadow.bias = -0.0004;
  sun->shadow.normalBias = 0.05;
  sun->shadow.radius = 1.6;
  scene->add(sun, sun->target, hemisphereLight(Color(0xbfd6ff), Color(0x6b6a55), 1.0));

  // the ground: same box as tools/dev/probe_scene.h
  auto ground = make<Mesh>(probe::box(400, 0.2, 400), lambert({.color = Color(0x6f8f55)}));
  ground->position.y = -0.2;
  ground->receiveShadow = true;
  scene->add(ground);

  // one of each, in a row along x, all facing −z as built
  const std::string mode = argc > 2 ? argv[2] : "";
  const struct { const char* name; double x; std::shared_ptr<Group> (*make)(); } row[] = {
      {"st5", -5.0, [] { return pantographSign(false); }},
      {"board", -2.5, [] { return stopBoard(); }},
      {"bin", 0.0, [] { return bin(); }},
      {"bench", 2.5, [] { return bench(); }},
      {"st6", 5.0, [] { return pantographSign(true); }},
  };
  Box3 seen;
  for (const auto& item : row) {
    if (!mode.empty() && mode != item.name) continue;
    auto g = item.make();
    g->position.set(item.x, 0, 0);
    scene->add(g);
    Box3 b;
    b.setFromObject(*g);
    seen.expandByPoint(b.min);
    seen.expandByPoint(b.max);
    std::printf("%-26s %.2f…%.2f x, %.2f…%.2f y, %.2f…%.2f z\n", item.name, b.min.x, b.max.x, b.min.y, b.max.y, b.min.z, b.max.z);
  }
  // a single model: put it in the middle and move the camera close enough to fill the frame
  if (!mode.empty()) {
    const Vector3 size = seen.max - seen.min;
    const Vector3 mid = (seen.min + seen.max) * 0.5;
    const double fov = 45 * PI / 180;
    const double d = 1.25 * std::max(size.y / (2 * std::tan(fov / 2)), size.x / (2 * std::tan(fov / 2) * (static_cast<double>(W) / H)));
    // in front of the model (it faces −z) and a little to the side and above
    camera->position.set(mid.x + 0.28 * d, seen.min.y + 0.62 * size.y + 0.45 * d, mid.z - 0.9 * d);
    camera->lookAt(mid.x, seen.min.y + 0.5 * size.y, mid.z);
  }

  renderer.render(*scene, *camera);
  const Renderer::Info& info = renderer.info;
  std::printf("%d draw calls, %d triangles, %d programs, %d geometries\n", info.calls, info.triangles, info.programs, info.geometries);
  const char* out = argc > 1 ? argv[1] : "stopmodels.png";
  std::printf("%s: %s\n", out, plat::gl::savePng(out, W, H) ? "written" : "NOT written");
  return 0;
}
