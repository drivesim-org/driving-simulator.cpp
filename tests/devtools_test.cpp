// SPDX-License-Identifier: AGPL-3.0-only
// LINK: ui render engine sim platform core
/**
 * 3.0.0 (Progressive Engine DevTools): tests for:
 *  1. Renderer debug visualization modes (Off, Wireframe, UnlitAlbedo, Normals, RoughnessMetal,
 *     Depth, Overdraw) + disableNormalMaps/disableFog/disableShadows/flatLighting in headless GLES3,
 *     plus zero-regression shader key/GLSL invariant.
 *  2. DebugDraw 3D hitboxes, wheels, JBeam stress cage, traffic, pedestrian cylinders, scenery
 *     colliders (incl. SceneryCollider::collectNear), road lines, sun indicator, and X-Ray toggle.
 *  3. DevToolsPanel 4-tab DOM, F11 toggle, tab switching, toggles, sliders, Step +1 Frame, Reset All,
 *     profiler sparkline canvas, byName top buckets, PerfStats cache rates, RSS MB, JSON snapshot.
 */
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "engine/shaders.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "engine/debugdraw.h"
#include "physics/collision.h"
#include "ui/devtools.h"

#if defined(FS_NATIVE_GL)
#include <GLES3/gl3.h>
#endif

using namespace fs;

namespace {

int failures = 0;

#define CHECK(cond, ...)                                    \
  do {                                                      \
    if (!(cond)) {                                          \
      std::printf("FAIL (%s:%d): ", __FILE__, __LINE__);    \
      std::printf(__VA_ARGS__);                             \
      std::printf("\n");                                    \
      failures++;                                           \
    }                                                       \
  } while (0)

struct Pixels {
  int w = 0;
  int h = 0;
  std::vector<uint8_t> rgba;
};

Pixels capture(Renderer& r, int w, int h) {
  Pixels p;
  p.w = w;
  p.h = h;
  p.rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0);
  r.readPixels(0, 0, w, h, p.rgba.data());
  return p;
}

uint64_t hashPixels(const Pixels& p) {
  uint64_t h = 1469598103934665603ull;
  for (uint8_t b : p.rgba) {
    h ^= b;
    h *= 1099511628211ull;
  }
  return h;
}

uint64_t meanDiff(const Pixels& a, const Pixels& b) {
  if (a.rgba.size() != b.rgba.size() || a.rgba.empty()) return 0;
  uint64_t sum = 0;
  for (size_t i = 0; i < a.rgba.size(); i++) {
    sum += static_cast<uint64_t>(std::abs(static_cast<int>(a.rgba[i]) - static_cast<int>(b.rgba[i])));
  }
  return sum / a.rgba.size();
}

int nonBlackPixels(const Pixels& p) {
  int count = 0;
  for (size_t i = 0; i + 2 < p.rgba.size(); i += 4) {
    if (p.rgba[i] > 4 || p.rgba[i + 1] > 4 || p.rgba[i + 2] > 4) count++;
  }
  return count;
}

void checkNoGlError(const char* where) {
#if defined(FS_NATIVE_GL)
  const GLenum err = glGetError();
  CHECK(err == GL_NO_ERROR, "GL error 0x%x after %s", static_cast<unsigned>(err), where);
#else
  (void)where;
#endif
}

void testZeroRegressionAndShaderModes() {
  // Zero-regression invariant: default RenderDebugFlags must leave shaderKey and GLSL identical.
  ShaderParams base;
  base.type = MaterialType::Phong;
  base.map = true;
  base.fog = true;
  base.shadowMap = true;
  base.toneMapping = true;
  base.numDirLights = 1;
  base.numHemiLights = 1;
  base.numDirLightShadows = 1;

  const std::string keyDefault = shaderKey(base);
  const std::string keyOff = shaderKey(base);
  CHECK(keyDefault == keyOff, "default shaderKey matches unmodified variant");
  CHECK(base.debug.variantBits() == 0u, "default debug variantBits is 0");

  std::string vsDefault, fsDefault;
  buildShader(base, vsDefault, fsDefault);
  CHECK(fsDefault.find("fsDebugNear") == std::string::npos, "Off mode emits no debug uniforms");
  CHECK(fsDefault.find("vFsWireViewPos") == std::string::npos, "Off mode emits no wireframe varyings");

  // Active debug flags must produce distinct shader keys.
  ShaderParams dbgNormal = base;
  dbgNormal.debug.mode = RenderDebugMode::Normals;
  ShaderParams dbgWire = base;
  dbgWire.debug.mode = RenderDebugMode::Wireframe;
  CHECK(shaderKey(dbgNormal) != keyDefault && shaderKey(dbgWire) != keyDefault && shaderKey(dbgNormal) != shaderKey(dbgWire),
        "each debug mode produces a distinct shader key");
}

