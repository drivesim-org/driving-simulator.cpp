// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 Pro integration tests on the real `Game` hub:
 *  - Engine DevTools & Profiler Suite (`F11`): panel open/close (single toggle), renderer debug mode
 *    sync, zero-overhead byName bucketing while closed, telemetry/world counters, render scale & sun
 *    callbacks, fog kill-switch with exact restore, all subsystem visibility kill-switches with clean
 *    restore, frozen vehicle physics + `Step +1 Frame`, and 3D DebugDraw geometry (vehicle OBB/wheels,
 *    JBeam cage, scenery colliders, sun direction, X-Ray).
 *  - Crash Destruction Inspector (`F12` / `Shift+F8` + floating trigger button): frame timeline
 *    recording across a real crash-test impact, freeze during inspect mode, backward/forward
 *    scrubbing restoring JBeam/rig state, component selection (`Radiator` / `Engine` / `WholeCar`)
 *    with smooth focus camera orbit, playback, clean close/restore and reset on `repairVehicle()` /
 *    `startCrashTest()`.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include "game/beamplay.h"
#include "game/crashinspector.h"
#include "game/crashtest.h"
#include "game/game.h"
#include "game/outdoors.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/actors.h"
#include "engine/debugdraw.h"
#include "render/damage.h"
#include "render/far.h"
#include "render/grass.h"
#include "render/landmarks.h"
#include "render/props.h"
#include "engine/sky.h"
#include "render/trams.h"
#include "render/weather.h"
#include "physics/pe_jbeam.h"
#include "sim/traffic.h"
#include "ui/crashinspector.h"
#include "ui/devtools.h"

using namespace fs;

