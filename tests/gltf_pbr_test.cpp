// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 (lane t): the detailed materials – the normal, roughness and occlusion maps of imported assets **drawn**
 * (render/skinmat.h; before 2.6 they were downloaded on a desktop and never drawn).
 *
 *  - the glTF reader: the occlusion texture beside the normal and metallic-roughness ones; a picture's size read
 *    from its bytes (PNG, JPEG, WebP);
 *  - a material made by skinmat: plain (Lambert) while the detailed materials are off – its maps not even asked for –,
 *    Phong with the patch of its shader when they are on; switching re-makes it in place; the device's default (off on
 *    a phone); the choice kept on the device;
 *  - the shader as the engine builds it: the tangent frame from the screen's derivatives, the normal map bending the
 *    normal, the roughness setting the highlight, the occlusion on the sky's light;
 *  - an imported model (the crate of tests/fixtures/assets: a normal map, roughness 0.8) and a picture with its maps
 *    get such materials from render/assetmodels;
 *  - **the picture** (OpenGL ES; said and left out where there is none): a wall lit from the side is brighter where
 *    its normal map leans towards the light and darker where it leans away – and the same as the plain material with
 *    the detailed materials off; a smooth surface has a sharper, brighter highlight than a rough one; occlusion
 *    darkens what only the sky lights; a metal is not black (issue #10: no environment map – it reflects the sky's
 *    light, about as bright as the plain material).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/gltf.h"
#include "engine/renderer.h"
#include "engine/shaders.h"
#include "patch/assets.h"
#include "platform/json.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "render/assetmodels.h"
#include "render/skinmat.h"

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