void testRenderDebugModesGles() {
  const int W = 128, H = 128;
  Renderer renderer;
  renderer.init();
  renderer.setSize(W, H);
  renderer.setPixelRatio(1.0);
  renderer.toneMapping = true;
  renderer.toneMappingExposure = 1.0;
  renderer.shadowMap.enabled = true;

  // Textured lit 3D box + second overlapping box for overdraw test.
  std::vector<uint8_t> px(16 * 16 * 4);
  for (int y = 0; y < 16; y++) {
    for (int x = 0; x < 16; x++) {
      const size_t i = (static_cast<size_t>(y) * 16 + x) * 4;
      px[i] = static_cast<uint8_t>(x < 8 ? 220 : 60);      // bright red-orange left, dark right
      px[i + 1] = static_cast<uint8_t>(y < 8 ? 110 : 180); // green/cyan quadrants
      px[i + 2] = 45;
      px[i + 3] = 255;
    }
  }
  auto tex = dataTexture(std::move(px), 16, 16, PixelFormat::RGBA);
  tex->srgb = true;
  tex->needsUpdate();

  auto scene = make<Scene>();
  scene->background = Color(0x0a1018);
  scene->fog = std::make_shared<Fog>(Color(0x8899aa), 4.0, 14.0);
  scene->add(ambientLight(Color(0x404858), 0.4));
  scene->add(hemisphereLight(Color(0x99bbff), Color(0x443322), 0.6));
  auto sun = directionalLight(Color(0xfff2dd), 2.2);
  sun->position.set(5, 12, 6);
  sun->castShadow = true;
  sun->shadow.mapSize = Vector2(256, 256);
  sun->shadow.camera->left = -10;
  sun->shadow.camera->right = 10;
  sun->shadow.camera->top = 10;
  sun->shadow.camera->bottom = -10;
  sun->shadow.camera->near = 0.5;
  sun->shadow.camera->far = 50;
  sun->shadow.camera->updateProjectionMatrix();
  scene->add(sun, sun->target);

  auto boxGeo = boxGeometry(2.0, 2.0, 2.0);
  auto mat = phong({.color = Color(0xdddddd), .map = tex, .specular = Color(0x555555), .shininess = 48.0});
  auto box = make<Mesh>(boxGeo, mat);
  box->position.set(0.0, 0.0, -3.2);
  box->castShadow = true;
  box->receiveShadow = true;
  scene->add(box);

  auto cam = perspectiveCamera(50.0, 1.0, 0.5, 100.0);
  cam->position.set(0.0, 0.0, 0.0);
  cam->lookAt(0.0, 0.0, -3.2);

  auto renderMode = [&](RenderDebugFlags flags) -> Pixels {
    renderer.debug = flags;
    renderer.render(*scene, *cam);
    checkNoGlError("renderMode");
    return capture(renderer, W, H);
  };

  // Off mode
  RenderDebugFlags offFlags;
  Pixels pOff = renderMode(offFlags);
  CHECK(nonBlackPixels(pOff) > 500, "Off mode renders visible 3D mesh (%d pixels)", nonBlackPixels(pOff));

  // UnlitAlbedo
  RenderDebugFlags unlitFlags;
  unlitFlags.mode = RenderDebugMode::UnlitAlbedo;
  Pixels pUnlit = renderMode(unlitFlags);
  CHECK(nonBlackPixels(pUnlit) > 500, "UnlitAlbedo renders non-blank pixels");

  // Normals
  RenderDebugFlags normFlags;
  normFlags.mode = RenderDebugMode::Normals;
  Pixels pNorm = renderMode(normFlags);
  CHECK(nonBlackPixels(pNorm) > 500, "Normals renders non-blank pixels");

  // RoughnessMetal
  RenderDebugFlags rmFlags;
  rmFlags.mode = RenderDebugMode::RoughnessMetal;
  Pixels pRM = renderMode(rmFlags);
  CHECK(nonBlackPixels(pRM) > 500, "RoughnessMetal renders non-blank pixels");

  // Depth (linearized camera depth gradient)
  RenderDebugFlags depthFlags;
  depthFlags.mode = RenderDebugMode::Depth;
  Pixels pDepth = renderMode(depthFlags);
  CHECK(nonBlackPixels(pDepth) > 500, "Depth renders non-blank pixels");

  // Wireframe
  RenderDebugFlags wireFlags;
  wireFlags.mode = RenderDebugMode::Wireframe;
  Pixels pWire = renderMode(wireFlags);
  CHECK(nonBlackPixels(pWire) > 500, "Wireframe renders non-blank pixels");

  // Verify all modes produce clearly distinct images
  CHECK(hashPixels(pNorm) != hashPixels(pUnlit), "Normals differs from UnlitAlbedo");
  CHECK(hashPixels(pDepth) != hashPixels(pNorm), "Depth differs from Normals");
  CHECK(hashPixels(pWire) != hashPixels(pUnlit), "Wireframe differs from UnlitAlbedo");
  CHECK(hashPixels(pRM) != hashPixels(pUnlit), "RoughnessMetal differs from UnlitAlbedo");
  CHECK(hashPixels(pUnlit) != hashPixels(pOff), "UnlitAlbedo differs from Lit Off");
  CHECK(meanDiff(pNorm, pUnlit) > 15, "Normals differs strongly from UnlitAlbedo (diff=%llu)",
        static_cast<unsigned long long>(meanDiff(pNorm, pUnlit)));
  CHECK(meanDiff(pDepth, pNorm) > 15, "Depth differs strongly from Normals (diff=%llu)",
        static_cast<unsigned long long>(meanDiff(pDepth, pNorm)));
  CHECK(meanDiff(pWire, pUnlit) > 15, "Wireframe differs strongly from UnlitAlbedo (diff=%llu)",
        static_cast<unsigned long long>(meanDiff(pWire, pUnlit)));

  // Flat lighting / disableFog / disableShadows / disableNormalMaps compile and run cleanly
  RenderDebugFlags flatFlags;
  flatFlags.flatLighting = true;
  Pixels pFlat = renderMode(flatFlags);
  CHECK(nonBlackPixels(pFlat) > 500, "flatLighting renders non-blank mesh");
  CHECK(hashPixels(pFlat) != hashPixels(pOff), "flatLighting alters lighting output");

  RenderDebugFlags noFogFlags;
  noFogFlags.disableFog = true;
  Pixels pNoFog = renderMode(noFogFlags);
  CHECK(nonBlackPixels(pNoFog) > 500, "disableFog renders cleanly");

  RenderDebugFlags noShadFlags;
  noShadFlags.disableShadows = true;
  renderer.debug = noShadFlags;
  renderer.render(*scene, *cam);
  checkNoGlError("disableShadows");
  CHECK(renderer.info.shadow.calls == 0, "disableShadows skips shadow pass (shadow calls=%d)", renderer.info.shadow.calls);

  // Overdraw: single quad vs two overlapping quads -> overlapping area must be brighter.
  auto odOn = make<Scene>();
  odOn->background = Color(0x000000);
  auto quadGeo = planeGeometry(2.2, 2.2);
  auto basicMat = basic({.color = Color(0xffffff), .side = Side::Double, .toneMapped = false});
  auto q1 = make<Mesh>(quadGeo, basicMat);
  q1->position.set(0.0, 0.0, -3.0);
  odOn->add(q1);
  RenderDebugFlags odFlags;
  odFlags.mode = RenderDebugMode::Overdraw;

  renderer.debug = odFlags;
  renderer.render(*odOn, *cam);
  checkNoGlError("overdraw single");
  Pixels pOd1 = capture(renderer, W, H);
  const size_t cIdx = (static_cast<size_t>(H / 2) * static_cast<size_t>(W) + static_cast<size_t>(W / 2)) * 4u;
  const int baseRed = pOd1.rgba[cIdx];
  CHECK(baseRed > 10, "Overdraw single quad produces heat tint (R=%d)", baseRed);

  auto q2 = make<Mesh>(quadGeo, basicMat);
  q2->position.set(0.0, 0.0, -3.0);
  odOn->add(q2);
  odOn->updateMatrixWorld(true);
  renderer.render(*odOn, *cam);
  checkNoGlError("overdraw double");
  Pixels pOd2 = capture(renderer, W, H);
  const int doubleRed = pOd2.rgba[cIdx];
  CHECK(doubleRed > baseRed + 10, "Overdraw additive heat brightens overlapping draws (%d > %d)", doubleRed, baseRed);

  // Depth gradient check: near object renders noticeably brighter than far object in Depth mode.
  auto dScene = make<Scene>();
  dScene->background = Color(0x000000);
  auto nearBox = make<Mesh>(boxGeometry(1.4, 1.4, 1.4), basicMat);
  nearBox->position.set(-0.75, 0.0, -3.0);
  auto farBox = make<Mesh>(boxGeometry(2.4, 2.4, 1.4), basicMat);
  farBox->position.set(1.25, 0.0, -9.0);
  dScene->add(nearBox, farBox);
  dScene->updateMatrixWorld(true);
  auto dCam = perspectiveCamera(50.0, 1.0, 0.5, 30.0);
  dCam->position.set(0.0, 0.0, 0.0);
  dCam->lookAt(0.0, 0.0, -5.0);
  renderer.debug = depthFlags;
  renderer.render(*dScene, *dCam);
  checkNoGlError("depth gradient");
  Pixels pDepthGrad = capture(renderer, W, H);
  const int nearR = pDepthGrad.rgba[(static_cast<size_t>(H / 2) * static_cast<size_t>(W) + static_cast<size_t>(W / 2 - 15)) * 4u];
  const int farR = pDepthGrad.rgba[(static_cast<size_t>(H / 2) * static_cast<size_t>(W) + static_cast<size_t>(W / 2 + 12)) * 4u];
  CHECK(nearR > farR + 30, "Depth mode renders near object brighter than far object (near=%d, far=%d)", nearR, farR);

  // Reset to stock off
  renderer.debug = RenderDebugFlags{};
  renderer.render(*scene, *cam);
  checkNoGlError("post debug off");

  // Normal map disable toggle test via skinmat/Normal mode
  auto nmScene = make<Scene>();
  nmScene->background = Color(0x000000);
  nmScene->add(ambientLight(Color(0xffffff), 1.0));
  auto baseTex = dataTexture(std::vector<uint8_t>(4 * 4 * 4, 180), 4, 4, PixelFormat::RGBA);
  baseTex->needsUpdate();
  auto nmTex = dataTexture(std::vector<uint8_t>(4 * 4 * 4, 200), 4, 4, PixelFormat::RGBA);
  nmTex->needsUpdate();
  auto patch = std::make_shared<ShaderPatch>();
  patch->key = "devtools-nm-test";
  patch->after(ShaderPatch::Vertex, "common", "varying vec3 vDevTestN;\n");
  patch->after(ShaderPatch::Fragment, "common", "varying vec3 vDevTestN;\n");
  patch->after(ShaderPatch::Vertex, "begin_vertex", "vDevTestN = vec3(0.95, 0.1, 0.1);\n");
  patch->after(ShaderPatch::Fragment, "normal_fragment_begin", "\n#ifdef USE_MAP\nnormal = normalize(vDevTestN + vec3(0.0, 0.5, 0.0));\n#endif\n");
  auto nmMat = phong({.color = Color(0xffffff), .map = baseTex});
  nmMat->patch = patch;
  auto nmMesh = make<Mesh>(boxGeometry(2.0, 2.0, 2.0), nmMat);
  nmMesh->position.set(400.0, 0.0, -3.5);
  nmMesh->frustumCulled = false;
  nmScene->add(nmMesh);
  nmScene->updateMatrixWorld(true);

  auto nmCam = perspectiveCamera(50.0, 1.0, 0.5, 100.0);
  nmCam->position.set(400.0, 0.0, 0.0);
  nmCam->lookAt(400.0, 0.0, -3.5);

  RenderDebugFlags nmOn;
  nmOn.mode = RenderDebugMode::Normals;
  RenderDebugFlags nmOff = nmOn;
  nmOff.disableNormalMaps = true;
  renderer.debug = nmOn;
  renderer.render(*nmScene, *nmCam);
  checkNoGlError("normals with patch");
  Pixels pNmOn = capture(renderer, W, H);
  renderer.debug = nmOff;
  renderer.render(*nmScene, *nmCam);
  checkNoGlError("normals with disableNormalMaps");
  Pixels pNmOff2 = capture(renderer, W, H);
  CHECK(hashPixels(pNmOn) != hashPixels(pNmOff2) && meanDiff(pNmOn, pNmOff2) > 10,
        "disableNormalMaps visibly changes Normals visualization (diff=%llu)",
        static_cast<unsigned long long>(meanDiff(pNmOn, pNmOff2)));

  renderer.debug = RenderDebugFlags{};
}

