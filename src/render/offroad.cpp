// SPDX-License-Identifier: AGPL-3.0-only
#include "render/offroad.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <unordered_map>

#include "core/geom.h"
#include "engine/geometries.h"
#include "engine/gltf.h"
#include "engine/renderer.h"
#include "render/assetmodels.h"
#include "render/expvehicle.h"
#include "render/skinmat.h"
#include "render/vehiclestream.h"
#include "world/assets.h"
#ifndef __EMSCRIPTEN__
#include "platform/native/canvas_native.h"
#endif

namespace fs {

namespace {

// ----------------------------------------------------------------------------- Utilities

double rand01(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return static_cast<double>(s & 0x00ffffffu) / static_cast<double>(0x01000000u);
}

std::string toLowerStr(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

#ifndef __EMSCRIPTEN__
bool readLocalBytes(const std::string& path, Bytes& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open()) return false;
  const std::streamsize sz = in.tellg();
  if (sz <= 0 || sz > 64 * 1024 * 1024) return false;
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(sz));
  return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz));
}
#endif

// ----------------------------------------------------------------------------- Real Poly Haven PBR texture bank

std::string& pbrDirStorage() {
  static auto* s = new std::string();
  return *s;
}

TexturePtr makeSolidFallbackTex(uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool srgb) {
  std::vector<uint8_t> px(4 * 4 * 4);
  for (size_t i = 0; i < 16; i++) {
    px[i * 4 + 0] = r;
    px[i * 4 + 1] = g;
    px[i * 4 + 2] = b;
    px[i * 4 + 3] = a;
  }
  TexturePtr t = dataTexture(std::move(px), 4, 4);
  t->wrapS = Wrapping::Repeat;
  t->wrapT = Wrapping::Repeat;
  t->minFilter = Filter::Linear;
  t->magFilter = Filter::Linear;
  t->generateMipmaps = false;
  t->srgb = srgb;
  t->needsUpdate();
  return t;
}

const TexturePtr& flatNormalTex() {
  static const auto* t = new TexturePtr(makeSolidFallbackTex(128, 128, 255, 255, false));
  return *t;
}

const TexturePtr& defaultRoughTex() {
  static const auto* t = new TexturePtr(makeSolidFallbackTex(204, 204, 204, 255, false));
  return *t;
}

#ifndef __EMSCRIPTEN__
TexturePtr decodeImageFileTex(const std::string& path, bool srgb, bool repeat = true, bool flipY = true) {
  Bytes bytes;
  if (!readLocalBytes(path, bytes)) return nullptr;
  Image img = canvasNative::decodeNow(bytes);
  if (!img) return nullptr;
  auto t = make<Texture>();
  t->image = img.handle;
  t->ownsImage = true;
  t->releaseSourceAfterUpload = false;
  t->width = img.width;
  t->height = img.height;
  t->srgb = srgb;
  t->flipY = flipY;
  t->wrapS = repeat ? Wrapping::Repeat : Wrapping::ClampToEdge;
  t->wrapT = repeat ? Wrapping::Repeat : Wrapping::ClampToEdge;
  t->minFilter = Filter::LinearMipmapLinear;
  t->magFilter = Filter::Linear;
  t->anisotropy = 8;
  t->needsUpdate();
  return t;
}

std::vector<std::string> candidatePbrDirs() {
  std::vector<std::string> dirs;
  if (!pbrDirStorage().empty()) dirs.push_back(pbrDirStorage());
  if (const char* env = std::getenv("FS_POLYHAVEN_CACHE"); env && *env) dirs.push_back(env);
  if (const char* env2 = std::getenv("FS_POLYHAVEN_DIR"); env2 && *env2) dirs.push_back(env2);
  dirs.push_back("polyhaven_cache");
  dirs.push_back("docs/polyhaven_cache");
  dirs.push_back("../driving-simulator.blend/docs/polyhaven_cache");
  if (const char* home = std::getenv("HOME"); home && *home) {
    dirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/docs/polyhaven_cache");
  }
  return dirs;
}

TexturePtr findLocalPbrMap(const std::string& slug, std::initializer_list<const char*> suffixes, bool srgb) {
  const std::vector<std::string> dirs = candidatePbrDirs();
  for (const std::string& dir : dirs) {
    for (const char* suf : suffixes) {
      if (TexturePtr t = decodeImageFileTex(dir + "/" + slug + suf, srgb)) return t;
    }
  }
  return nullptr;
}
#endif

struct PbrTriplet {
  TexturePtr diff;
  TexturePtr norm;
  TexturePtr rough;
  bool real = false;
};

PbrTriplet loadPolyHavenTriplet(std::initializer_list<const char*> slugs, Color fallbackColor) {
  PbrTriplet out;
  // 1. Check live in-game Poly Haven library (patch::Assets + AssetModels from look / phworld)
  const std::vector<patch::AssetMeta> mine = patch::Assets::get().mine();
  for (const char* slug : slugs) {
    const std::string from = std::string("polyhaven:") + slug;
    for (const patch::AssetMeta& m : mine) {
      if (m.kind == "texture" && m.role.empty() && m.from == from && patch::Assets::get().bytes(m.id)) {
        out.diff = AssetModels::get().texture(m.id);
        if (!m.nor.empty()) out.norm = AssetModels::get().map(m.nor);
        if (!m.arm.empty()) out.rough = AssetModels::get().map(m.arm);
        if (out.diff) {
          out.real = true;
          break;
        }
      }
    }
    if (out.real) break;
  }

#ifndef __EMSCRIPTEN__
  // 2. Native local Poly Haven 1K/2K JPEG/PNG cache (diffuse + nor_gl + rough)
  if (!out.real) {
    for (const char* slug : slugs) {
      TexturePtr d = findLocalPbrMap(slug, {"_diffuse_1k.jpg", "_diff_1k.jpg", "_diffuse_2k.jpg", "_diffuse_1k.png"}, true);
      if (!d) continue;
      out.diff = std::move(d);
      out.norm = findLocalPbrMap(slug, {"_nor_gl_1k.jpg", "_nor_gl_2k.jpg", "_nor_gl_1k.png"}, false);
      out.rough = findLocalPbrMap(slug, {"_rough_1k.jpg", "_arm_1k.jpg", "_rough_2k.jpg", "_rough_1k.png"}, false);
      out.real = true;
      break;
    }
  }
#endif

  if (!out.diff) {
    out.diff = makeSolidFallbackTex(
        static_cast<uint8_t>(std::clamp(std::lround(fallbackColor.r * 255.0), 0l, 255l)),
        static_cast<uint8_t>(std::clamp(std::lround(fallbackColor.g * 255.0), 0l, 255l)),
        static_cast<uint8_t>(std::clamp(std::lround(fallbackColor.b * 255.0), 0l, 255l)),
        255, true);
  }
  if (!out.norm) out.norm = flatNormalTex();
  if (!out.rough) out.rough = defaultRoughTex();
  return out;
}

struct OffroadPbrBank {
  std::string cachedDir;
  uint64_t cachedAssetsVer = 0;
  PbrTriplet mud;       // brown_mud_02 / brown_mud_03 (pure dark clay mud, zero grass)
  PbrTriplet shoulder;  // mud_forest / brown_mud_leaves_01 (forest floor leaves & damp soil)
  PbrTriplet grass;     // grass_ground (taiga valley grass)
  PbrTriplet gravel;    // gravel_road (rocky slopes & creek beds)
  PbrTriplet snow;      // snow_02 (granular winter snow)
  PbrTriplet rock;      // coast_land_rocks_01 (split mossy granite)
  PbrTriplet wood;      // bark_brown_02 / moss_wood (fissured tree bark)
};

const OffroadPbrBank& offroadPbrBank() {
  static auto* bank = new OffroadPbrBank();
  const uint64_t ver = patch::Assets::get().version;
  if (bank->mud.diff && bank->cachedDir == pbrDirStorage() && bank->cachedAssetsVer == ver) {
    return *bank;
  }
  bank->cachedDir = pbrDirStorage();
  bank->cachedAssetsVer = ver;
  bank->mud = loadPolyHavenTriplet({"brown_mud_02", "brown_mud_03", "mud_forest", "forrest_ground_01", "dirt"}, Color(0x3a2b1d));
  bank->shoulder = loadPolyHavenTriplet({"mud_forest", "brown_mud_leaves_01", "forrest_ground_01", "gravel_road"}, Color(0x403121));
  bank->grass = loadPolyHavenTriplet({"grass_ground", "sparse_grass", "leafy_grass"}, Color(0x3a4d2c));
  bank->gravel = loadPolyHavenTriplet({"gravel_road", "brown_mud_leaves_01", "rocky_trail"}, Color(0x5e584e));
  bank->snow = loadPolyHavenTriplet({"snow_02", "gravel_road"}, Color(0xdde6f0));
  bank->rock = loadPolyHavenTriplet({"coast_land_rocks_01", "rocky_trail", "gravel_road"}, Color(0x6b6d68));
  bank->wood = loadPolyHavenTriplet({"bark_brown_02", "moss_wood", "dirt"}, Color(0x4e3c29));
  return *bank;
}

// ----------------------------------------------------------------------------- Real CC0 3D European Trees (GLB)

struct TreePartTemplate {
  GeometryPtr geo;
  MaterialPtr mat;
  bool isFoliage = false;
};

struct TreeSpeciesTemplate {
  std::vector<TreePartTemplate> parts;
  double nativeHeight = 12.0;
  bool loaded = false;
};

#ifndef __EMSCRIPTEN__
bool findGameAssetGlbBytes(const std::string& id, bool preferLod1, Bytes& out) {
  // 1. Check patch::Assets registry
  const std::string from = "game_assets:" + id;
  for (const patch::AssetMeta& m : patch::Assets::get().mine()) {
    if (m.kind == "model" && m.from == from) {
      if (auto b = patch::Assets::get().bytes(m.id); b && gltf::isGlb(*b)) {
        out = *b;
        return true;
      }
    }
  }
  // 2. Check local game_assets/ directories
  std::vector<std::string> dirs;
  const std::string& vdir = VehicleStream::get().localDir();
  if (!vdir.empty()) {
    dirs.push_back(vdir);
  } else {
    if (const char* env = std::getenv("FS_EXPERIMENTAL_ASSETS"); env && *env) dirs.push_back(env);
    dirs.push_back("game_assets");
    dirs.push_back("web/game_assets");
    dirs.push_back("docs/game_assets");
    dirs.push_back("../driving-simulator.blend/docs/game_assets");
    dirs.push_back("../driving-simulator.blend/game_assets");
    if (const char* home = std::getenv("HOME"); home && *home) {
      dirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/docs/game_assets");
      dirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/game_assets");
    }
  }
  const std::vector<std::string> files = preferLod1
      ? std::vector<std::string>{id + "_lod1.glb", id + "_lod0.glb", id + ".glb"}
      : std::vector<std::string>{id + "_lod0.glb", id + "_lod1.glb", id + ".glb"};
  for (const std::string& d : dirs) {
    for (const std::string& f : files) {
      if (readLocalBytes(d + "/" + f, out) && gltf::isGlb(out)) return true;
    }
  }
  return false;
}
#endif

TexturePtr decodeGltfImageSync(const gltf::Image& im, bool srgb) {
  if (im.bytes.empty()) return nullptr;
#ifndef __EMSCRIPTEN__
  Image img = canvasNative::decodeNow(im.bytes);
  if (!img) return nullptr;
  auto t = make<Texture>();
  t->image = img.handle;
  t->ownsImage = true;
  t->releaseSourceAfterUpload = false;
  t->width = img.width;
  t->height = img.height;
  t->srgb = srgb;
  t->flipY = false;
  t->wrapS = Wrapping::Repeat;
  t->wrapT = Wrapping::Repeat;
  t->minFilter = Filter::LinearMipmapLinear;
  t->magFilter = Filter::Linear;
  t->anisotropy = 4;
  t->needsUpdate();
  return t;
#else
  TexturePtr t = gltf::mapTexture(im);
  if (t) {
    t->srgb = srgb;
    t->wrapS = Wrapping::Repeat;
    t->wrapT = Wrapping::Repeat;
  }
  return t;
#endif
}

const TreeSpeciesTemplate& loadTreeSpecies(const std::string& id, bool lod1, bool snowy) {
  static auto* cache = new std::unordered_map<std::string, TreeSpeciesTemplate>();
  const std::string key = id + (lod1 ? "|lod1" : "|lod0") + (snowy ? "|snow" : "|green");
  if (auto it = cache->find(key); it != cache->end()) return it->second;

  TreeSpeciesTemplate tpl;
  Bytes bytes;
#ifndef __EMSCRIPTEN__
  const bool found = findGameAssetGlbBytes(id, lod1, bytes);
#else
  bool found = false;
  const std::string from = "game_assets:" + id;
  for (const patch::AssetMeta& m : patch::Assets::get().mine()) {
    if (m.kind == "model" && m.from == from) {
      if (auto b = patch::Assets::get().bytes(m.id); b && gltf::isGlb(*b)) {
        bytes = *b;
        found = true;
        break;
      }
    }
  }
#endif

  gltf::Model model;
  if (found && gltf::parseGlb(bytes, model) && !model.prims.empty()) {
    const double minY = model.box[1];
    const double maxY = model.box[4];
    tpl.nativeHeight = std::max(0.8, maxY - minY);

    std::vector<TexturePtr> decodedTex(model.images.size());
    for (size_t i = 0; i < model.images.size(); i++) {
      decodedTex[i] = decodeGltfImageSync(model.images[i], true);
    }

    for (const gltf::Primitive& pr : model.prims) {
      if (pr.pos.empty() || pr.index.empty()) continue;
      std::vector<float> pos = pr.pos;
      // Ground root cleanly at Y = 0
      for (size_t i = 1; i < pos.size(); i += 3) {
        pos[i] = static_cast<float>(static_cast<double>(pos[i]) - minY);
      }
      auto geo = make<BufferGeometry>();
      geo->setAttribute("position", attr(std::move(pos), 3));
      if (!pr.normal.empty()) geo->setAttribute("normal", attr(pr.normal, 3));
      if (!pr.uv.empty()) geo->setAttribute("uv", attr(pr.uv, 2));
      geo->setIndex(pr.index);
      if (pr.normal.empty()) geo->computeVertexNormals();
      geo->computeBoundingSphere();

      const gltf::Material* gm = (pr.material >= 0 && static_cast<size_t>(pr.material) < model.materials.size())
                                     ? &model.materials[static_cast<size_t>(pr.material)]
                                     : nullptr;
      const bool isFoliage = gm && (gm->alphaMode == "MASK" || gm->doubleSided ||
                                    toLowerStr(gm->name).find("needle") != std::string::npos ||
                                    toLowerStr(gm->name).find("foliage") != std::string::npos ||
                                    toLowerStr(gm->name).find("leaf") != std::string::npos);

      TexturePtr mapTex;
      if (gm && gm->baseTex >= 0 && static_cast<size_t>(gm->baseTex) < decodedTex.size()) {
        mapTex = decodedTex[static_cast<size_t>(gm->baseTex)];
      }
      Color baseCol(1.0, 1.0, 1.0);
      if (gm) baseCol.setRGB(gm->base[0], gm->base[1], gm->base[2]);

      MaterialPtr mat = lambert({
          .color = baseCol,
          .map = mapTex,
          .side = isFoliage ? Side::Double : Side::Front,
          .alphaTest = (gm && gm->alphaMode == "MASK") ? std::clamp(gm->alphaCutoff, 0.25, 0.65) : 0.0,
      });

      // Soft canopy wrap lighting + backlit subsurface translucency + winter snow dusting on frozen_river
      if (isFoliage) {
        auto patch = std::make_shared<ShaderPatch>();
        patch->key = snowy ? "offroad-cc0-foliage-snow-v2" : "offroad-cc0-foliage-green-v2";
        patch->after(ShaderPatch::Vertex, "common", "varying float vTreeUpY;\n");
        patch->after(ShaderPatch::Vertex, "project_vertex", "vTreeUpY = clamp(normal.y, -1.0, 1.0);\n");
        patch->after(ShaderPatch::Fragment, "common", "varying float vTreeUpY;\n");
        if (snowy) {
          patch->after(ShaderPatch::Fragment, "color_fragment", R"GLSL(
{
  float snowCap = smoothstep(-0.25, 0.80, vTreeUpY) * 0.62 + 0.12;
  vec3 winterTint = mix(diffuseColor.rgb * vec3(0.68, 0.78, 0.82), vec3(0.84, 0.90, 0.96), snowCap);
  diffuseColor.rgb = winterTint;
}
)GLSL");
        }
        patch->after(ShaderPatch::Fragment, "lights_lambert_pars_fragment", R"GLSL(
void RE_Direct_OrFoliage(const in IncidentLight directLight, const in vec3 geometryPosition, const in vec3 geometryNormal,
                         const in vec3 geometryViewDir, const in vec3 geometryClearcoatNormal,
                         const in LambertMaterial material, inout ReflectedLight reflectedLight) {
  float dotNL = dot(geometryNormal, directLight.direction);
  float wrapNL = saturate((dotNL + 0.38) / 1.38);
  float backLight = pow(max(dot(-geometryViewDir, directLight.direction), 0.0), 3.0);
  vec3 sss = material.diffuseColor * vec3(1.12, 1.22, 0.72);
  reflectedLight.directDiffuse += (wrapNL * BRDF_Lambert(material.diffuseColor) + backLight * 0.34 * BRDF_Lambert(sss)) * directLight.color;
}
#undef RE_Direct
#define RE_Direct RE_Direct_OrFoliage
)GLSL");
        mat->patch = patch;
      }

      tpl.parts.push_back(TreePartTemplate{geo, mat, isFoliage});
    }
    tpl.loaded = !tpl.parts.empty();
  }

  return cache->emplace(key, std::move(tpl)).first->second;
}

// ----------------------------------------------------------------------------- 3D Sculpted Geometries (Boulders, Clods, Floes)

const GeometryPtr& sculptedBoulderGeometry() {
  static const auto* geo = new GeometryPtr([] {
    GeometryPtr g = icosahedronGeometry(1.0, 2);
    const AttrPtr pos = g->position();
    const size_t n = pos->count();
    std::vector<float> uvs(n * 2, 0.0f);
    std::vector<float> cols(n * 3, 1.0f);

    const std::array<Vector3, 6> planes = {{
        Vector3(0.75, 0.55, 0.36).normalize(),
        Vector3(-0.68, 0.42, 0.60).normalize(),
        Vector3(0.22, 0.64, -0.74).normalize(),
        Vector3(-0.45, 0.30, -0.84).normalize(),
        Vector3(0.86, -0.15, -0.49).normalize(),
        Vector3(-0.82, 0.25, -0.51).normalize(),
    }};

    for (size_t i = 0; i < n; i++) {
      Vector3 p(pos->getX(i), pos->getY(i), pos->getZ(i));
      const Vector3 dir = p.clone().normalize();
      double r = 0.92;
      for (const Vector3& pl : planes) {
        const double d = dir.dot(pl);
        if (d > 0.58) r -= (d - 0.58) * 0.55;
      }
      const double n1 = std::sin(dir.x * 4.7 + dir.z * 3.1) * std::cos(dir.y * 5.2 - dir.x * 2.3);
      const double n2 = std::sin(dir.x * 9.3 - dir.y * 7.8 + dir.z * 8.1);
      r += n1 * 0.11 + n2 * 0.045;
      p.copy(dir).multiplyScalar(r);
      p.x *= 1.18;
      p.z *= 0.96;
      if (p.y < -0.25) p.y = -0.25 + (p.y + 0.25) * 0.35;
      p.y += 0.36;
      pos->setXYZ(i, p.x, p.y, p.z);

      const double u = std::atan2(dir.z, dir.x) / (2.0 * PI) + 0.5;
      const double v = dir.y * 0.5 + 0.5;
      uvs[i * 2 + 0] = static_cast<float>(u * 2.0);
      uvs[i * 2 + 1] = static_cast<float>(v * 2.0);

      const double moss = std::clamp((dir.y - 0.38) * 1.65, 0.0, 0.55);
      const double ao = std::clamp(0.58 + (p.y / 1.2) * 0.52, 0.45, 1.05);
      cols[i * 3 + 0] = static_cast<float>(ao * (1.0 - moss * 0.38));
      cols[i * 3 + 1] = static_cast<float>(ao * (1.0 - moss * 0.08));
      cols[i * 3 + 2] = static_cast<float>(ao * (1.0 - moss * 0.46));
    }
    g->setAttribute("uv", attr(std::move(uvs), 2));
    g->setAttribute("color", attr(std::move(cols), 3));
    g->computeVertexNormals();
    g->computeBoundingSphere();
    return g;
  }());
  return *geo;
}

// Craggy torn 3D mud fleck / small irregular clay clump geometry (angular natural break edges, zero smooth potato look)
const GeometryPtr& mudClodGeometry() {
  static const auto* geo = new GeometryPtr([] {
    GeometryPtr g = icosahedronGeometry(1.0, 1);
    const AttrPtr pos = g->position();
    const size_t n = pos->count();
    std::vector<float> uvs(n * 2, 0.0f);
    for (size_t i = 0; i < n; i++) {
      Vector3 p(pos->getX(i), pos->getY(i), pos->getZ(i));
      const Vector3 d = p.clone().normalize();
      const double crag1 = std::sin(d.x * 5.7 + d.y * 4.1) * std::cos(d.z * 5.2 - d.x * 3.3);
      const double crag2 = std::sin(d.y * 9.4 - d.z * 8.1 + d.x * 7.2);
      const double pinch = (d.y > 0.2 ? 0.85 : 1.08);
      const double r = (0.72 + crag1 * 0.28 + crag2 * 0.14) * pinch;
      p.copy(d).multiplyScalar(r);
      p.x *= 1.32;
      p.y *= 0.72;
      p.z *= 0.94;
      pos->setXYZ(i, p.x, p.y, p.z);
      uvs[i * 2 + 0] = static_cast<float>(std::atan2(d.z, d.x) / (2.0 * PI) + 0.5);
      uvs[i * 2 + 1] = static_cast<float>(d.y * 0.5 + 0.5);
    }
    g->setAttribute("uv", attr(std::move(uvs), 2));
    g->computeVertexNormals();
    g->computeBoundingSphere();
    return g;
  }());
  return *geo;
}