static int failures = 0;
#define CHECK(cond, ...)                         \
  do {                                           \
    if (!(cond)) {                               \
      std::printf("FAIL %s: ", #cond);           \
      std::printf(__VA_ARGS__);                  \
      std::printf("\n");                         \
      failures++;                                \
    }                                            \
  } while (0)

static bool findNamedVisible(const std::shared_ptr<Group>& root, const std::string& name, bool& outVisible) {
  bool found = false;
  if (root) {
    root->traverse([&](Object3D& o) {
      if (!found && o.name == name) {
        found = true;
        outVisible = o.visible;
      }
    });
  }
  return found;
}

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_devtools_inspector_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }

  const dom::El root = dom::el("div");
  Game game(dom::el("canvas"), root);
  plat::native::wait(game.boot(URLSearchParams("?start=free")));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
  CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
  if (game.state != "drive" || !game.vehicle) return 1;
  for (int i = 0; i < 30; i++) picture();

  CHECK(game.devTools != nullptr, "Game created DevToolsPanel");
  CHECK(game.debugDraw != nullptr, "Game created DebugDraw");
  CHECK(game.crashInspector != nullptr, "Game created CrashInspectorSession");
  CHECK(game.crashInspectorPanel != nullptr, "Game created CrashInspectorPanel");
  if (!game.devTools || !game.debugDraw || !game.crashInspector || !game.crashInspectorPanel) return 1;

  // ---- 1. DevTools open/close via F11 (single toggle through Game window + Input) ----
  CHECK(!game.devTools->isOpen() && game.devTools->root().hidden(), "DevTools starts closed");
  CHECK(game.app.renderer.info.byName == nullptr, "byName profiling disabled while closed");

  const bool f11Down = dom::native::key("F11");
  CHECK(!f11Down, "F11 preventDefault reaches native key dispatcher");
  CHECK(game.devTools->isOpen() && !game.devTools->root().hidden(), "F11 opens DevTools exactly once (no double toggle)");
  dom::native::key("F11", "", false);
  picture();
  CHECK(game.devTools->isOpen(), "DevTools remains open after keyup + frame");
  CHECK(game.devTools->topBuckets().size() > 0, "Open DevTools captured byName draw buckets (%zu)", game.devTools->topBuckets().size());
  const std::string snap = game.devTools->lastSnapshotJson();
  CHECK(snap.find("\"tiles\":") != std::string::npos && snap.find("\"gpu\":") != std::string::npos && snap.find("\"byName\":[") != std::string::npos,
        "DevTools JSON snapshot contains world/GPU/byName telemetry");

  dom::native::key("F11");
  CHECK(!game.devTools->isOpen() && game.devTools->root().hidden(), "Second F11 closes DevTools exactly once");
  picture();
  CHECK(game.app.renderer.info.byName == nullptr, "byName pointer cleared after frame (zero overhead when closed)");

  // Direct Input::press path also fires the devTools action.
  game.input->press("F11", true);
  CHECK(game.devTools->isOpen(), "Input F11 action opens DevTools");
  game.input->press("F11", false);
  picture();

  // ---- 2. Renderer debug mode propagation + DebugDraw 3D geometry ----
  game.devTools->toggles().debugMode = RenderDebugMode::Wireframe;
  picture();
  CHECK(game.app.renderer.debug.mode == RenderDebugMode::Wireframe, "DevTools debug mode propagates to Renderer");
  game.devTools->toggles().debugMode = RenderDebugMode::Off;
  game.devTools->toggles().dbgMaster = true;
  game.devTools->toggles().dbgXray = true;
  picture();
  CHECK(game.app.renderer.debug.mode == RenderDebugMode::Off, "Renderer debug mode restored to Off");
  CHECK(game.debugDraw->visible(), "DebugDraw group visible when master enabled");
  const auto layers = game.debugDraw->layerCounts();
  CHECK(layers.vehicleObb > 0 && layers.wheels > 0, "DebugDraw built vehicle OBB (%zu verts) and wheels (%zu verts)", layers.vehicleObb, layers.wheels);
  CHECK(layers.jBeam > 0, "DebugDraw built JBeam stress cage (%zu verts)", layers.jBeam);
  CHECK(layers.scenery > 0, "DebugDraw built nearby scenery colliders (%zu verts)", layers.scenery);
  CHECK(layers.sunLight > 0, "DebugDraw built sun direction indicator (%zu verts)", layers.sunLight);
  CHECK(game.debugDraw->segmentCount() > 50, "DebugDraw has >50 segments (%zu)", game.debugDraw->segmentCount());
  bool xrayVisible = false;
  const bool hasXray = findNamedVisible(game.debugDraw->group(), "debugdraw_xray_lines", xrayVisible);
  CHECK(hasXray && xrayVisible, "X-Ray debug line layer visible when dbgXray enabled");
  game.devTools->toggles().dbgMaster = false;
  picture();
  CHECK(!game.debugDraw->visible() && game.debugDraw->segmentCount() == 0, "Disabling dbgMaster hides & clears DebugDraw");
  game.devTools->toggles().dbgXray = false;

  // ---- 3. Render scale & sun callbacks + Reset All ----
  {
    const dom::El scaleSlider = game.devTools->root().querySelector("input[data-key='renderScale']");
    CHECK(static_cast<bool>(scaleSlider), "renderScale slider in DevTools DOM");
    if (scaleSlider) {
      dom::native::type(scaleSlider, "0.5");
      CHECK(std::abs(game.app.renderScale - 0.5) < 1e-6, "RenderScale callback applied app.renderScale (%f)", game.app.renderScale);
      dom::native::type(scaleSlider, "1.0");
      CHECK(std::abs(game.app.renderScale - 1.0) < 1e-6, "RenderScale restored to 1.0");
    }
    const dom::El sunElev = game.devTools->root().querySelector("input[data-key='sunElevation']");
    const dom::El sunAuto = game.devTools->root().querySelector("button[data-key='sunAuto']");
    CHECK(static_cast<bool>(sunElev) && static_cast<bool>(sunAuto), "sun elevation slider & Auto button present");
    if (sunElev && sunAuto) {
      dom::native::type(sunElev, "20");
      CHECK(!game.devTools->toggles().sunAuto && std::abs(game.beams->sunElevation - 20.0) < 1e-6, "Sun slider overrides beams sun elevation (%f)", game.beams->sunElevation);
      for (int i = 0; i < 45; i++) picture();  // > 0.5 s -> clock updateSun tick must NOT overwrite manual sun
      CHECK(std::abs(game.beams->sunElevation - 20.0) < 1e-6, "Manual sun preserved across clock updateSun tick (%f)", game.beams->sunElevation);
      const Vector3 sd = std::get<Vector3>(game.app.sky.uSunDir->value);
      CHECK(sd.y > 0.2 && sd.y < 0.45, "Sky sun direction matches ~20 deg elevation (y=%f)", sd.y);
      sunAuto.click();
      picture();
      CHECK(game.devTools->toggles().sunAuto && std::abs(game.beams->sunElevation - 20.0) > 1e-3, "Sun Auto restores clock-driven sun (%f)", game.beams->sunElevation);
    }
  }

  // ---- 4. Fog & subsystem render visibility kill-switches (apply + clean restore) ----
  {
    const bool grassBase = game.grass->enabled();
    auto& tog = game.devTools->toggles();
    tog.fog = false;
    tog.renderTerrain = false;
    tog.renderLandmarks = false;
    tog.renderProps = false;
    tog.renderTrees = false;
    tog.renderGrass = false;
    tog.renderTrafficVehicles = false;
    tog.renderPedestrians = false;
    tog.renderRail = false;
    tog.renderSkyWeather = false;
    tog.renderMirrors = false;
    tog.renderFarTerrain = false;
    tog.renderFx = false;
    picture();
    picture();  // second frame confirms saved-visibility restore + re-hide is stable
    CHECK(game.app.scene->fog == nullptr && game.devFogHidden_, "Fog kill-switch detaches scene fog cleanly");
    CHECK(!game.app.tiles->group->visible, "renderTerrain hides tiles group");
    CHECK(!game.landmarks->layerVisible(), "renderLandmarks hides landmark layer");
    CHECK(!game.actors->group->visible && !game.actors->people->group->visible, "Traffic & pedestrian render toggles hide actors groups");
    CHECK(!game.railActors->group->visible, "renderRail hides rail actors group");
    CHECK(!game.app.sky.dome->visible, "renderSkyWeather hides sky dome");
    CHECK(game.outdoors && !game.outdoors->view.group->visible, "renderSkyWeather hides weather group");
    CHECK(!game.far->group->visible, "renderFarTerrain hides far terrain group");
    CHECK(!game.props->treeModels.group->visible && !game.props->parked.expGroup->visible && !game.props->lookGroup->visible,
          "renderProps/renderTrees hide prop groups");
    CHECK(!game.grass->enabled(), "renderGrass disables grass renderer");

    tog.resetToDefaults();
    picture();
    picture();
    CHECK(game.app.scene->fog == game.app.sky.fog && !game.devFogHidden_, "Fog kill-switch restores exact shared fog object");
    CHECK(game.app.tiles->group->visible, "renderTerrain restores tiles group");
    CHECK(game.landmarks->layerVisible(), "renderLandmarks restores landmark layer");
    CHECK(game.actors->group->visible && game.actors->people->group->visible, "Traffic & pedestrian groups restored");
    CHECK(game.railActors->group->visible, "renderRail restores rail actors");
    CHECK(game.app.sky.dome->visible, "renderSkyWeather restores sky dome");
    CHECK(game.outdoors && game.outdoors->view.group->visible, "renderSkyWeather restores weather group");
    CHECK(game.far->group->visible, "renderFarTerrain restores far terrain group");
    CHECK(game.props->treeModels.group->visible && game.props->parked.expGroup->visible && game.props->lookGroup->visible,
          "renderProps/renderTrees restore prop groups");
    CHECK(game.grass->enabled() == grassBase, "renderGrass restores baseline enabled state");
    CHECK(game.devSavedVis_.empty(), "Saved tile visibility entries cleared once all render toggles restored");
  }

  // Reset all via DOM button (also exercises onResetAll callback).
  {
    game.devTools->toggles().debugMode = RenderDebugMode::Depth;
    picture();
    const dom::El resetBtn = game.devTools->root().querySelector("button[data-key='resetAll']");
    CHECK(static_cast<bool>(resetBtn), "Reset All button present");
    if (resetBtn) {
      resetBtn.click();
      CHECK(game.devTools->toggles().debugMode == RenderDebugMode::Off && std::abs(game.app.renderScale - 1.0) < 1e-6 &&
                std::abs(game.devTools->toggles().exposure - 0.85) < 1e-6,
            "Reset All restores DevTools defaults");
    }
    picture();
    CHECK(game.app.renderer.debug.mode == RenderDebugMode::Off, "Renderer debug mode Off after Reset All");
  }

  // ---- 5. Frozen vehicle physics + Step +1 Frame ----
  {
    game.app.canvas.focus();
    game.input->press("KeyW", true);
    for (int i = 0; i < 90; i++) picture();
    CHECK(game.vehicle->speed > 1.0, "Vehicle accelerating before physics freeze (speed=%.2f m/s)", game.vehicle->speed);
    const double sx = game.mpos[0], sz = game.mpos[2], sy = game.mpos[1];
    const double spd0 = game.vehicle->speed;
    game.devTools->toggles().simVehiclePhysics = false;
    for (int i = 0; i < 12; i++) picture();
    const double mv = std::hypot(game.mpos[0] - sx, game.mpos[2] - sz);
    CHECK(mv < 1e-9 && std::abs(game.mpos[1] - sy) < 1e-9 && std::abs(game.vehicle->speed - spd0) < 1e-9,
          "simVehiclePhysics=false freezes vehicle motion (moved %.6f m, speed %.4f -> %.4f)", mv, spd0, game.vehicle->speed);
    CHECK(game.devTools->sparklineSamples() > 20, "DevTools sparkline collects frame history (%zu samples)", game.devTools->sparklineSamples());
    const double px = game.mpos[0], pz = game.mpos[2], pspd = game.vehicle->speed;
    game.devTools->requestSingleStep();
    picture();
    const double stepMove = std::hypot(game.mpos[0] - px, game.mpos[2] - pz);
    const double spdAfterStep = game.vehicle->speed;
    CHECK(stepMove > 1e-6 || std::abs(spdAfterStep - pspd) > 1e-6,
          "requestSingleStep advances exactly one frame while frozen (moved %.6f m, speed %.4f -> %.4f)", stepMove, pspd, spdAfterStep);
    for (int i = 0; i < 6; i++) picture();
    CHECK(std::abs(game.vehicle->speed - spdAfterStep) < 1e-9,
          "Frozen again after single step (speed %.4f -> %.4f)", spdAfterStep, game.vehicle->speed);
    const double fx2 = game.mpos[0], fz2 = game.mpos[2];
    for (int i = 0; i < 5; i++) picture();
    CHECK(std::hypot(game.mpos[0] - fx2, game.mpos[2] - fz2) < 1e-9, "Vehicle stays frozen after single step");
    game.devTools->toggles().simVehiclePhysics = true;
    for (int i = 0; i < 30; i++) picture();
    CHECK(std::hypot(game.mpos[0] - fx2, game.mpos[2] - fz2) > 0.05, "Vehicle moves again after re-enabling simVehiclePhysics");
    game.input->press("KeyW", false);
    game.input->press("KeyS", true);
    for (int i = 0; i < 240 && std::abs(game.vehicle->speed) > 0.05; i++) picture();
    game.input->press("KeyS", false);
  }

  // Close DevTools before crash inspector tests.
  if (game.devTools->isOpen()) {
    game.input->press("F11", true);
    game.input->press("F11", false);
  }
  CHECK(!game.devTools->isOpen(), "DevTools closed before crash inspector checks");
  CHECK(game.crashInspectorBtn.hidden(), "Crash inspector floating trigger hidden initially");

  // ---- 6. Crash Destruction Inspector end-to-end (F12 / Shift+F8 / floating button) ----
  {
    CrashTestConfig cfg;
    cfg.obstacle = "concreteWall";
    cfg.vehicleSpeedKmh = 70;
    // Find a heading with a clear runway ahead (same probe as game_crashtest_test).
    {
      const CrashTestPlan plan = crashTestPlan(cfg);
      std::array<double, 3> at{};
      game.vehicle->getModelPosition(at.data());
      const double yaw0 = game.vehicle->yaw;
      bool found = false;
      for (int k = 0; k < 16 && !found; k++) {
        const double yaw = yaw0 + k * (2 * M_PI / 16);
        game.vehicle->teleport(at[0], at[1] + 0.05, at[2], yaw);
        game.vehicle->resetDrivetrain(true);
        for (int i = 0; i < 2; i++) picture();
        found = game.crashTestBlockedAt(plan) < 0;
      }
      CHECK(found, "Found clear crash-test runway heading");
    }
    game.startCrashTest(cfg);
    CHECK(game.state == "drive" && game.crashTest && game.crashTest->active, "Crash test started (state=%s)", game.state.c_str());
    for (int i = 0; i < 900 && !game.crashTest->impacted; i++) picture();
    CHECK(game.crashTest->impacted, "Crash test wall impact reached");
    for (int i = 0; i < 120; i++) picture();
    CHECK(game.crashInspector->frameCount() > 20, "Crash inspector recorded timeline frames (%zu)", game.crashInspector->frameCount());
    CHECK(game.crashInspector->hasRecordedImpact() && !game.crashInspector->events().empty(),
          "Crash inspector detected impact event & events (%zu events, peak %.0f G)", game.crashInspector->events().size(), game.crashInspector->peakImpactG());
    CHECK(game.crashInspector->rig() == game.damageRig.get(), "Crash inspector attached to live damage rig");
    CHECK(!game.crashInspectorBtn.hidden(), "Floating Inspect Crash button shown after crash test frames recorded");

    // F12 opens panel & enters inspect mode
    game.input->press("F12", true);
    game.input->press("F12", false);
    CHECK(game.crashInspectorPanel->isOpen() && game.crashInspector->isInspecting(), "F12 opens crash inspector & enters inspect mode");
    CHECK(game.crashInspectorBtn.hidden(), "Floating trigger hidden while inspector open");
    CHECK(game.damageRig && game.damageRig->inspectorActive(), "Damage rig inspector view enabled");

    // Vehicle physics frozen while inspecting
    const double fx = game.mpos[0], fz = game.mpos[2], fspd = game.vehicle->speed;
    for (int i = 0; i < 8; i++) picture();
    CHECK(std::hypot(game.mpos[0] - fx, game.mpos[2] - fz) < 1e-9 && std::abs(game.vehicle->speed - fspd) < 1e-9,
          "Vehicle physics frozen while crash inspector active");

    // F12 closes panel, restores rig & camera state cleanly
    game.input->press("F12", true);
    game.input->press("F12", false);
    CHECK(!game.crashInspectorPanel->isOpen() && !game.crashInspector->isInspecting(), "Second F12 closes inspector");
    CHECK(game.damageRig && !game.damageRig->inspectorActive() && !game.damageRig->inspectorXrayShell() && !game.damageRig->inspectorJBeamCageVisible(),
          "Closing inspector restores rig materials/overlays");
    CHECK(!game.crashInspectCamReady_, "Inspector camera state reset on close");
    picture();
    CHECK(!game.crashInspectorBtn.hidden(), "Floating trigger visible again after closing inspector");

    // Shift+F8 backup hotkey opens panel WITHOUT toggling crash-test slow-mo
    const double tsBefore = game.crashTest->config.timeScale;
    dom::Event shiftF8;
    shiftF8.type = "keydown";
    shiftF8.code = "F8";
    shiftF8.shiftKey = true;
    dom::native::dispatch(dom::body(), shiftF8);
    CHECK(game.crashInspectorPanel->isOpen() && game.crashInspector->isInspecting(), "Shift+F8 opens crash inspector");
    CHECK(std::abs(game.crashTest->config.timeScale - tsBefore) < 1e-9, "Shift+F8 does not trigger slowMo (timeScale=%.2f)", game.crashTest->config.timeScale);

    // Plain F8 still cycles crash-test slow motion while inspector open (and does not toggle inspector)
    game.input->press("F8", true);
    game.input->press("F8", false);
    CHECK(std::abs(game.crashTest->config.timeScale - 0.25) < 1e-9 && game.crashInspectorPanel->isOpen(),
          "Plain F8 still cycles slowMo without closing inspector (%.2fx)", game.crashTest->config.timeScale);
    game.input->press("F8", true);
    game.input->press("F8", false);
    game.input->press("F8", true);
    game.input->press("F8", false);
    CHECK(std::abs(game.crashTest->config.timeScale - 1.0) < 1e-9, "SlowMo cycled back to 1.0x");

    // Scrubbing backwards/forwards through panel buttons + rig state restore
    const int total = static_cast<int>(game.crashInspector->frameCount());
    game.crashInspectorPanel->endBtn().click();
    CHECK(game.crashInspector->playhead() == total - 1, "End button jumps to last recorded frame (%d)", game.crashInspector->playhead());
    const double endDisp = game.damageRig->jbeam().cascade().maxNodeDisp;
    CHECK(endDisp > 0.03, "Post-impact frame shows JBeam crush (%.3f m)", endDisp);
    game.crashInspectorPanel->startBtn().click();
    CHECK(game.crashInspector->playhead() == 0, "Start button jumps to frame 0");
    const double startDisp = game.damageRig->jbeam().cascade().maxNodeDisp;
    CHECK(startDisp < 1e-6, "Frame 0 restores pristine JBeam state (maxDisp=%.6f m)", startDisp);
    game.crashInspectorPanel->nextBtn().click();
    game.crashInspectorPanel->nextBtn().click();
    CHECK(game.crashInspector->playhead() == 2, "Next button steps forward to frame 2 (%d)", game.crashInspector->playhead());
    game.crashInspectorPanel->prevBtn().click();
    CHECK(game.crashInspector->playhead() == 1, "Prev button steps back to frame 1 (%d)", game.crashInspector->playhead());
    game.crashInspectorPanel->endBtn().click();
    CHECK(game.crashInspector->playhead() == total - 1, "Returned to end frame (%d)", game.crashInspector->playhead());

    // Component selection: Radiator -> Engine -> WholeCar + focus camera orbits on selected component
    const auto clickComp = [&](const char* key) -> bool {
      const dom::El b = game.crashInspectorPanel->rootEl().querySelector(std::string(".ci-comp-pill[data-component=\"") + key + "\"]");
      if (!b) return false;
      b.click();
      return true;
    };
    CHECK(clickComp("radiator"), "Radiator component pill present");
    CHECK(game.crashInspector->selectedComponent() == CrashComponentId::Radiator && game.damageRig->inspectorFocus() == CrashComponentId::Radiator &&
              game.damageRig->inspectorXrayShell(),
          "Selecting Radiator focuses internal component & auto-enables X-Ray shell");
    picture();
    const Vector3 radLocal = game.crashInspector->cameraTargetLocal();
    Vector3 radTarget = radLocal;
    radTarget.applyQuaternion(game.car.root->quaternion).add(game.car.root->position);
    const double radDist = game.app.camera->position.distanceTo(radTarget);
    CHECK(std::abs(radDist - game.crashInspector->cameraTargetDistance()) < 0.05,
          "Focus camera snaps to Radiator target at distance %.2f m (wanted %.2f, got %.3f)",
          game.crashInspector->cameraTargetDistance(), game.crashInspector->cameraTargetDistance(), radDist);
    const Vector3 camFwd = Vector3(0, 0, -1).applyQuaternion(game.app.camera->quaternion);
    Vector3 toTarget = radTarget;
    toTarget.sub(game.app.camera->position).normalize();
    CHECK(camFwd.dot(toTarget) > 0.99, "Focus camera looks straight at Radiator component (dot=%.4f)", camFwd.dot(toTarget));

    CHECK(clickComp("engine"), "Engine component pill present");
    CHECK(game.crashInspector->selectedComponent() == CrashComponentId::Engine && game.damageRig->inspectorFocus() == CrashComponentId::Engine,
          "Selecting Engine focuses engine component");
    picture();
    const Vector3 engLocal = game.crashInspector->cameraTargetLocal();
    Vector3 engTarget = engLocal;
    engTarget.applyQuaternion(game.car.root->quaternion).add(game.car.root->position);
    const double engDist = game.app.camera->position.distanceTo(engTarget);
    CHECK(std::abs(engDist - game.crashInspector->cameraTargetDistance()) < 0.05, "Focus camera orbits onto Engine (dist=%.3f m)", engDist);
    CHECK(engTarget.distanceTo(radTarget) > 0.1, "Engine focus target distinct from Radiator target (%.2f m apart)", engTarget.distanceTo(radTarget));

    CHECK(clickComp("whole_car"), "WholeCar component pill present");
    CHECK(game.crashInspector->selectedComponent() == CrashComponentId::WholeCar && !game.damageRig->inspectorXrayShell(),
          "Selecting WholeCar disables X-Ray shell");
    picture();
    const Vector3 wholeLocal = game.crashInspector->cameraTargetLocal();
    Vector3 wholeTarget = wholeLocal;
    wholeTarget.applyQuaternion(game.car.root->quaternion).add(game.car.root->position);
    const double wholeDist = game.app.camera->position.distanceTo(wholeTarget);
    CHECK(std::abs(wholeDist - 5.4) < 0.05 && std::abs(wholeDist - game.crashInspector->cameraTargetDistance()) < 0.05,
          "WholeCar focus camera pulls back to %.2f m (got %.3f)", game.crashInspector->cameraTargetDistance(), wholeDist);

    // Playback: 1x speed advances playhead via panel->update(dt) in frozen stepDrive
    game.crashInspectorPanel->startBtn().click();
    const dom::El sp1 = game.crashInspectorPanel->rootEl().querySelector(".ci-speed-btn[data-speed=\"1x\"]");
    CHECK(static_cast<bool>(sp1), "1x playback speed pill present");
    if (sp1) sp1.click();
    game.crashInspectorPanel->playBtn().click();
    CHECK(game.crashInspector->isPlaying(), "Play button starts timeline playback");
    for (int i = 0; i < 8; i++) picture();
    const int pAfterPlay = game.crashInspector->playhead();
    CHECK(pAfterPlay > 0 && pAfterPlay < total - 1, "Playback advanced playhead in frozen inspector (frame %d)", pAfterPlay);
    game.crashInspectorPanel->playBtn().click();
    CHECK(!game.crashInspector->isPlaying(), "Play button pauses timeline playback");

    // Close via panel Close button, then reopen via floating trigger button
    game.crashInspectorPanel->closeBtn().click();
    CHECK(!game.crashInspectorPanel->isOpen() && !game.crashInspector->isInspecting(), "Panel Close button exits inspect mode");
    CHECK(!game.damageRig->inspectorActive(), "Rig overlays hidden after panel Close");
    picture();
    CHECK(!game.crashInspectorBtn.hidden(), "Floating trigger visible after panel close while crash test active");
    game.crashInspectorBtn.click();
    CHECK(game.crashInspectorPanel->isOpen() && game.crashInspector->isInspecting(), "Floating Inspect Crash button opens panel");

    // repairVehicle clears timeline, closes panel and restores rig cleanly
    game.repairVehicle();
    CHECK(!game.crashInspectorPanel->isOpen() && !game.crashInspector->isInspecting(), "repairVehicle closes crash inspector");
    CHECK(game.crashInspector->frameCount() == 0 && game.crashInspector->events().empty(), "repairVehicle clears recorded timeline");
    CHECK(game.damageRig && !game.damageRig->inspectorActive(), "repairVehicle restores rig cleanly");
    CHECK(game.crashInspectorBtn.hidden(), "Floating trigger hidden after repair clears timeline");
    CHECK(game.crashInspector->isRecording(), "Inspector ready to record again after repair");

    // startCrashTest resets existing timeline immediately
    game.startCrashTest(cfg);
    CHECK(game.crashInspector->frameCount() == 0 && !game.crashInspectorPanel->isOpen() && !game.crashInspector->isInspecting(),
          "startCrashTest resets crash inspector timeline & state");
  }

  if (failures) {
    std::printf("game_devtools_inspector_test: %d failed\n", failures);
    return 1;
  }
  std::printf("game_devtools_inspector_test: ok\n");
  return 0;
}
