// LINK: render engine sim world game core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 Night Lighting & Realistic Window Glow verification suite:
 *  1. Material classification gating (strictly 0 glow on garage doors, spandrels, frames, canopies, walls/roofs).
 *  2. Solar-elevation dusk/night curve (strictly 0 in daytime, smooth evening transition, 1.0 at night).
 *  3. Pixel-exact WindowAtlasDE glass pane mask (0.0 on garage door, stairwell Bruestung spandrel, Rollladen slats, frames/mullions).
 *  4. Live OpenGL ES 3.2 end-to-end rendering through LandmarkRenderer proving:
 *     - Daytime = 0 emitted light,
 *     - Night garage doors & spandrel panels = 0 emitted light,
 *     - Night residential windows have realistic partial occupancy (not 0%, not 100%) and natural non-clipped radiance.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/gltf.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "render/landmarks.h"
#include "engine/sky.h"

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

/** Build a tiny valid 4x4 mid-grey PNG in memory for glTF baseColorTexture tests. */
Bytes makeGreyPng() {
  // Minimal valid 1x1 RGB PNG (grey 0x70, 0x74, 0x7a — low enough to pass white-PVC guard as glass).
  static const uint8_t kPng[] = {
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
      0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
      0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53,
      0xde, 0x00, 0x00, 0x00, 0x0c, 0x49, 0x44, 0x41,
      0x54, 0x08, 0xd7, 0x63, 0xa8, 0xa8, 0xac, 0x02,
      0x00, 0x01, 0x6b, 0x00, 0xe8, 0xb8, 0x67, 0x89,
      0xf6, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e,
      0x44, 0xae, 0x42, 0x60, 0x82,
  };
  return Bytes(std::begin(kPng), std::end(kPng));
}

struct QuadSpec {
  float x0, y0, x1, y1, z;
  float u0, v0, u1, v1;
};