// 3D multi-blade swamp sedge, bog reed & tufted grass clump (1 single InstancedMesh draw call, zero alpha halos!)
const GeometryPtr& bogReedTuftGeometry() {
  static const auto* geo = new GeometryPtr([] {
    std::vector<float> pos, nor, col;
    std::vector<uint32_t> idx;

    auto addBlade = [&](double ox, double oz, double ang, double height, double width, double arch,
                        double rBase, double gBase, double bBase,
                        double rTip, double gTip, double bTip) {
      const double ca = std::cos(ang), sa = std::sin(ang);
      // Side vector perpendicular to blade bend direction
      const double sx = -sa, sz = ca;
      constexpr int SEGS = 4;
      const uint32_t baseV = static_cast<uint32_t>(pos.size() / 3);
      for (int s = 0; s <= SEGS; s++) {
        const double t = static_cast<double>(s) / SEGS;
        const double bend = arch * (0.35 * t * t + 0.65 * t * t * t);
        const double cx = ox + ca * bend;
        const double cz = oz + sa * bend;
        const double cy = height * (t - 0.18 * t * t * t);
        const double halfW = width * (1.0 - t * 0.94);
        // Upward-leaning normal so raking sunlight catches slender arched sedge blades cleanly
        Vector3 nVec(-ca * (0.24 + 0.42 * t), 0.80 - 0.24 * t, -sa * (0.24 + 0.42 * t));
        nVec.normalize();
        const float cr = static_cast<float>(rBase * (1.0 - t) + rTip * t);
        const float cg = static_cast<float>(gBase * (1.0 - t) + gTip * t);
        const float cb = static_cast<float>(bBase * (1.0 - t) + bTip * t);
        if (s < SEGS) {
          pos.insert(pos.end(), {static_cast<float>(cx - sx * halfW), static_cast<float>(cy), static_cast<float>(cz - sz * halfW)});
          nor.insert(nor.end(), {static_cast<float>(nVec.x), static_cast<float>(nVec.y), static_cast<float>(nVec.z)});
          col.insert(col.end(), {cr, cg, cb});
          pos.insert(pos.end(), {static_cast<float>(cx + sx * halfW), static_cast<float>(cy), static_cast<float>(cz + sz * halfW)});
          nor.insert(nor.end(), {static_cast<float>(nVec.x), static_cast<float>(nVec.y), static_cast<float>(nVec.z)});
          col.insert(col.end(), {cr, cg, cb});
        } else {
          // Pointed natural reed tip
          pos.insert(pos.end(), {static_cast<float>(cx), static_cast<float>(cy), static_cast<float>(cz)});
          nor.insert(nor.end(), {static_cast<float>(nVec.x), static_cast<float>(nVec.y), static_cast<float>(nVec.z)});
          col.insert(col.end(), {cr, cg, cb});
        }
      }
      for (int s = 0; s < SEGS - 1; s++) {
        const uint32_t v0 = baseV + static_cast<uint32_t>(s * 2);
        const uint32_t v1 = v0 + 1;
        const uint32_t v2 = v0 + 2;
        const uint32_t v3 = v0 + 3;
        idx.insert(idx.end(), {v0, v1, v2, v1, v3, v2});
      }
      const uint32_t topL = baseV + static_cast<uint32_t>((SEGS - 1) * 2);
      const uint32_t tipV = baseV + static_cast<uint32_t>(SEGS * 2);
      idx.insert(idx.end(), {topL, topL + 1, tipV});
    };

    // 16 slender arched sedge/grass blades + 3 fine golden-russet marsh stalks (organic silhouette even close up!)
    uint32_t seed = 0x5ed6e01u;
    for (int i = 0; i < 16; i++) {
      const double a = (2.0 * PI * i / 16.0) + (rand01(seed) - 0.5) * 0.28;
      const double rOff = 0.02 + rand01(seed) * 0.14;
      const double h = 0.34 + rand01(seed) * 0.42;
      const double w = 0.015 + rand01(seed) * 0.012;
      const double arch = 0.18 + rand01(seed) * 0.28;
      const bool russet = (i % 4 == 0);
      addBlade(std::cos(a) * rOff, std::sin(a) * rOff, a, h, w, arch,
               0.14, 0.16, 0.08,
               russet ? 0.46 : 0.32, russet ? 0.39 : 0.41, russet ? 0.18 : 0.16);
    }
    for (int i = 0; i < 3; i++) {
      const double a = 0.7 + i * 2.08;
      addBlade(std::cos(a) * 0.05, std::sin(a) * 0.05, a, 0.82 + i * 0.12, 0.014, 0.18,
               0.18, 0.17, 0.09, 0.52, 0.43, 0.20);
    }

    auto g = make<BufferGeometry>();
    g->setAttribute("position", attr(std::move(pos), 3));
    g->setAttribute("normal", attr(std::move(nor), 3));
    g->setAttribute("color", attr(std::move(col), 3));
    g->setIndex(idx);
    g->computeBoundingSphere();
    return g;
  }());
  return *geo;
}

// Bark-textured timber log (X-axis length 1.0, radius ~1.0) with pale saw-cut end-cap heartwood rings!
const GeometryPtr& barkLogGeometry() {
  static const auto* geo = new GeometryPtr([] {
    constexpr int SEG = 12;
    std::vector<float> pos, nor, uv, col;
    std::vector<uint32_t> idx;

    // 1. Cylindrical bark barrel along X in [-0.5, +0.5]
    for (int end = 0; end <= 1; end++) {
      const float x = end == 0 ? -0.5f : 0.5f;
      const float rad = end == 0 ? 0.96f : 1.0f;
      for (int s = 0; s <= SEG; s++) {
        const double a = 2.0 * PI * s / SEG;
        const float ca = static_cast<float>(std::cos(a));
        const float sa = static_cast<float>(std::sin(a));
        pos.insert(pos.end(), {x, ca * rad, sa * rad});
        nor.insert(nor.end(), {0.0f, ca, sa});
        // Wrap bark fissures lengthwise along V and around circumference along U
        uv.insert(uv.end(), {static_cast<float>(s) / SEG * 1.5f, end == 0 ? 0.0f : 2.4f});
        col.insert(col.end(), {0.96f, 0.94f, 0.90f});
      }
    }
    const int ring = SEG + 1;
    for (int s = 0; s < SEG; s++) {
      const uint32_t a = static_cast<uint32_t>(s);
      const uint32_t b = a + 1;
      const uint32_t c = a + static_cast<uint32_t>(ring);
      const uint32_t d = c + 1;
      idx.insert(idx.end(), {a, c, b, b, c, d});
    }

    // 2. Saw-cut lighter heartwood end-cap disks with concentric inner growth-ring tint at x = -0.5 and +0.5
    auto addCap = [&](float x, float nx, float rad, bool flip) {
      const uint32_t cIdx = static_cast<uint32_t>(pos.size() / 3);
      // Warm pale saw-cut spruce heartwood center
      pos.insert(pos.end(), {x, 0.0f, 0.0f});
      nor.insert(nor.end(), {nx, 0.0f, 0.0f});
      uv.insert(uv.end(), {0.5f, 0.5f});
      col.insert(col.end(), {1.65f, 1.38f, 0.96f});

      // Inner growth ring (r = 0.58)
      const uint32_t innerBase = static_cast<uint32_t>(pos.size() / 3);
      for (int s = 0; s < SEG; s++) {
        const double a = 2.0 * PI * s / SEG;
        const float ca = static_cast<float>(std::cos(a));
        const float sa = static_cast<float>(std::sin(a));
        pos.insert(pos.end(), {x, ca * rad * 0.58f, sa * rad * 0.58f});
        nor.insert(nor.end(), {nx, 0.0f, 0.0f});
        uv.insert(uv.end(), {0.5f + ca * 0.14f, 0.5f + sa * 0.14f});
        col.insert(col.end(), {1.38f, 1.12f, 0.76f});
      }
      // Outer sapwood & dark bark rim (r = 0.96)
      const uint32_t outerBase = static_cast<uint32_t>(pos.size() / 3);
      for (int s = 0; s < SEG; s++) {
        const double a = 2.0 * PI * s / SEG;
        const float ca = static_cast<float>(std::cos(a));
        const float sa = static_cast<float>(std::sin(a));
        pos.insert(pos.end(), {x, ca * rad, sa * rad});
        nor.insert(nor.end(), {nx, 0.0f, 0.0f});
        uv.insert(uv.end(), {0.5f + ca * 0.26f, 0.5f + sa * 0.26f});
        col.insert(col.end(), {1.52f, 1.26f, 0.88f});
      }
      for (int s = 0; s < SEG; s++) {
        const uint32_t sn = static_cast<uint32_t>((s + 1) % SEG);
        const uint32_t i0 = innerBase + static_cast<uint32_t>(s);
        const uint32_t i1 = innerBase + sn;
        const uint32_t o0 = outerBase + static_cast<uint32_t>(s);
        const uint32_t o1 = outerBase + sn;
        if (flip) {
          idx.insert(idx.end(), {cIdx, i1, i0, i0, i1, o0, i1, o1, o0});
        } else {
          idx.insert(idx.end(), {cIdx, i0, i1, i0, o0, i1, i1, o0, o1});
        }
      }
    };
    addCap(-0.5f, -1.0f, 0.96f, true);
    addCap(0.5f, 1.0f, 1.0f, false);

    auto g = make<BufferGeometry>();
    g->setAttribute("position", attr(std::move(pos), 3));
    g->setAttribute("normal", attr(std::move(nor), 3));
    g->setAttribute("uv", attr(std::move(uv), 2));
    g->setAttribute("color", attr(std::move(col), 3));
    g->setIndex(idx);
    g->computeBoundingSphere();
    return g;
  }());
  return *geo;
}

// Ambient floating ice floes along outer unfractured river channel
const GeometryPtr& iceFloeGeometry() {
  static const auto* geo = new GeometryPtr([] {
    constexpr int SIDES = 7;
    std::vector<float> pos, nor, col;
    std::vector<uint32_t> idx;
    const std::array<double, SIDES> rad = {1.05, 0.86, 1.12, 0.78, 0.98, 1.08, 0.84};
    const double hTop = 0.09, hBot = -0.09;

    pos.insert(pos.end(), {0.0f, static_cast<float>(hTop), 0.0f});
    nor.insert(nor.end(), {0.0f, 1.0f, 0.0f});
    col.insert(col.end(), {0.88f, 0.94f, 0.99f});
    for (int i = 0; i < SIDES; i++) {
      const double a = 2.0 * PI * i / SIDES;
      pos.insert(pos.end(), {static_cast<float>(std::cos(a) * rad[i]), static_cast<float>(hTop), static_cast<float>(std::sin(a) * rad[i])});
      nor.insert(nor.end(), {0.0f, 1.0f, 0.0f});
      col.insert(col.end(), {0.78f, 0.90f, 0.98f});
    }
    for (int i = 0; i < SIDES; i++) {
      idx.insert(idx.end(), {0u, static_cast<uint32_t>(1 + (i + 1) % SIDES), static_cast<uint32_t>(1 + i)});
    }
    const uint32_t sb = static_cast<uint32_t>(pos.size() / 3);
    for (int i = 0; i < SIDES; i++) {
      const double a = 2.0 * PI * i / SIDES;
      const double ca = std::cos(a), sa = std::sin(a);
      pos.insert(pos.end(), {static_cast<float>(ca * rad[i]), static_cast<float>(hTop), static_cast<float>(sa * rad[i])});
      nor.insert(nor.end(), {static_cast<float>(ca), 0.15f, static_cast<float>(sa)});
      col.insert(col.end(), {0.62f, 0.86f, 0.97f});
      pos.insert(pos.end(), {static_cast<float>(ca * rad[i] * 1.04), static_cast<float>(hBot), static_cast<float>(sa * rad[i] * 1.04)});
      nor.insert(nor.end(), {static_cast<float>(ca), -0.15f, static_cast<float>(sa)});
      col.insert(col.end(), {0.30f, 0.64f, 0.84f});
    }
    for (int i = 0; i < SIDES; i++) {
      const uint32_t a0 = sb + static_cast<uint32_t>(i * 2);
      const uint32_t a1 = a0 + 1;
      const uint32_t b0 = sb + static_cast<uint32_t>(((i + 1) % SIDES) * 2);
      const uint32_t b1 = b0 + 1;
      idx.insert(idx.end(), {a0, b0, a1, b0, b1, a1});
    }
    auto g = make<BufferGeometry>();
    g->setAttribute("position", attr(std::move(pos), 3));
    g->setAttribute("normal", attr(std::move(nor), 3));
    g->setAttribute("color", attr(std::move(col), 3));
    g->setIndex(idx);
    g->computeBoundingSphere();
    return g;
  }());
  return *geo;
}

// ----------------------------------------------------------------------------- Real Poly Haven PBR Materials