Bytes read(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

/** a picture of one value everywhere (4 × 4) */
TexturePtr flat(uint8_t r, uint8_t g, uint8_t b, bool srgb = false) {
  std::vector<uint8_t> px;
  for (int i = 0; i < 16; i++) px.insert(px.end(), {r, g, b, 255});
  TexturePtr t = dataTexture(std::move(px), 4, 4);
  t->srgb = srgb;
  t->wrapS = t->wrapT = Wrapping::Repeat;
  t->needsUpdate();
  return t;
}

const int W = 200, H = 150;

double brightness(Renderer& r, double x0, double x1, double y0, double y1) {
  std::vector<uint8_t> px(static_cast<size_t>(W * H * 4));
  r.readPixels(0, 0, W, H, px.data());
  double sum = 0;
  int n = 0;
  for (int y = static_cast<int>(y0 * H); y < static_cast<int>(y1 * H); y++)
    for (int x = static_cast<int>(x0 * W); x < static_cast<int>(x1 * W); x++) {
      const size_t i = (static_cast<size_t>(H - 1 - y) * W + static_cast<size_t>(x)) * 4;
      sum += (px[i] + px[i + 1] + px[i + 2]) / 3.0;
      n++;
    }
  return n ? sum / n : 0;
}

double peak(Renderer& r) {
  std::vector<uint8_t> px(static_cast<size_t>(W * H * 4));
  r.readPixels(0, 0, W, H, px.data());
  double best = 0;
  for (size_t i = 0; i < px.size(); i += 4) best = std::max(best, (px[i] + px[i + 1] + px[i + 2]) / 3.0);
  return best;
}

void reader() {
  gltf::Model m;
  CHECK(gltf::parseGlb(read("tests/fixtures/assets/crate.glb"), m) && m.materials.size() == 1, "the crate read");
  if (m.materials.empty()) return;
  CHECK(m.materials[0].baseTex == 0 && m.materials[0].normalTex == 1 && m.materials[0].roughTex == -1 && m.materials[0].occlusionTex == -1 && std::abs(m.materials[0].roughness - 0.8) < 1e-9, "its normal map and roughness");
  int w = 0, h = 0;
  CHECK(gltf::imageSize(m.images[0].bytes, w, h) && w == 2 && h == 2, "a PNG's size from its bytes (%d × %d)", w, h);
  CHECK(std::abs(gltf::picturePixels(m) - 5) < 1e-9, "the pixels of its pictures (%.0f)", gltf::picturePixels(m));
  // a JPEG's head: SOI, an APP0 of 16 bytes, SOF0 with 300 × 200
  const Bytes jpeg{0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0, 0xFF, 0xC0, 0x00, 0x11, 8, 0x00, 0xC8, 0x01, 0x2C, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1};
  CHECK(gltf::imageSize(jpeg, w, h) && w == 300 && h == 200, "a JPEG's (%d × %d)", w, h);
  CHECK(!gltf::imageSize(Bytes{1, 2, 3}, w, h), "what is no picture has none");
  // an occlusion texture that is the roughness picture ("ORM"): the crate's .gltf with both named
  const Bytes text = read("tests/fixtures/assets/crate.gltf");
  Json doc;
  CHECK(Json::parse(std::string(text.begin(), text.end()), doc), "the .gltf is JSON");
  Json one = Json::makeObject();
  one.set("index", Json(1));
  doc.object["materials"].array[0].object["pbrMetallicRoughness"].set("metallicRoughnessTexture", one);
  doc.object["materials"].array[0].set("occlusionTexture", one);
  static Bytes bin, diff, nor;
  bin = read("tests/fixtures/assets/crate.bin");
  diff = read("tests/fixtures/assets/textures/crate_diff.png");
  nor = read("tests/fixtures/assets/textures/crate_nor.png");
  gltf::Model orm;
  std::string why;
  const bool ok = gltf::parseGltf(doc.stringify(), [](const std::string& uri) -> const Bytes* { return uri == "crate.bin" ? &bin : uri == "textures/crate_diff.png" ? &diff : uri == "textures/crate_nor.png" ? &nor : nullptr; }, orm, &why);
  CHECK(ok && orm.materials.size() == 1 && orm.materials[0].roughTex == 1 && orm.materials[0].occlusionTex == 1, "the occlusion texture read: %s", why.c_str());
}

void materials() {
  plat::localStorage().removeItem(skinmat::DETAIL_KEY);
  skinmat::forgetDetailed();
  skinmat::setPhone(false);
  CHECK(skinmat::detailed() && !skinmat::detailedChosen(), "on by default on a desktop");
  skinmat::setPhone(true);
  CHECK(!skinmat::detailed(), "off by default on a phone");
  int asked = 0;
  const TexturePtr colour = flat(200, 200, 200, true), normal = flat(128, 128, 255), arm = flat(255, 128, 0);
  const auto maps = [&asked, normal, arm] {
    asked++;
    skinmat::Maps m;
    m.normal = normal;
    m.arm = arm;
    m.occlusion = true;
    return m;
  };
  const MaterialPtr m = skinmat::make({.map = colour}, maps);
  CHECK(m && m->type == MaterialType::Lambert && !m->patch && !skinmat::isDetailed(*m) && asked == 0, "off: the plain material, its maps not even asked for");
  const uint32_t version = m->version;
  skinmat::setDetailed(true);
  CHECK(skinmat::detailedChosen() && skinmat::isDetailed(*m) && m->type == MaterialType::Phong && m->patch && m->patch->key == "fspbrna" && asked == 1 && m->version != version, "switched on: re-made in place (%s)", m->patch ? m->patch->key.c_str() : "-");
  if (m->patch) {
    const auto n = m->patch->uniforms.find("fsNormalMap"), a = m->patch->uniforms.find("fsArmMap"), f = m->patch->uniforms.find("fsPbr");
    CHECK(n != m->patch->uniforms.end() && std::get<TexturePtr>(n->second->value) == normal && a != m->patch->uniforms.end() && std::get<TexturePtr>(a->second->value) == arm, "its maps are the shader's");
    CHECK(f != m->patch->uniforms.end() && std::get<Vector3>(f->second->value).z == 1, "with the occlusion");
  }
  CHECK(plat::localStorage().getItem(skinmat::DETAIL_KEY) == std::optional<std::string>("1"), "the choice kept on the device");
  skinmat::setDetailed(false);
  CHECK(!skinmat::isDetailed(*m) && m->type == MaterialType::Lambert && !m->patch, "switched off: plain again");
  skinmat::setDetailed(true);
  // what has nothing to show stays plain; one without a colour picture too
  CHECK(!skinmat::isDetailed(*skinmat::make({.map = colour}, [] { return skinmat::Maps(); })), "no maps, no factors: plain");
  CHECK(!skinmat::isDetailed(*skinmat::make({.color = Color(1, 0, 0)}, maps)), "no colour picture to lay them on: plain");
  CHECK(!skinmat::isDetailed(*skinmat::make({.map = colour}, nullptr)), "nobody to ask: plain");
  const MaterialPtr factors = skinmat::make({.map = colour}, [] {
    skinmat::Maps f;
    f.roughness = 0.4;
    return f;
  });
  CHECK(skinmat::isDetailed(*factors) && factors->patch->key == "fspbr", "a roughness factor alone shows (%s)", factors->patch ? factors->patch->key.c_str() : "-");
  CHECK(skinmat::alive() >= 2, "they are known (%zu)", skinmat::alive());

  // the shader as the engine builds it
  ShaderParams p;
  p.type = MaterialType::Phong;
  p.map = true;
  p.numDirLights = 1;
  p.numHemiLights = 1;
  p.patch = m->patch.get();
  std::string vs, fs;
  buildShader(p, vs, fs);
  CHECK(fs.find("mat3 fsTangentFrame") != std::string::npos && fs.find("uniform sampler2D fsNormalMap") != std::string::npos, "the tangent frame and the maps are in it");
  CHECK(fs.find("normal = normalize( fsTbn * fsMapN )") != std::string::npos, "the normal map bends the normal");
  CHECK(fs.find("material.specularShininess = clamp( 2.0 / ( fsAlpha * fsAlpha ) - 2.0") != std::string::npos && fs.find("texture2D( fsArmMap, vMapUv )") != std::string::npos, "the roughness sets the highlight");
  CHECK(fs.find("reflectedLight.indirectDiffuse *= fsSkinAo") != std::string::npos, "the occlusion lies on the sky's light");
  CHECK(fs.find("reflectedLight.indirectSpecular += ( fsEnv * RECIPROCAL_PI ) * fsBrdf") != std::string::npos && fs.find("RE_Direct_FsSkin") != std::string::npos, "GGX direct and analytical sky IBL for metals");
  ShaderParams plain = p;
  plain.patch = nullptr;
  CHECK(shaderKey(p) != shaderKey(plain), "a program of its own");
  p.patch = factors->patch.get();
  buildShader(p, vs, fs);
  CHECK(fs.find("normal = normalize( fsTbn * fsMapN )") == std::string::npos && fs.find("texture2D( fsArmMap") == std::string::npos && fs.find("fsPbr.x") != std::string::npos, "without maps: the factors alone, no picture read");
}

void assets() {
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  patch::resetImportLimits();
  skinmat::setDetailed(true);
  // the crate: a normal map, roughness 0.8
  const Bytes glb = read("tests/fixtures/assets/crate.glb");
  patch::AssetMeta meta;
  meta.kind = "model";
  meta.name = "crate";
  meta.mime = "model/gltf-binary";
  meta.triangles = 24;
  meta.licence.spdx = "CC0-1.0";
  meta.licence.own = true;
  const std::optional<patch::AssetMeta> crate = patch::Assets::get().keep(meta, glb, false);
  CHECK(crate.has_value(), "the crate kept");
  if (!crate) return;
  const ObjectPtr thing = AssetModels::get().instance(crate->id);
  size_t meshes = 0, detailed = 0;
  for (const ObjectPtr& c : thing->children)
    if (c->type == ObjectType::Mesh) {
      meshes++;
      const MaterialPtr& mat = static_cast<const Mesh&>(*c).material;
      if (mat && skinmat::isDetailed(*mat) && mat->patch->key == "fspbrn") {
        detailed++;
        CHECK(std::get<Vector2>(mat->patch->uniforms.at("fsNormalScale")->value).y == -1, "a model's pictures start at the top: the map's green the other way");
        CHECK(std::abs(std::get<Vector3>(mat->patch->uniforms.at("fsPbr")->value).x - 0.8) < 1e-9 && std::get<Vector3>(mat->patch->uniforms.at("fsPbr")->value).y == 0, "its roughness; no metal without a metalness picture");
      }
    }
  CHECK(meshes == 2 && detailed == 2, "the model's material is a detailed one, on the crate and on its lid (%zu of %zu)", detailed, meshes);
  skinmat::setDetailed(false);
  for (const ObjectPtr& c : thing->children)
    if (c->type == ObjectType::Mesh) CHECK(!skinmat::isDetailed(*static_cast<const Mesh&>(*c).material), "switched off: the thing that stands there is drawn plain");
  skinmat::setDetailed(true);
  // a picture with its maps: the skin of buildings and surfaces
  const auto picture = [&](const std::string& file, const std::string& role, const std::string& nor, const std::string& arm) {
    patch::AssetMeta t;
    t.kind = "texture";
    t.name = file;
    t.mime = "image/png";
    t.licence.spdx = "CC0-1.0";
    t.licence.own = true;
    t.role = role;
    t.nor = nor;
    t.arm = arm;
    return patch::Assets::get().keep(t, read("tests/fixtures/assets/" + file), false);
  };
  const std::optional<patch::AssetMeta> nor = picture("textures/crate_nor.png", "nor", "", ""), arm = picture("textures/crate_diff.png", "arm", "", "");
  const std::optional<patch::AssetMeta> brick = nor && arm ? picture("brick.png", "", nor->id, arm->id) : std::nullopt;
  CHECK(brick && brick->nor == nor->id && brick->arm == arm->id, "a picture kept with its maps");
  if (!brick) return;
  // (the list on the device carries them: read again, the picture still names its maps)
  patch::AssetMeta back;
  CHECK(patch::assetFrom(patch::assetJson(*brick, true), back) && back.nor == nor->id && back.arm == arm->id && back.role.empty(), "its record carries them");
  CHECK(patch::assetFrom(patch::assetJson(*nor, true), back) && back.role == "nor", "a map's record says what it is");
  const MaterialPtr skin = AssetModels::get().skin(brick->id);
  CHECK(skin && skinmat::isDetailed(*skin) && skin->patch->key == "fspbrna" && std::get<Vector2>(skin->patch->uniforms.at("fsNormalScale")->value).y == 1, "the picture's material draws them");
  const MaterialPtr lone = AssetModels::get().skin(arm->id);
  CHECK(lone && !skinmat::isDetailed(*lone), "a picture without maps: plain, as before");
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
}

void pictures() {
  if (!plat::gl::createContext("gltf_pbr_test", W, H)) {
    std::printf("the pictures: left out – no OpenGL ES here\n");
    return;
  }
  skinmat::setDetailed(true);
  Renderer renderer;
  renderer.init();
  renderer.setSize(W, H);
  auto camera = perspectiveCamera(40, static_cast<double>(W) / H, 0.1, 100);
  camera->position.set(0, 0, 6);
  camera->lookAt(0, 0, 0);
  camera->updateMatrixWorld();
  const TexturePtr colour = flat(190, 190, 190, true);
  // a wall facing the eye, lit from the right
  const auto shot = [&](const MaterialPtr& material, const Vector3& lightFrom, double sky, bool high = false) {
    auto scene = make<Scene>();
    scene->background = Color(0x000000);
    if (sky > 0) scene->add(ambientLight(Color(0xffffff), sky));
    if (lightFrom.length() > 0) {
      LightPtr sun = directionalLight(Color(0xffffff), 2.5);
      sun->position.copy(lightFrom);
      scene->add(sun);
    }
    auto wall = make<Mesh>(planeGeometry(4, 3, 8, 8), material);
    scene->add(wall);
    scene->updateMatrixWorld(true);
    renderer.render(*scene, *camera);
    if (const char* dir = std::getenv("FS_TEST_PNG")) {
      static int n = 0;
      plat::gl::savePng(std::string(dir) + "/pbr" + std::to_string(n++) + ".png", W, H);
    }
    return high ? peak(renderer) : brightness(renderer, 0.35, 0.65, 0.35, 0.65);
  };
  const auto withNormal = [&](uint8_t r, uint8_t g) {
    const TexturePtr n = flat(r, g, 220);
    return skinmat::make({.map = colour}, [n] {
      skinmat::Maps m;
      m.normal = n;
      m.roughness = 1;
      m.arm = nullptr;
      return m;
    });
  };
  const Vector3 right(5, 0, 3);
  const double plain = shot(lambert({.map = colour}), right, 0);
  const double level = shot(withNormal(128, 128), right, 0);
  const double towards = shot(withNormal(215, 128), right, 0);
  const double away = shot(withNormal(40, 128), right, 0);
  std::printf("a wall lit from the right: plain %.1f, a level normal map %.1f, leaning to the light %.1f, away from it %.1f\n", plain, level, towards, away);
  CHECK(plain > 20, "the wall is lit at all (%.1f)", plain);
  CHECK(std::abs(level - plain) < plain * 0.12 + 3, "a level normal map changes nothing much (%.1f, %.1f)", level, plain);
  CHECK(towards > level + 15 && away < level - 15, "the normal map is drawn: %.1f > %.1f > %.1f", towards, level, away);
  // the green channel: up in a picture laid the usual way; a light from above
  const Vector3 above(0, 5, 3);
  const double up = shot(withNormal(128, 215), above, 0), down = shot(withNormal(128, 40), above, 0);
  std::printf("lit from above: leaning up %.1f, down %.1f\n", up, down);
  CHECK(up > down + 20, "the map's green is up (%.1f, %.1f)", up, down);
  // switched off: the plain picture again, with the very same material
  const MaterialPtr leaning = withNormal(215, 128);
  const double on = shot(leaning, right, 0);
  skinmat::setDetailed(false);
  const double off = shot(leaning, right, 0);
  skinmat::setDetailed(true);
  std::printf("the detailed materials on %.1f, off %.1f (plain %.1f)\n", on, off, plain);
  CHECK(std::abs(off - plain) < 2 && on > off + 15, "off: as the plain material (%.1f, %.1f, %.1f)", on, off, plain);
  // roughness: a smooth wall has a brighter highlight than a rough one (the light mirrored into the eye)
  const auto withRoughness = [&](double roughness, uint8_t armGreen) {
    const TexturePtr arm = flat(255, armGreen, 0);
    return skinmat::make({.map = colour}, [arm, roughness] {
      skinmat::Maps m;
      m.arm = arm;
      m.roughness = roughness;
      return m;
    });
  };
  const Vector3 mirrored(0.6, 0.4, 6);
  const double rough = shot(withRoughness(1, 255), mirrored, 0, true), smooth = shot(withRoughness(1, 70), mirrored, 0, true), byFactor = shot(withRoughness(0.3, 255), mirrored, 0, true);
  std::printf("the highlight: rough %.1f, smooth by the map %.1f, smooth by the factor %.1f\n", rough, smooth, byFactor);
  CHECK(smooth > rough + 10 && byFactor > rough + 10, "the roughness is drawn (%.1f, %.1f, %.1f)", rough, smooth, byFactor);
  // occlusion: darkens the sky's light, not the sun's
  const auto withOcclusion = [&](uint8_t red, bool on) {
    const TexturePtr arm = flat(red, 255, 0);
    return skinmat::make({.map = colour}, [arm, on] {
      skinmat::Maps m;
      m.arm = arm;
      m.occlusion = on;
      return m;
    });
  };
  const Vector3 none(0, 0, 0);
  const double open = shot(withOcclusion(255, true), none, 1.2), hidden = shot(withOcclusion(60, true), none, 1.2), ignored = shot(withOcclusion(60, false), none, 1.2);
  std::printf("the sky's light: open %.1f, occluded %.1f, a picture whose red is no occlusion %.1f\n", open, hidden, ignored);
  CHECK(open > 20 && hidden < open * 0.6 && std::abs(ignored - open) < 3, "the occlusion is drawn (%.1f, %.1f, %.1f)", open, hidden, ignored);
  // (issue #10) a metal – the ARM map's blue 1, a glTF model's metalness factor 1 – lit by the sky alone: no
  // environment map to reflect, it reflected nothing and was black; it reflects the sky's light – about as bright as a
  // surface of its colour, the same picture drawn plain
  const auto metal = [&](uint8_t blue, double metallic) {
    const TexturePtr arm = flat(255, 170, blue);
    return skinmat::make({.map = colour}, [arm, metallic] {
      skinmat::Maps m;
      m.arm = arm;
      m.occlusion = true;
      m.gltf = true;
      m.metallic = metallic;
      return m;
    });
  };
  const double skyPlain = shot(lambert({.map = colour}), none, 1.2), skyMetal = shot(metal(255, 1), none, 1.2), skyNoMetal = shot(metal(0, 1), none, 1.2);
  std::printf("the sky's light: plain %.1f, a metal %.1f, no metal %.1f\n", skyPlain, skyMetal, skyNoMetal);
  CHECK(skyPlain > 20 && skyMetal > skyPlain * 0.85 && skyMetal < skyPlain * 1.15, "a metal is not black where only the sky lights it (%.1f, plain %.1f)", skyMetal, skyPlain);
  CHECK(std::abs(skyNoMetal - skyPlain) < 3, "what is no metal as before (%.1f, %.1f)", skyNoMetal, skyPlain);
  const double sunPlain = shot(lambert({.map = colour}), Vector3(2, 3, 6), 1.2), sunMetal = shot(metal(255, 1), Vector3(2, 3, 6), 1.2);
  std::printf("in the sun as well: plain %.1f, a metal %.1f\n", sunPlain, sunMetal);
  CHECK(sunMetal > sunPlain * 0.45, "a metal in the sun is not black (%.1f, plain %.1f)", sunMetal, sunPlain);
}

}  // namespace

int main() {
  reader();
  materials();
  assets();
  pictures();
  skinmat::forgetDetailed();
  if (fails) {
    std::printf("gltf_pbr_test: %d failure(s)\n", fails);
    return 1;
  }
  std::puts("gltf_pbr_test: ok");
  return 0;
}