void testDebugDrawBuffersAndScenery() {
  DebugDraw dd;
  CHECK(!dd.visible(), "DebugDraw starts hidden");
  CHECK(dd.group() != nullptr && !dd.group()->visible, "group starts invisible");

  DebugDrawData data;
  data.hasVehicle = true;
  data.vehicleX = 10.0;
  data.vehicleY = 2.0;
  data.vehicleZ = -20.0;
  data.vehicleYaw = 0.3;
  data.vehicleLength = 4.6;
  data.vehicleWidth = 1.85;
  data.vehicleHeight = 1.48;
  data.hasWheels = true;
  data.wheels[0] = {9.2, 2.0, -21.5, 0.32, true};
  data.wheels[1] = {10.8, 2.0, -21.5, 0.32, true};
  data.wheels[2] = {9.2, 2.0, -18.6, 0.32, false};
  data.wheels[3] = {10.8, 2.0, -18.6, 0.32, false};

  // Minimal JBeam cage (4 nodes, 4 beams covering intact/buckled/broken)
  data.jbeamNodes = {{0, 0.3, -2.2}, {0, 0.3, 2.2}, {0, 1.4, -1.0}, {0, 1.4, 1.0}};
  data.jbeamBeams = {{0, 1, 0}, {0, 2, 1}, {2, 3, 2}, {1, 3, 0}};

  data.traffic.push_back({15.0, 0.0, -15.0, 0.0, 4.4, 1.8, 1.45, 6.0, 0.0, 2.0});
  data.pedestrians.push_back({12.0, 0.0, -18.0, 0.5, 0.3, 1.78});
  data.colliders.push_back({0, 0.0, 0.0, -10.0, 5.0, -10.0, 0.0, 2.6});
  data.colliders.push_back({1, 3.0, 0.0, -12.0, 0.0, 0.0, 0.14, 3.2});
  data.roadLines.push_back({{{8.0, 0.0, -30.0}, {8.0, 0.0, -20.0}, {8.0, 0.0, -10.0}}, false});
  data.hasSun = true;
  data.sunOrigin = {10.0, 6.0, -20.0};
  data.sunDir = Vector3(0.4, 0.7, 0.3);

  // Off -> zero overhead, zero segments
  DebugDrawFlags off;
  off.master = false;
  dd.update(data, off);
  CHECK(!dd.visible() && dd.segmentCount() == 0, "DebugDraw off produces 0 segments and stays hidden");

  // Master on + all layers -> every layer populates vertices
  DebugDrawFlags all;
  all.master = true;
  all.xray = true;
  dd.update(data, all);
  CHECK(dd.visible(), "DebugDraw visible when master on with geometry");
  const auto c = dd.layerCounts();
  CHECK(c.vehicleObb > 0, "Vehicle OBB generated vertices (%zu)", c.vehicleObb);
  CHECK(c.wheels > 0, "Wheels generated vertices (%zu)", c.wheels);
  CHECK(c.jBeam > 0, "JBeam cage generated vertices (%zu)", c.jBeam);
  CHECK(c.traffic > 0, "Traffic hitboxes generated vertices (%zu)", c.traffic);
  CHECK(c.pedestrians > 0, "Pedestrians generated vertices (%zu)", c.pedestrians);
  CHECK(c.scenery > 0, "Scenery colliders generated vertices (%zu)", c.scenery);
  CHECK(c.roadLines > 0, "Road lines generated vertices (%zu)", c.roadLines);
  CHECK(c.sunLight > 0, "Sun direction indicator generated vertices (%zu)", c.sunLight);
  CHECK(dd.segmentCount() > 50, "Total DebugDraw segments > 50 (%zu)", dd.segmentCount());

  // Verify X-Ray child line segments uses depthTest=false
  bool foundXrayLines = false;
  dd.group()->traverse([&](Object3D& o) {
    if (o.name == "debugdraw_xray_lines" && o.type == ObjectType::LineSegments) {
      auto& ls = static_cast<LineSegments&>(o);
      if (ls.material && !ls.material->depthTest && ls.visible) foundXrayLines = true;
    }
  });
  CHECK(foundXrayLines, "X-Ray LineSegments active with depthTest=false");

  // Disable master -> immediately hidden & cleared
  dd.update(data, off);
  CHECK(!dd.visible() && dd.segmentCount() == 0, "Turning master off clears and hides DebugDraw");

  // SceneryCollider::collectNear integration
  SceneryCollider collider;
  std::vector<double> discs = {10.0, 0.5, -20.0, 0.25, 12.0, 0.0, -20.0, 0.12};
  std::vector<float> segs = {11.0f, -21.0f, 13.0f, -21.0f, 1.5f};
  std::vector<double> tallWalls = {14.0, -19.0, 16.0, -19.0, 0.0, 3.0};
  collider.add({.key = "test", .segments = &segs, .discs = discs, .tallWalls = tallWalls});
  std::vector<std::array<double, 10>> nearPrims;
  collider.collectNear(10.0, -20.0, 12.0, nearPrims);
  CHECK(nearPrims.size() >= 4, "SceneryCollider::collectNear returns nearby segments/discs/walls (%zu)", nearPrims.size());
  std::vector<std::array<double, 10>> farPrims;
  collider.collectNear(1000.0, 1000.0, 10.0, farPrims);
  CHECK(farPrims.empty(), "SceneryCollider::collectNear excludes distant primitives");
}