MaterialPtr makeTerrainPbrMaterial(bool isClipmap, bool isSnowy, const UniformPtr& uClipCenter, const UniformPtr& uClipInnerR) {
  const OffroadPbrBank& pbr = offroadPbrBank();
  MaterialPtr mat = phong({
      .color = Color(0xffffff),
      .map = pbr.mud.diff,
      .vertexColors = true,
      .specular = Color(0x40454c),
      .shininess = 24.0,
  });
  if (isClipmap) {
    mat->polygonOffset = true;
    mat->polygonOffsetFactor = -1.0;
    mat->polygonOffsetUnits = -1.0;
  }

  auto patch = std::make_shared<ShaderPatch>();
  patch->key = std::string(isClipmap ? "offroad-voxel-clipmap-pbr-v3" : "offroad-outer-terrain-pbr-v3") +
               (isSnowy ? "-snow" : "-mud");
  patch->uniform("uOrMudNorm", uniform(pbr.mud.norm));
  patch->uniform("uOrMudRough", uniform(isSnowy ? pbr.snow.rough : pbr.mud.rough));
  patch->uniform("uOrShoulderDiff", uniform(isSnowy ? pbr.snow.diff : pbr.shoulder.diff));
  patch->uniform("uOrShoulderNorm", uniform(isSnowy ? pbr.snow.norm : pbr.shoulder.norm));
  patch->uniform("uOrGrassDiff", uniform(pbr.grass.diff));
  patch->uniform("uOrGrassNorm", uniform(pbr.grass.norm));
  patch->uniform("uOrGravelDiff", uniform(pbr.gravel.diff));
  patch->uniform("uOrGravelNorm", uniform(pbr.gravel.norm));
  if (!isClipmap && uClipCenter && uClipInnerR) {
    patch->uniform("uClipCenter", uClipCenter);
    patch->uniform("uClipInnerR", uClipInnerR);
  }

  if (isClipmap) {
    patch->after(ShaderPatch::Vertex, "common", R"GLSL(
attribute vec4 aSplat;
attribute vec4 aVoxel;
varying vec4 vOrSplat;
varying vec4 vOrVoxel;
varying vec3 vOrWorldPos;
varying float vOrUp;
)GLSL");
    patch->after(ShaderPatch::Vertex, "project_vertex", R"GLSL(
vOrSplat = aSplat;
vOrVoxel = aVoxel;
vOrWorldPos = (modelMatrix * vec4(transformed, 1.0)).xyz;
vOrUp = clamp(normal.y, 0.0, 1.0);
)GLSL");
  } else {
    patch->after(ShaderPatch::Vertex, "common", R"GLSL(
attribute vec4 aSplat;
varying vec4 vOrSplat;
varying vec3 vOrWorldPos;
varying float vOrUp;
)GLSL");
    patch->after(ShaderPatch::Vertex, "project_vertex", R"GLSL(
vOrSplat = aSplat;
vOrWorldPos = (modelMatrix * vec4(transformed, 1.0)).xyz;
vOrUp = clamp(normal.y, 0.0, 1.0);
)GLSL");
  }

  std::string fragCommon = R"GLSL(
uniform sampler2D uOrMudNorm;
uniform sampler2D uOrMudRough;
uniform sampler2D uOrShoulderDiff;
uniform sampler2D uOrShoulderNorm;
uniform sampler2D uOrGrassDiff;
uniform sampler2D uOrGrassNorm;
uniform sampler2D uOrGravelDiff;
uniform sampler2D uOrGravelNorm;
varying vec4 vOrSplat;
varying vec3 vOrWorldPos;
varying float vOrUp;
float fsOrWet = 0.0;
float fsOrIce = 0.0;
float fsOrSnow = 0.0;
float fsOrPureMudW = 0.0;
float fsOrShoulderW = 0.0;
float fsOrGrassW = 0.0;
float fsOrGravelW = 0.0;
vec2 fsOrTreadGrad = vec2(0.0);

float fsOrHash21(vec2 p) {
  p = fract(p * vec2(123.34, 456.21));
  p += dot(p, p + 45.32);
  return fract(p.x * p.y);
}

float fsOrNoise(vec2 p) {
  vec2 i = floor(p);
  vec2 f = fract(p);
  vec2 u = f * f * (3.0 - 2.0 * f);
  return mix(mix(fsOrHash21(i), fsOrHash21(i + vec2(1.0, 0.0)), u.x),
             mix(fsOrHash21(i + vec2(0.0, 1.0)), fsOrHash21(i + vec2(1.0, 1.0)), u.x), u.y);
}

mat3 fsOrTangentFrame(vec3 eyePos, vec3 surfNorm, vec2 tUv) {
  vec3 q0 = dFdx(eyePos);
  vec3 q1 = dFdy(eyePos);
  vec2 st0 = dFdx(tUv);
  vec2 st1 = dFdy(tUv);
  vec3 N = surfNorm;
  vec3 q1perp = cross(q1, N);
  vec3 q0perp = cross(N, q0);
  vec3 T = q1perp * st0.x + q0perp * st1.x;
  vec3 B = q1perp * st0.y + q0perp * st1.y;
  float det = max(dot(T, T), dot(B, B));
  float sc = (det == 0.0) ? 0.0 : inversesqrt(det);
  return mat3(T * sc, B * sc, N);
}
)GLSL";
  if (isClipmap) {
    fragCommon += "varying vec4 vOrVoxel;\n";
  } else {
    fragCommon += "uniform vec2 uClipCenter;\nuniform float uClipInnerR;\n";
  }
  patch->after(ShaderPatch::Fragment, "common", fragCommon);

  std::string colorCode = isClipmap ? "" : R"GLSL(
{
  float discNoise = (fsOrNoise(vOrWorldPos.xz * 0.55) - 0.5) * 0.55;
  if (length(vOrWorldPos.xz - uClipCenter) < (uClipInnerR + discNoise)) discard;
}
)GLSL";

  colorCode += R"GLSL(
{
  vec2 uv1 = vMapUv;
  vec2 uv2 = vec2(uv1.x * 0.707 - uv1.y * 0.707, uv1.x * 0.707 + uv1.y * 0.707) * 0.36 + vec2(0.23, 0.41);

  fsOrWet = clamp(vOrSplat.x, 0.0, 1.0);
  fsOrSnow = clamp(vOrSplat.y, 0.0, 1.0);
  float isMud = clamp(vOrSplat.z, 0.0, 1.0);
  fsOrIce = clamp(vOrSplat.w, 0.0, 1.0);
)GLSL";

  if (isClipmap) {
    colorCode += R"GLSL(
  float rutD = clamp(vOrVoxel.x, 0.0, 0.65);
  float wFill = clamp(vOrVoxel.y, 0.0, 0.55);
  float tread = clamp(vOrVoxel.z, 0.0, 1.0);
  float treadAng = vOrVoxel.w;
  // Carved ruts and water-filled troughs strictly force pure dark mud (ZERO green grass!)
  float forceMud = max(smoothstep(0.012, 0.040, rutD), smoothstep(0.008, 0.032, wFill));
  isMud = max(isMud, forceMud);
)GLSL";
  }

  colorCode += R"GLSL(
  // Real Poly Haven PBR 4-layer albedo (brown_mud_02 + mud_forest/snow_02 + grass_ground + gravel_road)
  vec3 mudTex = mix(texture2D(map, uv1).rgb, texture2D(map, uv2).rgb, 0.34);
  vec3 shoulderTex = mix(texture2D(uOrShoulderDiff, uv1 * 0.88).rgb, texture2D(uOrShoulderDiff, uv2 * 0.92).rgb, 0.34);
  vec3 grassTex = mix(texture2D(uOrGrassDiff, uv1 * 0.80).rgb, texture2D(uOrGrassDiff, uv2 * 0.85).rgb, 0.36);
  vec3 gravelTex = mix(texture2D(uOrGravelDiff, uv1 * 0.95).rgb, texture2D(uOrGravelDiff, uv2 * 0.85).rgb, 0.30);

  // Organic world-space noise breakup along mud-track shoulders (zero geometric boundary lines!)
  float edgeN = (fsOrNoise(vOrWorldPos.xz * 0.38) - 0.5) * 0.24 + (fsOrNoise(vOrWorldPos.xz * 1.35) - 0.5) * 0.11;
  float mudMask = clamp(isMud + edgeN * (1.0 - smoothstep(0.70, 0.95, isMud)) * smoothstep(0.04, 0.22, isMud), 0.0, 1.0);

  float slopeRock = smoothstep(0.28, 0.62, 1.0 - vOrUp) * (1.0 - fsOrSnow) * (1.0 - fsOrIce) * (1.0 - smoothstep(0.30, 0.65, mudMask));
  // Strictly force grass to 0.0 wherever isMud > 0.35, on ruts, or on extruded mud berms!
  fsOrGrassW = clamp((1.0 - smoothstep(0.14, 0.35, mudMask)) * (1.0 - fsOrSnow) * (1.0 - fsOrIce) * (1.0 - slopeRock * 0.65), 0.0, 1.0);
  fsOrPureMudW = clamp(smoothstep(0.36, 0.68, mudMask) * (1.0 - fsOrSnow) * (1.0 - fsOrIce), 0.0, 1.0);
  fsOrShoulderW = clamp(smoothstep(0.05, 0.38, mudMask) * (1.0 - fsOrPureMudW) * (1.0 - fsOrSnow) * (1.0 - fsOrIce), 0.0, 1.0);
  fsOrGravelW = clamp(slopeRock * 0.75 + (1.0 - fsOrGrassW) * (1.0 - mudMask) * 0.30 * (1.0 - fsOrSnow) * (1.0 - fsOrIce), 0.0, 1.0);

  vec3 pbrAlb = mix(shoulderTex, mudTex, fsOrPureMudW);
  pbrAlb = mix(pbrAlb, grassTex, fsOrGrassW);
  pbrAlb = mix(pbrAlb, gravelTex, fsOrGravelW);

  // Macro soil patchiness so hillsides & mudflats never look uniform or plastic
  float macroVar = 0.86 + 0.26 * fsOrNoise(vOrWorldPos.xz * 0.11 + vec2(4.2, -7.1));
  vec3 biomeTint = vColor.rgb;
  if (fsOrSnow > 0.05) {
    // Real Poly Haven snow_02 albedo + crisp frost micro-sparkle
    float snowTexLum = dot(shoulderTex, vec3(0.333));
    vec3 snowAlb = biomeTint * mix(vec3(0.84, 0.88, 0.94), shoulderTex * 1.18, 0.65) * (0.94 + 0.10 * snowTexLum);
    vec2 spCell = floor(vOrWorldPos.xz * 28.0);
    float sp = step(0.968, fsOrHash21(spCell)) * 0.18;
    snowAlb += vec3(0.78, 0.90, 1.0) * sp;
    pbrAlb = mix(pbrAlb * biomeTint * 2.25, snowAlb, smoothstep(0.05, 0.55, fsOrSnow));
  } else if (fsOrIce > 0.05) {
    float iceGrain = dot(gravelTex, vec3(0.333));
    vec2 ip = vOrWorldPos.xz * 0.55;
    float f1 = abs(fract(ip.x + sin(ip.y * 2.3) * 0.32) - 0.5);
    float f2 = abs(fract(ip.y * 1.15 - cos(ip.x * 1.9) * 0.28) - 0.5);
    float crackLine = 1.0 - smoothstep(0.008, 0.036, min(f1, f2));
    vec3 iceAlb = biomeTint * (0.86 + 0.22 * iceGrain);
    iceAlb = mix(iceAlb, vec3(0.90, 0.96, 1.0), crackLine * 0.52);
    pbrAlb = mix(pbrAlb * biomeTint * 2.25, iceAlb, fsOrIce);
  } else {
    // Pure mud gets slightly higher albedo lift before wet darkening so brown_mud_02 grain & chevron ribs pop cleanly
    float gain = mix(2.28, 2.95, fsOrPureMudW);
    pbrAlb = pbrAlb * biomeTint * gain * macroVar;
  }

  diffuseColor.rgb = pbrAlb;
)GLSL";

  if (isClipmap) {
    colorCode += R"GLSL(
  // High-resolution 15 cm sculpted voxel effects: darkened wet capillary rim & deep chevron tire lug imprints
  float capillaryWet = clamp(smoothstep(0.0, 0.048, wFill) * 1.0 + smoothstep(0.015, 0.20, rutD) * 0.78, 0.0, 1.0);
  fsOrWet = max(fsOrWet, capillaryWet * (1.0 - fsOrSnow * 0.85));

  if (fsOrSnow < 0.5 && fsOrIce < 0.4) {
    // Rich wet dark-chocolate / espresso clay inside carved ruts & capillary shoreline rim
    vec3 wetClay = diffuseColor.rgb * vec3(0.48, 0.40, 0.32);
    diffuseColor.rgb = mix(diffuseColor.rgb, wetClay, capillaryWet * 0.72);
  } else if (fsOrSnow >= 0.5) {
    // Compressed cool blue-shadow snow inside carved snow tracks
    diffuseColor.rgb = mix(diffuseColor.rgb, diffuseColor.rgb * vec3(0.68, 0.77, 0.90), smoothstep(0.02, 0.22, rutD) * 0.68);
  }

  // Pronounced mud-terrain V-chevron tire lug imprint (deep dark clay cavities + sharp directional lug ribs)
  if (tread > 0.03 && fsOrIce < 0.3) {
    float ca = cos(treadAng), sa = sin(treadAng);
    float tx = vOrWorldPos.x * ca - vOrWorldPos.z * sa;
    float ty = vOrWorldPos.x * sa + vOrWorldPos.z * ca;
    float latWave = abs(fract(tx * 1.75 + 0.5) - 0.5) * 2.0;
    float chevPhase = ty * 34.0 + latWave * 3.8;
    float rib = sin(chevPhase);
    float lugMask = smoothstep(-0.24, 0.30, rib);
    float groove = smoothstep(0.05, 0.17, abs(fract(tx * 1.75 + 0.5) - 0.5));
    float lugBlock = lugMask * (0.24 + 0.76 * groove);
    float cavityAO = (1.0 - lugBlock) * tread;
    diffuseColor.rgb *= (1.0 - cavityAO * (fsOrSnow > 0.5 ? 0.40 : 0.62));

    // Pronounced tactile relief slope catching raking sunlight on pressed clay lugs (zero metallic blowout!)
    float dRib = cos(chevPhase) * tread * (fsOrSnow > 0.5 ? 0.46 : 0.72);
    fsOrTreadGrad = vec2(dRib * sa, dRib * ca);
  }
)GLSL";
  }

  colorCode += R"GLSL(
  // Water-saturated clay absorbs diffuse light and deepens into rich espresso mud (never black void!)
  diffuseColor.rgb *= mix(1.0, 0.56, fsOrWet * (1.0 - fsOrIce * 0.75) * (1.0 - fsOrSnow * 0.80));
}
)GLSL";
  patch->after(ShaderPatch::Fragment, "color_fragment", colorCode);

  patch->after(ShaderPatch::Fragment, "normal_fragment_maps", R"GLSL(
{
  vec2 uv1 = vMapUv;
  vec2 uv2 = uv1 * 0.38 + vec2(0.41, 0.19);
  vec3 nMud = mix(texture2D(uOrMudNorm, uv1).xyz * 2.0 - 1.0, texture2D(uOrMudNorm, uv2).xyz * 2.0 - 1.0, 0.35);
  vec3 nShoulder = texture2D(uOrShoulderNorm, uv1 * 0.88).xyz * 2.0 - 1.0;
  vec3 nGrass = texture2D(uOrGrassNorm, uv1 * 0.80).xyz * 2.0 - 1.0;
  vec3 nGravel = texture2D(uOrGravelNorm, uv1 * 0.95).xyz * 2.0 - 1.0;

  vec3 mapN = mix(nShoulder, nMud, fsOrPureMudW);
  mapN = mix(mapN, nGrass, fsOrGrassW);
  mapN = mix(mapN, nGravel, fsOrGravelW);
  if (fsOrSnow > 0.05) {
    // Real Poly Haven snow_02 wind-drifted granular normal map
    mapN = mix(mapN, nShoulder, smoothstep(0.05, 0.55, fsOrSnow));
  }
  float smoothK = clamp(fsOrWet * 0.44 + fsOrIce * 0.78 + fsOrSnow * 0.18, 0.0, 0.85);
  mapN.xy *= mix(1.38, 0.36, smoothK);
  // Add crisp analytical chevron tire lug normal relief!
  mapN.xy -= fsOrTreadGrad;
  mapN = normalize(mapN);

  mat3 tbn = fsOrTangentFrame(-vViewPosition, normal, uv1);
  normal = normalize(tbn * mapN);
}
)GLSL");

  patch->after(ShaderPatch::Fragment, "lights_phong_fragment", R"GLSL(
{
  float roughMap = texture2D(uOrMudRough, vMapUv).r;
  // Glossy wet mud walls & squeezed berms (roughness 0.10-0.22) contrasting against dry matte banks (0.85+)!
  float wetMask = clamp(fsOrWet * (0.58 + 0.42 * smoothstep(0.32, 0.92, vOrUp)) * (1.0 - fsOrSnow * 0.75) + fsOrIce * 0.90, 0.0, 1.0);
  float dryRough = mix(clamp(roughMap, 0.78, 0.96), 0.92, fsOrGrassW);
  float effRough = mix(dryRough, mix(0.14, 0.08, fsOrIce), wetMask);
  float drySpec = (1.0 - effRough) * 0.06;
  vec3 wetSpecCol = mix(vec3(0.42, 0.36, 0.29), vec3(0.56, 0.66, 0.78), fsOrIce);
  material.specularColor = mix(vec3(drySpec), wetSpecCol, wetMask);
  material.specularShininess = mix(10.0, mix(92.0, 132.0, fsOrIce), wetMask);
  material.specularStrength = mix(0.08, mix(0.84, 0.94, fsOrIce), wetMask);
}
)GLSL");

  patch->before(ShaderPatch::Fragment, "opaque_fragment", R"GLSL(
{
  float sheen = clamp(fsOrWet * 0.56 * smoothstep(0.42, 0.94, vOrUp) * (1.0 - fsOrSnow * 0.85) + fsOrIce * 0.72, 0.0, 1.0);
  if (sheen > 0.02) {
    vec3 V = normalize(vViewPosition);
    // Clamp ndotv floor so micro-normal tire lugs catch clean wet clay glaze without white grazing flash
    float ndotv = clamp(dot(normal, V), 0.28, 1.0);
    float fres = pow(1.0 - ndotv, 3.6);
    vec3 skyRef = mix(vec3(0.16, 0.20, 0.22), vec3(0.36, 0.46, 0.56), fres);
    outgoingLight += skyRef * (0.018 + 0.16 * fres) * sheen;
  }
}
)GLSL");

  mat->patch = patch;
  return mat;
}

// Murky dark-chocolate muddy slurry rut puddle shader (noise-feathered organic edges + muted canopy/sky Fresnel + warm sun glints!)
MaterialPtr makeRutPuddleMaterial(const UniformPtr& uTime) {
  const char* const VS = R"GLSL(
attribute float aFill;
varying vec3 vWorldPos;
varying float vFill;
#include <fog_pars_vertex>
void main() {
  vFill = aFill;
  vec4 wp = modelMatrix * vec4(position, 1.0);
  vWorldPos = wp.xyz;
  vec4 mvPosition = viewMatrix * wp;
  gl_Position = projectionMatrix * mvPosition;
  #include <fog_vertex>
}
)GLSL";

  const char* const FS = R"GLSL(
uniform float uTime;
varying vec3 vWorldPos;
varying float vFill;
#include <fog_pars_fragment>

float pHash(vec2 p) {
  p = fract(p * vec2(127.1, 311.7));
  p += dot(p, p + 34.5);
  return fract(p.x * p.y);
}
float pNoise(vec2 p) {
  vec2 i = floor(p);
  vec2 f = fract(p);
  vec2 u = f * f * (3.0 - 2.0 * f);
  return mix(mix(pHash(i), pHash(i + vec2(1.0, 0.0)), u.x),
             mix(pHash(i + vec2(0.0, 1.0)), pHash(i + vec2(1.0, 1.0)), u.x), u.y);
}
float rippleH(vec2 p) {
  float r1 = pNoise(p * 4.4 + vec2(uTime * 0.32, -uTime * 0.24));
  float r2 = pNoise(p * 10.5 - vec2(uTime * 0.50, uTime * 0.38));
  return r1 * 0.62 + r2 * 0.38;
}

void main() {
  vec2 p = vWorldPos.xz;
  // Organic micro-noise shoreline breakup (kills sharp geometric triangle ribbon edges!)
  float edgeNoise = (pNoise(p * 4.2) - 0.5) * 0.018 + (pNoise(p * 11.5) - 0.5) * 0.008;
  float effFill = vFill + edgeNoise;
  if (effFill < 0.012) discard;

  float eps = 0.032;
  float h0 = rippleH(p);
  float hx = rippleH(p + vec2(eps, 0.0));
  float hz = rippleH(p + vec2(0.0, eps));
  vec3 N = normalize(vec3((h0 - hx) * 0.62, 1.0, (h0 - hz) * 0.62));

  vec3 V = normalize(cameraPosition - vWorldPos);
  vec3 sunDir = normalize(vec3(0.32, 0.64, 0.70));
  vec3 R = reflect(-V, N);

  float ndotv = clamp(dot(N, V), 0.0, 1.0);
  // Muted murky slurry Fresnel (max 0.34 — stays rich warm dark-chocolate mud-water even at low macro angles!)
  float fresnel = clamp(0.02 + 0.32 * pow(1.0 - ndotv, 3.6), 0.0, 0.34);

  // Dark evergreen taiga canopy + warm murky overcast sky reflection ONLY at steep grazing angles
  float skyT = clamp(R.y * 1.25 + 0.02, 0.0, 1.0);
  vec3 reflCol = mix(vec3(0.09, 0.08, 0.05), vec3(0.22, 0.24, 0.24), skyT);

  // Deep murky dark-chocolate / coffee-brown suspended clay slurry with swirling silt clouds
  float depthK = clamp((effFill - 0.012) / 0.13, 0.0, 1.0);
  float silt = pNoise(p * 2.8 + vec2(uTime * 0.04, -uTime * 0.03));
  vec3 muddyWater = mix(vec3(0.068, 0.042, 0.021), vec3(0.028, 0.017, 0.009), depthK) * (0.82 + 0.36 * silt);
  vec3 col = mix(muddyWater, reflCol, fresnel);

  // Crisp warm directional sun micro-glints on tire-disturbed ripples
  vec3 H = normalize(sunDir + V);
  float spec = pow(clamp(dot(N, H), 0.0, 1.0), 190.0) * 2.35 + pow(clamp(dot(N, H), 0.0, 1.0), 34.0) * 0.18;
  col += vec3(1.0, 0.91, 0.72) * spec;

  float edgeFade = smoothstep(0.012, 0.068, effFill);
  float alpha = edgeFade * mix(0.68, 0.95, clamp(depthK * 0.70 + fresnel * 0.40, 0.0, 1.0));
  gl_FragColor = vec4(col, alpha);
  #include <tonemapping_fragment>
  #include <colorspace_fragment>
  #include <fog_fragment>
}
)GLSL";

  return shaderMaterial(VS, FS, {{"uTime", uTime}},
                        {.transparent = true, .side = Side::Double, .depthWrite = false, .fog = true});
}

  // Crystalline 3D extruded Voronoi fractured river ice material (pale blue-white frosted top + glowing turquoise sidewalls)
MaterialPtr makeFracturedIceMaterial() {
  MaterialPtr mat = phong({
      .color = Color(0xffffff),
      .vertexColors = true,
      .side = Side::Double,
      .specular = Color(0xe4f7ff),
      .shininess = 135.0,
  });
  auto patch = std::make_shared<ShaderPatch>();
  patch->key = "offroad-voronoi-ice-slab-v2";
  patch->after(ShaderPatch::Vertex, "common", "varying float vIceSideMask;\n");
  patch->after(ShaderPatch::Vertex, "project_vertex", "vIceSideMask = 1.0 - smoothstep(0.35, 0.82, abs(normal.y));\n");
  patch->after(ShaderPatch::Fragment, "common", "varying float vIceSideMask;\n");
  patch->before(ShaderPatch::Fragment, "opaque_fragment", R"GLSL(
{
  vec3 V = normalize(vViewPosition);
  float ndotv = clamp(dot(normal, V), 0.0, 1.0);
  float fres = pow(1.0 - ndotv, 3.2);
  // Glacial sky reflection + crystalline translucent cyan fracture-edge glow
  vec3 glacialSky = mix(vec3(0.52, 0.78, 0.94), vec3(0.84, 0.95, 1.0), fres);
  outgoingLight += glacialSky * (0.08 + 0.34 * fres);
  outgoingLight += vec3(0.18, 0.44, 0.56) * vIceSideMask * (0.38 + 0.35 * (1.0 - ndotv));
}
)GLSL");
  mat->patch = patch;
  return mat;
}

// Animated river/bog water shader (Fresnel + dual-octave current ripples + shoreline foam)
MaterialPtr makeRiverWaterMaterial(const std::string& mapId, const UniformPtr& uTime, const UniformPtr& uFlow) {
  const bool isSwamp = (mapId == "swamp_crossing");
  const Color shallowCol = isSwamp ? Color(0x282114) : (mapId == "frozen_river" ? Color(0x1f5676) : Color(0x2d4339));
  const Color deepCol = isSwamp ? Color(0x12100a) : (mapId == "frozen_river" ? Color(0x092238) : Color(0x10242c));
  const Color foamCol = isSwamp ? Color(0x6e694d) : Color(0xdce8f2);
  const double fresCap = isSwamp ? 0.44 : 0.88;

  const char* const VS = R"GLSL(
attribute float aDepth;
varying vec3 vWorldPos;
varying float vDepth;
#include <fog_pars_vertex>
void main() {
  vDepth = aDepth;
  vec4 wp = modelMatrix * vec4(position, 1.0);
  vWorldPos = wp.xyz;
  vec4 mvPosition = viewMatrix * wp;
  gl_Position = projectionMatrix * mvPosition;
  #include <fog_vertex>
}
)GLSL";

  const char* const FS = R"GLSL(
uniform float uTime;
uniform vec2 uFlow;
uniform vec3 uShallow;
uniform vec3 uDeep;
uniform vec3 uFoam;
uniform float uFresCap;
varying vec3 vWorldPos;
varying float vDepth;
#include <fog_pars_fragment>

float hash21(vec2 p) {
  p = fract(p * vec2(123.34, 456.21));
  p += dot(p, p + 45.32);
  return fract(p.x * p.y);
}

float vnoise(vec2 p) {
  vec2 i = floor(p);
  vec2 f = fract(p);
  vec2 u = f * f * (3.0 - 2.0 * f);
  return mix(mix(hash21(i), hash21(i + vec2(1.0, 0.0)), u.x),
             mix(hash21(i + vec2(0.0, 1.0)), hash21(i + vec2(1.0, 1.0)), u.x), u.y);
}

float waveH(vec2 p) {
  vec2 flow = uFlow * uTime;
  float o1 = vnoise(p * 0.62 - flow * 0.55);
  float o2 = vnoise(vec2(p.x * 1.15 - p.y * 0.72, p.x * 0.72 + p.y * 1.15) * 1.15 - flow * 1.05 + vec2(3.7, 1.9));
  float o3 = vnoise(p * 2.8 + vec2(-flow.y, flow.x) * 0.45);
  return o1 * 0.52 + o2 * 0.34 + o3 * 0.14;
}

void main() {
  if (vDepth < -0.14) discard;
  vec2 p = vWorldPos.xz;
  float eps = 0.12;
  float h0 = waveH(p);
  float hx = waveH(p + vec2(eps, 0.0));
  float hz = waveH(p + vec2(0.0, eps));
  vec3 N = normalize(vec3((h0 - hx) * 1.65, 1.0, (h0 - hz) * 1.65));

  vec3 V = normalize(cameraPosition - vWorldPos);
  vec3 sunDir = normalize(vec3(0.32, 0.64, 0.70));
  vec3 R = reflect(-V, N);

  float ndotv = clamp(dot(N, V), 0.0, 1.0);
  float fresnel = 0.03 + 0.94 * pow(1.0 - ndotv, 4.2);

  float skyT = clamp(R.y * 1.35 + 0.10, 0.0, 1.0);
  vec3 skyCol = (uFresCap < 0.6)
                    ? mix(vec3(0.11, 0.14, 0.09), vec3(0.28, 0.36, 0.42), skyT)
                    : mix(vec3(0.62, 0.74, 0.84), vec3(0.22, 0.46, 0.76), skyT);

  float depthK = clamp(vDepth / 1.15, 0.0, 1.0);
  vec3 bodyCol = mix(uShallow, uDeep, depthK);
  vec3 col = mix(bodyCol, skyCol, clamp(fresnel * uFresCap + 0.04, 0.0, uFresCap));

  vec3 H = normalize(sunDir + V);
  float spec = pow(clamp(dot(N, H), 0.0, 1.0), 130.0) * 1.45 + pow(clamp(dot(N, H), 0.0, 1.0), 24.0) * 0.16;
  col += vec3(1.0, 0.95, 0.84) * spec;

  float edgeBand = (1.0 - smoothstep(0.0, 0.20, abs(vDepth))) * smoothstep(-0.02, 0.05, vDepth);
  float foamNoise = smoothstep(0.46, 0.78, h0 + edgeBand * 0.25);
  float foam = edgeBand * foamNoise * (uFresCap < 0.6 ? 0.18 : 0.36);
  col = mix(col, uFoam, foam);

  float alpha = smoothstep(-0.02, 0.12, vDepth) * mix(0.66, 0.94, clamp(depthK + fresnel * 0.45 + foam, 0.0, 1.0));
  gl_FragColor = vec4(col, alpha);
  #include <tonemapping_fragment>
  #include <colorspace_fragment>
  #include <fog_fragment>
}
)GLSL";

  return shaderMaterial(
      VS, FS,
      {
          {"uTime", uTime},
          {"uFlow", uFlow},
          {"uShallow", uniform(shallowCol)},
          {"uDeep", uniform(deepCol)},
          {"uFoam", uniform(foamCol)},
          {"uFresCap", uniform(fresCap)},
      },
      {.transparent = true, .side = Side::Double, .depthWrite = false, .fog = true});
}