/** Pack a minimal glTF 2.0 binary (.glb) containing one named material and a list of facing +Z quads. */
Bytes buildQuadGlb(const std::string& matName, double roughness, bool withTex, const std::vector<QuadSpec>& quads) {
  std::vector<float> pos, nor, uv;
  std::vector<uint32_t> idx;
  for (const QuadSpec& q : quads) {
    const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
    pos.insert(pos.end(), {q.x0, q.y0, q.z, q.x1, q.y0, q.z, q.x1, q.y1, q.z, q.x0, q.y1, q.z});
    nor.insert(nor.end(), {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1});
    // glTF top-left UV: y1 is top (v0), y0 is bottom (v1)
    uv.insert(uv.end(), {q.u0, q.v1, q.u1, q.v1, q.u1, q.v0, q.u0, q.v0});
    idx.insert(idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
  }
  const Bytes png = withTex ? makeGreyPng() : Bytes{};

  Bytes bin;
  auto appendAlign4 = [&](const void* src, size_t nBytes) -> size_t {
    while (bin.size() % 4 != 0) bin.push_back(0);
    const size_t off = bin.size();
    const auto* p = static_cast<const uint8_t*>(src);
    bin.insert(bin.end(), p, p + nBytes);
    return off;
  };
  const size_t posOff = appendAlign4(pos.data(), pos.size() * sizeof(float));
  const size_t posLen = pos.size() * sizeof(float);
  const size_t norOff = appendAlign4(nor.data(), nor.size() * sizeof(float));
  const size_t norLen = nor.size() * sizeof(float);
  const size_t uvOff = appendAlign4(uv.data(), uv.size() * sizeof(float));
  const size_t uvLen = uv.size() * sizeof(float);
  const size_t idxOff = appendAlign4(idx.data(), idx.size() * sizeof(uint32_t));
  const size_t idxLen = idx.size() * sizeof(uint32_t);
  size_t imgOff = 0, imgLen = 0;
  if (withTex) {
    imgOff = appendAlign4(png.data(), png.size());
    imgLen = png.size();
  }
  while (bin.size() % 4 != 0) bin.push_back(0);

  float minX = 1e9f, minY = 1e9f, minZ = 1e9f, maxX = -1e9f, maxY = -1e9f, maxZ = -1e9f;
  for (size_t i = 0; i < pos.size(); i += 3) {
    minX = std::min(minX, pos[i]); maxX = std::max(maxX, pos[i]);
    minY = std::min(minY, pos[i + 1]); maxY = std::max(maxY, pos[i + 1]);
    minZ = std::min(minZ, pos[i + 2]); maxZ = std::max(maxZ, pos[i + 2]);
  }

  char buf[4096];
  std::string imgPart;
  std::string texPart;
  std::string bvImg;
  if (withTex) {
    bvImg = ",{\"buffer\":0,\"byteOffset\":" + std::to_string(imgOff) + ",\"byteLength\":" + std::to_string(imgLen) + "}";
    imgPart = ",\"images\":[{\"bufferView\":4,\"mimeType\":\"image/png\"}],\"textures\":[{\"source\":0}]";
    texPart = "\"baseColorTexture\":{\"index\":0},";
  }
  const int nVerts = static_cast<int>(pos.size() / 3);
  const int nIdx = static_cast<int>(idx.size());
  std::snprintf(
      buf, sizeof(buf),
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
      "\"materials\":[{\"name\":\"%s\",\"pbrMetallicRoughness\":{%s\"baseColorFactor\":[0.5,0.5,0.5,1],\"metallicFactor\":0,\"roughnessFactor\":%.3f}}],"
      "\"buffers\":[{\"byteLength\":%zu}],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu},"
      "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu},"
      "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu},"
      "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu}%s],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":%d,\"type\":\"VEC3\",\"min\":[%.3f,%.3f,%.3f],\"max\":[%.3f,%.3f,%.3f]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":%d,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":%d,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5125,\"count\":%d,\"type\":\"SCALAR\"}]"
      "%s}",
      matName.c_str(), texPart.c_str(), roughness, bin.size(),
      posOff, posLen, norOff, norLen, uvOff, uvLen, idxOff, idxLen, bvImg.c_str(),
      nVerts, minX, minY, minZ, maxX, maxY, maxZ, nVerts, nVerts, nIdx, imgPart.c_str());

  std::string js(buf);
  while (js.size() % 4 != 0) js.push_back(' ');

  const uint32_t totalLen = static_cast<uint32_t>(12 + 8 + js.size() + 8 + bin.size());
  Bytes glb;
  glb.reserve(totalLen);
  auto pushU32 = [&](uint32_t v) {
    glb.push_back(static_cast<uint8_t>(v & 0xff));
    glb.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    glb.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
    glb.push_back(static_cast<uint8_t>((v >> 24) & 0xff));
  };
  pushU32(0x46546c67u);  // "glTF"
  pushU32(2u);
  pushU32(totalLen);
  pushU32(static_cast<uint32_t>(js.size()));
  pushU32(0x4e4f534au);  // "JSON"
  glb.insert(glb.end(), js.begin(), js.end());
  pushU32(static_cast<uint32_t>(bin.size()));
  pushU32(0x004e4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  return glb;
}

double sampleBoxMean(const std::vector<uint8_t>& px, int w, int h, double x0, double x1, double y0, double y1) {
  double sum = 0.0;
  int n = 0;
  const int ix0 = std::clamp(static_cast<int>(x0 * w), 0, w - 1);
  const int ix1 = std::clamp(static_cast<int>(x1 * w), ix0 + 1, w);
  const int iy0 = std::clamp(static_cast<int>(y0 * h), 0, h - 1);
  const int iy1 = std::clamp(static_cast<int>(y1 * h), iy0 + 1, h);
  for (int y = iy0; y < iy1; y++) {
    for (int x = ix0; x < ix1; x++) {
      const size_t i = (static_cast<size_t>(h - 1 - y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
      sum += (px[i] + px[i + 1] + px[i + 2]) / 3.0;
      n++;
    }
  }
  return n > 0 ? sum / n : 0.0;
}

}  // namespace

int main() {
  // 1. Material classification gating
  CHECK(classifyLandmarkNightMaterial("GarageDoorSteelDE", true, false, false, 0.46, 0.14) == LandmarkNightKind::None,
        "GarageDoorSteelDE must NEVER glow");
  CHECK(classifyLandmarkNightMaterial("SpandrelPanelDE", false, false, false, 0.52, 0.10) == LandmarkNightKind::None,
        "SpandrelPanelDE must NEVER glow");
  CHECK(classifyLandmarkNightMaterial("KlinkerBrick", true, false, false, 0.86, 0.0) == LandmarkNightKind::None,
        "KlinkerBrick must NEVER glow");
  CHECK(classifyLandmarkNightMaterial("WhitePaintMetal", false, false, false, 0.36, 0.0) == LandmarkNightKind::None,
        "WhitePaintMetal must NEVER glow");
  CHECK(classifyLandmarkNightMaterial("ZOB_CanopyGlass", false, false, true, 0.06, 0.18) == LandmarkNightKind::None,
        "Outdoor glass canopies must NEVER glow like rooms");
  CHECK(classifyLandmarkNightMaterial("GlassCanopyBlue", false, false, false, 0.08, 0.10) == LandmarkNightKind::None,
        "GlassCanopyBlue must NEVER glow");
  CHECK(classifyLandmarkNightMaterial("DarkWindowFrame11", false, false, false, 0.40, 0.20) == LandmarkNightKind::None,
        "Window frames must NEVER glow");
  CHECK(classifyLandmarkNightMaterial("VW_Signal_Red", false, true, false, 0.20, 0.0) == LandmarkNightKind::None,
        "Traffic signals stay always-on (not dusk-suppressed)");
  CHECK(classifyLandmarkNightMaterial("WindowAtlasDE", true, false, false, 0.24, 0.0) == LandmarkNightKind::WindowAtlasDE,
        "WindowAtlasDE classified correctly");
  CHECK(classifyLandmarkNightMaterial("EntranceDoorAtlasDE", true, false, false, 0.42, 0.0) == LandmarkNightKind::EntranceDoorDE,
        "EntranceDoorAtlasDE classified correctly");
  CHECK(classifyLandmarkNightMaterial("ShopfrontsAtlasDE", true, false, false, 0.20, 0.0) == LandmarkNightKind::ShopfrontsAtlasDE,
        "ShopfrontsAtlasDE classified correctly");
  CHECK(classifyLandmarkNightMaterial("EntranceDetailsAtlas", true, false, false, 0.58, 0.0) == LandmarkNightKind::EntranceDetailsDE,
        "EntranceDetailsAtlas classified correctly");
  CHECK(classifyLandmarkNightMaterial("ReflectiveGlass11", false, false, false, 0.12, 0.15) == LandmarkNightKind::ArchWindowGlass,
        "ReflectiveGlass11 classified as ArchWindowGlass");
  CHECK(classifyLandmarkNightMaterial("W41_Glass", false, false, false, 0.12, 0.0) == LandmarkNightKind::ArchWindowGlass,
        "W41_Glass classified as ArchWindowGlass");
  CHECK(classifyLandmarkNightMaterial("DarkGlassSkylight", false, false, false, 0.12, 0.18) == LandmarkNightKind::SubtleDarkGlass,
        "DarkGlassSkylight classified as SubtleDarkGlass");
  CHECK(classifyLandmarkNightMaterial("ZOB_UnderCanopyLED", false, true, false, 0.20, 0.0) == LandmarkNightKind::StaticEmissive,
        "ZOB_UnderCanopyLED classified as StaticEmissive");

  // 2. Solar-elevation dusk/night gating
  CHECK(landmarkNightFactor(52.0) == 0.0, "High noon must have 0.0 night glow");
  CHECK(landmarkNightFactor(12.0) == 0.0, "Daylight must have 0.0 night glow");
  CHECK(landmarkNightFactor(4.0) == 0.0, "Low afternoon sun >= 4 deg must have 0.0 night glow");
  const double duskF = landmarkNightFactor(-1.35);
  CHECK(duskF > 0.65 && duskF < 0.92, "Dusk (-1.35 deg) should be strong smooth dusk (got %.3f)", duskF);
  CHECK(landmarkNightFactor(-3.5) == 1.0 && landmarkNightFactor(-18.0) == 1.0, "Night <= -3.5 deg must be 1.0");

  // 3. Pixel-exact WindowAtlasDE glass mask invariants
  // 3a. Garage door cell: 100% strictly 0.0 everywhere
  double maxGarageMask = 0.0;
  for (int iy = 0; iy <= 10; iy++) {
    for (int ix = 0; ix <= 10; ix++) {
      const double u = 0.779 + 0.192 * (ix / 10.0);
      const double v = 0.595 + 0.310 * (iy / 10.0);
      maxGarageMask = std::max(maxGarageMask, windowAtlasGlassMask(u, v));
    }
  }
  CHECK(maxGarageMask == 0.0, "Garage door UV cell must have strictly 0.0 glass mask (got %.4f)", maxGarageMask);

  // 3b. Stairwell lower opaque spandrel (Bruestung): 100% strictly 0.0 everywhere
  double maxSpandrelMask = 0.0;
  for (int iy = 0; iy <= 10; iy++) {
    for (int ix = 0; ix <= 10; ix++) {
      const double u = 0.065 + 0.119 * (ix / 10.0);
      const double v = 0.780 + 0.150 * (iy / 10.0);
      maxSpandrelMask = std::max(maxSpandrelMask, windowAtlasGlassMask(u, v));
    }
  }
  CHECK(maxSpandrelMask == 0.0, "Stairwell lower spandrel (Bruestung) must have strictly 0.0 glass mask (got %.4f)", maxSpandrelMask);

  // 3c. Rollladen upper opaque grey shutter slats: strictly 0.0
  double maxShutterMask = 0.0;
  for (int iy = 0; iy <= 8; iy++) {
    for (int ix = 0; ix <= 8; ix++) {
      const double u = 0.550 + 0.150 * (ix / 8.0);
      const double v = 0.095 + 0.175 * (iy / 8.0);
      maxShutterMask = std::max(maxShutterMask, windowAtlasGlassMask(u, v));
    }
  }
  CHECK(maxShutterMask == 0.0, "Closed Rollladen shutter slats must have strictly 0.0 glass mask (got %.4f)", maxShutterMask);

  // 3d. Frames, central mullions, transoms, door handle: strictly 0.0
  CHECK(windowAtlasGlassMask(0.124, 0.240) == 0.0, "win_2pane central white mullion must be 0.0");
  CHECK(windowAtlasGlassMask(0.125, 0.778) == 0.0, "win_stairwell horizontal transom must be 0.0");
  CHECK(windowAtlasGlassMask(0.648, 0.750) == 0.0, "door_entrance dark wood stile/handle must be 0.0");

  // 3e. Genuine glass pane centers: > 0.99 with expected cell kinds
  int ck = 0;
  CHECK(windowAtlasGlassMask(0.086, 0.245, &ck) > 0.99 && ck == 1, "win_2pane left glass must be lit residential (kind=1)");
  CHECK(windowAtlasGlassMask(0.375, 0.245, &ck) > 0.99 && ck == 1, "win_3pane mid glass must be lit residential (kind=1)");
  CHECK(windowAtlasGlassMask(0.586, 0.325, &ck) > 0.99 && ck == 1, "win_rollladen lower exposed glass must be lit (kind=1)");
  CHECK(windowAtlasGlassMask(0.875, 0.260, &ck) > 0.99 && ck == 2, "win_bath glass must be bath (kind=2)");
  CHECK(windowAtlasGlassMask(0.125, 0.680, &ck) > 0.99 && ck == 3, "win_stairwell UPPER glass must be stairwell (kind=3)");
  CHECK(windowAtlasGlassMask(0.603, 0.750, &ck) > 0.99 && ck == 4, "door_entrance frosted inset must be entranceDoor (kind=4)");

  // 4. Live OpenGL ES 3.2 shader verification
  constexpr int W = 320, H = 200;
  if (!plat::gl::createContext("night_lighting_v300_test", W, H)) {
    std::printf("night_lighting_v300_test: CPU checks passed (GL context skipped), fails=%d\n", fails);
    return fails ? 1 : 0;
  }

  Renderer renderer;
  renderer.init();
  renderer.setSize(W, H);
  auto scene = make<Scene>();
  scene->background = Color(0x000000);  // Pitch black, zero lights -> ONLY true emissive radiance shows!

  LandmarkRenderer lr;
  const std::string manifest = R"JSON({
    "buildings": [
      {"id": "test_windows", "glb": "w.glb", "x": 0, "z": 0},
      {"id": "test_garage",  "glb": "g.glb", "x": 0, "z": 0},
      {"id": "test_spandrel","glb": "s.glb", "x": 0, "z": 0}
    ]
  })JSON";
  CHECK(lr.setManifestJson(manifest, "/tmp/"), "manifest parsed");

  // 4x5 grid of 20 distinct residential WindowAtlasDE quads across x=[-8..+8], y=[1..9]
  std::vector<QuadSpec> winQuads;
  for (int row = 0; row < 4; row++) {
    for (int col = 0; col < 5; col++) {
      const float x0 = -7.5f + col * 3.1f;
      const float y0 = 1.0f + row * 2.2f;
      // Full win_2pane cell UV (top-left glTF space)
      winQuads.push_back({x0, y0, x0 + 2.2f, y0 + 1.6f, 0.0f, 0.0445f, 0.0965f, 0.2045f, 0.3950f});
    }
  }
  const Bytes winGlb = buildQuadGlb("WindowAtlasDE", 0.24, true, winQuads);
  // Garage door quads: one on GarageDoorSteelDE + one legacy door_garage UV on WindowAtlasDE
  const Bytes garGlb = buildQuadGlb("GarageDoorSteelDE", 0.46, true, {{-6.0f, 1.0f, -1.0f, 7.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f}});
  // Stairwell lower spandrel quad on WindowAtlasDE (strictly the Bruestung UV band v=[0.79..0.92])
  const Bytes spanGlb = buildQuadGlb("WindowAtlasDE", 0.24, true, {{1.0f, 1.0f, 6.0f, 7.0f, 0.0f, 0.070f, 0.790f, 0.180f, 0.920f}});

  CHECK(lr.registerBuildingGlb("test_windows", winGlb), "registered test_windows GLB");
  CHECK(lr.registerBuildingGlb("test_garage", garGlb), "registered test_garage GLB");
  CHECK(lr.registerBuildingGlb("test_spandrel", spanGlb), "registered test_spandrel GLB");
  // Manually reveal nodes in our lightless test scene (no TileManager needed for unit shader test).
  lr.group->visible = true;
  ObjectPtr nodeWin, nodeGar, nodeSpan;
  for (const ObjectPtr& ch : lr.group->children) {
    if (!ch) continue;
    ch->visible = true;
    if (ch->name == "landmark:test_windows") nodeWin = ch;
    if (ch->name == "landmark:test_garage") nodeGar = ch;
    if (ch->name == "landmark:test_spandrel") nodeSpan = ch;
  }
  scene->add(lr.group);
  // Pump native async texture decode queue so PNG textures finish uploading before render.
  for (int i = 0; i < 30; i++) plat::native::pump();

  auto cam = perspectiveCamera(50.0, static_cast<double>(W) / H, 0.1, 100.0);
  cam->position.set(0.0, 5.0, 18.0);
  cam->lookAt(0.0, 5.0, 0.0);
  cam->updateMatrixWorld();

  std::vector<uint8_t> px(static_cast<size_t>(W * H * 4));
  auto renderAndRead = [&]() {
    scene->updateMatrixWorld(true);
    renderer.render(*scene, *cam);
    renderer.readPixels(0, 0, W, H, px.data());
  };

  // A. Daytime (night=0.0): ALL windows must emit 0.0
  nodeWin->visible = true; nodeGar->visible = false; nodeSpan->visible = false;
  lr.setNight(0.0);
  renderAndRead();
  const double dayMean = sampleBoxMean(px, W, H, 0.05, 0.95, 0.05, 0.95);
  std::printf("GL daytime windows mean=%.2f\n", dayMean);
  CHECK(dayMean < 0.5, "Daytime windows must emit zero light (got mean=%.2f)", dayMean);

  // B. Night (night=1.0): Garage door & stairwell Bruestung spandrel must emit 0.0
  nodeWin->visible = false; nodeGar->visible = true; nodeSpan->visible = true;
  lr.setNight(1.0);
  renderAndRead();
  const double garMean = sampleBoxMean(px, W, H, 0.05, 0.48, 0.15, 0.85);
  const double spanMean = sampleBoxMean(px, W, H, 0.52, 0.95, 0.15, 0.85);
  std::printf("GL night garage=%.2f spandrel=%.2f\n", garMean, spanMean);
  CHECK(garMean < 0.5, "Closed garage door must emit zero light at night (got %.2f)", garMean);
  CHECK(spanMean < 0.5, "Stairwell lower spandrel (Bruestung) must emit zero light at night (got %.2f)", spanMean);

  // C. Night (night=1.0): 20 residential windows must show realistic partial occupancy & varied non-clipped luminance
  nodeWin->visible = true; nodeGar->visible = false; nodeSpan->visible = false;
  lr.setNight(1.0);
  renderAndRead();
  int litCount = 0, darkCount = 0;
  double maxWinMean = 0.0;
  for (int row = 0; row < 4; row++) {
    for (int col = 0; col < 5; col++) {
      // Project approximate window center onto viewport
      const double wx = -6.4 + col * 3.1;
      const double wy = 1.8 + row * 2.2;
      Vector3 p(wx, wy, 0.0);
      p.project(*cam);
      const double sx = (p.x * 0.5 + 0.5);
      const double sy = (1.0 - (p.y * 0.5 + 0.5));
      const double m = sampleBoxMean(px, W, H, sx - 0.025, sx + 0.025, sy - 0.03, sy + 0.03);
      if (m > 18.0) litCount++;
      else if (m < 4.0) darkCount++;
      maxWinMean = std::max(maxWinMean, m);
    }
  }
  std::printf("GL night 20 windows: lit=%d dark=%d maxWinMean=%.1f\n", litCount, darkCount, maxWinMean);
  CHECK(litCount >= 4 && litCount <= 16, "Night occupancy must be realistic partial mix, not 0%% or 100%% (lit=%d/20)", litCount);
  CHECK(darkCount >= 4, "Must have genuinely dark unlit rooms at night (dark=%d/20)", darkCount);
  CHECK(maxWinMean > 35.0 && maxWinMean < 235.0, "Lit windows must be luminous yet non-clipped (maxWinMean=%.1f)", maxWinMean);

  std::printf("night_lighting_v300_test: %s (%d failures)\n", fails ? "FAILED" : "ALL CHECKS PASSED", fails);
  return fails ? 1 : 0;
}
