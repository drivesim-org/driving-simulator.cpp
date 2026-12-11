// LINK: render engine core platform
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.7.0: Unit & visual verification of live 3D engine & gearbox cutaway window (`DrivetrainView`).
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "render/drivetrainview.h"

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
  constexpr int W = 480, H = 320;
  if (!plat::gl::createContext("", W, H)) {
    std::printf("FAIL: could not create EGL context\n");
    return 1;
  }
  Renderer renderer;
  if (!renderer.init()) {
    std::printf("FAIL: renderer.init() failed\n");
    return 1;
  }
  renderer.setSize(W, H);
  renderer.toneMapping = true;
  renderer.toneMappingExposure = 1.0;
  const char* dumpEnv = std::getenv("FS_TEST_PNG");
  const std::string outDir = (dumpEnv && *dumpEnv) ? std::string(dumpEnv) : std::string();
  if (!outDir.empty()) std::filesystem::create_directories(outDir);

  DrivetrainView view;
  DrivetrainState st;
  st.rpm = 2400;
  st.throttle = 0.6;
  st.clutch = 0.0;
  st.gear = 1;
  st.automatic = false;
  st.speed = 6.0;
  st.gearRatio = 3.5;

  // 1. Disabled when experimentalModels is false -> never visible
  for (int i = 0; i < 15; i++) view.update(st, 0.05, "always", false);
  CHECK(!view.visible(), "must stay hidden when experimentalModels is off");

  // 2. Mode "never" -> stays hidden even during shift
  st.gear = 2;
  st.clutch = 1.0;
  for (int i = 0; i < 15; i++) view.update(st, 0.05, "never", true);
  CHECK(!view.visible(), "must stay hidden in mode 'never'");

  // 3. Mode "shift" -> pops up on clutch press / gear shift and hides after hold expires
  st.gear = 1;
  st.clutch = 0.0;
  for (int i = 0; i < 60; i++) view.update(st, 0.05, "shift", true);
  CHECK(!view.visible(), "must auto-hide in 'shift' mode after shift finishes (alpha=%.3f)", view.alpha());

  st.clutch = 1.0;
  for (int i = 0; i < 10; i++) view.update(st, 0.05, "shift", true);
  CHECK(view.visible() && view.alpha() > 0.7, "must show when clutch is pressed in 'shift' mode (alpha=%.3f)", view.alpha());

  // Render manual clutch-disengaged cutaway
  view.render(renderer, W, H, 0, 0, W, H);
  if (!outDir.empty()) plat::gl::savePng(outDir + "/manual_clutch_open.png", W, H);

  // Shift into 3rd gear
  st.gear = 3;
  st.clutch = 0.35;
  st.speed = 16.0;
  st.rpm = 3200;
  st.throttle = 0.85;
  for (int i = 0; i < 12; i++) view.update(st, 0.04, "always", true);
  CHECK(view.visible() && view.prevGear() == 1 && view.curGear() == 3, "tracked shift 1 -> 3");
  view.render(renderer, W, H, 0, 0, W, H);
  if (!outDir.empty()) plat::gl::savePng(outDir + "/manual_shifting_3rd.png", W, H);

  // 4. Automatic gearbox mode (torque converter + planetary gearset)
  DrivetrainState ast;
  ast.automatic = true;
  ast.rpm = 2800;
  ast.throttle = 0.75;
  ast.selector = 1;
  ast.gear = 2;
  ast.speed = 11.0;
  ast.converterLocked = false;
  for (int i = 0; i < 20; i++) view.update(ast, 0.05, "always", true);
  CHECK(view.visible() && view.alpha() > 0.9, "visible in 'always' mode for automatic gearbox");
  view.render(renderer, W, H, 0, 0, W, H);
  if (!outDir.empty()) plat::gl::savePng(outDir + "/auto_planetary_d2.png", W, H);

  // 4b (2.7.2): Verify DrivetrainView::render() preserves the main frame's triangle counter instead of resetting/freezing it!
  {
    auto worldScene = make<Scene>();
    worldScene->add(make<Mesh>(boxGeometry(2, 2, 2), basic({.color = Color(0x4488cc)})));
    auto worldCam = perspectiveCamera(50.0, static_cast<double>(W) / H, 0.1, 100.0);
    worldCam->position.set(0, 0, 5);
    worldCam->lookAt(0, 0, 0);
    renderer.info.autoReset = true;
    renderer.render(*worldScene, *worldCam);
    const int worldTris = renderer.info.frameTriangles();
    CHECK(worldTris == 12, "world box rendered 12 triangles (got %d)", worldTris);
    view.render(renderer, W, H, 0, 0, W, H);
    const int afterTris = renderer.info.frameTriangles();
    CHECK(afterTris > worldTris, "DrivetrainView::render preserves & accumulates frameTriangles (world=%d -> total=%d)", worldTris, afterTris);
    CHECK(renderer.info.autoReset, "DrivetrainView::render restores renderer.info.autoReset");
  }

  // Verify non-empty rendered pixels
  std::vector<uint8_t> px(static_cast<size_t>(W) * H * 4);
  renderer.readPixels(0, 0, W, H, px.data());
  int bright = 0;
  for (size_t i = 0; i + 3 < px.size(); i += 4) {
    if (px[i] > 50 || px[i + 1] > 50 || px[i + 2] > 50) bright++;
  }
  CHECK(bright > 2500, "drivetrain cutaway rendered %d bright pixels", bright);

  if (fails) {
    std::printf("drivetrain_view_test: %d failure(s)\n", fails);
    return 1;
  }
  std::printf("drivetrain_view_test: ok (%d bright pixels)\n", bright);
  return 0;
}