// Biome color and PBR splat weights (wetness, snow, mud, ice) matching 1:1 between 15 cm clipmap and outer terrain!
void computeBiomeAndSplat(OffroadSurface surf, float trailMud, float rutDepth, float bermLift, float waterFill,
                          float iceIntegrity, float waterProx, double wx, double wz, double slope,
                          float& r, float& g, float& b, float& outWet, float& outSnow, float& outMud, float& outIce) {
  const float rutDark = std::clamp(rutDepth * 1.05f, 0.0f, 0.52f);
  const float bermBoost = std::clamp(bermLift * 0.72f, 0.0f, 0.20f);
  const float churn = std::clamp(rutDepth * 5.2f + bermLift * 9.0f, 0.0f, 1.0f);
  const double var = 0.92 + 0.16 * std::sin(wx * 0.11 + wz * 0.09) * std::cos(wx * 0.06 - wz * 0.13);

  outWet = std::clamp(rutDepth * 2.55f + bermLift * 3.8f + waterFill * 5.0f + waterProx * 0.45f, 0.0f, 1.0f);
  outSnow = 0.0f;
  outMud = 0.0f;
  outIce = 0.0f;

  // Continuous grassy-forest -> leafy trail shoulder -> pure wet dark-chocolate clay mud transition (zero square seams!)
  auto blendNaturalSoil = [&](float mudW, float swampBoost) {
    const float rock = std::clamp(static_cast<float>((slope - 0.18) * 2.2), 0.0f, 0.68f) * (1.0f - mudW);
    const float grassR = static_cast<float>((0.33 * var) * (1.0 - rock) + 0.40 * rock);
    const float grassG = static_cast<float>((0.39 * var) * (1.0 - rock) + 0.39 * rock);
    const float grassB = static_cast<float>((0.23 * var) * (1.0 - rock) + 0.36 * rock);

    // Rich dark espresso / dark-chocolate clay mud (ZERO olive-green tint on mud ruts or extruded berms!)
    const float mudR = std::clamp(static_cast<float>(0.34 * var) * (1.0f - swampBoost * 0.28f) - rutDark * 0.15f + bermBoost * 0.18f, 0.065f, 0.56f);
    const float mudG = std::clamp(static_cast<float>(0.24 * var) * (1.0f - swampBoost * 0.26f) - rutDark * 0.12f + bermBoost * 0.12f, 0.045f, 0.42f);
    const float mudB = std::clamp(static_cast<float>(0.15 * var) * (1.0f - swampBoost * 0.22f) - rutDark * 0.08f + bermBoost * 0.08f, 0.030f, 0.28f);

    const float effMud = std::clamp(std::max(mudW, churn), 0.0f, 1.0f);
    r = grassR * (1.0f - effMud) + mudR * effMud;
    g = grassG * (1.0f - effMud) + mudG * effMud;
    b = grassB * (1.0f - effMud) + mudB * effMud;
    outMud = effMud;
    outWet = std::max(outWet, std::clamp(effMud * (0.34f + swampBoost * 0.42f) + churn * 0.60f + waterFill * 5.2f, 0.0f, 1.0f));
  };

  switch (surf) {
    case OffroadSurface::Dirt:
    case OffroadSurface::Mud:
      blendNaturalSoil(trailMud, 0.0f);
      break;
    case OffroadSurface::DeepSwamp:
      blendNaturalSoil(std::max(trailMud, 0.72f), 0.85f);
      break;
    case OffroadSurface::DeepSnow:
      r = std::clamp(0.91f - rutDark * 0.36f + bermBoost * 0.10f, 0.50f, 0.98f);
      g = std::clamp(0.94f - rutDark * 0.28f + bermBoost * 0.10f, 0.56f, 0.99f);
      b = std::clamp(0.99f - rutDark * 0.16f + bermBoost * 0.06f, 0.68f, 1.00f);
      outSnow = 1.0f;
      outWet = std::clamp(rutDepth * 0.75f, 0.0f, 0.35f);
      break;
    case OffroadSurface::RiverBed:
      r = 0.25f;
      g = 0.24f;
      b = 0.20f;
      outMud = 0.82f;
      outWet = 0.96f;
      break;
    case OffroadSurface::ThinIce:
      if (iceIntegrity > 0.25f) {
        const float stress = 1.0f - iceIntegrity;
        r = 0.66f - stress * 0.26f;
        g = 0.84f - stress * 0.20f;
        b = 0.96f - stress * 0.10f;
        outIce = 1.0f;
        outWet = 0.82f;
      } else {
        r = 0.10f;
        g = 0.22f;
        b = 0.32f;
        outWet = 1.0f;
      }
      break;
    case OffroadSurface::ThickIce:
      r = 0.76f;
      g = 0.89f;
      b = 0.98f;
      outIce = 0.96f;
      outWet = 0.70f;
      break;
    case OffroadSurface::LogBridge:
      r = 0.34f;
      g = 0.24f;
      b = 0.16f;
      outMud = 0.85f;
      outWet = 0.45f;
      break;
  }
}

void surfaceBiomeAndSplat(const OffroadTerrain& t, const OffroadTerrain::Cell& c, double wx, double wz, double slope,
                          float& r, float& g, float& b, float& outWet, float& outSnow, float& outMud, float& outIce) {
  const float waterProx = std::clamp(static_cast<float>((c.waterY - (c.baseH - c.rutDepth) + 0.38f) / 0.55f), 0.0f, 1.0f);
  const float trailMud = t.trailMudWeight(wx, wz);
  computeBiomeAndSplat(c.surface, trailMud, c.rutDepth, c.bermH, 0.0f, c.iceIntegrity, waterProx, wx, wz, slope,
                       r, g, b, outWet, outSnow, outMud, outIce);
}

bool isCoatableTireMat(const std::string& name) {
  const std::string lo = toLowerStr(name);
  return lo.find("tire") != std::string::npos || lo.find("tyre") != std::string::npos ||
         lo.find("wheel_steel") != std::string::npos || lo.find("rim") != std::string::npos;
}

bool isCoatableBodyMat(const std::string& name) {
  const std::string lo = toLowerStr(name);
  return lo.find("chassis") != std::string::npos || lo.find("plastic_trim") != std::string::npos ||
         lo.find("bumper") != std::string::npos || lo.find("mudflap") != std::string::npos ||
         lo.find("diamondplate") != std::string::npos || lo.find("fender") != std::string::npos ||
         lo.find("mudguard") != std::string::npos || lo.find("skidplate") != std::string::npos ||
         lo.find("undercarriage") != std::string::npos;
}

}  // namespace

// ----------------------------------------------------------------------------- OffroadRenderer

void OffroadRenderer::setPbrTextureDir(std::string dir) {
  while (!dir.empty() && dir.back() == '/') dir.pop_back();
  pbrDirStorage() = std::move(dir);
}

const std::string& OffroadRenderer::pbrTextureDir() {
  return pbrDirStorage();
}

OffroadRenderer::OffroadRenderer() { root->name = "offroad:world"; }

OffroadRenderer::~OffroadRenderer() {
  detachRig();
  clear();
}

void OffroadRenderer::clear() {
  root->clear();
  terrainGeo_.reset();
  terrainMesh_.reset();
  uClipCenter_.reset();
  uClipInnerR_.reset();
  skirtMesh_.reset();
  clipVerts_.clear();
  clipGridToVert_.clear();
  clipBaseQuads_.clear();
  clipGeo_.reset();
  clipMesh_.reset();
  clipmapTriCount_ = 0;
  clipCenterInit_ = false;
  clipSeenWindowVer_ = 0;
  rutPuddleGeo_.reset();
  rutPuddleMesh_.reset();
  puddlePos_.reset();
  puddleFill_.reset();
  puddleIdxBuf_.clear();
  uPuddleTime_.reset();
  waterMesh_.reset();
  uWaterTime_.reset();
  uWaterFlow_.reset();
  fracturedIceGeo_.reset();
  fracturedIceMesh_.reset();
  iceFloesMesh_.reset();
  iceFloeBase_.clear();
  iceFloePhase_.clear();
  propsGroup_.reset();
  cpGroup_.reset();
  winchCable_.reset();
  winchRing_.reset();
  clodPool_.clear();
  clodLive_ = 0;
  clodNext_ = 0;
  clodMesh_.reset();
  sprayPool_.clear();
  sprayLive_ = 0;
  sprayNext_ = 0;
  sprayGeo_.reset();
  sprayPos_.reset();
  spraySize_.reset();
  sprayAlpha_.reset();
  sprayCol_.reset();
  sprayKind_.reset();
  sprayViewH_.reset();
  sprayPoints_.reset();
}

void OffroadRenderer::build(OffroadSession& session) {
  clear();
  OffroadTerrain& t = session.terrain;
  const int N = OffroadTerrain::GRID_N;
  const size_t vCount = static_cast<size_t>(N) * N;

  std::vector<float> pos(vCount * 3, 0.0f);
  std::vector<float> col(vCount * 3, 0.4f);
  std::vector<float> nor(vCount * 3, 0.0f);
  std::vector<float> uv(vCount * 2, 0.0f);
  std::vector<float> splat(vCount * 4, 0.0f);
  for (int gz = 0; gz < N; gz++) {
    const float wz = static_cast<float>(t.worldZ(gz));
    for (int gx = 0; gx < N; gx++) {
      const size_t i = static_cast<size_t>(gz) * N + static_cast<size_t>(gx);
      const float wx = static_cast<float>(t.worldX(gx));
      uv[i * 2 + 0] = wx / 2.8f;
      uv[i * 2 + 1] = wz / 2.8f;
    }
  }

  std::vector<uint32_t> idx;
  idx.reserve(static_cast<size_t>(N - 1) * (N - 1) * 6);
  for (int z = 0; z < N - 1; z++) {
    for (int x = 0; x < N - 1; x++) {
      const uint32_t a = static_cast<uint32_t>(z * N + x);
      const uint32_t b = a + 1;
      const uint32_t c = a + static_cast<uint32_t>(N);
      const uint32_t d = c + 1;
      idx.insert(idx.end(), {a, c, b, b, c, d});
    }
  }

  terrainGeo_ = make<BufferGeometry>();
  auto pAttr = attr(std::move(pos), 3);
  auto cAttr = attr(std::move(col), 3);
  auto nAttr = attr(std::move(nor), 3);
  auto sAttr = attr(std::move(splat), 4);
  pAttr->setDynamic();
  cAttr->setDynamic();
  nAttr->setDynamic();
  sAttr->setDynamic();
  terrainGeo_->setAttribute("position", pAttr);
  terrainGeo_->setAttribute("color", cAttr);
  terrainGeo_->setAttribute("normal", nAttr);
  terrainGeo_->setAttribute("uv", attr(std::move(uv), 2));
  terrainGeo_->setAttribute("aSplat", sAttr);
  terrainGeo_->setIndex(idx);

  uClipCenter_ = uniform(Vector2(t.spawnX, t.spawnZ));
  // Overlap outer 2.7 m radial morph ring seamlessly over outer terrain (zero circular or square box seam!)
  uClipInnerR_ = uniform((CLIP_RAD - 18.0) * OffroadTerrain::VOXEL_CELL_M);
  const bool isSnowy = (t.mapId == "frozen_river");
  MaterialPtr terrMat = makeTerrainPbrMaterial(false, isSnowy, uClipCenter_, uClipInnerR_);
  terrainMesh_ = make<Mesh>(terrainGeo_, terrMat);
  terrainMesh_->name = "offroad:terrain";
  terrainMesh_->receiveShadow = true;
  root->add(terrainMesh_);
  syncTerrainMesh(t, true);

  // Dense near-field 15 cm vertex-displaced clipmap (1 draw call) + dynamic reflective rut puddle layer (1 draw call)
  buildClipmap(t);
  syncClipmap(t, t.spawnX, t.spawnZ, true);

  // Outer valley skirt to the horizon (Poly Haven PBR textured)
  buildHorizonSkirt(t);

  // Animated river/bog water + dynamic 3D extruded Voronoi fractured ice slabs
  buildWater(t);
  buildFracturedIce();
  syncFracturedIce(t);

  // Real CC0 3D European forest (conifer, birch, broadleaf, shrubs), Poly Haven mossy granite boulders, fallen logs
  buildForestAndRocks(t);

  // Real 3D corduroy log bridge textured with Poly Haven moss_wood PBR
  buildLogBridges(t);

  // Glowing route checkpoint rings
  cpGroup_ = make<Group>();
  cpGroup_->name = "offroad:checkpoints";
  static MaterialPtr cpMat = basic({.color = Color(0xf5a623), .transparent = true, .opacity = 0.65, .depthWrite = false});
  for (size_t i = 0; i < t.checkpoints.size(); i++) {
    auto ring = make<Mesh>(torusGeometry(3.2, 0.14, 8, 24)->rotateX(PI * 0.5).shared_from_this(), cpMat);
    ring->position.set(t.checkpoints[i][0], t.checkpoints[i][1] + 0.35, t.checkpoints[i][2]);
    cpGroup_->add(ring);
  }
  root->add(cpGroup_);

  // Steel winch cable and anchor tie-off ring
  static MaterialPtr cableMat = phong({.color = Color(0xd0d6dc), .specular = Color(0xffffff), .shininess = 90});
  winchCable_ = make<Mesh>(cylinderGeometry(0.024, 0.024, 1.0, 6)->rotateX(PI * 0.5).shared_from_this(), cableMat);
  winchCable_->name = "offroad:winchCable";
  winchCable_->visible = false;
  static MaterialPtr ringMat = basic({.color = Color(0xff9900)});
  winchRing_ = make<Mesh>(torusGeometry(0.55, 0.06, 8, 16)->rotateX(PI * 0.5).shared_from_this(), ringMat);
  winchRing_->name = "offroad:winchRing";
  winchRing_->visible = false;
  root->add(winchCable_, winchRing_);

  // 3D volumetric flung mud/snow clod chunk pool (InstancedMesh, 1 draw call) + fine spray mist pool
  buildClodPool(t.mapId == "frozen_river");
  buildSprayPool();
}

// ----------------------------------------------------------------------------- Near-Field 15 cm Clipmap & Rut Puddle Layer

void OffroadRenderer::buildClipmap(OffroadTerrain& t) {
  (void)t;
  const int D = CLIP_RAD * 2 + 1;
  clipGridToVert_.assign(static_cast<size_t>(D) * D, -1);
  clipVerts_.clear();
  clipBaseQuads_.clear();

  const double rMax = static_cast<double>(CLIP_RAD) + 0.25;
  const double rInner = static_cast<double>(CLIP_RAD - 18);  // 2.7 m smooth radial feather ring into outer terrain
  for (int dz = -CLIP_RAD; dz <= CLIP_RAD; dz++) {
    for (int dx = -CLIP_RAD; dx <= CLIP_RAD; dx++) {
      const double r = std::hypot(static_cast<double>(dx), static_cast<double>(dz));
      if (r > rMax) continue;
      const float morph = static_cast<float>(std::clamp((r - rInner) / std::max(1.0, rMax - rInner), 0.0, 1.0));
      const int vid = static_cast<int>(clipVerts_.size());
      clipVerts_.push_back(ClipVertex{dx, dz, morph * morph * (3.0f - 2.0f * morph)});
      clipGridToVert_[static_cast<size_t>(dz + CLIP_RAD) * D + static_cast<size_t>(dx + CLIP_RAD)] = vid;
    }
  }

  std::vector<uint32_t> idx;
  idx.reserve(clipVerts_.size() * 6);
  clipBaseQuads_.reserve(clipVerts_.size() * 4);
  for (int z = 0; z < D - 1; z++) {
    for (int x = 0; x < D - 1; x++) {
      const int v00 = clipGridToVert_[static_cast<size_t>(z) * D + static_cast<size_t>(x)];
      const int v10 = clipGridToVert_[static_cast<size_t>(z) * D + static_cast<size_t>(x + 1)];
      const int v01 = clipGridToVert_[static_cast<size_t>(z + 1) * D + static_cast<size_t>(x)];
      const int v11 = clipGridToVert_[static_cast<size_t>(z + 1) * D + static_cast<size_t>(x + 1)];
      if (v00 < 0 || v10 < 0 || v01 < 0 || v11 < 0) continue;
      const uint32_t a = static_cast<uint32_t>(v00);
      const uint32_t b = static_cast<uint32_t>(v10);
      const uint32_t c = static_cast<uint32_t>(v01);
      const uint32_t d = static_cast<uint32_t>(v11);
      idx.insert(idx.end(), {a, c, b, b, c, d});
      clipBaseQuads_.insert(clipBaseQuads_.end(), {a, b, c, d});
    }
  }

  clipmapTriCount_ = idx.size() / 3;
  const size_t vc = clipVerts_.size();

  auto pAttr = attr(std::vector<float>(vc * 3, 0.0f), 3);
  auto nAttr = attr(std::vector<float>(vc * 3, 0.0f), 3);
  auto cAttr = attr(std::vector<float>(vc * 3, 0.5f), 3);
  auto uAttr = attr(std::vector<float>(vc * 2, 0.0f), 2);
  auto sAttr = attr(std::vector<float>(vc * 4, 0.0f), 4);
  auto vAttr = attr(std::vector<float>(vc * 4, 0.0f), 4);
  pAttr->setDynamic();
  nAttr->setDynamic();
  cAttr->setDynamic();
  uAttr->setDynamic();
  sAttr->setDynamic();
  vAttr->setDynamic();

  clipGeo_ = make<BufferGeometry>();
  clipGeo_->setAttribute("position", pAttr);
  clipGeo_->setAttribute("normal", nAttr);
  clipGeo_->setAttribute("color", cAttr);
  clipGeo_->setAttribute("uv", uAttr);
  clipGeo_->setAttribute("aSplat", sAttr);
  clipGeo_->setAttribute("aVoxel", vAttr);
  clipGeo_->setIndex(idx);

  MaterialPtr clipMat = makeTerrainPbrMaterial(true, t.mapId == "frozen_river", nullptr, nullptr);
  clipMesh_ = make<Mesh>(clipGeo_, clipMat);
  clipMesh_->name = "offroad:voxelClipmap";
  clipMesh_->receiveShadow = true;
  clipMesh_->frustumCulled = false;
  root->add(clipMesh_);

  // Dynamic reflective rut puddle water mesh sharing the clipmap disk vertices (1 draw call)
  puddlePos_ = attr(std::vector<float>(vc * 3, 0.0f), 3);
  puddleFill_ = attr(std::vector<float>(vc, 0.0f), 1);
  puddlePos_->setDynamic();
  puddleFill_->setDynamic();
  puddleIdxBuf_.assign(idx.size(), 0u);
  auto puddleIdxAttr = attr(std::vector<uint32_t>(idx.size(), 0u), 1);
  puddleIdxAttr->setDynamic();

  rutPuddleGeo_ = make<BufferGeometry>();
  rutPuddleGeo_->setAttribute("position", puddlePos_);
  rutPuddleGeo_->setAttribute("aFill", puddleFill_);
  rutPuddleGeo_->index = puddleIdxAttr;
  rutPuddleGeo_->setDrawRange(0, 0);

  uPuddleTime_ = uniform(0.0);
  rutPuddleMesh_ = make<Mesh>(rutPuddleGeo_, makeRutPuddleMaterial(uPuddleTime_));
  rutPuddleMesh_->name = "offroad:rutPuddles";
  rutPuddleMesh_->renderOrder = 2;
  rutPuddleMesh_->frustumCulled = false;
  rutPuddleMesh_->visible = false;
  root->add(rutPuddleMesh_);
}