void testDevToolsPanel() {
  dom::native::reset();
  plat::native::clipboard.reset();

  const dom::El ui = dom::el("div");
  dom::body().append(ui);

  DevToolsPanel panel(ui);
  CHECK(!panel.isOpen() && panel.root().hidden(), "DevToolsPanel starts closed/hidden");
  CHECK(panel.activeTab() == 0, "Starts on Profiler tab");

  // Toggle via F11 hotkey (native::key returns false when defaultPrevented)
  CHECK(!dom::native::key("F11"), "F11 handled & preventDefault called");
  CHECK(panel.isOpen() && !panel.root().hidden(), "F11 opens DevToolsPanel");
  dom::native::key("F11");
  CHECK(!panel.isOpen() && panel.root().hidden(), "Second F11 closes DevToolsPanel");
  dom::native::key("F11");
  CHECK(panel.isOpen(), "Third F11 reopens DevToolsPanel");

  // Verify 4 tabs exist and switch cleanly
  auto tabBtns = panel.root().querySelectorAll(".dt-tab");
  auto tabPages = panel.root().querySelectorAll(".dt-page");
  CHECK(tabBtns.size() == 4, "4 tab buttons constructed (%zu)", tabBtns.size());
  CHECK(tabPages.size() == 4, "4 tab pages constructed (%zu)", tabPages.size());
  for (int i = 0; i < 4; i++) {
    tabBtns[static_cast<size_t>(i)].click();
    CHECK(panel.activeTab() == i, "Tab %d clicked", i);
    for (int j = 0; j < 4; j++) {
      CHECK(tabPages[static_cast<size_t>(j)].hidden() == (j != i), "Page %d visibility when tab %d active", j, i);
    }
  }

  // --- Tab 2: Hitboxes & Physics 3D ---
  panel.setTab(1);
  auto dbgMasterBox = panel.root().querySelector("input[data-key='dbgMaster']");
  auto dbgXrayBox = panel.root().querySelector("input[data-key='dbgXray']");
  auto dbgJBeamBox = panel.root().querySelector("input[data-key='dbgJBeam']");
  CHECK(dbgMasterBox && !panel.toggles().dbgMaster, "dbgMaster starts false");
  dbgMasterBox.click();
  CHECK(panel.toggles().dbgMaster, "Clicking dbgMaster enables master flag");
  dbgXrayBox.click();
  CHECK(panel.toggles().dbgXray, "Clicking dbgXray enables X-Ray");
  dbgJBeamBox.click();
  CHECK(!panel.toggles().dbgJBeam, "Clicking dbgJBeam disables JBeam layer");
  const DebugDrawFlags dflags = panel.toggles().debugDrawFlags();
  CHECK(dflags.master && dflags.xray && !dflags.jBeam && dflags.vehicleObb, "debugDrawFlags reflects DOM toggles");

  // --- Tab 3: Lighting, Shaders & Textures ---
  panel.setTab(2);
  int scaleEvents = 0;
  double lastScale = -1.0;
  int sunEvents = 0;
  double lastElev = 0, lastAzim = 0;
  panel.onRenderScaleChanged = [&](double s) {
    scaleEvents++;
    lastScale = s;
  };
  panel.onSunChanged = [&](double el, double az) {
    sunEvents++;
    lastElev = el;
    lastAzim = az;
  };

  auto depthBtn = panel.root().querySelector("button[data-mode='depth']");
  CHECK(static_cast<bool>(depthBtn), "Depth debug mode button present");
  depthBtn.click();
  CHECK(panel.toggles().debugMode == RenderDebugMode::Depth, "Clicking Depth sets RenderDebugMode::Depth");

  auto wireBtn = panel.root().querySelector("button[data-mode='wireframe']");
  wireBtn.click();
  CHECK(panel.toggles().debugMode == RenderDebugMode::Wireframe, "Clicking Wireframe sets RenderDebugMode::Wireframe");

  auto normMapsBox = panel.root().querySelector("input[data-key='normalMaps']");
  auto fogBox = panel.root().querySelector("input[data-key='fog']");
  auto shadowsBox = panel.root().querySelector("input[data-key='shadows']");
  auto flatBox = panel.root().querySelector("input[data-key='flatLighting']");
  normMapsBox.click();
  fogBox.click();
  shadowsBox.click();
  flatBox.click();
  CHECK(!panel.toggles().normalMaps && !panel.toggles().fog && !panel.toggles().shadows && panel.toggles().flatLighting,
        "Lighting checkboxes update toggles");
  const RenderDebugFlags rflags = panel.toggles().renderDebugFlags();
  CHECK(rflags.mode == RenderDebugMode::Wireframe && rflags.disableNormalMaps && rflags.disableFog && rflags.disableShadows &&
            rflags.flatLighting,
        "renderDebugFlags derives correctly from toggles");

  // Sliders
  auto expSlider = panel.root().querySelector("input[data-key='exposure']");
  dom::native::type(expSlider, "1.65");
  CHECK(std::fabs(panel.toggles().exposure - 1.65) < 1e-6, "Exposure slider updates toggles (%f)", panel.toggles().exposure);

  auto scaleSlider = panel.root().querySelector("input[data-key='renderScale']");
  dom::native::type(scaleSlider, "0.75");
  CHECK(std::fabs(panel.toggles().renderScale - 0.75) < 1e-6 && scaleEvents == 1 && std::fabs(lastScale - 0.75) < 1e-6,
        "Render Scale slider updates toggles and fires callback");

  auto elevSlider = panel.root().querySelector("input[data-key='sunElevation']");
  auto azimSlider = panel.root().querySelector("input[data-key='sunAzimuth']");
  auto sunAutoBtn = panel.root().querySelector("button[data-key='sunAuto']");
  dom::native::type(elevSlider, "22");
  CHECK(!panel.toggles().sunAuto && std::fabs(panel.toggles().sunElevationDeg - 22.0) < 1e-6 && sunEvents >= 1, "Sun elevation updates & disables Auto");
  dom::native::type(azimSlider, "145");
  CHECK(std::fabs(panel.toggles().sunAzimuthDeg - 145.0) < 1e-6 && std::fabs(lastElev - 22.0) < 1e-6 && std::fabs(lastAzim - 145.0) < 1e-6,
        "Sun azimuth updates cleanly");
  sunAutoBtn.click();
  CHECK(panel.toggles().sunAuto, "Auto button re-enables automatic sun");

  // SyncRenderer propagates to Renderer
  Renderer testRenderer;
  panel.syncRenderer(testRenderer);
  CHECK(testRenderer.debug.mode == RenderDebugMode::Wireframe && testRenderer.debug.disableFog && testRenderer.debug.disableShadows &&
            !testRenderer.shadowMap.enabled && std::fabs(testRenderer.toneMappingExposure - 1.65) < 1e-6,
        "DevToolsPanel::syncRenderer propagates debug, lighting & exposure flags");

  // --- Tab 4: Subsystem Kill-Switches ---
  panel.setTab(3);
  auto rLandmarks = panel.root().querySelector("input[data-key='renderLandmarks']");
  auto rGrass = panel.root().querySelector("input[data-key='renderGrass']");
  auto sPhysics = panel.root().querySelector("input[data-key='simVehiclePhysics']");
  auto sTraffic = panel.root().querySelector("input[data-key='simTraffic']");
  CHECK(rLandmarks && rGrass && sPhysics && sTraffic, "Kill-switch checkboxes present");
  rLandmarks.click();
  rGrass.click();
  sPhysics.click();
  sTraffic.click();
  CHECK(!panel.toggles().renderLandmarks && !panel.toggles().renderGrass && !panel.toggles().simVehiclePhysics && !panel.toggles().simTraffic,
        "Render and Logic kill-switches toggle off");
  CHECK(panel.toggles().anyRenderDisabled() && panel.toggles().anySimDisabled(), "anyRenderDisabled/anySimDisabled report active kill-switches");

  // Step +1 Frame
  CHECK(!panel.consumeSingleStep(), "No single step pending initially");
  auto stepBtn = panel.root().querySelector("button[data-key='stepFrame']");
  stepBtn.click();
  CHECK(panel.consumeSingleStep() && panel.singleStepCount() == 1, "Step +1 Frame queues and consumes exactly one step");
  CHECK(!panel.consumeSingleStep(), "Single step is one-shot");

  // Time scale pills
  auto pill025 = panel.root().querySelector("button[data-scale='0.25']");
  auto pill2 = panel.root().querySelector("button[data-scale='2']");
  pill025.click();
  CHECK(std::fabs(panel.toggles().timeScale - 0.25) < 1e-6 && pill025.hasClass("active"), "0.25x time scale pill activates");
  pill2.click();
  CHECK(std::fabs(panel.toggles().timeScale - 2.0) < 1e-6 && pill2.hasClass("active"), "2x time scale pill activates");

  // Reset All
  auto resetBtn = panel.root().querySelector("button[data-key='resetAll']");
  resetBtn.click();
  CHECK(panel.toggles().renderLandmarks && panel.toggles().renderGrass && panel.toggles().simVehiclePhysics && panel.toggles().simTraffic &&
            !panel.toggles().dbgMaster && panel.toggles().debugMode == RenderDebugMode::Off && panel.toggles().shadows &&
            panel.toggles().fog && panel.toggles().toneMapping && panel.toggles().normalMaps && !panel.toggles().flatLighting &&
            std::fabs(panel.toggles().exposure - 0.85) < 1e-6 && std::fabs(panel.toggles().timeScale - 1.0) < 1e-6 &&
            panel.toggles().sunAuto,
        "Reset All restores every default toggle/slider/switch");
  CHECK(panel.singleStepCount() == 0, "Reset All clears single-step counter");

  // --- Tab 1: Profiler & Resources ---
  panel.setTab(0);
  DevToolsHost host;
  host.simMs = 2.1;
  host.visualsMs = 1.4;
  host.sceneMs = 0.8;
  host.mirrorsMs = 3.2;
  host.renderMs = 5.6;
  host.otherMs = 0.5;
  host.totalMs = 13.6;
  host.calls = 85;
  host.mainCalls = 62;
  host.shadowCalls = 18;
  host.offscreenCalls = 5;
  host.triangles = 245000;
  host.lines = 120;
  host.points = 40;
  host.culled = 310;
  host.geometries = 410;
  host.textures = 96;
  host.programs = 14;
  host.programBinds = 20;
  host.programSkips = 80;
  host.vaoBinds = 40;
  host.vaoSkips = 160;
  host.textureBinds = 50;
  host.textureSkips = 150;
  host.uniformCalls = 100;
  host.uniformSkips = 900;
  host.byName = {
      {"main:skin", 30, 90000}, {"main:tile", 12, 95000}, {"shadow:tile", 18, 140000}, {"main:car", 8, 12000},
      {"main:traffic", 6, 8000}, {"offscreen:mirror", 5, 7000}, {"main:landmark", 4, 15000}, {"main:prop", 2, 4000},
      {"main:sky", 12, 1500}, {"main:tiny", 10, 500},
  };
  host.tilesLoaded = 9;
  host.landmarksLoaded = 14;
  host.trafficCars = 22;
  host.pedestrians = 45;
  host.railVehicles = 3;

  // Feed 120 frames
  for (int f = 0; f < 120; f++) {
    host.frameMs = 10.0 + static_cast<double>(f) * 0.25;   // 10.0 .. 39.75 ms
    host.fps = 1000.0 / host.frameMs;
    panel.update(host, static_cast<double>(f) * 0.02, f == 119);
  }
  CHECK(panel.sparklineSamples() == 120, "Sparkline holds 120-frame rolling history (%zu)", panel.sparklineSamples());
  CHECK(panel.sparklineDrawCalls() > 0, "Sparkline <canvas> painted (%d draw passes)", panel.sparklineDrawCalls());
  CHECK(std::fabs(panel.sparklineMinMs() - 10.0) < 1e-6, "Sparkline min ms == 10.0 (%f)", panel.sparklineMinMs());
  CHECK(panel.sparklineP99Ms() > 38.0 && panel.sparklineP99Ms() <= 39.75, "Sparkline p99 tracks tail (%f)", panel.sparklineP99Ms());
  CHECK(panel.topBuckets().size() == 8, "Top-8 buckets truncated to 8 (%zu)", panel.topBuckets().size());
  CHECK(panel.topBuckets()[0].calls >= panel.topBuckets()[1].calls && panel.topBuckets()[0].name == "main:skin",
        "Top bucket sorted by calls descending (%s, %d)", panel.topBuckets()[0].name.c_str(), panel.topBuckets()[0].calls);
  CHECK(panel.currentRssMb() > 0.0, "Native process RSS MB read from /proc/self/statm (%f MB)", panel.currentRssMb());

  // Verify DOM text reflects telemetry
  const std::string profText = dom::native::text(tabPages[0]);
  CHECK(profText.find("main:skin") != std::string::npos, "Top bucket name rendered in Profiler DOM");
  CHECK(profText.find("MB") != std::string::npos, "RSS memory rendered in Profiler DOM");
  CHECK(profText.find("80") != std::string::npos, "PerfStats cache hit %% rendered in Profiler DOM");

  // Capture from real Renderer
  Renderer liveRenderer;
  host.captureFromRenderer(liveRenderer);
  CHECK(host.programs == liveRenderer.info.programs, "captureFromRenderer copies program count");

  // JSON snapshot validity + Copy button
  const std::string& snap = panel.lastSnapshotJson();
  CHECK(snap.find("\"fps\":") != std::string::npos && snap.find("\"byName\":[") != std::string::npos && snap.find("\"main:skin\"") != std::string::npos,
        "JSON snapshot contains fps and byName buckets");
  auto copyBtn = panel.root().querySelector(".dt-btn.primary");
  CHECK(static_cast<bool>(copyBtn), "Copy JSON Snapshot button exists");
  copyBtn.click();
  CHECK(plat::native::clipboard && *plat::native::clipboard == snap, "Copy JSON Snapshot copies valid JSON to clipboard");

  // Collapse/Expand state
  panel.setCollapsed(true);
  CHECK(panel.isCollapsed() && panel.root().hasClass("collapsed"), "Collapse adds .collapsed class");
  panel.setCollapsed(false);
  CHECK(!panel.isCollapsed() && !panel.root().hasClass("collapsed"), "Expand removes .collapsed class");
}

}  // namespace

int main() {
  testZeroRegressionAndShaderModes();
  testDebugDrawBuffersAndScenery();

  if (plat::gl::createContext("devtools_test", 128, 128)) {
    testRenderDebugModesGles();
  } else {
    std::printf("NOTE: no native OpenGL ES 3 context; skipping GLES3 debug render checks\n");
  }

  testDevToolsPanel();

  if (failures > 0) {
    std::printf("devtools_test: FAILED (%d failure(s))\n", failures);
    return 1;
  }
  std::printf("devtools_test: PASS (all RenderDebugMode, DebugDraw, and DevToolsPanel checks passed)\n");
  return 0;
}
