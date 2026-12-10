// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Issue #10 (reported on 2.6.0, "black, instead of white, windows"): Poly Haven's roller shutters – white galvanised
 * metal on polyhaven.com – were drawn black.  Their material is a metal (no metalness factor: the format's 1, the ARM
 * map's blue 1); the detailed materials (render/skinmat.h, 2.6 lane t) took the diffuse colour away from a metal, and
 * a metal shows what it reflects – the standard material's environment map, which the game has none of.  So nothing
 * but the sun's narrow highlight was left.  A metal now reflects the sky's light in its place.
 *
 *  - the model imported the game's way (`polyImportSet`: Poly Haven's API and download servers answered from
 *    tests/fixtures/polyhaven – the answers recorded, the model's own .gltf and .bin, its pictures made 64 × 64; no
 *    test reaches polyhaven.com): two materials, metals with their ARM map – and render/assetmodels draws them in
 *    detail, metalness 1;
 *  - **the picture** (OpenGL ES; said and left out where there is none): the shutter under the game's sky and sun,
 *    the detailed materials on, about as bright as the same model drawn plain – in the shade (the sky's light alone)
 *    and in the sun –, and far from black.
 */
#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "engine/engine.h"
#include "engine/gltf.h"
#include "engine/renderer.h"
#include "patch/assets.h"
#include "platform/glhost.h"
#include "platform/json.h"
#include "platform/native/native.h"
#include "render/assetmodels.h"
#include "render/skinmat.h"
#include "polyhaven_shutter.h"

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

const int W = 240, H = 160;

/** the average of a part of the picture (0 … 255), and its brightest place */
double brightness(Renderer& r, double x0, double x1, double y0, double y1, double* brightest = nullptr) {
  std::vector<uint8_t> px(static_cast<size_t>(W * H * 4));
  r.readPixels(0, 0, W, H, px.data());
  double sum = 0, best = 0;
  int n = 0;
  for (int y = static_cast<int>(y0 * H); y < static_cast<int>(y1 * H); y++)
    for (int x = static_cast<int>(x0 * W); x < static_cast<int>(x1 * W); x++) {
      const size_t i = (static_cast<size_t>(H - 1 - y) * W + static_cast<size_t>(x)) * 4;
      const double v = (px[i] + px[i + 1] + px[i + 2]) / 3.0;
      sum += v;
      best = std::max(best, v);
      n++;
    }
  if (brightest) *brightest = best;
  return n ? sum / n : 0;
}

void rollerShutter() {
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  patch::resetImportLimits();
  skinmat::setPhone(false);
  skinmat::setDetailed(true);
  const shutter::Imported got = shutter::import();
  const ed::PolySet& set = got.set;
  CHECK(set.main.ok() && set.main.meta.kind == "model" && set.main.meta.name == "Rollershutter Window 01" && set.main.meta.licence.spdx == "CC0-1.0", "imported from Poly Haven: %s", set.main.why.c_str());
  if (!set.main.ok()) return;
  gltf::Model m;
  CHECK(gltf::parseGlb(set.main.bytes, m) && m.materials.size() == 2, "its two materials (the shutter, the one with graffiti)");
  for (const gltf::Material& mat : m.materials)
    CHECK(mat.baseTex >= 0 && mat.normalTex >= 0 && mat.roughTex >= 0 && mat.metallic == 1 && mat.doubleSided && mat.alphaMode == "OPAQUE", "%s: a metal with its colour, normal and ARM maps", mat.name.c_str());
  const std::optional<patch::AssetMeta>& kept = got.kept;
  CHECK(kept.has_value(), "kept");
  if (!kept) return;
  const ObjectPtr thing = AssetModels::get().instance(kept->id);
  plat::native::drain();
  size_t meshes = 0, metal = 0;
  for (const ObjectPtr& c : thing->children)
    if (c->type == ObjectType::Mesh) {
      meshes++;
      const MaterialPtr& mat = static_cast<const Mesh&>(*c).material;
      if (mat && skinmat::isDetailed(*mat) && mat->patch->key == "fspbrna" && std::get<Vector3>(mat->patch->uniforms.at("fsPbr")->value).y == 1) metal++;
    }
  CHECK(meshes == 2 && metal == 2, "drawn in detail, as metals (%zu of %zu)", metal, meshes);

  if (!plat::gl::createContext("polyhaven_metal_test", W, H)) {
    std::printf("the pictures: left out – no OpenGL ES here\n");
    return;
  }
  Renderer renderer;
  renderer.init();
  renderer.setSize(W, H);
  // (the shutter is 5.1 m across and 1.85 m high: the camera before it, the middle of it filling the middle of the picture)
  const double cx = (m.box[0] + m.box[3]) / 2, cy = (m.box[1] + m.box[4]) / 2, cz = (m.box[2] + m.box[5]) / 2;
  std::printf("the model's box: %.2f %.2f %.2f – %.2f %.2f %.2f\n", m.box[0], m.box[1], m.box[2], m.box[3], m.box[4], m.box[5]);
  auto camera = perspectiveCamera(40, static_cast<double>(W) / H, 0.1, 100);
  const auto shot = [&](double side, const Vector3& sunFrom, const char* name) {
    camera->position.set(cx, cy, cz + side * 6.5);
    camera->lookAt(cx, cy, cz);
    camera->updateMatrixWorld();
    auto scene = make<Scene>();
    scene->background = Color(0x000000);
    // the game's sky and sun (render/sky.h)
    scene->add(hemisphereLight(Color(0xbfd6ff), Color(0x6b6a55), 1.1));
    if (sunFrom.length() > 0) {
      LightPtr sun = directionalLight(Color(0xfff4e0), 3.0);
      sun->position.set(cx + sunFrom.x, cy + sunFrom.y, cz + side * sunFrom.z);
      sun->target->position.set(cx, cy, cz);
      scene->add(sun);
      scene->add(sun->target);
    }
    const ObjectPtr drawn = AssetModels::get().instance(kept->id);
    scene->add(drawn);
    scene->updateMatrixWorld(true);
    plat::native::drain();
    renderer.render(*scene, *camera);
    if (const char* dir = std::getenv("FS_TEST_PNG")) plat::gl::savePng(std::string(dir) + "/shutter-" + name + (skinmat::detailed() ? "-detailed" : "-plain") + ".png", W, H);
    double best = 0;
    const double mean = brightness(renderer, 0.3, 0.7, 0.35, 0.65, &best);
    std::printf("  %s, %s: %.1f on average, %.1f at the brightest\n", name, skinmat::detailed() ? "detailed" : "plain", mean, best);
    return mean;
  };
  // both sides (the shutter is drawn from both): direct sun, oblique sun (real-game angle), and shade
  for (const double side : {1.0, -1.0}) {
    const Vector3 sun(3, 5, 8), oblique(8, 12, 4), behind(3, 5, -8);
    const char* const sunName = side > 0 ? "front, sun" : "back, sun";
    const char* const obliqueName = side > 0 ? "front, oblique" : "back, oblique";
    const char* const shadeName = side > 0 ? "front, shade" : "back, shade";
    skinmat::setDetailed(true);
    plat::native::drain();
    const double litOn = shot(side, sun, sunName), obOn = shot(side, oblique, obliqueName), shadeOn = shot(side, behind, shadeName);
    skinmat::setDetailed(false);
    const double litOff = shot(side, sun, sunName), obOff = shot(side, oblique, obliqueName), shadeOff = shot(side, behind, shadeName);
    CHECK(shadeOff > 30 && litOff > shadeOff, "drawn plain: lit (%.1f in the sun, %.1f in the shade)", litOff, shadeOff);
    CHECK(shadeOn > shadeOff * 0.85, "in the shade, in detail: about as bright as plain, not black (%.1f, plain %.1f)", shadeOn, shadeOff);
    CHECK(litOn > litOff * 0.85 && litOn > 80, "in the sun, in detail: matches plain/Poly Haven brightness (%.1f, plain %.1f)", litOn, litOff);
    CHECK(obOn > obOff * 0.82 && obOn > shadeOn * 1.15, "at oblique sunlight angle, metal stays bright (%.1f, plain %.1f, shade %.1f)", obOn, obOff, shadeOn);
  }
  // also verify under the real game's ACESFilmic tone mapping + 0.85 exposure
  renderer.toneMapping = true;
  renderer.toneMappingExposure = 0.85;
  {
    const Vector3 oblique(8, 12, 4);
    skinmat::setDetailed(true);
    plat::native::drain();
    const double acesOn = shot(1.0, oblique, "front, aces_oblique");
    skinmat::setDetailed(false);
    const double acesOff = shot(1.0, oblique, "front, aces_oblique");
    CHECK(acesOn > acesOff * 0.82 && acesOn > 55, "under ACES 0.85 + oblique sun: metal matches plain (%.1f, plain %.1f)", acesOn, acesOff);
  }
  skinmat::setDetailed(true);
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
}

}  // namespace

int main() {
  rollerShutter();
  skinmat::forgetDetailed();
  if (fails) {
    std::printf("polyhaven_metal_test: %d failure(s)\n", fails);
    return 1;
  }
  std::puts("polyhaven_metal_test: ok");
  return 0;
}