void OffroadRenderer::syncClipmap(OffroadTerrain& t, double focusX, double focusZ, bool force) {
  if (!clipGeo_ || !t.voxelReady) return;
  const int targetIx = static_cast<int>(std::floor(focusX / OffroadTerrain::VOXEL_CELL_M + 0.5));
  const int targetIz = static_cast<int>(std::floor(focusZ / OffroadTerrain::VOXEL_CELL_M + 0.5));

  bool fullRebuild = force || !clipCenterInit_ || (t.voxelWindowVersion != clipSeenWindowVer_) || t.voxelFullDirty;
  if (!fullRebuild && (std::abs(targetIx - clipCenterIx_) >= 10 || std::abs(targetIz - clipCenterIz_) >= 10)) {
    fullRebuild = true;
  }
  if (!fullRebuild && !t.voxelDirty) return;

  if (fullRebuild) {
    clipCenterIx_ = targetIx;
    clipCenterIz_ = targetIz;
    clipCenterInit_ = true;
    clipSeenWindowVer_ = t.voxelWindowVersion;
    if (uClipCenter_) {
      uClipCenter_->value = Vector2(static_cast<double>(clipCenterIx_) * OffroadTerrain::VOXEL_CELL_M,
                                    static_cast<double>(clipCenterIz_) * OffroadTerrain::VOXEL_CELL_M);
    }
  }

  AttrPtr p = clipGeo_->getAttribute("position");
  AttrPtr n = clipGeo_->getAttribute("normal");
  AttrPtr c = clipGeo_->getAttribute("color");
  AttrPtr u = clipGeo_->getAttribute("uv");
  AttrPtr s = clipGeo_->getAttribute("aSplat");
  AttrPtr vox = clipGeo_->getAttribute("aVoxel");
  if (!p || !n || !c || !u || !s || !vox) return;

  const int dirtyIx0 = t.voxelOriginIx + t.voxelDirtyX0 - 1;
  const int dirtyIx1 = t.voxelOriginIx + t.voxelDirtyX1 + 1;
  const int dirtyIz0 = t.voxelOriginIz + t.voxelDirtyZ0 - 1;
  const int dirtyIz1 = t.voxelOriginIz + t.voxelDirtyZ1 + 1;

  auto heightAtGlobal = [&](int ix, int iz) -> double {
    int lx = 0, lz = 0;
    if (t.inVoxelGlobal(ix, iz, lx, lz)) {
      return static_cast<double>(t.voxelAt(lx, lz).surfaceY());
    }
    return t.coarseSurfaceY(static_cast<double>(ix) * OffroadTerrain::VOXEL_CELL_M,
                            static_cast<double>(iz) * OffroadTerrain::VOXEL_CELL_M);
  };

  constexpr double INV_2CELL = 1.0 / (2.0 * OffroadTerrain::VOXEL_CELL_M);
  const size_t vc = clipVerts_.size();

  for (size_t i = 0; i < vc; i++) {
    const ClipVertex& cv = clipVerts_[i];
    const int ix = clipCenterIx_ + cv.dx;
    const int iz = clipCenterIz_ + cv.dz;
    if (!fullRebuild && (ix < dirtyIx0 || ix > dirtyIx1 || iz < dirtyIz0 || iz > dirtyIz1)) continue;

    const double wx = static_cast<double>(ix) * OffroadTerrain::VOXEL_CELL_M;
    const double wz = static_cast<double>(iz) * OffroadTerrain::VOXEL_CELL_M;

    int lx = 0, lz = 0;
    const bool inVox = t.inVoxelGlobal(ix, iz, lx, lz);
    const double coarseY = t.coarseSurfaceY(wx, wz);
    double wy = coarseY;
    float rut = 0.0f, berm = 0.0f, wFill = 0.0f, tread = 0.0f, treadAng = 0.0f;
    OffroadSurface surf = OffroadSurface::Dirt;
    float iceInt = 1.0f;
    float waterProx = 0.0f;

    int gx = 0, gz = 0;
    t.inGrid(wx, wz, gx, gz);
    gx = std::clamp(gx, 0, OffroadTerrain::GRID_N - 1);
    gz = std::clamp(gz, 0, OffroadTerrain::GRID_N - 1);
    const OffroadTerrain::Cell& cc = t.cellAt(gx, gz);
    iceInt = cc.iceIntegrity;

    if (inVox) {
      const VoxelColumn& col = t.voxelAt(lx, lz);
      const double voxY = static_cast<double>(col.surfaceY());
      wy = voxY * (1.0 - static_cast<double>(cv.morph)) + coarseY * static_cast<double>(cv.morph);
      if (cv.morph > 0.85f) wy -= 0.008 * static_cast<double>((cv.morph - 0.85f) / 0.15f);
      rut = col.rutDepth() * (1.0f - cv.morph);
      berm = col.bermLift() * (1.0f - cv.morph);
      wFill = col.waterFill * (1.0f - cv.morph);
      tread = col.treadStamp * (1.0f - cv.morph);
      treadAng = col.treadAngle;
      surf = col.surface;
      // Intact voxel ice columns bordering a jagged fracture hole stay crisp icy blue-white (never dark riverbed!)
      if (surf == OffroadSurface::ThinIce || surf == OffroadSurface::ThickIce) {
        iceInt = std::max(iceInt, 0.74f);
      }
      waterProx = std::clamp(static_cast<float>((cc.waterY - static_cast<float>(voxY) + 0.36f) / 0.52f), 0.0f, 1.0f);
    } else {
      surf = cc.surface;
      rut = cc.rutDepth;
      berm = cc.bermH;
    }

    // Crisp 15 cm finite-difference normal inside near-field, smoothly morphed to coarse outer terrain normal on outer ring
    const double hL = heightAtGlobal(ix - 1, iz);
    const double hR = heightAtGlobal(ix + 1, iz);
    const double hD = heightAtGlobal(ix, iz - 1);
    const double hU = heightAtGlobal(ix, iz + 1);
    double dhdx = (hR - hL) * INV_2CELL;
    double dhdz = (hU - hD) * INV_2CELL;
    if (cv.morph > 0.01f) {
      constexpr double COARSE_STEP = OffroadTerrain::CELL_M;
      const double chdx = (t.coarseSurfaceY(wx + COARSE_STEP, wz) - t.coarseSurfaceY(wx - COARSE_STEP, wz)) / (2.0 * COARSE_STEP);
      const double chdz = (t.coarseSurfaceY(wx, wz + COARSE_STEP) - t.coarseSurfaceY(wx, wz - COARSE_STEP)) / (2.0 * COARSE_STEP);
      const double mf = static_cast<double>(cv.morph);
      dhdx = dhdx * (1.0 - mf) + chdx * mf;
      dhdz = dhdz * (1.0 - mf) + chdz * mf;
    }
    const double invL = 1.0 / std::sqrt(dhdx * dhdx + 1.0 + dhdz * dhdz);

    p->f32[i * 3 + 0] = static_cast<float>(wx);
    p->f32[i * 3 + 1] = static_cast<float>(wy);
    p->f32[i * 3 + 2] = static_cast<float>(wz);

    n->f32[i * 3 + 0] = static_cast<float>(-dhdx * invL);
    n->f32[i * 3 + 1] = static_cast<float>(invL);
    n->f32[i * 3 + 2] = static_cast<float>(-dhdz * invL);

    u->f32[i * 2 + 0] = static_cast<float>(wx / 2.8);
    u->f32[i * 2 + 1] = static_cast<float>(wz / 2.8);

    float cr = 0.4f, cg = 0.35f, cb = 0.25f;
    float wet = 0.0f, snow = 0.0f, mud = 0.0f, ice = 0.0f;
    const float trailMud = t.trailMudWeight(wx, wz);
    computeBiomeAndSplat(surf, trailMud, rut, berm, wFill, iceInt, waterProx, wx, wz, 1.0 - invL,
                         cr, cg, cb, wet, snow, mud, ice);
    c->f32[i * 3 + 0] = cr;
    c->f32[i * 3 + 1] = cg;
    c->f32[i * 3 + 2] = cb;

    s->f32[i * 4 + 0] = wet;
    s->f32[i * 4 + 1] = snow;
    s->f32[i * 4 + 2] = mud;
    s->f32[i * 4 + 3] = ice;

    vox->f32[i * 4 + 0] = rut;
    vox->f32[i * 4 + 1] = wFill;
    vox->f32[i * 4 + 2] = tread;
    vox->f32[i * 4 + 3] = treadAng;

    // Record puddle horizontal water surface where waterFill > 0.008 m (dry neighbors resolved flat in pass below!)
    if (puddlePos_ && puddleFill_) {
      puddlePos_->f32[i * 3 + 0] = static_cast<float>(wx);
      puddlePos_->f32[i * 3 + 2] = static_cast<float>(wz);
      const bool riverOrIce = (surf == OffroadSurface::RiverBed || surf == OffroadSurface::ThinIce ||
                               surf == OffroadSurface::ThickIce || surf == OffroadSurface::DeepSnow);
      const float effFill = riverOrIce ? 0.0f : wFill;
      puddleFill_->f32[i] = effFill;
      puddlePos_->f32[i * 3 + 1] = static_cast<float>(wy + static_cast<double>(effFill));
    }
  }

  p->needsUpdate();
  n->needsUpdate();
  c->needsUpdate();
  u->needsUpdate();
  s->needsUpdate();
  vox->needsUpdate();
  if (fullRebuild) clipGeo_->computeBoundingSphere();

  // Keep every rut-puddle quad dead-flat horizontal at local groundwater level (dry border vertices inherit
  // neighbor waterline elevation so depth-testing slices cleanly against the 3D mud rut walls with zero climbing sheets!)
  if (rutPuddleGeo_ && rutPuddleMesh_ && rutPuddleGeo_->index && puddlePos_ && puddleFill_) {
    const int D = CLIP_RAD * 2 + 1;
    for (size_t i = 0; i < vc; i++) {
      if (puddleFill_->f32[i] >= 0.008f) continue;
      const ClipVertex& cv = clipVerts_[i];
      const int gx = cv.dx + CLIP_RAD;
      const int gz = cv.dz + CLIP_RAD;
      float sumY = 0.0f;
      int cnt = 0;
      for (int oz = -1; oz <= 1; oz++) {
        const int nz = gz + oz;
        if (nz < 0 || nz >= D) continue;
        for (int ox = -1; ox <= 1; ox++) {
          const int nx = gx + ox;
          if (nx < 0 || nx >= D) continue;
          const int nv = clipGridToVert_[static_cast<size_t>(nz) * D + static_cast<size_t>(nx)];
          if (nv >= 0 && puddleFill_->f32[static_cast<size_t>(nv)] >= 0.012f) {
            sumY += puddlePos_->f32[static_cast<size_t>(nv) * 3 + 1];
            cnt++;
          }
        }
      }
      if (cnt > 0) {
        puddlePos_->f32[i * 3 + 1] = sumY / static_cast<float>(cnt);
      }
    }

    uint32_t* outIdx = rutPuddleGeo_->index->u32.data();
    size_t writeCount = 0;
    const size_t qCount = clipBaseQuads_.size();
    for (size_t q = 0; q < qCount; q += 4) {
      const uint32_t a = clipBaseQuads_[q + 0];
      const uint32_t b = clipBaseQuads_[q + 1];
      const uint32_t c0 = clipBaseQuads_[q + 2];
      const uint32_t d = clipBaseQuads_[q + 3];
      const float maxF = std::max({puddleFill_->f32[a], puddleFill_->f32[b], puddleFill_->f32[c0], puddleFill_->f32[d]});
      if (maxF < 0.015f) continue;
      outIdx[writeCount++] = a;
      outIdx[writeCount++] = c0;
      outIdx[writeCount++] = b;
      outIdx[writeCount++] = b;
      outIdx[writeCount++] = c0;
      outIdx[writeCount++] = d;
    }
    puddlePos_->needsUpdate();
    puddleFill_->needsUpdate();
    rutPuddleGeo_->index->needsUpdate();
    rutPuddleGeo_->setDrawRange(0, static_cast<int>(writeCount));
    rutPuddleMesh_->visible = (writeCount > 0);
  }

  t.voxelDirty = false;
  t.voxelFullDirty = false;
}

// ----------------------------------------------------------------------------- Horizon Skirt, Water & Voronoi Fractured Ice

void OffroadRenderer::buildHorizonSkirt(const OffroadTerrain& t) {
  const int N = OffroadTerrain::GRID_N;
  const double minX = t.worldX(0), maxX = t.worldX(N - 1);
  const double minZ = t.worldZ(0), maxZ = t.worldZ(N - 1);
  const double cx = 0.5 * (minX + maxX);
  const double cz = 0.5 * (minZ + maxZ);
  const double halfX = 0.5 * (maxX - minX);
  const double halfZ = 0.5 * (maxZ - minZ);
  const bool snowy = (t.mapId == "frozen_river");
  constexpr int ANG = 72;
  constexpr int RINGS = 6;
  const std::array<double, RINGS> ringD = {0.0, 38.0, 88.0, 160.0, 250.0, 380.0};

  std::vector<float> pos, col, uv;
  std::vector<uint32_t> idx;
  pos.reserve(static_cast<size_t>(RINGS) * (ANG + 1) * 3);
  col.reserve(static_cast<size_t>(RINGS) * (ANG + 1) * 3);
  uv.reserve(static_cast<size_t>(RINGS) * (ANG + 1) * 2);

  for (int r = 0; r < RINGS; r++) {
    const double extra = ringD[static_cast<size_t>(r)];
    for (int a = 0; a <= ANG; a++) {
      const double ang = 2.0 * PI * a / ANG;
      const double ca = std::cos(ang), sa = std::sin(ang);
      const double maxAxis = std::max(std::abs(ca), std::abs(sa));
      const double bx = (ca / std::max(1e-5, maxAxis)) * halfX;
      const double bz = (sa / std::max(1e-5, maxAxis)) * halfZ;
      const double wx = cx + bx + ca * extra;
      const double wz = cz + bz + sa * extra;

      int gx = 0, gz = 0;
      t.inGrid(cx + bx, cz + bz, gx, gz);
      gx = std::clamp(gx, 0, N - 1);
      gz = std::clamp(gz, 0, N - 1);
      const double edgeY = t.cellSurfaceY(gx, gz);

      const double ridge = (r == 0)
                               ? -0.02
                               : (std::pow(static_cast<double>(r) / (RINGS - 1), 1.45) * 18.0 *
                                  (0.55 + 0.45 * std::sin(ang * 3.0 + 0.6) * std::cos(ang * 2.0 - 0.9) +
                                   0.25 * std::sin(ang * 7.0 + 1.2)));
      const double wy = edgeY + ridge;
      pos.insert(pos.end(), {static_cast<float>(wx), static_cast<float>(wy), static_cast<float>(wz)});
      uv.insert(uv.end(), {static_cast<float>(wx / 14.0), static_cast<float>(wz / 14.0)});
      if (snowy) {
        const float k = 0.90f - static_cast<float>(r) * 0.02f;
        col.insert(col.end(), {k * 0.94f, k * 0.97f, k * 1.02f});
      } else {
        const float k = 1.0f - static_cast<float>(r) * 0.05f;
        col.insert(col.end(), {0.34f * k, 0.44f * k, 0.25f * k});
      }
    }
  }
  for (int r = 0; r < RINGS - 1; r++) {
    for (int a = 0; a < ANG; a++) {
      const uint32_t i0 = static_cast<uint32_t>(r * (ANG + 1) + a);
      const uint32_t i1 = i0 + 1;
      const uint32_t i2 = i0 + static_cast<uint32_t>(ANG + 1);
      const uint32_t i3 = i2 + 1;
      idx.insert(idx.end(), {i0, i1, i2, i1, i3, i2});
    }
  }

  auto geo = make<BufferGeometry>();
  geo->setAttribute("position", attr(std::move(pos), 3));
  geo->setAttribute("color", attr(std::move(col), 3));
  geo->setAttribute("uv", attr(std::move(uv), 2));
  geo->setIndex(idx);
  geo->computeVertexNormals();
  geo->computeBoundingSphere();

  const OffroadPbrBank& pbr = offroadPbrBank();
  MaterialPtr mat = snowy
      ? lambert({.color = Color(0xf0f5fb), .map = pbr.snow.diff, .vertexColors = true})
      : lambert({.color = Color(0xffffff), .map = pbr.grass.diff, .vertexColors = true});
  skirtMesh_ = make<Mesh>(geo, mat);
  skirtMesh_->name = "offroad:horizonSkirt";
  skirtMesh_->receiveShadow = true;
  root->add(skirtMesh_);
}

void OffroadRenderer::buildWater(const OffroadTerrain& t) {
  const double waterY = (t.mapId == "swamp_crossing") ? (t.originY - 0.34)
                        : (t.mapId == "frozen_river" ? (t.originY - 0.18) : (t.originY - 0.22));

  double sumFx = 0.0, sumFz = 0.0;
  int flowCount = 0;
  for (const OffroadTerrain::Cell& c : t.cells) {
    if (std::hypot(c.flowX, c.flowZ) > 0.05) {
      sumFx += c.flowX;
      sumFz += c.flowZ;
      flowCount++;
    }
  }
  const double avgFx = flowCount > 0 ? (sumFx / flowCount) : 0.45;
  const double avgFz = flowCount > 0 ? (sumFz / flowCount) : 0.18;

  constexpr int WN = 72;
  const double span = OffroadTerrain::GRID_N * OffroadTerrain::CELL_M;
  const size_t vc = static_cast<size_t>(WN + 1) * (WN + 1);
  std::vector<float> pos(vc * 3);
  std::vector<float> depth(vc);
  std::vector<uint32_t> idx;
  idx.reserve(static_cast<size_t>(WN) * WN * 6);

  for (int z = 0; z <= WN; z++) {
    const double fz = static_cast<double>(z) / WN;
    const double wz = t.originZ + (fz - 0.5) * span;
    for (int x = 0; x <= WN; x++) {
      const double fx = static_cast<double>(x) / WN;
      const double wx = t.originX + (fx - 0.5) * span;
      const size_t i = static_cast<size_t>(z) * (WN + 1) + static_cast<size_t>(x);
      pos[i * 3 + 0] = static_cast<float>(wx);
      pos[i * 3 + 1] = static_cast<float>(waterY);
      pos[i * 3 + 2] = static_cast<float>(wz);

      int gx = 0, gz = 0;
      t.inGrid(wx, wz, gx, gz);
      gx = std::clamp(gx, 0, OffroadTerrain::GRID_N - 1);
      gz = std::clamp(gz, 0, OffroadTerrain::GRID_N - 1);
      const OffroadTerrain::Cell& c = t.cellAt(gx, gz);
      const bool hasOpenWater = (c.waterY > t.originY - 5.0f);
      if (!hasOpenWater) {
        depth[i] = -0.35f;
      } else {
        const double bedY = (t.mapId == "frozen_river" && (c.surface == OffroadSurface::ThinIce || c.surface == OffroadSurface::ThickIce || c.surface == OffroadSurface::RiverBed))
                                ? static_cast<double>(c.baseH)
                                : t.cellSurfaceY(gx, gz);
        depth[i] = static_cast<float>(waterY - bedY);
      }
    }
  }
  for (int z = 0; z < WN; z++) {
    for (int x = 0; x < WN; x++) {
      const uint32_t a = static_cast<uint32_t>(z * (WN + 1) + x);
      const uint32_t b = a + 1;
      const uint32_t c = a + static_cast<uint32_t>(WN + 1);
      const uint32_t d = c + 1;
      idx.insert(idx.end(), {a, c, b, b, c, d});
    }
  }

  auto wGeo = make<BufferGeometry>();
  wGeo->setAttribute("position", attr(std::move(pos), 3));
  wGeo->setAttribute("aDepth", attr(std::move(depth), 1));
  wGeo->setIndex(idx);
  wGeo->computeBoundingSphere();

  uWaterTime_ = uniform(0.0);
  uWaterFlow_ = uniform(Vector2(avgFx, avgFz));
  MaterialPtr waterMat = makeRiverWaterMaterial(t.mapId, uWaterTime_, uWaterFlow_);
  waterMesh_ = make<Mesh>(wGeo, waterMat);
  waterMesh_->name = "offroad:water";
  waterMesh_->renderOrder = 1;
  root->add(waterMesh_);

  // Ambient 3D floating ice floes on open channel sections of frozen_river
  if (t.mapId == "frozen_river") {
    std::vector<Matrix4> mats;
    std::vector<double> phases;
    uint32_t rng = 0xf0531ce7u;
    const int N = OffroadTerrain::GRID_N;
    for (int gz = 4; gz < N - 4; gz += 3) {
      for (int gx = 4; gx < N - 4; gx += 3) {
        const OffroadTerrain::Cell& c = t.cellAt(gx, gz);
        if (c.surface != OffroadSurface::RiverBed) continue;
        if (rand01(rng) > 0.42) continue;
        const double wx = t.worldX(gx) + (rand01(rng) - 0.5) * 1.4;
        const double wz = t.worldZ(gz) + (rand01(rng) - 0.5) * 1.4;
        const double sc = 0.85 + rand01(rng) * 1.35;
        Matrix4 m;
        Quaternion q;
        q.setFromEuler(Euler((rand01(rng) - 0.5) * 0.08, rand01(rng) * 2.0 * PI, (rand01(rng) - 0.5) * 0.08, Euler::YXZ));
        m.compose(Vector3(wx, waterY + 0.02, wz), q, Vector3(sc, 0.9 + rand01(rng) * 0.5, sc * (0.75 + rand01(rng) * 0.5)));
        mats.push_back(m);
        phases.push_back(rand01(rng) * 6.283);
        if (mats.size() >= 84) break;
      }
      if (mats.size() >= 84) break;
    }
    if (!mats.empty()) {
      MaterialPtr iceMat = makeFracturedIceMaterial();
      iceFloesMesh_ = make<InstancedMesh>(iceFloeGeometry(), iceMat, static_cast<int>(mats.size()));
      iceFloesMesh_->name = "offroad:iceFloes";
      iceFloesMesh_->receiveShadow = true;
      for (size_t i = 0; i < mats.size(); i++) iceFloesMesh_->setMatrixAt(static_cast<int>(i), mats[i]);
      iceFloesMesh_->instanceMatrix->needsUpdate();
      iceFloesMesh_->computeBoundingSphere();
      iceFloeBase_ = std::move(mats);
      iceFloePhase_ = std::move(phases);
      root->add(iceFloesMesh_);
    }
  }
}

void OffroadRenderer::buildFracturedIce() {
  constexpr size_t MAX_VERTS = OffroadTerrain::MAX_ICE_SLABS * 96;
  auto pos = attr(std::vector<float>(MAX_VERTS * 3, 0.0f), 3);
  auto nor = attr(std::vector<float>(MAX_VERTS * 3, 0.0f), 3);
  auto col = attr(std::vector<float>(MAX_VERTS * 3, 0.8f), 3);
  pos->setDynamic();
  nor->setDynamic();
  col->setDynamic();

  fracturedIceGeo_ = make<BufferGeometry>();
  fracturedIceGeo_->setAttribute("position", pos);
  fracturedIceGeo_->setAttribute("normal", nor);
  fracturedIceGeo_->setAttribute("color", col);
  fracturedIceGeo_->setDrawRange(0, 0);

  fracturedIceMesh_ = make<Mesh>(fracturedIceGeo_, makeFracturedIceMaterial());
  fracturedIceMesh_->name = "offroad:fracturedIceSlabs";
  fracturedIceMesh_->castShadow = true;
  fracturedIceMesh_->receiveShadow = true;
  fracturedIceMesh_->frustumCulled = false;
  fracturedIceMesh_->visible = false;
  root->add(fracturedIceMesh_);
}

void OffroadRenderer::syncFracturedIce(OffroadTerrain& t) {
  if (!fracturedIceGeo_ || !fracturedIceMesh_) return;
  if (!t.iceSlabsDirty) return;
  t.iceSlabsDirty = false;

  if (t.iceSlabs.empty()) {
    fracturedIceGeo_->setDrawRange(0, 0);
    fracturedIceMesh_->visible = false;
    return;
  }

  AttrPtr pos = fracturedIceGeo_->getAttribute("position");
  AttrPtr nor = fracturedIceGeo_->getAttribute("normal");
  AttrPtr col = fracturedIceGeo_->getAttribute("color");
  const size_t maxV = pos->count();
  size_t vIdx = 0;

  auto pushVert = [&](const Vector3& p, const Vector3& n, float r, float g, float b) {
    if (vIdx >= maxV) return;
    pos->f32[vIdx * 3 + 0] = static_cast<float>(p.x);
    pos->f32[vIdx * 3 + 1] = static_cast<float>(p.y);
    pos->f32[vIdx * 3 + 2] = static_cast<float>(p.z);
    nor->f32[vIdx * 3 + 0] = static_cast<float>(n.x);
    nor->f32[vIdx * 3 + 1] = static_cast<float>(n.y);
    nor->f32[vIdx * 3 + 2] = static_cast<float>(n.z);
    col->f32[vIdx * 3 + 0] = r;
    col->f32[vIdx * 3 + 1] = g;
    col->f32[vIdx * 3 + 2] = b;
    vIdx++;
  };

  for (const FracturedIceSlab& s : t.iceSlabs) {
    if (s.polyCount < 3 || vIdx + 96 > maxV) continue;
    Quaternion q;
    q.setFromEuler(Euler(s.pitch, s.yaw, s.roll, Euler::YXZ));
    Matrix4 m;
    m.compose(Vector3(s.cx, s.y, s.cz), q, Vector3(1, 1, 1));
    Matrix3 nMat;
    nMat.getNormalMatrix(m);

    const double hTop = s.thickness * 0.5;
    const double hBot = -s.thickness * 0.5;

    auto xfPos = [&](double x, double y, double z) {
      Vector3 v(x, y, z);
      return v.applyMatrix4(m);
    };
    auto xfNor = [&](double x, double y, double z) {
      Vector3 v(x, y, z);
      return v.applyMatrix3(nMat).normalize();
    };

    const Vector3 topCenter = xfPos(0.0, hTop, 0.0);
    const Vector3 botCenter = xfPos(0.0, hBot, 0.0);
    const Vector3 nUp = xfNor(0.0, 1.0, 0.0);
    const Vector3 nDn = xfNor(0.0, -1.0, 0.0);

    // Subtle frosted snow-white top tint with cool cyan rim
    const float subDim = s.submerged ? 0.72f : 1.0f;
    const float trC = 0.88f * subDim, tgC = 0.94f * subDim, tbC = 0.99f * subDim;
    const float trE = 0.74f * subDim, tgE = 0.88f * subDim, tbE = 0.98f * subDim;

    for (int k = 0; k < s.polyCount; k++) {
      const int kn = (k + 1) % s.polyCount;
      const double ax = s.poly[static_cast<size_t>(k)][0];
      const double az = s.poly[static_cast<size_t>(k)][1];
      const double bx = s.poly[static_cast<size_t>(kn)][0];
      const double bz = s.poly[static_cast<size_t>(kn)][1];

      const Vector3 tA = xfPos(ax, hTop, az);
      const Vector3 tB = xfPos(bx, hTop, bz);
      const Vector3 bA = xfPos(ax * 1.03, hBot, az * 1.03);
      const Vector3 bB = xfPos(bx * 1.03, hBot, bz * 1.03);

      // Top cap triangle (CCW viewed from +Y: cross(tA-C, tB-C) = +Y!)
      pushVert(topCenter, nUp, trC, tgC, tbC);
      pushVert(tA, nUp, trE, tgE, tbE);
      pushVert(tB, nUp, trE, tgE, tbE);

      // Crystalline 12-22 cm fractured vertical side wall (CCW viewed from outside: cross(bA-tA, tB-tA) = outward!)
      const double ex = bx - ax, ez = bz - az;
      const double eLen = std::max(1e-5, std::hypot(ex, ez));
      const Vector3 sideN = xfNor(-ez / eLen, 0.10, ex / eLen);
      const float srT = 0.66f, sgT = 0.90f, sbT = 1.00f;
      const float srB = 0.24f, sgB = 0.64f, sbB = 0.86f;

      pushVert(tA, sideN, srT, sgT, sbT);
      pushVert(bA, sideN, srB, sgB, sbB);
      pushVert(tB, sideN, srT, sgT, sbT);

      pushVert(tB, sideN, srT, sgT, sbT);
      pushVert(bA, sideN, srB, sgB, sbB);
      pushVert(bB, sideN, srB, sgB, sbB);

      // Bottom cap triangle (CCW viewed from -Y)
      pushVert(botCenter, nDn, 0.20f, 0.50f, 0.72f);
      pushVert(bB, nDn, 0.24f, 0.56f, 0.78f);
      pushVert(bA, nDn, 0.24f, 0.56f, 0.78f);
    }
  }

  pos->needsUpdate();
  nor->needsUpdate();
  col->needsUpdate();
  fracturedIceGeo_->setDrawRange(0, static_cast<int>(vIdx));
  fracturedIceMesh_->visible = (vIdx > 0);
}

// ----------------------------------------------------------------------------- Real CC0 3D European Forest & Poly Haven Rocks/Logs

void OffroadRenderer::buildForestAndRocks(const OffroadTerrain& t) {
  propsGroup_ = make<Group>();
  propsGroup_->name = "offroad:forestAndRocks";
  const bool snowy = (t.mapId == "frozen_river");
  const bool swamp = (t.mapId == "swamp_crossing");

  struct TreeInst {
    double x, y, z, h, yaw, tiltX, tiltZ;
    int species;  // 0 = conifer, 1 = birch, 2 = broadleaf, 3 = shrub
    bool nearTrail;
    Color tint;
  };
  struct RockInst {
    double x, y, z, sx, sy, sz, yaw, pitch, roll;
    Color tint;
  };
  struct LogInst {
    double x, y, z, len, rad, yaw, pitch;
  };

  std::vector<TreeInst> trees;
  std::vector<RockInst> rocks;
  std::vector<LogInst> fallenLogs;
  uint32_t rng = swamp ? 0x5aa9102u : (snowy ? 0xf105791u : 0x7a16a88u);

  auto pickSpecies = [&](double roll) -> int {
    if (snowy) return (roll < 0.78) ? 0 : 1;      // Spruce + frosty Silver Birch
    if (swamp) return (roll < 0.46) ? 0 : (roll < 0.80 ? 1 : 2);
    return (roll < 0.60) ? 0 : (roll < 0.84 ? 1 : 2);  // Classic European mixed taiga forest
  };

  // 1. All winch anchor trees & boulders (placed strictly at WinchAnchor coordinates!)
  for (const WinchAnchor& a : t.anchors) {
    if (a.kind == "boulder") {
      const double sc = 0.85 + rand01(rng) * 0.45;
      rocks.push_back({a.x, a.y - 0.14, a.z, sc * 1.15, sc * 0.78, sc * 1.0,
                       rand01(rng) * 2.0 * PI, (rand01(rng) - 0.5) * 0.25, (rand01(rng) - 0.5) * 0.25,
                       snowy ? Color(0xd0dce4) : Color(0xc8ccc6)});
    } else {
      const int sp = pickSpecies(rand01(rng));
      const double h = 9.5 + rand01(rng) * 4.8;
      const double vTint = 0.86 + rand01(rng) * 0.24;
      Color c;
      c.setRGB(vTint * (snowy ? 0.96 : 0.94), vTint * (snowy ? 1.0 : 1.0), vTint * (snowy ? 1.04 : 0.92));
      trees.push_back({a.x, a.y - 0.12, a.z, h, rand01(rng) * 2.0 * PI,
                       (rand01(rng) - 0.5) * 0.05, (rand01(rng) - 0.5) * 0.05, sp, true, c});
    }
  }

  // 2. Dense European spruce/birch/broadleaf forest across valley slopes (215+ trees)
  const int N = OffroadTerrain::GRID_N;
  const double halfSpan = N * OffroadTerrain::CELL_M * 0.5 - 3.0;
  for (int tries = 0; tries < 1050 && trees.size() < 220; tries++) {
    const double lx = (rand01(rng) * 2.0 - 1.0) * halfSpan;
    const double lz = (rand01(rng) * 2.0 - 1.0) * halfSpan;
    const double wx = t.originX + lx;
    const double wz = t.originZ + lz;
    int gx = 0, gz = 0;
    if (!t.inGrid(wx, wz, gx, gz)) continue;
    const OffroadTerrain::Cell& c = t.cellAt(gx, gz);
    if (c.surface == OffroadSurface::Mud || c.surface == OffroadSurface::DeepSwamp ||
        c.surface == OffroadSurface::RiverBed || c.surface == OffroadSurface::ThinIce ||
        c.surface == OffroadSurface::ThickIce || c.surface == OffroadSurface::LogBridge)
      continue;
    const double wy = t.cellSurfaceY(gx, gz);
    if (wy < c.waterY + 0.35) continue;
    if (std::hypot(wx - t.spawnX, wz - t.spawnZ) < 10.0) continue;
    bool nearCp = false;
    for (const auto& cp : t.checkpoints)
      if (std::hypot(wx - cp[0], wz - cp[2]) < 9.5) nearCp = true;
    if (nearCp) continue;

    // Distance to trail centerline determines LOD0 (near trail) vs LOD1 (mid/far hillside)
    double trailX = 0.0;
    if (swamp) trailX = std::sin(lz * 0.045) * 18.0 + std::cos(lz * 0.022) * 8.0;
    else if (snowy) trailX = std::sin(lz * 0.032) * 22.0;
    else trailX = std::sin(lz * 0.052) * 15.0 + std::sin(lz * 0.018) * 10.0;
    const double dTrail = std::abs(lx - trailX);
    if (snowy && dTrail < 8.8) continue;

    bool tooClose = false;
    for (const TreeInst& o : trees) {
      if (std::hypot(wx - o.x, wz - o.z) < 5.0) {
        tooClose = true;
        break;
      }
    }
    if (tooClose) continue;

    const int sp = pickSpecies(rand01(rng));
    const double h = (sp == 0 ? 9.0 : 8.2) + rand01(rng) * 7.2;
    const double vTint = 0.78 + rand01(rng) * 0.32;
    const double warm = (rand01(rng) - 0.5) * 0.12;
    Color tc;
    if (snowy) tc.setRGB(vTint * 0.95, vTint * 0.99, vTint * 1.04);
    else tc.setRGB(std::clamp(vTint * (0.94 + warm), 0.55, 1.15), std::clamp(vTint * (1.0 + warm * 0.3), 0.58, 1.18), std::clamp(vTint * 0.90, 0.52, 1.10));

    trees.push_back({wx, wy - 0.16, wz, h, rand01(rng) * 2.0 * PI,
                     (rand01(rng) - 0.5) * 0.06, (rand01(rng) - 0.5) * 0.06,
                     sp, dTrail < 26.0, tc});
  }

  // 3. Undergrowth European shrubs along trail shoulders & clearings (~60 shrubs)
  std::vector<TreeInst> shrubs;
  for (int tries = 0; tries < 360 && shrubs.size() < 64; tries++) {
    const double lz = (rand01(rng) * 2.0 - 1.0) * (halfSpan - 8.0);
    double trailX = 0.0;
    if (swamp) trailX = std::sin(lz * 0.045) * 18.0 + std::cos(lz * 0.022) * 8.0;
    else if (snowy) trailX = std::sin(lz * 0.032) * 22.0;
    else trailX = std::sin(lz * 0.052) * 15.0 + std::sin(lz * 0.018) * 10.0;
    const double side = (rand01(rng) > 0.5) ? 1.0 : -1.0;
    const double lx = trailX + side * (6.2 + rand01(rng) * 12.0);
    const double wx = t.originX + lx;
    const double wz = t.originZ + lz;
    int gx = 0, gz = 0;
    if (!t.inGrid(wx, wz, gx, gz)) continue;
    const OffroadTerrain::Cell& c = t.cellAt(gx, gz);
    if (c.surface != OffroadSurface::Dirt && c.surface != OffroadSurface::DeepSnow) continue;
    const double wy = t.cellSurfaceY(gx, gz);
    if (wy < c.waterY + 0.25) continue;
    if (std::hypot(wx - t.spawnX, wz - t.spawnZ) < 8.5) continue;
    const double h = 1.1 + rand01(rng) * 1.15;
    const double vt = 0.80 + rand01(rng) * 0.30;
    Color sc;
    sc.setRGB(vt * (snowy ? 0.95 : 0.92), vt * 1.0, vt * (snowy ? 1.04 : 0.88));
    shrubs.push_back({wx, wy - 0.08, wz, h, rand01(rng) * 2.0 * PI, 0.0, 0.0, 3, true, sc});
  }

  // 4. Split mossy granite boulders & fallen windfall logs
  for (int tries = 0; tries < 240 && rocks.size() < 56; tries++) {
    const double wx = t.originX + (rand01(rng) * 2.0 - 1.0) * (halfSpan - 4.0);
    const double wz = t.originZ + (rand01(rng) * 2.0 - 1.0) * (halfSpan - 4.0);
    int gx = 0, gz = 0;
    if (!t.inGrid(wx, wz, gx, gz)) continue;
    const OffroadTerrain::Cell& c = t.cellAt(gx, gz);
    if (c.surface == OffroadSurface::Mud || c.surface == OffroadSurface::LogBridge || c.surface == OffroadSurface::ThickIce) continue;
    if (std::hypot(wx - t.spawnX, wz - t.spawnZ) < 11.0) continue;
    const double wy = t.cellSurfaceY(gx, gz);
    const double sc = 0.45 + rand01(rng) * 1.25;
    const double shade = 0.78 + rand01(rng) * 0.32;
    Color rc;
    rc.setRGB(shade * (snowy ? 0.94 : 0.94), shade * (snowy ? 0.98 : 0.96), shade * (snowy ? 1.04 : 0.92));
    rocks.push_back({wx, wy - 0.12 * sc, wz, sc * (0.9 + rand01(rng) * 0.45), sc * (0.55 + rand01(rng) * 0.4), sc * (0.85 + rand01(rng) * 0.4),
                     rand01(rng) * 2.0 * PI, (rand01(rng) - 0.5) * 0.4, (rand01(rng) - 0.5) * 0.4, rc});
  }
  for (int tries = 0; tries < 120 && fallenLogs.size() < 18; tries++) {
    const double wx = t.originX + (rand01(rng) * 2.0 - 1.0) * (halfSpan - 8.0);
    const double wz = t.originZ + (rand01(rng) * 2.0 - 1.0) * (halfSpan - 8.0);
    int gx = 0, gz = 0;
    if (!t.inGrid(wx, wz, gx, gz)) continue;
    const OffroadTerrain::Cell& c = t.cellAt(gx, gz);
    if (c.surface != OffroadSurface::Dirt) continue;
    if (std::hypot(wx - t.spawnX, wz - t.spawnZ) < 12.0) continue;
    const double wy = t.cellSurfaceY(gx, gz);
    if (wy < c.waterY + 0.4) continue;
    fallenLogs.push_back({wx, wy + 0.10, wz, 3.2 + rand01(rng) * 3.8, 0.14 + rand01(rng) * 0.10,
                          rand01(rng) * 2.0 * PI, (rand01(rng) - 0.5) * 0.14});
  }

  // GPU InstancedMesh batches for all real CC0 3D European tree species (LOD0 near trail + LOD1 hillside)
  auto addSpeciesBatch = [&](const std::string& assetId, bool lod1, const std::vector<const TreeInst*>& batch, bool castShadows) {
    if (batch.empty()) return;
    const TreeSpeciesTemplate& tpl = loadTreeSpecies(assetId, lod1, snowy);
    if (!tpl.loaded) return;
    for (size_t pi = 0; pi < tpl.parts.size(); pi++) {
      const TreePartTemplate& pt = tpl.parts[pi];
      auto inst = make<InstancedMesh>(pt.geo, pt.mat, static_cast<int>(batch.size()));
      inst->name = "offroad:" + assetId + (lod1 ? "_lod1_" : "_lod0_") + std::to_string(pi);
      inst->castShadow = castShadows;
      inst->receiveShadow = true;
      Matrix4 m;
      Quaternion q;
      for (size_t i = 0; i < batch.size(); i++) {
        const TreeInst& tr = *batch[i];
        const double scY = tr.h / std::max(0.8, tpl.nativeHeight);
        const double scW = scY * (0.90 + 0.18 * std::sin(tr.yaw * 2.7));
        q.setFromEuler(Euler(tr.tiltX, tr.yaw, tr.tiltZ, Euler::YXZ));
        m.compose(Vector3(tr.x, tr.y, tr.z), q, Vector3(scW, scY, scW));
        inst->setMatrixAt(static_cast<int>(i), m);
        if (pt.isFoliage) inst->setColorAt(static_cast<int>(i), tr.tint);
      }
      inst->instanceMatrix->needsUpdate();
      if (inst->instanceColor) inst->instanceColor->needsUpdate();
      inst->computeBoundingSphere();
      propsGroup_->add(inst);
    }
  };

  std::array<std::vector<const TreeInst*>, 3> nearBySpecies{};
  std::array<std::vector<const TreeInst*>, 3> farBySpecies{};
  for (const TreeInst& tr : trees) {
    const int sp = std::clamp(tr.species, 0, 2);
    if (tr.nearTrail) nearBySpecies[static_cast<size_t>(sp)].push_back(&tr);
    else farBySpecies[static_cast<size_t>(sp)].push_back(&tr);
  }

  const std::array<const char*, 3> spIds = {"tree_conifer", "tree_birch", "tree_broadleaf"};
  for (int sp = 0; sp < 3; sp++) {
    addSpeciesBatch(spIds[static_cast<size_t>(sp)], false, nearBySpecies[static_cast<size_t>(sp)], true);
    addSpeciesBatch(spIds[static_cast<size_t>(sp)], true, farBySpecies[static_cast<size_t>(sp)], false);
  }
  std::vector<const TreeInst*> shrubPtrs;
  shrubPtrs.reserve(shrubs.size());
  for (const TreeInst& sh : shrubs) shrubPtrs.push_back(&sh);
  addSpeciesBatch("shrub_european", false, shrubPtrs, false);

  // Poly Haven PBR split granite boulders (`coast_land_rocks_01`, 1 draw call)
  const OffroadPbrBank& pbr = offroadPbrBank();
  if (!rocks.empty()) {
    MaterialPtr rockMat = skinmat::make(
        {.color = Color(0xffffff), .map = pbr.rock.diff, .vertexColors = true},
        [&pbr] {
          skinmat::Maps m;
          m.normal = pbr.rock.norm;
          m.arm = pbr.rock.rough;
          m.roughness = 0.86;
          m.metallic = 0.0;
          return m;
        });
    auto rockInst = make<InstancedMesh>(sculptedBoulderGeometry(), rockMat, static_cast<int>(rocks.size()));
    rockInst->name = "offroad:boulders";
    rockInst->castShadow = true;
    rockInst->receiveShadow = true;
    Matrix4 m;
    Quaternion q;
    for (size_t i = 0; i < rocks.size(); i++) {
      const RockInst& rk = rocks[i];
      q.setFromEuler(Euler(rk.pitch, rk.yaw, rk.roll, Euler::YXZ));
      m.compose(Vector3(rk.x, rk.y, rk.z), q, Vector3(rk.sx, rk.sy, rk.sz));
      rockInst->setMatrixAt(static_cast<int>(i), m);
      rockInst->setColorAt(static_cast<int>(i), rk.tint);
    }
    rockInst->instanceMatrix->needsUpdate();
    if (rockInst->instanceColor) rockInst->instanceColor->needsUpdate();
    rockInst->computeBoundingSphere();
    propsGroup_->add(rockInst);
  }

  // Poly Haven PBR fallen bark logs (`bark_brown_02` + lighter saw-cut end-caps, 1 draw call)
  if (!fallenLogs.empty()) {
    MaterialPtr fallenMat = skinmat::make(
        {.color = Color(0xc8b8a4), .map = pbr.wood.diff, .vertexColors = true},
        [&pbr] {
          skinmat::Maps m;
          m.normal = pbr.wood.norm;
          m.arm = pbr.wood.rough;
          m.roughness = 0.88;
          m.metallic = 0.0;
          return m;
        });
    auto logInst = make<InstancedMesh>(barkLogGeometry(), fallenMat, static_cast<int>(fallenLogs.size()));
    logInst->name = "offroad:fallenLogs";
    logInst->castShadow = true;
    logInst->receiveShadow = true;
    Matrix4 m;
    Quaternion q;
    for (size_t i = 0; i < fallenLogs.size(); i++) {
      const LogInst& lg = fallenLogs[i];
      q.setFromEuler(Euler(lg.pitch, lg.yaw, 0.0, Euler::YXZ));
      m.compose(Vector3(lg.x, lg.y, lg.z), q, Vector3(lg.len, lg.rad, lg.rad));
      logInst->setMatrixAt(static_cast<int>(i), m);
    }
    logInst->instanceMatrix->needsUpdate();
    logInst->computeBoundingSphere();
    propsGroup_->add(logInst);
  }

  // 5. Instanced 3D swamp sedge / bog reeds / tufted grass clumps (1 single InstancedMesh draw call!)
  {
    std::vector<Matrix4> reedMats;
    std::vector<Color> reedCols;
    const size_t targetReeds = snowy ? 210 : (swamp ? 640 : 560);
    reedMats.reserve(targetReeds);
    reedCols.reserve(targetReeds);

    for (int tries = 0; tries < 2800 && reedMats.size() < targetReeds; tries++) {
      const bool alongShoulder = (tries % 5 != 0);
      double lx = 0.0, lz = 0.0;
      if (alongShoulder) {
        lz = (rand01(rng) * 2.0 - 1.0) * (halfSpan - 6.0);
        const double tx = t.trailCenterX(lz);
        const double side = (rand01(rng) > 0.5) ? 1.0 : -1.0;
        const double minD = swamp ? 3.1 : (snowy ? 5.6 : 3.5);
        const double maxD = swamp ? 15.5 : 16.0;
        lx = tx + side * (minD + std::pow(rand01(rng), 1.35) * (maxD - minD));
      } else {
        lx = (rand01(rng) * 2.0 - 1.0) * (halfSpan - 5.0);
        lz = (rand01(rng) * 2.0 - 1.0) * (halfSpan - 5.0);
      }
      const double wx = t.originX + lx;
      const double wz = t.originZ + lz;
      int gx = 0, gz = 0;
      if (!t.inGrid(wx, wz, gx, gz)) continue;
      const OffroadTerrain::Cell& c = t.cellAt(gx, gz);
      if (c.surface == OffroadSurface::LogBridge || c.surface == OffroadSurface::ThinIce ||
          c.surface == OffroadSurface::ThickIce) continue;
      const double dTrail = std::abs(lx - t.trailCenterX(lz));
      if (dTrail < (swamp ? 2.9 : 3.4)) continue;  // Keep core wheel track corridor clear of reeds
      if (snowy && c.surface == OffroadSurface::RiverBed) continue;

      const double wy = t.coarseSurfaceY(wx, wz);
      if (wy < c.waterY - 0.14) continue;  // Reeds may stand in shallow bog margins up to 14 cm deep

      const double scXZ = (swamp ? 0.85 : 0.72) + rand01(rng) * 0.78;
      const double scY = (swamp ? 0.92 : 0.65) + rand01(rng) * 0.85;
      Matrix4 m;
      Quaternion q;
      q.setFromEuler(Euler((rand01(rng) - 0.5) * 0.14, rand01(rng) * 2.0 * PI, (rand01(rng) - 0.5) * 0.14, Euler::YXZ));
      m.compose(Vector3(wx, wy - 0.05, wz), q, Vector3(scXZ, scY, scXZ));
      reedMats.push_back(m);

      const double vTone = 0.76 + rand01(rng) * 0.36;
      const bool dryGold = (rand01(rng) < (swamp ? 0.35 : 0.25));
      Color rc;
      if (snowy) {
        // Frosted dry golden-tan winter sedge poking above snowbanks
        rc.setRGB(0.86 * vTone, 0.82 * vTone, 0.72 * vTone);
      } else if (dryGold) {
        rc.setRGB(0.98 * vTone, 0.86 * vTone, 0.56 * vTone);
      } else {
        rc.setRGB(0.78 * vTone, 0.92 * vTone, 0.54 * vTone);
      }
      reedCols.push_back(rc);
    }

    if (!reedMats.empty()) {
      MaterialPtr reedMat = lambert({.color = Color(0xffffff), .vertexColors = true, .side = Side::Double});
      auto reedInst = make<InstancedMesh>(bogReedTuftGeometry(), reedMat, static_cast<int>(reedMats.size()));
      reedInst->name = "offroad:bogReeds";
      reedInst->castShadow = false;  // Keeps Intel Iris Xe QHD/FHD silky smooth
      reedInst->receiveShadow = true;
      for (size_t i = 0; i < reedMats.size(); i++) {
        reedInst->setMatrixAt(static_cast<int>(i), reedMats[i]);
        reedInst->setColorAt(static_cast<int>(i), reedCols[i]);
      }
      reedInst->instanceMatrix->needsUpdate();
      if (reedInst->instanceColor) reedInst->instanceColor->needsUpdate();
      reedInst->computeBoundingSphere();
      propsGroup_->add(reedInst);
    }
  }

  root->add(propsGroup_);
}

void OffroadRenderer::buildLogBridges(const OffroadTerrain& t) {
  const int N = OffroadTerrain::GRID_N;
  struct RowSpan {
    double xMin = 1e9, xMax = -1e9, ySum = 0.0;
    int count = 0;
  };
  std::vector<std::pair<int, RowSpan>> rows;
  for (int gz = 0; gz < N; gz++) {
    RowSpan rs;
    for (int gx = 0; gx < N; gx++) {
      if (t.cellAt(gx, gz).surface != OffroadSurface::LogBridge) continue;
      const double wx = t.worldX(gx);
      rs.xMin = std::min(rs.xMin, wx);
      rs.xMax = std::max(rs.xMax, wx);
      rs.ySum += t.cellSurfaceY(gx, gz);
      rs.count++;
    }
    if (rs.count > 0) rows.push_back({gz, rs});
  }
  if (rows.empty()) return;

  std::vector<Matrix4> logMats;
  std::vector<Color> logCols;
  uint32_t rng = 0xc07d0209u;

  for (const auto& [gz, rs] : rows) {
    const double cx = 0.5 * (rs.xMin + rs.xMax);
    const double spanW = std::max(4.6, (rs.xMax - rs.xMin) + OffroadTerrain::CELL_M * 1.15);
    const double avgY = rs.ySum / rs.count;
    const double wz0 = t.worldZ(gz) - OffroadTerrain::CELL_M * 0.5;
    constexpr int LOGS_PER_CELL = 5;
    for (int k = 0; k < LOGS_PER_CELL; k++) {
      const double z = wz0 + (static_cast<double>(k) + 0.5) * (OffroadTerrain::CELL_M / LOGS_PER_CELL);
      const double rad = 0.135 + (rand01(rng) - 0.5) * 0.025;
      const double yawJ = (rand01(rng) - 0.5) * 0.05;
      const double yJ = (rand01(rng) - 0.5) * 0.02;
      Matrix4 m;
      Quaternion q;
      q.setFromEuler(Euler(0.0, yawJ, 0.0, Euler::YXZ));
      m.compose(Vector3(cx, avgY - rad * 0.52 + yJ, z), q, Vector3(spanW + (rand01(rng) - 0.5) * 0.35, rad, rad));
      logMats.push_back(m);
      const double shade = 0.80 + rand01(rng) * 0.32;
      Color c;
      c.setRGB(shade, shade * 0.94, shade * 0.84);
      logCols.push_back(c);
    }
    for (const double side : {-1.0, 1.0}) {
      Matrix4 m;
      Quaternion q;
      q.setFromEuler(Euler(0.0, PI * 0.5, 0.0, Euler::YXZ));
      m.compose(Vector3(cx + side * (spanW * 0.46), avgY + 0.10, t.worldZ(gz)), q, Vector3(OffroadTerrain::CELL_M * 1.06, 0.13, 0.13));
      logMats.push_back(m);
      logCols.push_back(Color(0xa89276));
    }
  }

  const OffroadPbrBank& pbr = offroadPbrBank();
  MaterialPtr logMat = skinmat::make(
      {.color = Color(0xffffff), .map = pbr.wood.diff, .vertexColors = true},
      [&pbr] {
        skinmat::Maps m;
        m.normal = pbr.wood.norm;
        m.arm = pbr.wood.rough;
        m.roughness = 0.84;
        m.metallic = 0.0;
        return m;
      });
  auto bridgeInst = make<InstancedMesh>(barkLogGeometry(), logMat, static_cast<int>(logMats.size()));
  bridgeInst->name = "offroad:logBridge";
  bridgeInst->castShadow = true;
  bridgeInst->receiveShadow = true;
  for (size_t i = 0; i < logMats.size(); i++) {
    bridgeInst->setMatrixAt(static_cast<int>(i), logMats[i]);
    bridgeInst->setColorAt(static_cast<int>(i), logCols[i]);
  }
  bridgeInst->instanceMatrix->needsUpdate();
  if (bridgeInst->instanceColor) bridgeInst->instanceColor->needsUpdate();
  bridgeInst->computeBoundingSphere();
  root->add(bridgeInst);
}

// ----------------------------------------------------------------------------- 3D Volumetric Mud / Snow Clods Pool (InstancedMesh)

void OffroadRenderer::buildClodPool(bool snowy) {
  clodPool_.assign(MAX_CLODS, ClodSlot{});
  clodLive_ = 0;
  clodNext_ = 0;

  const OffroadPbrBank& pbr = offroadPbrBank();
  MaterialPtr clodMat = snowy
      ? phong({.color = Color(0xeef5fc), .specular = Color(0x88a8c8), .shininess = 28})
      : phong({.color = Color(0xffffff), .map = pbr.mud.diff, .specular = Color(0x3a3026), .shininess = 28});

  clodMesh_ = make<InstancedMesh>(mudClodGeometry(), clodMat, MAX_CLODS);
  clodMesh_->name = "offroad:mudClods";
  clodMesh_->castShadow = false;  // Keep Iris Xe Full HD >= 30 FPS
  clodMesh_->receiveShadow = true;
  clodMesh_->frustumCulled = false;
  clodMesh_->count = 0;
  clodMesh_->visible = false;
  // Pre-initialize instanceColor attribute so per-clod wet mud / snow tones work immediately
  for (int i = 0; i < MAX_CLODS; i++) {
    clodMesh_->setColorAt(i, snowy ? Color(0xe8f2fa) : Color(0x2d1e12));
  }
  if (clodMesh_->instanceColor) clodMesh_->instanceColor->needsUpdate();
  root->add(clodMesh_);
}

void OffroadRenderer::updateClodPool(const OffroadTerrain& terrain, const std::vector<OffroadSprayEvent>& events, double dt) {
  if (!clodMesh_) return;

  for (const OffroadSprayEvent& ev : events) {
    if (!ev.isClod) continue;
    // Spawn compact angular mud/snow flecks & small torn chunks strictly along rear wheel spin vector
    const int burst = (std::abs(ev.wheelOmega) > 6.0f || ev.sinkage > 0.14f) ? 4 : 2;
    for (int k = 0; k < burst; k++) {
      ClodSlot* slot = nullptr;
      if (clodLive_ < MAX_CLODS) slot = &clodPool_[static_cast<size_t>(clodLive_++)];
      else {
        slot = &clodPool_[static_cast<size_t>(clodNext_)];
        clodNext_ = (clodNext_ + 1) % MAX_CLODS;
      }
      slot->x = ev.x + (rand01(rng_) - 0.5) * 0.14;
      slot->y = ev.y + (rand01(rng_) - 0.3) * 0.10;
      slot->z = ev.z + (rand01(rng_) - 0.5) * 0.14;
      slot->vx = ev.vx * (0.72 + rand01(rng_) * 0.45) + (rand01(rng_) - 0.5) * 0.85;
      slot->vy = ev.vy * (0.65 + rand01(rng_) * 0.55) + rand01(rng_) * 0.55;
      slot->vz = ev.vz * (0.72 + rand01(rng_) * 0.45) + (rand01(rng_) - 0.5) * 0.85;
      slot->rx = rand01(rng_) * 6.283;
      slot->ry = rand01(rng_) * 6.283;
      slot->rz = rand01(rng_) * 6.283;
      slot->vrx = (rand01(rng_) - 0.5) * 18.0;
      slot->vry = (rand01(rng_) - 0.5) * 18.0;
      slot->vrz = (rand01(rng_) - 0.5) * 18.0;
      // Realistic small flecks & torn clumps (0.014-0.040 m radius, ZERO oversized hovering balls!)
      const double uSc = std::pow(rand01(rng_), 1.5);
      const double baseSc = (ev.surface == OffroadSurface::DeepSnow ? 0.018 : 0.013) + uSc * 0.025;
      slot->sx = baseSc * (0.85 + rand01(rng_) * 0.50);
      slot->sy = baseSc * (0.55 + rand01(rng_) * 0.40);
      slot->sz = baseSc * (0.75 + rand01(rng_) * 0.45);
      slot->age = 0.0;
      slot->life = 0.55 + rand01(rng_) * 0.42;
      slot->splatted = false;
      if (ev.surface == OffroadSurface::DeepSnow) {
        const double sh = 0.88 + rand01(rng_) * 0.12;
        slot->tint.setRGB(sh * 0.94, sh * 0.97, sh);
      } else if (ev.surface == OffroadSurface::DeepSwamp) {
        const double sh = 0.55 + rand01(rng_) * 0.40;
        slot->tint.setRGB(0.22 * sh, 0.16 * sh, 0.09 * sh);
      } else {
        const double sh = 0.62 + rand01(rng_) * 0.42;
        slot->tint.setRGB(0.30 * sh, 0.20 * sh, 0.12 * sh);
      }
    }
  }

  const double h = std::clamp(dt, 0.0, 0.08);
  int n = 0;
  for (int i = 0; i < clodLive_; i++) {
    ClodSlot& c = clodPool_[static_cast<size_t>(i)];
    c.age += h;
    if (c.age >= c.life) continue;
    if (!c.splatted) {
      const double drag = std::exp(-h * 0.65);
      c.vx *= drag;
      c.vz *= drag;
      c.vy = c.vy * drag - 9.81 * h;
      c.x += c.vx * h;
      c.y += c.vy * h;
      c.z += c.vz * h;
      c.rx += c.vrx * h;
      c.ry += c.vry * h;
      c.rz += c.vrz * h;

      // Ground impact absorption: brief subtle splat that merges quickly back into the wet mud
      const double gy = terrain.voxelSurfaceY(c.x, c.z);
      if (c.y <= gy + c.sy * 0.30 && c.vy < 0.0) {
        c.splatted = true;
        c.y = gy + 0.006;
        c.vx = c.vy = c.vz = 0.0;
        c.vrx = c.vry = c.vrz = 0.0;
        c.rx = 0.0;
        c.rz = 0.0;
        c.sx *= 1.15;
        c.sz *= 1.15;
        c.sy *= 0.24;
        c.life = std::min(c.life, c.age + 0.18);
      }
    }
    if (n != i) std::swap(clodPool_[static_cast<size_t>(i)], clodPool_[static_cast<size_t>(n)]);
    n++;
  }
  clodLive_ = n;
  if (clodNext_ >= n) clodNext_ = 0;

  Matrix4 m;
  Quaternion q;
  for (int i = 0; i < n; i++) {
    const ClodSlot& c = clodPool_[static_cast<size_t>(i)];
    const double fade = (c.life - c.age < 0.18) ? std::max(0.05, (c.life - c.age) / 0.18) : 1.0;
    q.setFromEuler(Euler(c.rx, c.ry, c.rz, Euler::YXZ));
    m.compose(Vector3(c.x, c.y, c.z), q, Vector3(c.sx * fade, c.sy * fade, c.sz * fade));
    clodMesh_->setMatrixAt(i, m);
    clodMesh_->setColorAt(i, c.tint);
  }
  clodMesh_->count = n;
  clodMesh_->visible = (n > 0);
  if (n > 0) {
    clodMesh_->instanceMatrix->needsUpdate();
    if (clodMesh_->instanceColor) clodMesh_->instanceColor->needsUpdate();
  }
}

// ----------------------------------------------------------------------------- Fine Spray / Snow Mist / Splash Points Pool

void OffroadRenderer::buildSprayPool() {
  sprayPool_.assign(MAX_SPRAY, SpraySlot{});
  sprayLive_ = 0;
  sprayNext_ = 0;

  sprayPos_ = attr(std::vector<float>(MAX_SPRAY * 3, 0.0f), 3);
  spraySize_ = attr(std::vector<float>(MAX_SPRAY, 0.0f), 1);
  sprayAlpha_ = attr(std::vector<float>(MAX_SPRAY, 0.0f), 1);
  sprayCol_ = attr(std::vector<float>(MAX_SPRAY * 3, 0.5f), 3);
  sprayKind_ = attr(std::vector<float>(MAX_SPRAY, 0.0f), 1);
  sprayPos_->setDynamic();
  spraySize_->setDynamic();
  sprayAlpha_->setDynamic();
  sprayCol_->setDynamic();
  sprayKind_->setDynamic();

  sprayGeo_ = make<BufferGeometry>();
  sprayGeo_->setAttribute("position", sprayPos_);
  sprayGeo_->setAttribute("aSize", spraySize_);
  sprayGeo_->setAttribute("aAlpha", sprayAlpha_);
  sprayGeo_->setAttribute("aColor", sprayCol_);
  sprayGeo_->setAttribute("aKind", sprayKind_);
  sprayGeo_->setDrawRange(0, 0);

  sprayViewH_ = uniform(720.0);
  const char* const VS = R"GLSL(
attribute float aSize;
attribute float aAlpha;
attribute vec3 aColor;
attribute float aKind;
uniform float uViewH;
varying float vAlpha;
varying vec3 vColor;
varying float vKind;
#include <fog_pars_vertex>
void main() {
  vec4 mvPosition = modelViewMatrix * vec4(position, 1.0);
  gl_Position = projectionMatrix * mvPosition;
  gl_PointSize = clamp(aSize * projectionMatrix[1][1] * 0.5 * uViewH / max(-mvPosition.z, 0.15), 0.0, 96.0);
  vAlpha = aAlpha;
  vColor = aColor;
  vKind = aKind;
  #include <fog_vertex>
}
)GLSL";

  const char* const FS = R"GLSL(
varying float vAlpha;
varying vec3 vColor;
varying float vKind;
#include <fog_pars_fragment>
void main() {
  vec2 d = gl_PointCoord * 2.0 - 1.0;
  float r = length(d);
  if (r > 1.0 || vAlpha <= 0.005) discard;
  float mask = 0.0;
  if (vKind < 0.5) {
    float ang = atan(d.y, d.x);
    float edge = 0.78 + 0.16 * sin(ang * 3.0 + 1.2) + 0.08 * cos(ang * 5.0 - 0.7);
    mask = 1.0 - smoothstep(edge * 0.55, edge, r);
  } else if (vKind < 1.5) {
    mask = pow(max(0.0, 1.0 - r * r), 1.85);
  } else {
    float ring = exp(-pow((r - 0.55) * 4.5, 2.0)) * 0.45;
    mask = clamp(pow(max(0.0, 1.0 - r), 1.4) + ring, 0.0, 1.0);
  }
  float a = vAlpha * mask;
  if (a < 0.01) discard;
  gl_FragColor = vec4(vColor, a);
  #include <tonemapping_fragment>
  #include <colorspace_fragment>
  #include <fog_fragment>
}
)GLSL";

  MaterialPtr mat = shaderMaterial(VS, FS, {{"uViewH", sprayViewH_}}, {.transparent = true, .depthWrite = false, .fog = true});
  sprayPoints_ = make<Points>(sprayGeo_, mat);
  sprayPoints_->name = "offroad:sprayPoints";
  sprayPoints_->frustumCulled = false;
  sprayPoints_->renderOrder = 3;
  sprayPoints_->visible = false;
  UniformPtr vh = sprayViewH_;
  sprayPoints_->onBeforeRender = [vh](Renderer& renderer, Scene&, Camera&) {
    vh->value = static_cast<double>(renderer.bufferHeight());
  };
  root->add(sprayPoints_);
}

void OffroadRenderer::updateSprayPool(const std::vector<OffroadSprayEvent>& events, double dt) {
  if (!sprayGeo_ || !sprayPoints_) return;
  for (const OffroadSprayEvent& ev : events) {
    // Emit fine wet mud spray droplets / mist alongside 3D angular flecks along the tangential spin arc!
    const int subCount = (ev.isClod && ev.surface != OffroadSurface::DeepSnow) ? 3 : 2;
    for (int sub = 0; sub < subCount; sub++) {
      SpraySlot* slot = nullptr;
      if (sprayLive_ < MAX_SPRAY) slot = &sprayPool_[static_cast<size_t>(sprayLive_++)];
      else {
        slot = &sprayPool_[static_cast<size_t>(sprayNext_)];
        sprayNext_ = (sprayNext_ + 1) % MAX_SPRAY;
      }
      slot->x = ev.x + (rand01(rng_) - 0.5) * 0.16;
      slot->y = ev.y + (rand01(rng_) - 0.2) * 0.12;
      slot->z = ev.z + (rand01(rng_) - 0.5) * 0.16;
      slot->vx = ev.vx * (0.65 + rand01(rng_) * 0.45) + (rand01(rng_) - 0.5) * 1.1;
      slot->vy = ev.vy * (0.65 + rand01(rng_) * 0.45) + rand01(rng_) * 0.7;
      slot->vz = ev.vz * (0.65 + rand01(rng_) * 0.45) + (rand01(rng_) - 0.5) * 1.1;
      slot->age = 0.0;
      if (ev.surface == OffroadSurface::DeepSnow) {
        slot->life = 0.60 + rand01(rng_) * 0.50;
        slot->size0 = 0.24;
        slot->size1 = 0.88;
        slot->r = 0.90f;
        slot->g = 0.94f;
        slot->b = 0.98f;
        slot->kind = 1.0f;
      } else if (ev.surface == OffroadSurface::RiverBed) {
        slot->life = 0.55 + rand01(rng_) * 0.45;
        slot->size0 = 0.26;
        slot->size1 = 0.86;
        slot->r = 0.78f;
        slot->g = 0.89f;
        slot->b = 0.96f;
        slot->kind = 2.0f;
      } else {
        // Fine dark wet mud spray mist & micro-droplets arcing from rear of spinning tires
        slot->life = 0.32 + rand01(rng_) * 0.30;
        slot->size0 = 0.06 + rand01(rng_) * 0.06;
        slot->size1 = 0.18 + rand01(rng_) * 0.14;
        const float tone = static_cast<float>(0.72 + rand01(rng_) * 0.38);
        slot->r = 0.11f * tone;
        slot->g = 0.074f * tone;
        slot->b = 0.042f * tone;
        slot->kind = 0.0f;
      }
    }
  }

  const double h = std::clamp(dt, 0.0, 0.1);
  int n = 0;
  for (int i = 0; i < sprayLive_; i++) {
    SpraySlot& p = sprayPool_[static_cast<size_t>(i)];
    p.age += h;
    if (p.age >= p.life) continue;
    const double drag = std::exp(-h * (p.kind > 0.5f ? 1.8 : 0.9));
    p.vx *= drag;
    p.vz *= drag;
    p.vy = p.vy * drag - (p.kind > 0.5f ? 6.2 : 9.81) * h;
    p.x += p.vx * h;
    p.y += p.vy * h;
    p.z += p.vz * h;
    if (n != i) std::swap(sprayPool_[static_cast<size_t>(i)], sprayPool_[static_cast<size_t>(n)]);
    n++;
  }
  sprayLive_ = n;
  if (sprayNext_ >= n) sprayNext_ = 0;

  for (int i = 0; i < n; i++) {
    const SpraySlot& p = sprayPool_[static_cast<size_t>(i)];
    const double t = p.age / std::max(0.05, p.life);
    const size_t ui = static_cast<size_t>(i);
    sprayPos_->f32[ui * 3 + 0] = static_cast<float>(p.x);
    sprayPos_->f32[ui * 3 + 1] = static_cast<float>(p.y);
    sprayPos_->f32[ui * 3 + 2] = static_cast<float>(p.z);
    spraySize_->f32[ui] = static_cast<float>(p.size0 + (p.size1 - p.size0) * t);
    const double baseA = (p.kind < 0.5f) ? 0.85 : 0.62;
    sprayAlpha_->f32[ui] = static_cast<float>(baseA * std::min(1.0, t * 7.0) * (1.0 - t));
    sprayCol_->f32[ui * 3 + 0] = p.r;
    sprayCol_->f32[ui * 3 + 1] = p.g;
    sprayCol_->f32[ui * 3 + 2] = p.b;
    sprayKind_->f32[ui] = p.kind;
  }
  sprayGeo_->setDrawRange(0, n);
  for (const AttrPtr& a : {sprayPos_, spraySize_, sprayAlpha_, sprayCol_, sprayKind_}) a->needsUpdate();
  sprayPoints_->visible = n > 0;
}

// ----------------------------------------------------------------------------- Coarse Terrain Sync & Frame Update

void OffroadRenderer::syncTerrainMesh(OffroadTerrain& t, bool full) {
  if (!terrainGeo_) return;
  AttrPtr p = terrainGeo_->getAttribute("position");
  AttrPtr c = terrainGeo_->getAttribute("color");
  AttrPtr n = terrainGeo_->getAttribute("normal");
  AttrPtr s = terrainGeo_->getAttribute("aSplat");
  if (!p || !c || !n || !s) return;

  const int N = OffroadTerrain::GRID_N;
  const int x0 = full ? 0 : std::max(0, t.dirtyX0);
  const int z0 = full ? 0 : std::max(0, t.dirtyZ0);
  const int x1 = full ? N - 1 : std::min(N - 1, t.dirtyX1);
  const int z1 = full ? N - 1 : std::min(N - 1, t.dirtyZ1);

  for (int gz = z0; gz <= z1; gz++) {
    const double wz = t.worldZ(gz);
    for (int gx = x0; gx <= x1; gx++) {
      const size_t idx = static_cast<size_t>(gz) * N + static_cast<size_t>(gx);
      const double wx = t.worldX(gx);
      const double wy = t.cellSurfaceY(gx, gz);
      p->setXYZ(idx, wx, wy, wz);

      const double hL = t.cellSurfaceY(gx - 1, gz);
      const double hR = t.cellSurfaceY(gx + 1, gz);
      const double hD = t.cellSurfaceY(gx, gz - 1);
      const double hU = t.cellSurfaceY(gx, gz + 1);
      const double dx = (hR - hL) / (2.0 * OffroadTerrain::CELL_M);
      const double dz = (hU - hD) / (2.0 * OffroadTerrain::CELL_M);
      const double inv = 1.0 / std::sqrt(dx * dx + 1.0 + dz * dz);
      n->setXYZ(idx, -dx * inv, inv, -dz * inv);

      float r = 0.4f, g = 0.35f, b = 0.25f;
      float wet = 0.0f, snow = 0.0f, mud = 0.0f, ice = 0.0f;
      surfaceBiomeAndSplat(t, t.cellAt(gx, gz), wx, wz, 1.0 - inv, r, g, b, wet, snow, mud, ice);
      c->setXYZ(idx, r, g, b);
      s->setXYZW(idx, wet, snow, mud, ice);
    }
  }
  p->needsUpdate();
  c->needsUpdate();
  n->needsUpdate();
  s->needsUpdate();
  if (full) terrainGeo_->computeBoundingSphere();
  t.meshDirty = false;
}

void OffroadRenderer::update(OffroadSession& session, const Vehicle& v, const std::vector<OffroadSprayEvent>& spray, double dt, double now) {
  if (!session.active) return;
  if (session.terrain.meshDirty) syncTerrainMesh(session.terrain, false);

  // Near-field 15 cm vertex-displaced clipmap & reflective rut puddle layer follow the vehicle
  syncClipmap(session.terrain, v.pos[0], v.pos[2], false);
  if (uPuddleTime_) uPuddleTime_->value = now;

  // Dynamic 3D extruded Voronoi fractured ice slabs
  syncFracturedIce(session.terrain);

  // River current and ripple animation + gentle bobbing of ambient ice floes
  if (uWaterTime_) uWaterTime_->value = now;
  if (iceFloesMesh_ && !iceFloeBase_.empty()) {
    Matrix4 m;
    for (size_t i = 0; i < iceFloeBase_.size(); i++) {
      m = iceFloeBase_[i];
      m.elements[13] += std::sin(now * 1.45 + iceFloePhase_[i]) * 0.025;
      iceFloesMesh_->setMatrixAt(static_cast<int>(i), m);
    }
    iceFloesMesh_->instanceMatrix->needsUpdate();
  }

  // Route checkpoint rings
  if (cpGroup_) {
    for (size_t i = 0; i < cpGroup_->children.size(); i++) {
      cpGroup_->children[i]->visible = (i >= session.nextCheckpoint);
      if (i == session.nextCheckpoint) {
        const double pulse = 1.0 + 0.08 * std::sin(now * 4.5);
        cpGroup_->children[i]->scale.set(pulse, 1.0, pulse);
      }
    }
  }

  // Winch cable from front bumper to active anchor
  if (winchCable_ && winchRing_) {
    if (session.winch.attached) {
      const double halfL = v.spec.length.value_or(4.6) * 0.48;
      const Vector3 a(v.pos[0] - std::sin(v.yaw) * halfL, v.pos[1] + 0.1, v.pos[2] - std::cos(v.yaw) * halfL);
      const Vector3 b(session.winch.anchor.x, session.winch.anchor.y + 0.85, session.winch.anchor.z);
      const double len = a.distanceTo(b);
      winchCable_->visible = len > 0.2;
      winchCable_->position.set((a.x + b.x) * 0.5, (a.y + b.y) * 0.5, (a.z + b.z) * 0.5);
      winchCable_->scale.set(1.0, 1.0, std::max(0.1, len));
      winchCable_->lookAt(b);
      winchRing_->visible = true;
      winchRing_->position.copy(b);
    } else {
      winchCable_->visible = false;
      winchRing_->visible = false;
    }
  }

  // 3D volumetric flung mud/snow clods + fine spray/splash mist
  updateClodPool(session.terrain, spray, dt);
  updateSprayPool(spray, dt);

  // Track progressive wheel & lower-body mud/snow coating for syncRig()
  const float avgWheelCoat = 0.25f * (session.wheelCoating[0] + session.wheelCoating[1] +
                                      session.wheelCoating[2] + session.wheelCoating[3]);
  lastWheelCoat_ = avgWheelCoat;
  lastBodyCoat_ = session.bodyCoating;
  lastCoatSnowy_ = (session.terrain.mapId == "frozen_river");
  updateRigCoating(lastWheelCoat_, lastBodyCoat_, lastCoatSnowy_);
}

// ----------------------------------------------------------------------------- Live Blender GLB Vehicle + Progressive Mud Coating

void OffroadRenderer::applyRigCoating(Object3D& rigRoot, float wheelCoat, float bodyCoat, bool snowy) {
  const float wc = std::clamp(wheelCoat, 0.0f, 1.0f);
  const float bc = std::clamp(bodyCoat, 0.0f, 1.0f);
  if (wc < 0.01f && bc < 0.01f) return;

  const Color mudTireCol(0x4a321c);
  const Color snowTireCol(0xd4dfe8);
  const Color mudBodyCol(0x462f1a);
  const Color snowBodyCol(0xc6d4e0);

  std::unordered_map<const Material*, MaterialPtr> clonedMap;
  rigRoot.traverse([&](Object3D& o) {
    auto* m = dynamic_cast<Mesh*>(&o);
    if (!m || !m->material) return;
    const bool tire = isCoatableTireMat(m->material->name);
    const bool body = !tire && isCoatableBodyMat(m->material->name);
    if (!tire && !body) return;

    auto it = clonedMap.find(m->material.get());
    if (it == clonedMap.end()) {
      MaterialPtr copy = m->material->clone();
      const float k = tire ? (wc * (snowy ? 0.24f : 0.62f)) : (bc * (snowy ? 0.22f : 0.48f));
      const Color& target = tire ? (snowy ? snowTireCol : mudTireCol) : (snowy ? snowBodyCol : mudBodyCol);
      copy->color.r = copy->color.r * (1.0 - k) + target.r * k;
      copy->color.g = copy->color.g * (1.0 - k) + target.g * k;
      copy->color.b = copy->color.b * (1.0 - k) + target.b * k;
      if (!snowy && copy->type == MaterialType::Phong) {
        copy->shininess = copy->shininess * (1.0 - k * 0.4) + 72.0 * (k * 0.6);
      }
      copy->needsUpdate();
      it = clonedMap.emplace(m->material.get(), std::move(copy)).first;
    }
    m->material = it->second;
  });
}

void OffroadRenderer::updateRigCoating(float wheelCoat, float bodyCoat, bool snowy) {
  if (!rigExp_ || !rigExp_->active()) return;
  if (rigExp_->buildId() != coatedBuildId_) {
    coatedBuildId_ = rigExp_->buildId();
    rigCoatedMats_.clear();
    std::unordered_map<const Material*, MaterialPtr> cloned;
    rigExp_->holder->traverse([&](Object3D& o) {
      auto* m = dynamic_cast<Mesh*>(&o);
      if (!m || !m->material) return;
      const bool tire = isCoatableTireMat(m->material->name);
      const bool body = !tire && isCoatableBodyMat(m->material->name);
      if (!tire && !body) return;
      auto it = cloned.find(m->material.get());
      if (it == cloned.end()) {
        MaterialPtr copy = m->material->clone();
        rigCoatedMats_.push_back(CoatedMat{copy, copy->color, copy->shininess, tire});
        it = cloned.emplace(m->material.get(), std::move(copy)).first;
      }
      m->material = it->second;
    });
  }

  const float wc = std::clamp(wheelCoat, 0.0f, 1.0f);
  const float bc = std::clamp(bodyCoat, 0.0f, 1.0f);
  const Color mudTireCol(0x4a321c);
  const Color snowTireCol(0xd4dfe8);
  const Color mudBodyCol(0x462f1a);
  const Color snowBodyCol(0xc6d4e0);

  for (CoatedMat& cm : rigCoatedMats_) {
    const float k = cm.isTire ? (wc * (snowy ? 0.24f : 0.62f)) : (bc * (snowy ? 0.22f : 0.48f));
    const Color& target = cm.isTire ? (snowy ? snowTireCol : mudTireCol) : (snowy ? snowBodyCol : mudBodyCol);
    cm.mat->color.r = cm.baseColor.r * (1.0 - k) + target.r * k;
    cm.mat->color.g = cm.baseColor.g * (1.0 - k) + target.g * k;
    cm.mat->color.b = cm.baseColor.b * (1.0 - k) + target.b * k;
    if (!snowy && cm.mat->type == MaterialType::Phong) {
      cm.mat->shininess = cm.baseShininess * (1.0 - k * 0.4) + 72.0 * (k * 0.6);
    }
  }
}

std::shared_ptr<Group> OffroadRenderer::attachRig(const OffroadRigDef& rig, bool allowGlb) {
  detachRig();
  rigId_ = rig.id;
  rigLastAllowGlb_ = allowGlb;
  rigGroup_ = make<Group>();
  rigGroup_->name = "offroad:rigRoot:" + rig.id;

  rigFallback_ = buildRigVisual(rig, true);
  rigGroup_->add(rigFallback_);

  rigExp_ = std::make_unique<ExpVehicleRig>();
  rigExp_->setShowSchoolBranding(false);
  rigGroup_->add(rigExp_->holder);

  if (allowGlb && expvehicle::enabled()) {
    VehicleStream::get().setPinnedAsset(rig.id);
    const bool ok = rigExp_->sync(rig.id, ModelLod::Full, rig.paintHex, nullptr);
    if (ok) {
      rigFallback_->visible = false;
      rigExp_->holder->visible = true;
    }
  }
  return rigGroup_;
}

void OffroadRenderer::syncRig(const OffroadRigDef& rig, const Vehicle& v, bool allowGlb,
                              bool braking, bool reverse, bool lowBeam, bool highBeam, bool blinkL, bool blinkR) {
  if (!rigGroup_ || !rigExp_) return;
  const bool wantGlb = allowGlb && expvehicle::enabled();
  if (wantGlb) {
    rigExp_->setShowSchoolBranding(false);
    const bool ok = rigExp_->sync(rig.id, ModelLod::Full, rig.paintHex, nullptr);
    if (rigFallback_) rigFallback_->visible = !ok;
    if (ok) {
      std::array<double, 4> wyArr{rig.spec.wheelRadius, rig.spec.wheelRadius, rig.spec.wheelRadius, rig.spec.wheelRadius};
      v.getWheelHeights(wyArr.data());
      const std::vector<double> ws = {v.wheels[0].steer, v.wheels[1].steer, v.wheels[2].steer, v.wheels[3].steer};
      const std::vector<double> wsp = {v.wheels[0].spin, v.wheels[1].spin, v.wheels[2].spin, v.wheels[3].spin};
      const std::vector<double> wy = {wyArr[0], wyArr[1], wyArr[2], wyArr[3]};
      rigExp_->setWheels(ws, wsp, wy, rig.spec.wheelRadius);
      rigExp_->setSteeringWheel(v.steerWheelAngle);
      rigExp_->setLamps(lowBeam, highBeam, braking, reverse, blinkL, blinkR);
      updateRigCoating(lastWheelCoat_, lastBodyCoat_, lastCoatSnowy_);
    }
  } else {
    if (rigExp_->active()) rigExp_->clear();
    if (rigFallback_) rigFallback_->visible = true;
  }
}

void OffroadRenderer::detachRig() {
  if (rigExp_) {
    rigExp_->clear();
    rigExp_.reset();
  }
  coatedBuildId_ = 0;
  rigCoatedMats_.clear();
  rigFallback_.reset();
  rigGroup_.reset();
  rigId_.clear();
}

ExpVehicleRig* OffroadRenderer::activeRig() const {
  return (rigExp_ && rigExp_->active()) ? rigExp_.get() : nullptr;
}

void OffroadRenderer::stashCrewRoot(const std::shared_ptr<Group>& crewRoot, const Vector3& savedEye) {
  if (!hasSavedEye_) {
    savedEye_ = savedEye;
    hasSavedEye_ = true;
  }
  if (crewRoot) {
    stashedCrew_ = crewRoot;
    stashedCrew_->visible = false;
    stashedCrew_->removeFromParent();
  }
}

void OffroadRenderer::restoreCrewRoot(const std::shared_ptr<Group>& hostRoot, Vector3& outEye) {
  if (stashedCrew_ && hostRoot) {
    hostRoot->add(stashedCrew_);
    stashedCrew_->visible = true;
  }
  stashedCrew_.reset();
  if (hasSavedEye_) {
    outEye = savedEye_;
    hasSavedEye_ = false;
  }
}

std::shared_ptr<Group> OffroadRenderer::buildRigVisual(const OffroadRigDef& rig, bool proceduralOnly) {
  auto g = make<Group>();
  g->name = "offroad:rig:" + rig.id;

  if (!proceduralOnly) {
    ModelLod gotLod = ModelLod::Far;
    std::array<double, 6> box{0, 0, 0, 0, 0, 0};
    gltf::BuiltHierarchy inst = VehicleStream::get().instantiate(
        rig.id, ModelLod::Full,
        [](const std::string& mName) {
          return VehicleStream::isVehicleRecolorMaterial(mName) || isCoatableTireMat(mName) || isCoatableBodyMat(mName);
        },
        &gotLod, &box);
    if (inst.root) {
      const double minY = box[1];
      if (std::abs(minY) > 0.004 && std::abs(minY) < 1.5) inst.root->position.y = -minY;
      for (const MaterialPtr& m : inst.materials) {
        if (m && VehicleStream::isVehicleRecolorMaterial(m->name) && rig.paintHex >= 0) {
          m->color.setHex(rig.paintHex);
        }
      }
      inst.root->traverse([](Object3D& o) {
        const std::string lo = toLowerStr(o.name);
        if (lo.find("roofsign") != std::string::npos || lo.find("roof_sign") != std::string::npos ||
            lo.find("drivingschool") != std::string::npos || lo.find("decal_drivesim") != std::string::npos) {
          o.visible = false;
        }
      });
      g->add(inst.root);
      return g;
    }
  }

  // Temporary procedural fallback while GLB streams or in primitive/low mode
  const double L = rig.spec.length.value_or(4.8);
  const double W = rig.spec.width.value_or(2.0);
  const double wr = rig.spec.wheelRadius;

  MaterialPtr paint = phong({.color = Color(rig.paintHex), .specular = Color(0x404448), .shininess = 24});
  static MaterialPtr steel = lambert({.color = Color(0x25282c)});
  static MaterialPtr tyre = lambert({.color = Color(0x181a1d)});
  static MaterialPtr rim = phong({.color = Color(0x8a929a), .specular = Color(0xffffff), .shininess = 50});
  static MaterialPtr glass = phong({.color = Color(0x486278), .transparent = true, .opacity = 0.65, .specular = Color(0xffffff), .shininess = 80});
  static MaterialPtr led = basic({.color = Color(0xfff4cc)});

  auto chassis = make<Mesh>(boxGeometry(W * 0.58, 0.24, L * 0.92), steel);
  chassis->position.set(0, wr * 1.15, 0);
  g->add(chassis);

  const double deckY = wr * 1.35;
  auto cab = make<Mesh>(boxGeometry(W * 0.92, 1.05, L * 0.38), paint);
  cab->position.set(0, deckY + 0.55, -L * 0.16);
  cab->castShadow = true;
  auto wind = make<Mesh>(boxGeometry(W * 0.82, 0.48, 0.08), glass);
  wind->position.set(0, deckY + 0.74, -L * 0.35);
  auto hood = make<Mesh>(boxGeometry(W * 0.86, 0.52, L * 0.24), paint);
  hood->position.set(0, deckY + 0.28, -L * 0.42);
  auto bed = make<Mesh>(boxGeometry(W * 0.94, 0.62, L * 0.44), rig.axles >= 3 ? steel : paint);
  bed->position.set(0, deckY + 0.35, L * 0.26);
  bed->castShadow = true;
  g->add(cab, wind, hood, bed);

  auto bumper = make<Mesh>(boxGeometry(W * 0.98, 0.28, 0.24), steel);
  bumper->position.set(0, deckY + 0.08, -L * 0.54);
  auto snorkel = make<Mesh>(cylinderGeometry(0.055, 0.055, 1.05, 8), steel);
  snorkel->position.set(W * 0.48, deckY + 0.72, -L * 0.30);
  auto rack = make<Mesh>(boxGeometry(W * 0.80, 0.09, L * 0.30), steel);
  rack->position.set(0, deckY + 1.14, -L * 0.14);
  auto lightbar = make<Mesh>(boxGeometry(W * 0.62, 0.07, 0.07), led);
  lightbar->position.set(0, deckY + 1.18, -L * 0.30);
  g->add(bumper, snorkel, rack, lightbar);

  const double halfT = rig.spec.track * 0.5;
  for (int a = 0; a < rig.axles; a++) {
    const double t = (rig.axles > 1) ? (static_cast<double>(a) / static_cast<double>(rig.axles - 1)) : 0.5;
    const double az = -L * 0.34 + t * (L * 0.68);
    for (const double sx : {-halfT, halfT}) {
      auto tw = make<Mesh>(cylinderGeometry(wr, wr, 0.34, 18)->rotateZ(PI * 0.5).shared_from_this(), tyre);
      tw->position.set(sx, wr, az);
      tw->castShadow = true;
      auto rm = make<Mesh>(cylinderGeometry(wr * 0.52, wr * 0.52, 0.35, 12)->rotateZ(PI * 0.5).shared_from_this(), rim);
      rm->position.set(sx, wr, az);
      g->add(tw, rm);
    }
  }
  return g;
}

}  // namespace fs
