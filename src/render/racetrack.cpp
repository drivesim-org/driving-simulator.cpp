// SPDX-License-Identifier: AGPL-3.0-only
#include "render/racetrack.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <unordered_map>

#include "core/geom.h"
#include "engine/geometries.h"
#include "engine/gltf.h"
#include "engine/renderer.h"
#include "patch/assets.h"
#include "platform/canvas.h"
#include "render/assetmodels.h"
#include "render/carshapes.h"
#include "render/expvehicle.h"
#include "render/vehiclestream.h"
#ifndef __EMSCRIPTEN__
#include "platform/native/canvas_native.h"
#endif

namespace fs {

namespace {

// ----------------------------------------------------------------------------- Deterministic noise and Nürburgring PBR track textures

double rand01(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return static_cast<double>(s & 0x00ffffffu) / static_cast<double>(0x01000000u);
}

inline uint32_t hashU32(uint32_t x, uint32_t y, uint32_t seed) {
  uint32_t h = (x * 374761393u + y * 668265263u) ^ (seed * 2246822519u);
  h = (h ^ (h >> 13)) * 1274126177u;
  return h ^ (h >> 16);
}

inline double hashTile(int x, int y, int period, uint32_t seed) {
  const int wx = ((x % period) + period) % period;
  const int wy = ((y % period) + period) % period;
  return static_cast<double>(hashU32(static_cast<uint32_t>(wx), static_cast<uint32_t>(wy), seed) & 0xffffffu) /
         static_cast<double>(0x01000000u);
}

double tileNoise(double u, double v, int period, uint32_t seed) {
  const double x = u * period;
  const double y = v * period;
  const int ix = static_cast<int>(std::floor(x));
  const int iy = static_cast<int>(std::floor(y));
  const double fx = x - ix;
  const double fy = y - iy;
  const double sx = fx * fx * (3.0 - 2.0 * fx);
  const double sy = fy * fy * (3.0 - 2.0 * fy);
  const double a = hashTile(ix, iy, period, seed);
  const double b = hashTile(ix + 1, iy, period, seed);
  const double c = hashTile(ix, iy + 1, period, seed);
  const double d = hashTile(ix + 1, iy + 1, period, seed);
  return (a * (1.0 - sx) + b * sx) * (1.0 - sy) + (c * (1.0 - sx) + d * sx) * sy;
}

double tileFbm(double u, double v, int basePeriod, int octaves, uint32_t seed) {
  double sum = 0.0, amp = 0.5, norm = 0.0;
  int p = basePeriod;
  for (int i = 0; i < octaves; i++) {
    sum += tileNoise(u, v, p, seed + static_cast<uint32_t>(i) * 1013u) * amp;
    norm += amp;
    amp *= 0.5;
    p *= 2;
  }
  return sum / std::max(1e-6, norm);
}

inline uint8_t toByte(double x) {
  return static_cast<uint8_t>(std::clamp(std::lround(x * 255.0), 0l, 255l));
}

TexturePtr makeRepeatTex(std::vector<uint8_t> px, int w, int h, bool srgb) {
  TexturePtr t = dataTexture(std::move(px), w, h);
  t->wrapS = Wrapping::Repeat;
  t->wrapT = Wrapping::Repeat;
  t->minFilter = Filter::LinearMipmapLinear;
  t->magFilter = Filter::Linear;
  t->anisotropy = 8;
  t->srgb = srgb;
  t->needsUpdate();
  return t;
}

// PBR triplet: albedo + tangent normal map + optional separate roughness map (real Poly Haven or fallback)
struct PbrPair {
  TexturePtr albedo;
  TexturePtr normRough;
  TexturePtr roughMap;
  bool realPolyHaven = false;
};

std::string& rtPbrDirStorage() {
  static auto* s = new std::string();
  return *s;
}

std::string rtToLower(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

#ifndef __EMSCRIPTEN__
bool rtReadLocalBytes(const std::string& path, Bytes& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open()) return false;
  const std::streamsize sz = in.tellg();
  if (sz <= 0 || sz > 64 * 1024 * 1024) return false;
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(sz));
  return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz));
}

TexturePtr rtDecodeLocalTex(const std::string& path, bool srgb, bool repeat = true, bool flipY = true) {
  Bytes bytes;
  if (!rtReadLocalBytes(path, bytes)) return nullptr;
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

std::vector<std::string> rtCandidatePbrDirs() {
  std::vector<std::string> dirs;
  if (!rtPbrDirStorage().empty()) dirs.push_back(rtPbrDirStorage());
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

TexturePtr rtFindLocalPbr(const std::string& slug, std::initializer_list<const char*> suffixes, bool srgb) {
  for (const std::string& dir : rtCandidatePbrDirs()) {
    for (const char* suf : suffixes) {
      if (TexturePtr t = rtDecodeLocalTex(dir + "/" + slug + suf, srgb)) return t;
    }
  }
  return nullptr;
}
#endif

PbrPair loadRtPolyHavenPbr(std::initializer_list<const char*> slugs, const PbrPair& fallback) {
  PbrPair out;
  const std::vector<patch::AssetMeta> mine = patch::Assets::get().mine();
  for (const char* slug : slugs) {
    const std::string from = std::string("polyhaven:") + slug;
    for (const patch::AssetMeta& m : mine) {
      if (m.kind == "texture" && m.role.empty() && m.from == from && patch::Assets::get().bytes(m.id)) {
        out.albedo = AssetModels::get().texture(m.id);
        if (!m.nor.empty()) out.normRough = AssetModels::get().map(m.nor);
        if (!m.arm.empty()) out.roughMap = AssetModels::get().map(m.arm);
        if (out.albedo) {
          out.realPolyHaven = true;
          break;
        }
      }
    }
    if (out.realPolyHaven) break;
  }
#ifndef __EMSCRIPTEN__
  if (!out.realPolyHaven) {
    for (const char* slug : slugs) {
      TexturePtr d = rtFindLocalPbr(slug, {"_diffuse_1k.jpg", "_diff_1k.jpg", "_diffuse_2k.jpg", "_diffuse_1k.png"}, true);
      if (!d) continue;
      out.albedo = std::move(d);
      out.normRough = rtFindLocalPbr(slug, {"_nor_gl_1k.jpg", "_nor_gl_2k.jpg", "_nor_gl_1k.png"}, false);
      out.roughMap = rtFindLocalPbr(slug, {"_rough_1k.jpg", "_arm_1k.jpg", "_rough_2k.jpg", "_rough_1k.png"}, false);
      out.realPolyHaven = true;
      break;
    }
  }
#endif
  if (!out.realPolyHaven) return fallback;
  if (!out.normRough) out.normRough = fallback.normRough;
  return out;
}

struct RtTreePart {
  GeometryPtr geo;
  MaterialPtr mat;
  bool isFoliage = false;
};

struct RtTreeSpecies {
  std::vector<RtTreePart> parts;
  double nativeHeight = 12.0;
  bool loaded = false;
};

#ifndef __EMSCRIPTEN__
bool rtFindTreeGlb(const std::string& id, Bytes& out) {
  const std::string from = "game_assets:" + id;
  for (const patch::AssetMeta& m : patch::Assets::get().mine()) {
    if (m.kind == "model" && m.from == from) {
      if (auto b = patch::Assets::get().bytes(m.id); b && gltf::isGlb(*b)) {
        out = *b;
        return true;
      }
    }
  }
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
    if (const char* home = std::getenv("HOME"); home && *home) {
      dirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/docs/game_assets");
    }
  }
  for (const std::string& d : dirs) {
    for (const std::string& f : {id + "_lod1.glb", id + "_lod0.glb", id + ".glb"}) {
      if (rtReadLocalBytes(d + "/" + f, out) && gltf::isGlb(out)) return true;
    }
  }
  return false;
}
#endif

const RtTreeSpecies& loadRtTreeSpecies(std::string_view idView) {
  const std::string id(idView);
  static auto* cache = new std::unordered_map<std::string, RtTreeSpecies>();
  if (auto it = cache->find(id); it != cache->end()) return it->second;
  RtTreeSpecies tpl;
  Bytes bytes;
#ifndef __EMSCRIPTEN__
  const bool found = rtFindTreeGlb(id, bytes);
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
    const double minY = model.box[1], maxY = model.box[4];
    tpl.nativeHeight = std::max(0.8, maxY - minY);
    std::vector<TexturePtr> decodedTex(model.images.size());
    for (size_t i = 0; i < model.images.size(); i++) {
      if (model.images[i].bytes.empty()) continue;
#ifndef __EMSCRIPTEN__
      Image img = canvasNative::decodeNow(model.images[i].bytes);
      if (img) {
        auto t = make<Texture>();
        t->image = img.handle;
        t->ownsImage = true;
        t->width = img.width;
        t->height = img.height;
        t->srgb = true;
        t->flipY = false;
        t->wrapS = Wrapping::Repeat;
        t->wrapT = Wrapping::Repeat;
        t->minFilter = Filter::LinearMipmapLinear;
        t->magFilter = Filter::Linear;
        t->anisotropy = 4;
        t->needsUpdate();
        decodedTex[i] = std::move(t);
      }
#else
      TexturePtr t = gltf::mapTexture(model.images[i]);
      if (t) {
        t->srgb = true;
        t->wrapS = Wrapping::Repeat;
        t->wrapT = Wrapping::Repeat;
        decodedTex[i] = std::move(t);
      }
#endif
    }
    for (const gltf::Primitive& pr : model.prims) {
      if (pr.pos.empty() || pr.index.empty()) continue;
      std::vector<float> pos = pr.pos;
      for (size_t i = 1; i < pos.size(); i += 3) pos[i] = static_cast<float>(static_cast<double>(pos[i]) - minY);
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
      const bool isFol = gm && (gm->alphaMode == "MASK" || gm->doubleSided ||
                                rtToLower(gm->name).find("needle") != std::string::npos ||
                                rtToLower(gm->name).find("foliage") != std::string::npos ||
                                rtToLower(gm->name).find("leaf") != std::string::npos);
      TexturePtr mapTex = (gm && gm->baseTex >= 0 && static_cast<size_t>(gm->baseTex) < decodedTex.size())
                              ? decodedTex[static_cast<size_t>(gm->baseTex)]
                              : nullptr;
      Color baseCol(1.0, 1.0, 1.0);
      if (gm) baseCol.setRGB(gm->base[0], gm->base[1], gm->base[2]);
      MaterialPtr mat = lambert({
          .color = baseCol,
          .map = mapTex,
          .side = isFol ? Side::Double : Side::Front,
          .alphaTest = (gm && gm->alphaMode == "MASK") ? std::clamp(gm->alphaCutoff, 0.25, 0.65) : 0.0,
      });
      if (isFol) {
        auto patch = std::make_shared<ShaderPatch>();
        patch->key = "rt-cc0-eifel-foliage";
        patch->after(ShaderPatch::Fragment, "lights_lambert_pars_fragment", R"GLSL(
void RE_Direct_RtGlbFoliage(const in IncidentLight directLight, const in vec3 geometryPosition, const in vec3 geometryNormal,
                            const in vec3 geometryViewDir, const in vec3 geometryClearcoatNormal,
                            const in LambertMaterial material, inout ReflectedLight reflectedLight) {
  float dotNL = dot(geometryNormal, directLight.direction);
  float wrapNL = saturate((dotNL + 0.36) / 1.36);
  float backLight = pow(max(dot(-geometryViewDir, directLight.direction), 0.0), 3.0);
  vec3 sss = material.diffuseColor * vec3(1.12, 1.22, 0.72);
  reflectedLight.directDiffuse += (wrapNL * BRDF_Lambert(material.diffuseColor) + backLight * 0.32 * BRDF_Lambert(sss)) * directLight.color;
}
#undef RE_Direct
#define RE_Direct RE_Direct_RtGlbFoliage
)GLSL");
        mat->patch = patch;
      }
      tpl.parts.push_back(RtTreePart{std::move(geo), std::move(mat), isFol});
    }
    tpl.loaded = !tpl.parts.empty();
  }
  return cache->emplace(id, std::move(tpl)).first->second;
}

TexturePtr normalRoughFromHeight(const std::vector<double>& hField, int S, double strength, double baseRough, double roughSpan) {
  std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 128);
  for (int y = 0; y < S; y++) {
    const int ym = (y - 1 + S) % S;
    const int yp = (y + 1) % S;
    for (int x = 0; x < S; x++) {
      const int xm = (x - 1 + S) % S;
      const int xp = (x + 1) % S;
      const size_t idx = static_cast<size_t>(y) * S + static_cast<size_t>(x);
      const double hL = hField[static_cast<size_t>(y) * S + static_cast<size_t>(xm)];
      const double hR = hField[static_cast<size_t>(y) * S + static_cast<size_t>(xp)];
      const double hD = hField[static_cast<size_t>(ym) * S + static_cast<size_t>(x)];
      const double hU = hField[static_cast<size_t>(yp) * S + static_cast<size_t>(x)];
      double nx = (hL - hR) * strength;
      double ny = (hD - hU) * strength;
      double nz = 1.0;
      const double inv = 1.0 / std::sqrt(nx * nx + ny * ny + nz * nz);
      px[idx * 4 + 0] = toByte(nx * inv * 0.5 + 0.5);
      px[idx * 4 + 1] = toByte(ny * inv * 0.5 + 0.5);
      px[idx * 4 + 2] = toByte(nz * inv * 0.5 + 0.5);
      px[idx * 4 + 3] = toByte(std::clamp(baseRough + (1.0 - hField[idx]) * roughSpan, 0.20, 0.98));
    }
  }
  return makeRepeatTex(std::move(px), S, S, false);
}

// 1. Nürburgring racing asphalt (mineral aggregate, tire tracks, micro-cracks)
const PbrPair& racingAsphaltTex() {
  static const auto* pair = new PbrPair([] {
    constexpr int S = 256;
    std::vector<double> h(static_cast<size_t>(S) * S);
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = static_cast<double>(y) / S;
      for (int x = 0; x < S; x++) {
        const double u = static_cast<double>(x) / S;
        const size_t i = static_cast<size_t>(y) * S + static_cast<size_t>(x);
        const double grit = hashTile(x, y, S, 1021u);
        const double med = tileFbm(u, v, 16, 3, 2039u);
        const double streak = tileFbm(u * 2.5, v * 0.35, 8, 3, 4051u);
        const double macro = tileFbm(u, v, 4, 2, 6073u);
        const double hv = grit * 0.36 + med * 0.42 + streak * 0.22;
        h[i] = hv;
        const double lum = 0.23 + hv * 0.14 + (macro - 0.5) * 0.05 - (streak > 0.65 ? 0.025 : 0.0);
        px[i * 4 + 0] = toByte(std::clamp(lum * 0.96, 0.12, 0.48));
        px[i * 4 + 1] = toByte(std::clamp(lum * 0.98, 0.12, 0.49));
        px[i * 4 + 2] = toByte(std::clamp(lum * 1.03, 0.13, 0.52));
        px[i * 4 + 3] = 255;
      }
    }
    return PbrPair{makeRepeatTex(std::move(px), S, S, true), normalRoughFromHeight(h, S, 2.2, 0.52, 0.34), nullptr, false};
  }());
  return *pair;
}

// 2. Caracciola-Karussell banked concrete slabs with distinct transverse and longitudinal joints!
const PbrPair& karussellConcreteTex() {
  static const auto* pair = new PbrPair([] {
    constexpr int S = 256;
    std::vector<double> h(static_cast<size_t>(S) * S);
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = static_cast<double>(y) / S;
      for (int x = 0; x < S; x++) {
        const double u = static_cast<double>(x) / S;
        const size_t i = static_cast<size_t>(y) * S + static_cast<size_t>(x);
        const double grain = tileFbm(u, v, 14, 3, 7121u);
        const double brush = tileFbm(u * 4.0, v * 0.8, 12, 2, 8231u);
        // Crisp expansion joints between concrete slabs (2 rows across and 2 slabs along the tile)
        const double jointV = std::min(std::fmod(v * 2.0, 1.0), 1.0 - std::fmod(v * 2.0, 1.0));
        const double jointU = std::min(std::fmod(u * 2.0, 1.0), 1.0 - std::fmod(u * 2.0, 1.0));
        const double seamV = std::clamp((jointV - 0.014) / 0.018, 0.0, 1.0);
        const double seamU = std::clamp((jointU - 0.010) / 0.014, 0.0, 1.0);
        const double seam = std::min(seamV, 0.25 + 0.75 * seamU);
        // Rubber tire marks along the inner Karussell trough
        const double scrub = std::exp(-std::pow((u - 0.45) * 4.2, 2.0)) * (0.14 + 0.10 * grain);
        const double hv = (grain * 0.6 + brush * 0.4) * seam;
        h[i] = hv;
        const double lum = (0.56 + (grain - 0.5) * 0.14 + (brush - 0.5) * 0.06 - scrub) * (0.34 + 0.66 * seam);
        px[i * 4 + 0] = toByte(std::clamp(lum * 1.02, 0.15, 0.82));
        px[i * 4 + 1] = toByte(std::clamp(lum * 1.00, 0.15, 0.80));
        px[i * 4 + 2] = toByte(std::clamp(lum * 0.94, 0.14, 0.76));
        px[i * 4 + 3] = 255;
      }
    }
    return PbrPair{makeRepeatTex(std::move(px), S, S, true), normalRoughFromHeight(h, S, 3.4, 0.62, 0.30), nullptr, false};
  }());
  return *pair;
}

// 3. FIA gravel trap (coarse pale pebbles with rake furrows parallel to the track)
const PbrPair& gravelTrapTex() {
  static const auto* pair = new PbrPair([] {
    constexpr int S = 256;
    std::vector<double> h(static_cast<size_t>(S) * S);
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = static_cast<double>(y) / S;
      for (int x = 0; x < S; x++) {
        const double u = static_cast<double>(x) / S;
        const size_t i = static_cast<size_t>(y) * S + static_cast<size_t>(x);
        const double peb = tileFbm(u, v, 32, 3, 5309u);
        const double fine = hashTile(x, y, S, 6311u);
        const double rake = 0.5 + 0.5 * std::sin(u * 2.0 * PI * 6.0 + peb * 1.2);
        const double hv = peb * 0.52 + fine * 0.30 + rake * 0.18;
        h[i] = hv;
        const double shade = 0.44 + hv * 0.34;
        const double warm = (fine > 0.65) ? 1.06 : 0.96;
        px[i * 4 + 0] = toByte(std::clamp(shade * 1.05 * warm, 0.25, 0.85));
        px[i * 4 + 1] = toByte(std::clamp(shade * 0.99 * warm, 0.24, 0.82));
        px[i * 4 + 2] = toByte(std::clamp(shade * 0.88, 0.20, 0.75));
        px[i * 4 + 3] = 255;
      }
    }
    return PbrPair{makeRepeatTex(std::move(px), S, S, true), normalRoughFromHeight(h, S, 3.8, 0.78, 0.20), nullptr, false};
  }());
  return *pair;
}

// 4. Weathered red-and-white racing kerbs with black tire scuffs
const TexturePtr& curbPaintTex() {
  static const auto* tex = new TexturePtr([] {
    constexpr int S = 128;
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = static_cast<double>(y) / S;
      for (int x = 0; x < S; x++) {
        const double u = static_cast<double>(x) / S;
        const size_t i = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
        const double grit = tileFbm(u, v, 12, 3, 9203u);
        const double scuff = std::clamp((tileFbm(u * 1.6, v * 3.0, 6, 3, 4447u) - 0.58) * 2.4, 0.0, 0.42);
        // Crisp sawtooth ridge across the kerb
        const double tooth = 0.88 + 0.12 * std::sin(v * 2.0 * PI * 4.0);
        const double lum = (0.84 + (grit - 0.5) * 0.20) * tooth * (1.0 - scuff * 0.65);
        px[i + 0] = toByte(std::clamp(lum, 0.30, 1.0));
        px[i + 1] = toByte(std::clamp(lum, 0.30, 1.0));
        px[i + 2] = toByte(std::clamp(lum, 0.30, 1.0));
        px[i + 3] = 255;
      }
    }
    return makeRepeatTex(std::move(px), S, S, true);
  }());
  return *tex;
}

// 5. Galvanized corrugated ARMCO steel guardrails
const TexturePtr& armcoSteelTex() {
  static const auto* tex = new TexturePtr([] {
    constexpr int S = 128;
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = static_cast<double>(y) / S;
      for (int x = 0; x < S; x++) {
        const double u = static_cast<double>(x) / S;
        const size_t i = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
        // Hot-dip galvanized spangle pattern + dark horizontal W-beam corrugations + panel splices
        const double spangle = tileFbm(u * 2.0, v * 2.0, 16, 3, 3001u);
        const double wave = 0.78 + 0.22 * std::cos(v * 2.0 * PI * 2.0);
        const double boltSeam = (std::abs(std::fmod(u, 1.0) - 0.5) < 0.018) ? 0.62 : 1.0;
        const double lum = (0.64 + (spangle - 0.5) * 0.16) * wave * boltSeam;
        px[i + 0] = toByte(std::clamp(lum * 0.96, 0.25, 0.92));
        px[i + 1] = toByte(std::clamp(lum * 0.99, 0.26, 0.94));
        px[i + 2] = toByte(std::clamp(lum * 1.03, 0.28, 0.96));
        px[i + 3] = 255;
      }
    }
    return makeRepeatTex(std::move(px), S, S, true);
  }());
  return *tex;
}

// 6. Eifel mountain meadows and conifer hillside ground cover
const PbrPair& eifelMeadowTex() {
  static const auto* pair = new PbrPair([] {
    constexpr int S = 256;
    std::vector<double> h(static_cast<size_t>(S) * S);
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = static_cast<double>(y) / S;
      for (int x = 0; x < S; x++) {
        const double u = static_cast<double>(x) / S;
        const size_t i = static_cast<size_t>(y) * S + static_cast<size_t>(x);
        const double f1 = tileFbm(u, v, 8, 4, 8011u);
        const double f2 = tileFbm(u, v, 28, 3, 2207u);
        h[i] = f1 * 0.6 + f2 * 0.4;
        const double shade = 0.76 + (h[i] - 0.5) * 0.42;
        px[i * 4 + 0] = toByte(std::clamp(shade * 0.94, 0.35, 1.0));
        px[i * 4 + 1] = toByte(std::clamp(shade * 1.02, 0.38, 1.0));
        px[i * 4 + 2] = toByte(std::clamp(shade * 0.88, 0.32, 0.98));
        px[i * 4 + 3] = 255;
      }
    }
    return PbrPair{makeRepeatTex(std::move(px), S, S, true), normalRoughFromHeight(h, S, 2.5, 0.78, 0.18), nullptr, false};
  }());
  return *pair;
}

// Apply tangent-space normal map + micro-roughness to a track/terrain Phong material (supports both real Poly Haven maps and packed fallback)
MaterialPtr makeNormalMappedPhong(const PbrPair& pbr, const std::string& patchKey,
                                  const Color& specCol, double shininess, bool vertexColors = true) {
  MaterialPtr mat = phong({
      .color = Color(0xffffff),
      .map = pbr.albedo,
      .vertexColors = vertexColors,
      .specular = specCol,
      .shininess = shininess,
  });
  const bool hasSepRough = static_cast<bool>(pbr.roughMap);
  auto patch = std::make_shared<ShaderPatch>();
  patch->key = hasSepRough ? (patchKey + "-sep") : patchKey;
  patch->uniform("uRtNormRough", uniform(pbr.normRough));
  if (hasSepRough) patch->uniform("uRtRough", uniform(pbr.roughMap));
  patch->after(ShaderPatch::Fragment, "common", hasSepRough ? R"GLSL(
uniform sampler2D uRtNormRough;
uniform sampler2D uRtRough;
mat3 fsRtTangentFrame(vec3 eyePos, vec3 surfNorm, vec2 tUv) {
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
)GLSL" : R"GLSL(
uniform sampler2D uRtNormRough;
mat3 fsRtTangentFrame(vec3 eyePos, vec3 surfNorm, vec2 tUv) {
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
)GLSL");
  patch->after(ShaderPatch::Fragment, "normal_fragment_maps", R"GLSL(
{
  vec4 nr = texture2D(uRtNormRough, vMapUv);
  vec3 mapN = normalize(nr.xyz * 2.0 - 1.0);
  mat3 tbn = fsRtTangentFrame(-vViewPosition, normal, vMapUv);
  normal = normalize(tbn * mapN);
}
)GLSL");
  patch->after(ShaderPatch::Fragment, "lights_phong_fragment", hasSepRough ? R"GLSL(
{
  float rgh = texture2D(uRtRough, vMapUv).g;
  material.specularStrength *= clamp(1.35 - rgh, 0.25, 1.25);
}
)GLSL" : R"GLSL(
{
  float rgh = texture2D(uRtNormRough, vMapUv).a;
  material.specularStrength *= clamp(1.35 - rgh, 0.25, 1.25);
}
)GLSL");
  mat->patch = patch;
  return mat;
}

// ----------------------------------------------------------------------------- Eifel mountain textures and 3D trees (spruce + beech/oak)

const TexturePtr& eifelBarkTex() {
  static const auto* tex = new TexturePtr([] {
    constexpr int S = 128;
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = static_cast<double>(y) / S;
      for (int x = 0; x < S; x++) {
        const double u = static_cast<double>(x) / S;
        const double r1 = tileFbm(u * 2.5, v * 0.5, 8, 3, 1777u);
        const double k = 0.14 + r1 * 0.22;
        const size_t i = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
        px[i + 0] = toByte(k * 1.05);
        px[i + 1] = toByte(k * 0.80);
        px[i + 2] = toByte(k * 0.60);
        px[i + 3] = 255;
      }
    }
    return makeRepeatTex(std::move(px), S, S, true);
  }());
  return *tex;
}

// Dilate transparent edges for clean alpha-testing without mipmap halos
void dilateRgbaEdges(std::vector<uint8_t>& px, int S, int passes) {
  std::vector<uint8_t> tmp(px.size());
  for (int pass = 0; pass < passes; pass++) {
    tmp = px;
    for (int y = 0; y < S; y++) {
      for (int x = 0; x < S; x++) {
        const size_t idx = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
        if (px[idx + 3] > 0) continue;
        int sr = 0, sg = 0, sb = 0, cnt = 0;
        for (int dy = -1; dy <= 1; dy++) {
          const int ny = y + dy;
          if (ny < 0 || ny >= S) continue;
          for (int dx = -1; dx <= 1; dx++) {
            const int nx = x + dx;
            if (nx < 0 || nx >= S) continue;
            const size_t ni = (static_cast<size_t>(ny) * S + static_cast<size_t>(nx)) * 4;
            if (px[ni + 3] > 128 || (pass > 0 && (px[ni + 0] | px[ni + 1] | px[ni + 2]) != 0)) {
              sr += px[ni + 0];
              sg += px[ni + 1];
              sb += px[ni + 2];
              cnt++;
            }
          }
        }
        if (cnt > 0) {
          tmp[idx + 0] = static_cast<uint8_t>(sr / cnt);
          tmp[idx + 1] = static_cast<uint8_t>(sg / cnt);
          tmp[idx + 2] = static_cast<uint8_t>(sb / cnt);
        }
      }
    }
    px.swap(tmp);
  }
}

// Alpha-masked Eifel spruce conifer bough
const TexturePtr& eifelSpruceBoughTex() {
  static const auto* tex = new TexturePtr([] {
    constexpr int S = 192;
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 0);
    auto plot = [&](int x, int y, double r, double g, double b, uint8_t a) {
      if (x < 0 || x >= S || y < 0 || y >= S) return;
      const size_t i = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
      if (a >= px[i + 3]) {
        px[i + 0] = toByte(std::clamp(r, 0.0, 1.0));
        px[i + 1] = toByte(std::clamp(g, 0.0, 1.0));
        px[i + 2] = toByte(std::clamp(b, 0.0, 1.0));
        px[i + 3] = a;
      }
    };
    auto drawSeg = [&](double x0, double y0, double x1, double y1, double rad, double r, double g, double b) {
      const int steps = std::max(4, static_cast<int>(std::hypot(x1 - x0, y1 - y0) * 1.6));
      const int ir = std::max(1, static_cast<int>(std::ceil(rad)));
      for (int s = 0; s <= steps; s++) {
        const double t = static_cast<double>(s) / steps;
        const double cx = x0 + (x1 - x0) * t;
        const double cy = y0 + (y1 - y0) * t;
        for (int dy = -ir; dy <= ir; dy++)
          for (int dx = -ir; dx <= ir; dx++)
            if (std::hypot(dx, dy) <= rad) plot(static_cast<int>(std::lround(cx)) + dx, static_cast<int>(std::lround(cy)) + dy, r, g, b, 255);
      }
    };
    uint32_t rng = 0xe1fe1123u;
    drawSeg(S * 0.5, S * 0.04, S * 0.5, S * 0.92, 2.5, 0.22, 0.15, 0.09);
    auto drawShoot = [&](double bx, double by, double ang, double len, double wSc, double tone) {
      const double ex = bx + std::cos(ang) * len;
      const double ey = by + std::sin(ang) * len;
      drawSeg(bx, by, ex, ey, 1.4 * wSc, 0.20, 0.14, 0.08);
      const int needles = std::max(12, static_cast<int>(len * 0.65));
      for (int k = 0; k < needles; k++) {
        const double t = static_cast<double>(k) / std::max(1, needles - 1);
        const double px0 = bx + (ex - bx) * t;
        const double py0 = by + (ey - by) * t;
        const double taper = 1.0 - t * 0.55;
        for (const double side : {-1.0, 1.0}) {
          const double na = ang + side * (0.58 + (rand01(rng) - 0.5) * 0.32);
          const double nl = (8.5 + rand01(rng) * 7.5) * wSc * taper;
          const double boost = 0.72 + 0.42 * t + rand01(rng) * 0.15;
          drawSeg(px0, py0, px0 + std::cos(na) * nl, py0 + std::sin(na) * nl, 1.2 * wSc, 0.10 * tone * boost, 0.25 * tone * boost, 0.11 * tone * boost);
        }
      }
    };
    for (int i = 0; i < 8; i++) {
      const double u = 0.10 + static_cast<double>(i) * 0.102;
      const double env = std::sin(std::clamp((1.0 - u) * 1.15, 0.1, 1.0) * (PI * 0.58));
      const double slen = S * (0.17 + 0.28 * env);
      for (const double side : {-1.0, 1.0}) {
        drawShoot(S * 0.5, S * u, (side > 0 ? 0.48 : PI - 0.48), slen, 0.78 + 0.30 * env, 0.78 + u * 0.34);
      }
    }
    drawShoot(S * 0.5, S * 0.18, PI * 0.5, S * 0.75, 1.0, 1.02);
    dilateRgbaEdges(px, S, 5);
    TexturePtr t = dataTexture(std::move(px), S, S);
    t->minFilter = Filter::LinearMipmapLinear;
    t->magFilter = Filter::Linear;
    t->anisotropy = 4;
    t->srgb = true;
    t->needsUpdate();
    return t;
  }());
  return *tex;
}

// Alpha-masked European beech/oak foliage cluster (for mixed Eifel woodland)
const TexturePtr& eifelLeafClusterTex() {
  static const auto* tex = new TexturePtr([] {
    constexpr int S = 192;
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 0);
    uint32_t rng = 0xb33c4881u;

    // 70 overlapping oval leaves radiating from a twig
    for (int i = 0; i < 72; i++) {
      const double a = rand01(rng) * 2.0 * PI;
      const double rad = std::sqrt(rand01(rng)) * (S * 0.39);
      const double cx = S * 0.5 + std::cos(a) * rad;
      const double cy = S * 0.5 + std::sin(a) * rad;
      const double la = a + (rand01(rng) - 0.5) * 0.85;
      const double rx = 10.5 + rand01(rng) * 7.5;
      const double ry = 6.0 + rand01(rng) * 4.0;
      const double ca = std::cos(la), sa = std::sin(la);
      const double light = 0.62 + 0.50 * (static_cast<double>(i) / 72.0) + (rand01(rng) - 0.5) * 0.16;
      const double lr = 0.18 * light;
      const double lg = 0.34 * light;
      const double lb = 0.12 * light;
      const int box = static_cast<int>(std::ceil(std::max(rx, ry))) + 1;
      const int ix0 = static_cast<int>(std::lround(cx));
      const int iy0 = static_cast<int>(std::lround(cy));
      for (int dy = -box; dy <= box; dy++) {
        const int py = iy0 + dy;
        if (py < 0 || py >= S) continue;
        for (int dx = -box; dx <= box; dx++) {
          const int pxX = ix0 + dx;
          if (pxX < 0 || pxX >= S) continue;
          const double lx = dx * ca + dy * sa;
          const double ly = -dx * sa + dy * ca;
          const double d2 = (lx * lx) / (rx * rx) + (ly * ly) / (ry * ry);
          if (d2 <= 1.0) {
            const double vein = 1.0 - 0.14 * std::exp(-std::abs(ly) * 1.4);
            const size_t idx = (static_cast<size_t>(py) * S + static_cast<size_t>(pxX)) * 4;
            px[idx + 0] = toByte(std::clamp(lr * vein, 0.04, 0.9));
            px[idx + 1] = toByte(std::clamp(lg * vein, 0.06, 0.95));
            px[idx + 2] = toByte(std::clamp(lb * vein, 0.03, 0.8));
            px[idx + 3] = 255;
          }
        }
      }
    }
    dilateRgbaEdges(px, S, 5);
    TexturePtr t = dataTexture(std::move(px), S, S);
    t->minFilter = Filter::LinearMipmapLinear;
    t->magFilter = Filter::Linear;
    t->anisotropy = 4;
    t->srgb = true;
    t->needsUpdate();
    return t;
  }());
  return *tex;
}

struct TreeGeoPair {
  GeometryPtr trunk;
  GeometryPtr crown;
};

// Unit-height 3D Eifel spruce (trunk + multi-tier drooping conifer boughs, 0 cones!)
const TreeGeoPair& eifelSpruceGeo() {
  static const auto* pair = new TreeGeoPair([] {
    std::vector<float> tPos, tNor, tUv;
    std::vector<uint32_t> tIdx;
    auto pushCyl = [&](double y0, double y1, double r0, double r1, int seg) {
      const uint32_t base = static_cast<uint32_t>(tPos.size() / 3);
      for (int row = 0; row <= 1; row++) {
        const double y = row == 0 ? y0 : y1;
        const double r = row == 0 ? r0 : r1;
        for (int s = 0; s <= seg; s++) {
          const double a = 2.0 * PI * s / seg;
          tPos.insert(tPos.end(), {static_cast<float>(std::cos(a) * r), static_cast<float>(y), static_cast<float>(std::sin(a) * r)});
          tNor.insert(tNor.end(), {static_cast<float>(std::cos(a)), 0.08f, static_cast<float>(std::sin(a))});
          tUv.insert(tUv.end(), {static_cast<float>(s) / seg * 2.0f, static_cast<float>(y * 4.0)});
        }
      }
      for (int s = 0; s < seg; s++) {
        const uint32_t a = base + static_cast<uint32_t>(s);
        const uint32_t b = a + static_cast<uint32_t>(seg + 1);
        tIdx.insert(tIdx.end(), {a, b, a + 1, a + 1, b, b + 1});
      }
    };
    pushCyl(-0.05, 0.35, 0.034, 0.020, 7);
    pushCyl(0.35, 0.92, 0.020, 0.005, 6);
    auto tg = make<BufferGeometry>();
    tg->setAttribute("position", attr(std::move(tPos), 3));
    tg->setAttribute("normal", attr(std::move(tNor), 3));
    tg->setAttribute("uv", attr(std::move(tUv), 2));
    tg->setIndex(tIdx);
    tg->computeBoundingSphere();

    std::vector<float> bPos, bNor, bUv, bCol;
    std::vector<uint32_t> bIdx;
    auto addBough = [&](double yRoot, double az, double len, double wid, double droop, double twist, double aoIn, double aoOut) {
      const double ca = std::cos(az), sa = std::sin(az);
      const double rx = -sa, rz = ca;
      const double ct = std::cos(twist), st = std::sin(twist);
      const uint32_t base = static_cast<uint32_t>(bPos.size() / 3);
      for (int row = 0; row < 3; row++) {
        const double v = row * 0.5;
        const double d = len * v;
        const double yCur = yRoot - droop * v * 0.85 + (row == 2 ? droop * 0.14 : 0.0);
        const double hw = wid * 0.5 * (row == 0 ? 0.55 : (row == 1 ? 1.0 : 0.70));
        const double ao = aoIn + (aoOut - aoIn) * v;
        for (int col = 0; col < 3; col++) {
          const double side = static_cast<double>(col - 1);
          const double dip = (col == 1) ? 0.02 * wid : -0.02 * wid;
          const double px = ca * d + rx * side * hw * ct;
          const double py = yCur + dip + side * hw * st;
          const double pz = sa * d + rz * side * hw * ct;
          double nx = ca * 0.55 + rx * side * 0.32, ny = 0.72, nz = sa * 0.55 + rz * side * 0.32;
          const double nl = std::sqrt(nx * nx + ny * ny + nz * nz);
          bPos.insert(bPos.end(), {static_cast<float>(px), static_cast<float>(py), static_cast<float>(pz)});
          bNor.insert(bNor.end(), {static_cast<float>(nx / nl), static_cast<float>(ny / nl), static_cast<float>(nz / nl)});
          bUv.insert(bUv.end(), {static_cast<float>(col * 0.5), static_cast<float>(v)});
          const float sh = static_cast<float>(ao);
          bCol.insert(bCol.end(), {sh, sh, sh});
        }
      }
      for (int r = 0; r < 2; r++)
        for (int c = 0; c < 2; c++) {
          const uint32_t a = base + static_cast<uint32_t>(r * 3 + c);
          bIdx.insert(bIdx.end(), {a, a + 1, a + 3, a + 1, a + 4, a + 3});
        }
    };
    uint32_t rng = 0x2026e1f1u;
    constexpr int TIERS = 8;
    for (int t = 0; t < TIERS; t++) {
      const double f = static_cast<double>(t) / (TIERS - 1);
      const double yT = 0.16 + f * 0.74;
      const double rProf = std::pow(1.0 - f * 0.83, 0.78);
      const int br = (t < 3) ? 5 : 4;
      for (int b = 0; b < br; b++) {
        const double az = t * 2.39996 + (2.0 * PI * b / br) + (rand01(rng) - 0.5) * 0.35;
        const double len = (0.28 * rProf + 0.05) * (0.85 + rand01(rng) * 0.28);
        addBough(yT, az, len, len * 0.85, (0.09 - f * 0.05), (rand01(rng) - 0.5) * 0.38, 0.45 + f * 0.22, 0.90 + f * 0.14);
      }
    }
    auto cg = make<BufferGeometry>();
    cg->setAttribute("position", attr(std::move(bPos), 3));
    cg->setAttribute("normal", attr(std::move(bNor), 3));
    cg->setAttribute("uv", attr(std::move(bUv), 2));
    cg->setAttribute("color", attr(std::move(bCol), 3));
    cg->setIndex(bIdx);
    cg->computeBoundingSphere();
    return TreeGeoPair{tg, cg};
  }());
  return *pair;
}

// 3D broadleaf tree (Eifel beech/oak): forked trunk + cloud of alpha foliage clusters
const TreeGeoPair& eifelBroadleafGeo() {
  static const auto* pair = new TreeGeoPair([] {
    std::vector<float> tPos, tNor, tUv;
    std::vector<uint32_t> tIdx;
    auto pushBranch = [&](const Vector3& p0, const Vector3& p1, double r0, double r1, int seg) {
      const Vector3 axis = p1.clone().sub(p0);
      const double len = axis.length();
      if (len < 1e-4) return;
      const Vector3 dir = axis.clone().multiplyScalar(1.0 / len);
      Vector3 ref = (std::abs(dir.y) < 0.9) ? Vector3(0, 1, 0) : Vector3(1, 0, 0);
      Vector3 u = ref.clone().cross(dir).normalize();
      Vector3 v = dir.clone().cross(u).normalize();
      const uint32_t base = static_cast<uint32_t>(tPos.size() / 3);
      for (int row = 0; row <= 1; row++) {
        const Vector3& c = (row == 0) ? p0 : p1;
        const double r = (row == 0) ? r0 : r1;
        for (int s = 0; s <= seg; s++) {
          const double a = 2.0 * PI * s / seg;
          const Vector3 n = u.clone().multiplyScalar(std::cos(a)).add(v.clone().multiplyScalar(std::sin(a)));
          const Vector3 p = c.clone().add(n.clone().multiplyScalar(r));
          tPos.insert(tPos.end(), {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)});
          tNor.insert(tNor.end(), {static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z)});
          tUv.insert(tUv.end(), {static_cast<float>(s) / seg * 2.0f, static_cast<float>(row * len * 4.0)});
        }
      }
      for (int s = 0; s < seg; s++) {
        const uint32_t a = base + static_cast<uint32_t>(s);
        const uint32_t b = a + static_cast<uint32_t>(seg + 1);
        tIdx.insert(tIdx.end(), {a, b, a + 1, a + 1, b, b + 1});
      }
    };
    pushBranch(Vector3(0, -0.05, 0), Vector3(0.01, 0.42, -0.01), 0.044, 0.026, 7);
    pushBranch(Vector3(0.01, 0.38, -0.01), Vector3(0.16, 0.68, 0.08), 0.020, 0.008, 5);
    pushBranch(Vector3(0.01, 0.40, -0.01), Vector3(-0.15, 0.70, 0.06), 0.020, 0.008, 5);
    pushBranch(Vector3(0.01, 0.41, -0.01), Vector3(0.02, 0.72, -0.16), 0.018, 0.008, 5);
    auto tg = make<BufferGeometry>();
    tg->setAttribute("position", attr(std::move(tPos), 3));
    tg->setAttribute("normal", attr(std::move(tNor), 3));
    tg->setAttribute("uv", attr(std::move(tUv), 2));
    tg->setIndex(tIdx);
    tg->computeBoundingSphere();

    // 18 crossed foliage clusters forming a volumetric spreading canopy with outward radial normals
    std::vector<float> cPos, cNor, cUv, cCol;
    std::vector<uint32_t> cIdx;
    struct Lobe {
      double x, y, z, r;
    };
    const std::array<Lobe, 10> lobes = {{
        {0.0, 0.76, 0.0, 0.28},   {0.18, 0.68, 0.09, 0.24},  {-0.18, 0.66, 0.07, 0.24},
        {0.03, 0.70, -0.19, 0.24}, {-0.04, 0.64, 0.19, 0.23}, {0.14, 0.84, -0.09, 0.21},
        {-0.14, 0.85, -0.06, 0.21}, {0.0, 0.92, 0.02, 0.19},  {0.22, 0.56, -0.08, 0.19},
        {-0.21, 0.57, -0.10, 0.19},
    }};
    uint32_t rng = 0x7b0ad1efu;
    const Vector3 crownMid(0, 0.68, 0);
    for (const Lobe& lb : lobes) {
      for (int card = 0; card < 2; card++) {
        const double yaw = card * (PI * 0.5) + rand01(rng) * 0.6;
        const double pitch = (rand01(rng) - 0.5) * 0.55;
        Quaternion q;
        q.setFromEuler(Euler(pitch, yaw, (rand01(rng) - 0.5) * 0.35, Euler::YXZ));
        const uint32_t base = static_cast<uint32_t>(cPos.size() / 3);
        const std::array<std::array<double, 4>, 4> corners = {{
            {-lb.r, -lb.r, 0.0, 0.0},
            {lb.r, -lb.r, 1.0, 0.0},
            {-lb.r, lb.r, 0.0, 1.0},
            {lb.r, lb.r, 1.0, 1.0},
        }};
        for (const auto& c : corners) {
          Vector3 p(c[0], c[1], 0.0);
          p.applyQuaternion(q);
          p.x += lb.x;
          p.y += lb.y;
          p.z += lb.z;
          Vector3 n = p.clone().sub(crownMid);
          n.y = std::max(0.15, n.y + 0.18);
          n.normalize();
          const double ao = std::clamp(0.55 + (p.y - 0.42) * 0.85, 0.45, 1.08);
          cPos.insert(cPos.end(), {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)});
          cNor.insert(cNor.end(), {static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z)});
          cUv.insert(cUv.end(), {static_cast<float>(c[2]), static_cast<float>(c[3])});
          cCol.insert(cCol.end(), {static_cast<float>(ao), static_cast<float>(ao), static_cast<float>(ao)});
        }
        cIdx.insert(cIdx.end(), {base, base + 1, base + 2, base + 1, base + 3, base + 2});
      }
    }
    auto cg = make<BufferGeometry>();
    cg->setAttribute("position", attr(std::move(cPos), 3));
    cg->setAttribute("normal", attr(std::move(cNor), 3));
    cg->setAttribute("uv", attr(std::move(cUv), 2));
    cg->setAttribute("color", attr(std::move(cCol), 3));
    cg->setIndex(cIdx);
    cg->computeBoundingSphere();
    return TreeGeoPair{tg, cg};
  }());
  return *pair;
}

MaterialPtr makeFoliageMat(const TexturePtr& map, const char* key) {
  MaterialPtr mat = lambert({.color = Color(0xffffff), .map = map, .vertexColors = true, .side = Side::Double, .alphaTest = 0.42});
  auto patch = std::make_shared<ShaderPatch>();
  patch->key = key;
  patch->before(ShaderPatch::Fragment, "opaque_fragment", R"GLSL(
outgoingLight += diffuseColor.rgb * vec3(0.10, 0.13, 0.09);
)GLSL");
  mat->patch = patch;
  return mat;
}

// ----------------------------------------------------------------------------- Architecture textures (NÜRBURGRING banner, pit boxes, grandstand, 150/100/50 m boards)

const TexturePtr& nurburgringBannerTex() {
  static const auto* tex = new TexturePtr([] {
    Canvas cv(1024, 192);
    Ctx2D g = cv.getContext2D();
    // Dark anthracite body + iconic Nürburgring red stripe
    g.fillStyle("#151920");
    g.fillRect(0, 0, 1024, 192);
    g.fillStyle("#c41e24");
    g.fillRect(0, 0, 1024, 24);
    g.fillRect(0, 168, 1024, 24);
    // Checkered finish trim on both ends of the banner
    for (int col = 0; col < 3; col++) {
      for (int row = 0; row < 4; row++) {
        g.fillStyle(((col + row) % 2 == 0) ? "#f2f2ee" : "#1c2026");
        g.fillRect(16 + col * 24, 48 + row * 24, 24, 24);
        g.fillRect(1024 - 16 - (col + 1) * 24, 48 + row * 24, 24, 24);
      }
    }
    g.font("700 84px system-ui, -apple-system, sans-serif");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle("#f6f7f9");
    g.fillText("NÜRBURGRING", 512, 98);
    g.font("600 22px system-ui, -apple-system, sans-serif");
    g.fillStyle("#e4c068");
    g.fillText("GRAND PRIX · NORDSCHLEIFE · EIFEL", 512, 148);
    TexturePtr t = canvasTexture(cv);
    t->srgb = true;
    t->anisotropy = 8;
    return t;
  }());
  return *tex;
}

const TexturePtr& pitBaySignTex(int bayNum) {
  static std::array<TexturePtr, 8> cache;
  const int idx = std::clamp(bayNum - 1, 0, 7);
  if (!cache[static_cast<size_t>(idx)]) {
    Canvas cv(256, 64);
    Ctx2D g = cv.getContext2D();
    g.fillStyle("#1a2028");
    g.fillRect(0, 0, 256, 64);
    g.fillStyle("#c41e24");
    g.fillRect(0, 0, 256, 8);
    g.fillStyle("#e4e8ec");
    g.fillRect(0, 58, 256, 6);
    g.textAlign("center");
    g.textBaseline("middle");
    g.font("700 32px system-ui, -apple-system, sans-serif");
    g.fillStyle("#f4f6fa");
    char num[16];
    std::snprintf(num, sizeof num, "BOX %02d", idx + 1);
    g.fillText(num, 128, 33);
    TexturePtr t = canvasTexture(cv);
    t->srgb = true;
    t->anisotropy = 4;
    cache[static_cast<size_t>(idx)] = t;
  }
  return cache[static_cast<size_t>(idx)];
}

const TexturePtr& brakingBoardTex(int meters) {
  auto makeBoard = [](int m) {
    Canvas cv(192, 128);
    Ctx2D g = cv.getContext2D();
    g.fillStyle("#f4f4ef");
    g.fillRect(0, 0, 192, 128);
    g.strokeStyle("#1b1f24");
    g.lineWidth(8);
    g.strokeRect(4, 4, 184, 120);
    // Diagonal black FIA stripes (3 for 150 m, 2 for 100 m, 1 for 50 m)
    const int bars = (m >= 150) ? 3 : (m >= 100 ? 2 : 1);
    g.fillStyle("#181c20");
    for (int i = 0; i < bars; i++) {
      g.fillRect(14 + i * 20, 16, 11, 96);
    }
    g.font("700 66px system-ui, -apple-system, sans-serif");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle("#15181c");
    g.fillText(std::to_string(m), 128, 68);
    TexturePtr t = canvasTexture(cv);
    t->srgb = true;
    return t;
  };
  static const auto* b150 = new TexturePtr(makeBoard(150));
  static const auto* b100 = new TexturePtr(makeBoard(100));
  static const auto* b50 = new TexturePtr(makeBoard(50));
  return (meters >= 150) ? *b150 : (meters >= 100 ? *b100 : *b50);
}

// Soft multi-lobe cloud texture for tire drift smoke (128x128 RGBA)
const TexturePtr& driftSmokeTex() {
  static const auto* tex = new TexturePtr([] {
    constexpr int S = 128;
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = (y + 0.5) / S * 2.0 - 1.0;
      for (int x = 0; x < S; x++) {
        const double u = (x + 0.5) / S * 2.0 - 1.0;
        const double r = std::hypot(u, v);
        const double n = tileFbm((u + 1.0) * 0.5, (v + 1.0) * 0.5, 4, 3, 7711u);
        const double radial = std::max(0.0, 1.0 - r * (0.95 + (0.5 - n) * 0.42));
        const double alpha = std::pow(radial, 1.75) * (0.72 + 0.35 * n);
        const double lit = 0.84 + 0.16 * (1.0 - v * 0.5) + (n - 0.5) * 0.10;
        const size_t i = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
        px[i + 0] = toByte(std::clamp(lit * 0.96, 0.5, 1.0));
        px[i + 1] = toByte(std::clamp(lit * 0.97, 0.5, 1.0));
        px[i + 2] = toByte(std::clamp(lit * 1.00, 0.5, 1.0));
        px[i + 3] = toByte(std::clamp(alpha, 0.0, 1.0));
      }
    }
    TexturePtr t = dataTexture(std::move(px), S, S);
    t->minFilter = Filter::Linear;
    t->magFilter = Filter::Linear;
    t->srgb = true;
    t->needsUpdate();
    return t;
  }());
  return *tex;
}

// Helper struct for assembling UV-mapped track ribbons with consistent +Y upward winding
struct StripBuf {
  std::vector<float> pos;
  std::vector<float> uv;
  std::vector<float> col;
  std::vector<uint32_t> idx;

  void quad(const Vector3& a, const Vector3& b, const Vector3& c, const Vector3& d,
            float u0, float v0, float u1, float v1,
            const std::array<float, 3>& ca, const std::array<float, 3>& cb,
            const std::array<float, 3>& cc, const std::array<float, 3>& cd) {
    const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
    const std::array<Vector3, 4> ps = {a, b, c, d};
    const std::array<std::array<float, 2>, 4> uvs = {{{u0, v0}, {u1, v0}, {u0, v1}, {u1, v1}}};
    const std::array<std::array<float, 3>, 4> cs = {ca, cb, cc, cd};
    for (size_t k = 0; k < 4; k++) {
      pos.insert(pos.end(), {static_cast<float>(ps[k].x), static_cast<float>(ps[k].y), static_cast<float>(ps[k].z)});
      uv.insert(uv.end(), {uvs[k][0], uvs[k][1]});
      col.insert(col.end(), {cs[k][0], cs[k][1], cs[k][2]});
    }
    // (b - a) x (c - a) = (+right) x (+forward) = +Y (strictly upward!)
    idx.insert(idx.end(), {base, base + 1, base + 2, base + 1, base + 3, base + 2});
  }

  void quadFlat(const Vector3& a, const Vector3& b, const Vector3& c, const Vector3& d,
                float u0, float v0, float u1, float v1, float r, float g, float bl) {
    const std::array<float, 3> k = {r, g, bl};
    quad(a, b, c, d, u0, v0, u1, v1, k, k, k, k);
  }

  GeometryPtr buildGeo() {
    auto g = make<BufferGeometry>();
    g->setAttribute("position", attr(std::move(pos), 3));
    g->setAttribute("uv", attr(std::move(uv), 2));
    g->setAttribute("color", attr(std::move(col), 3));
    g->setIndex(idx);
    g->computeVertexNormals();
    g->computeBoundingSphere();
    return g;
  }
};

Vector3 trackPointAt(const TrackSample& s, double lat, double yOff = 0.0) {
  const double hw = s.width * 0.5;
  const double bLat = std::clamp(lat, -hw, hw);
  const double y = s.y + std::sin(s.bankRad) * (bLat + hw * 0.45) + yOff;
  return Vector3(s.x + s.rx * lat, y, s.z + s.rz * lat);
}

}  // namespace

// ----------------------------------------------------------------------------- RaceTrackRenderer

RaceTrackRenderer::RaceTrackRenderer() { root->name = "racing:nuerburgring"; }

RaceTrackRenderer::~RaceTrackRenderer() { clear(); }

void RaceTrackRenderer::setPolyHavenDir(const std::string& dir) { rtPbrDirStorage() = dir; }

void RaceTrackRenderer::clear() {
  root->clear();
  startLightMats_.clear();
  botCars_.clear();
  smokePool_.clear();
  smokeLive_ = 0;
  smokeNext_ = 0;
  smokeGeo_.reset();
  smokePos_.reset();
  smokeSize_.reset();
  smokeAlpha_.reset();
  smokeRot_.reset();
  smokeViewH_.reset();
  smokePoints_.reset();
  smokeAccum_ = 0.0;
}

void RaceTrackRenderer::build(const RacingSession& session) {
  clear();
  if (session.track.samples.size() < 4) return;

  // 1. Separate UV-mapped PBR track layers (asphalt + rubbered racing line, Karussell concrete, gravel, 3D kerbs)
  buildTrackLayers(session.track);

  // 2. Corrugated steel ARMCO barriers + posts every 4 m + tire walls + 150/100/50 m braking boards
  buildBarriersAndMarkers(session.track);

  // 3. Continuous Eifel mountain terrain to the horizon + dense instanced forest (380+ conifer and broadleaf 3D trees)
  buildEifelTerrainAndForest(session.track);

  // 4. Architectural start complex (NÜRBURGRING truss gantry, 5 hooded light pods, grandstand, pit building, control tower)
  buildStartComplex(session.track);

  // 5. AI rivals sized to actual carModelDims(b.modelId) (ready for Blender GLBs passat3bg/golf4/bora/e39/a4)
  for (const RaceBot& b : session.bots) {
    CarExteriorOptions opts;
    opts.dims = carModelDims(b.modelId);
    opts.merged = true;
    auto car = std::make_unique<CarExterior>(b.paintHex, opts);
    car->group->name = "racebot:" + b.name;
    car->group->position.set(b.x, b.y, b.z);
    car->group->rotation.y = b.yaw;
    root->add(car->group);
    botCars_.push_back(std::move(car));
  }

  // 6. Unified pool of soft textured tire drift smoke (1 draw call)
  buildSmokePool();
}

void RaceTrackRenderer::buildTrackLayers(const NuerburgringTrack& track) {
  const auto& samples = track.samples;
  const size_t M = samples.size();

  StripBuf asphalt, karussell, gravel, curbs, lines;

  // 6-strip transverse asphalt profile to blend the rubbered-in racing line and braking zones smoothly
  constexpr int ASPH_STRIPS = 6;
  auto racingLineShade = [&](const TrackSample& st, const TrackSample& nextSt, double lat) -> std::array<float, 3> {
    const double hw = st.width * 0.5;
    // Shift the racing line toward the inside apex in corners
    const double apexLat = std::clamp(-st.curvature * 190.0, -hw * 0.58, hw * 0.58);
    const double dLine = std::abs(lat - apexLat);
    // Dark rubbered-in groove ~2.4 m wide
    const double rubber = std::exp(-std::pow(dLine / 1.45, 2.0)) * 0.24;
    // Heavier braking rubber marks ahead of sharp corners
    const double brakeZone = std::clamp((std::abs(nextSt.curvature) - std::abs(st.curvature)) * 45.0, 0.0, 1.0);
    const double wheelTrack = std::exp(-std::pow((std::abs(lat - apexLat) - 0.85) / 0.42, 2.0)) * brakeZone * 0.20;
    const float k = static_cast<float>(std::clamp(0.96 - rubber - wheelTrack, 0.52, 1.02));
    return {k, k, static_cast<float>(k * 1.01f)};
  };

  for (size_t i = 0; i < M; i++) {
    const TrackSample& s0 = samples[i];
    const TrackSample& s1 = samples[(i + 1) % M];
    const TrackSample& sAhead0 = samples[(i + 4) % M];
    const TrackSample& sAhead1 = samples[(i + 5) % M];
    const double hw0 = s0.width * 0.5;
    const double hw1 = s1.width * 0.5;
    const float v0 = static_cast<float>(s0.s / 5.5);
    const double s1Eff = (i + 1 == M) ? track.totalLength : s1.s;
    const float v1 = static_cast<float>(s1Eff / 5.5);

    // 1. Gravel traps on both sides of the track (gently sloped away from the edge)
    gravel.quadFlat(trackPointAt(s0, -hw0 - 8.2, -0.09), trackPointAt(s0, -hw0 - 1.05, -0.02),
                    trackPointAt(s1, -hw1 - 8.2, -0.09), trackPointAt(s1, -hw1 - 1.05, -0.02),
                    0.0f, v0 * 0.85f, 1.8f, v1 * 0.85f, 0.96f, 0.94f, 0.90f);
    gravel.quadFlat(trackPointAt(s0, hw0 + 1.05, -0.02), trackPointAt(s0, hw0 + 8.2, -0.09),
                    trackPointAt(s1, hw1 + 1.05, -0.02), trackPointAt(s1, hw1 + 8.2, -0.09),
                    0.0f, v0 * 0.85f, 1.8f, v1 * 0.85f, 0.96f, 0.94f, 0.90f);

    // 2. Caracciola-Karussell banked concrete slabs + main racing asphalt
    if (s0.concreteInner) {
      const float kv0 = static_cast<float>(s0.s / 5.6);
      const float kv1 = static_cast<float>(s1Eff / 5.6);
      karussell.quadFlat(trackPointAt(s0, -hw0, 0.015), trackPointAt(s0, -1.1, 0.015),
                         trackPointAt(s1, -hw1, 0.015), trackPointAt(s1, -1.1, 0.015),
                         0.0f, kv0, 1.0f, kv1, 1.0f, 0.99f, 0.97f);
      // Upper asphalt bypass around the Karussell
      asphalt.quad(trackPointAt(s0, -1.1, 0.012), trackPointAt(s0, hw0, 0.012),
                   trackPointAt(s1, -1.1, 0.012), trackPointAt(s1, hw1, 0.012),
                   0.8f, v0, 2.2f, v1,
                   racingLineShade(s0, sAhead0, -1.1), racingLineShade(s0, sAhead0, hw0),
                   racingLineShade(s1, sAhead1, -1.1), racingLineShade(s1, sAhead1, hw1));
    } else {
      for (int k = 0; k < ASPH_STRIPS; k++) {
        const double tA = static_cast<double>(k) / ASPH_STRIPS;
        const double tB = static_cast<double>(k + 1) / ASPH_STRIPS;
        const double l0a = -hw0 + tA * s0.width;
        const double l0b = -hw0 + tB * s0.width;
        const double l1a = -hw1 + tA * s1.width;
        const double l1b = -hw1 + tB * s1.width;
        asphalt.quad(trackPointAt(s0, l0a, 0.012), trackPointAt(s0, l0b, 0.012),
                     trackPointAt(s1, l1a, 0.012), trackPointAt(s1, l1b, 0.012),
                     static_cast<float>(tA * 2.4), v0, static_cast<float>(tB * 2.4), v1,
                     racingLineShade(s0, sAhead0, l0a), racingLineShade(s0, sAhead0, l0b),
                     racingLineShade(s1, sAhead1, l1a), racingLineShade(s1, sAhead1, l1b));
      }
    }

    // 3. Crisp white track-limit edge lines
    lines.quadFlat(trackPointAt(s0, -hw0 + 0.04, 0.028), trackPointAt(s0, -hw0 + 0.24, 0.028),
                   trackPointAt(s1, -hw1 + 0.04, 0.028), trackPointAt(s1, -hw1 + 0.24, 0.028),
                   0.0f, 0.0f, 1.0f, 1.0f, 0.94f, 0.94f, 0.92f);
    lines.quadFlat(trackPointAt(s0, hw0 - 0.24, 0.028), trackPointAt(s0, hw0 - 0.04, 0.028),
                   trackPointAt(s1, hw1 - 0.24, 0.028), trackPointAt(s1, hw1 - 0.04, 0.028),
                   0.0f, 0.0f, 1.0f, 1.0f, 0.94f, 0.94f, 0.92f);

    // 4. 3D beveled red-and-white kerbs at apexes and clipping zones (sloped entry + crest + outer drop)
    const bool red = (i % 2 == 0);
    const float cr = red ? 0.86f : 0.95f;
    const float cg = red ? 0.14f : 0.95f;
    const float cb = red ? 0.14f : 0.93f;
    const float cv0 = static_cast<float>(s0.s / 2.2);
    const float cv1 = static_cast<float>(s1Eff / 2.2);

    if (s0.curbLeft || s0.clipZone) {
      // Outer drop -> top crest (+8.5 cm) -> inner beveled ramp down to asphalt
      curbs.quadFlat(trackPointAt(s0, -hw0 - 1.12, -0.02), trackPointAt(s0, -hw0 - 0.95, 0.085),
                     trackPointAt(s1, -hw1 - 1.12, -0.02), trackPointAt(s1, -hw1 - 0.95, 0.085),
                     0.0f, cv0, 0.2f, cv1, cr * 0.72f, cg * 0.72f, cb * 0.72f);
      curbs.quadFlat(trackPointAt(s0, -hw0 - 0.95, 0.085), trackPointAt(s0, -hw0 - 0.24, 0.085),
                     trackPointAt(s1, -hw1 - 0.95, 0.085), trackPointAt(s1, -hw1 - 0.24, 0.085),
                     0.2f, cv0, 0.8f, cv1, cr, cg, cb);
      curbs.quadFlat(trackPointAt(s0, -hw0 - 0.24, 0.085), trackPointAt(s0, -hw0, 0.015),
                     trackPointAt(s1, -hw1 - 0.24, 0.085), trackPointAt(s1, -hw1, 0.015),
                     0.8f, cv0, 1.0f, cv1, cr * 0.88f, cg * 0.88f, cb * 0.88f);
    }
    if (s0.curbRight || s0.clipZone) {
      curbs.quadFlat(trackPointAt(s0, hw0, 0.015), trackPointAt(s0, hw0 + 0.24, 0.085),
                     trackPointAt(s1, hw1, 0.015), trackPointAt(s1, hw1 + 0.24, 0.085),
                     0.0f, cv0, 0.2f, cv1, cr * 0.88f, cg * 0.88f, cb * 0.88f);
      curbs.quadFlat(trackPointAt(s0, hw0 + 0.24, 0.085), trackPointAt(s0, hw0 + 0.95, 0.085),
                     trackPointAt(s1, hw1 + 0.24, 0.085), trackPointAt(s1, hw1 + 0.95, 0.085),
                     0.2f, cv0, 0.8f, cv1, cr, cg, cb);
      curbs.quadFlat(trackPointAt(s0, hw0 + 0.95, 0.085), trackPointAt(s0, hw0 + 1.12, -0.02),
                     trackPointAt(s1, hw1 + 0.95, 0.085), trackPointAt(s1, hw1 + 1.12, -0.02),
                     0.8f, cv0, 1.0f, cv1, cr * 0.72f, cg * 0.72f, cb * 0.72f);
    }
  }

  // White starting grid boxes (6 positions behind the start/finish line)
  for (int slot = 0; slot < 6; slot++) {
    const double sBack = track.totalLength - 18.0 - slot * 8.5;
    const TrackSample sf = track.atArc(sBack + 2.3);
    const TrackSample sb = track.atArc(sBack - 0.5);
    const double lat = (slot % 2 == 0) ? -2.6 : 2.6;
    const double bw = 1.25;
    // Front bar of the starting grid box
    lines.quadFlat(trackPointAt(sf, lat - bw, 0.030), trackPointAt(sf, lat + bw, 0.030),
                   trackPointAt(track.atArc(sBack + 2.6), lat - bw, 0.030), trackPointAt(track.atArc(sBack + 2.6), lat + bw, 0.030),
                   0, 0, 1, 1, 0.95f, 0.95f, 0.92f);
    // Short side ticks
    for (const double sd : {-1.0, 1.0}) {
      lines.quadFlat(trackPointAt(sb, lat + sd * bw - 0.08, 0.030), trackPointAt(sb, lat + sd * bw + 0.08, 0.030),
                     trackPointAt(sf, lat + sd * bw - 0.08, 0.030), trackPointAt(sf, lat + sd * bw + 0.08, 0.030),
                     0, 0, 1, 1, 0.95f, 0.95f, 0.92f);
    }
  }

  auto addLayer = [&](StripBuf& buf, const MaterialPtr& mat, const char* name, bool recvShadow = true) {
    if (buf.idx.empty()) return;
    auto m = make<Mesh>(buf.buildGeo(), mat);
    m->name = name;
    m->receiveShadow = recvShadow;
    root->add(m);
  };

  const PbrPair phAsphalt = loadRtPolyHavenPbr({"clean_asphalt", "asphalt_04"}, racingAsphaltTex());
  const PbrPair phConcrete = loadRtPolyHavenPbr({"concrete_floor_02", "concrete_pavement"}, karussellConcreteTex());
  const PbrPair phGravel = loadRtPolyHavenPbr({"gravel_road", "rocky_trail"}, gravelTrapTex());
  addLayer(asphalt, makeNormalMappedPhong(phAsphalt, "rt-asphalt-pbr", Color(0x4a505a), 32.0, true), "racing:asphalt");
  addLayer(karussell, makeNormalMappedPhong(phConcrete, "rt-karussell-pbr", Color(0x3a3e42), 20.0, true), "racing:karussellConcrete");
  addLayer(gravel, makeNormalMappedPhong(phGravel, "rt-gravel-pbr", Color(0x1c1c18), 10.0, true), "racing:gravel");
  addLayer(curbs, phong({.color = Color(0xffffff), .map = curbPaintTex(), .vertexColors = true, .specular = Color(0x303030), .shininess = 22}), "racing:curbs");
  addLayer(lines, lambert({.color = Color(0xffffff), .vertexColors = true, .polygonOffset = true, .polygonOffsetFactor = -1, .polygonOffsetUnits = -2}), "racing:lines");
}

void RaceTrackRenderer::buildBarriersAndMarkers(const NuerburgringTrack& track) {
  const auto& samples = track.samples;
  const size_t M = samples.size();

  // 1. Authentic 3D W-beam corrugated steel ARMCO guardrail along both sides of the track
  StripBuf armco;
  struct ProfilePt {
    double dOut;
    double y;
    float v;
  };
  // 5-segment W-beam wave profile (height 0.36..0.86 m)
  const std::array<ProfilePt, 6> prof = {{
      {0.08, 0.36, 0.00f},
      {0.00, 0.46, 0.22f},
      {0.09, 0.59, 0.48f},
      {0.00, 0.72, 0.76f},
      {0.08, 0.84, 0.96f},
      {0.16, 0.84, 1.00f},
  }};

  for (size_t i = 0; i < M; i++) {
    const TrackSample& s0 = samples[i];
    const TrackSample& s1 = samples[(i + 1) % M];
    const double hw0 = s0.width * 0.5;
    const double hw1 = s1.width * 0.5;
    const double s1Eff = (i + 1 == M) ? track.totalLength : s1.s;
    const float u0 = static_cast<float>(s0.s / 4.0);
    const float u1 = static_cast<float>(s1Eff / 4.0);

    // Leave a gap in the right-hand barrier across from the pit-lane exit near start/finish (s near 0)
    const bool pitOpening = (s0.s < 32.0 || s0.s > track.totalLength - 38.0);
    for (const double side : {-1.0, 1.0}) {
      if (side > 0.0 && pitOpening) continue;
      const double baseLat0 = side * (hw0 + 7.95);
      const double baseLat1 = side * (hw1 + 7.95);
      for (size_t p = 0; p + 1 < prof.size(); p++) {
        const Vector3 a = trackPointAt(s0, baseLat0 + side * prof[p].dOut, prof[p].y);
        const Vector3 b = trackPointAt(s0, baseLat0 + side * prof[p + 1].dOut, prof[p + 1].y);
        const Vector3 c = trackPointAt(s1, baseLat1 + side * prof[p].dOut, prof[p].y);
        const Vector3 d = trackPointAt(s1, baseLat1 + side * prof[p + 1].dOut, prof[p + 1].y);
        const float shade = (p == 1 || p == 3) ? 0.78f : 0.98f;
        if (side < 0.0) {
          armco.quadFlat(a, b, c, d, u0, prof[p].v, u1, prof[p + 1].v, shade, shade, shade * 1.02f);
        } else {
          armco.quadFlat(b, a, d, c, u0, prof[p + 1].v, u1, prof[p].v, shade, shade, shade * 1.02f);
        }
      }
    }
  }
  if (!armco.idx.empty()) {
    static MaterialPtr armcoMat = phong({
        .color = Color(0xd6dde4),
        .map = armcoSteelTex(),
        .vertexColors = true,
        .side = Side::Double,
        .specular = Color(0x9aa6b4),
        .shininess = 75.0,
    });
    auto armcoMesh = make<Mesh>(armco.buildGeo(), armcoMat);
    armcoMesh->name = "racing:armco";
    armcoMesh->castShadow = true;
    armcoMesh->receiveShadow = true;
    root->add(armcoMesh);
  }

  // 2. Galvanized ARMCO barrier posts every 4 m around the entire circuit (1 GPU InstancedMesh!)
  std::vector<Matrix4> postMats;
  for (double s = 0.0; s < track.totalLength; s += 4.0) {
    const TrackSample st = track.atArc(s);
    const double hw = st.width * 0.5;
    const double yaw = std::atan2(-st.tx, -st.tz);
    const bool pitOpening = (s < 32.0 || s > track.totalLength - 38.0);
    for (const double side : {-1.0, 1.0}) {
      if (side > 0.0 && pitOpening) continue;
      const Vector3 pt = trackPointAt(st, side * (hw + 8.15), 0.42);
      Matrix4 m;
      Quaternion q;
      q.setFromEuler(Euler(0.0, yaw, st.bankRad, Euler::YXZ));
      m.compose(pt, q, Vector3(1.0, 1.0, 1.0));
      postMats.push_back(m);
    }
  }
  if (!postMats.empty()) {
    static GeometryPtr postGeo = boxGeometry(0.11, 0.96, 0.14);
    static MaterialPtr postMat = phong({.color = Color(0x88929c), .specular = Color(0xc8d2dc), .shininess = 55});
    auto postInst = make<InstancedMesh>(postGeo, postMat, static_cast<int>(postMats.size()));
    postInst->name = "racing:armcoPosts";
    postInst->castShadow = true;
    for (size_t i = 0; i < postMats.size(); i++) postInst->setMatrixAt(static_cast<int>(i), postMats[i]);
    postInst->instanceMatrix->needsUpdate();
    postInst->computeBoundingSphere();
    root->add(postInst);
  }

  // 3. Red-and-white tire walls on the outer radius of key corners (2 InstancedMesh: red and white)
  std::vector<Matrix4> redTires, whiteTires;
  for (double s = 0.0; s < track.totalLength; s += 1.45) {
    const TrackSample st = track.atArc(s);
    if (std::abs(st.curvature) < 0.0052) continue;
    // Place tire stacks on the outer (impact) side of the corner
    const double outerSide = (st.curvature > 0.0) ? 1.0 : -1.0;
    const double hw = st.width * 0.5;
    const bool isRed = (static_cast<int>(s / 2.9) % 2 == 0);
    auto& target = isRed ? redTires : whiteTires;
    for (int stack = 0; stack < 3; stack++) {
      const Vector3 pt = trackPointAt(st, outerSide * (hw + 7.25), 0.16 + stack * 0.29);
      Matrix4 m;
      m.makeTranslation(pt.x, pt.y, pt.z);
      target.push_back(m);
    }
  }
  static GeometryPtr tireRingGeo = torusGeometry(0.32, 0.135, 8, 16)->rotateX(PI * 0.5).shared_from_this();
  if (!redTires.empty()) {
    static MaterialPtr redTireMat = lambert({.color = Color(0xc42222)});
    auto inst = make<InstancedMesh>(tireRingGeo, redTireMat, static_cast<int>(redTires.size()));
    inst->name = "racing:tireBarriersRed";
    inst->castShadow = true;
    for (size_t i = 0; i < redTires.size(); i++) inst->setMatrixAt(static_cast<int>(i), redTires[i]);
    inst->instanceMatrix->needsUpdate();
    inst->computeBoundingSphere();
    root->add(inst);
  }
  if (!whiteTires.empty()) {
    static MaterialPtr whiteTireMat = lambert({.color = Color(0xecece6)});
    auto inst = make<InstancedMesh>(tireRingGeo, whiteTireMat, static_cast<int>(whiteTires.size()));
    inst->name = "racing:tireBarriersWhite";
    inst->castShadow = true;
    for (size_t i = 0; i < whiteTires.size(); i++) inst->setMatrixAt(static_cast<int>(i), whiteTires[i]);
    inst->instanceMatrix->needsUpdate();
    inst->computeBoundingSphere();
    root->add(inst);
  }

  // 4. 150 m / 100 m / 50 m braking boards ahead of major braking zones (including T1 after start/finish!)
  auto boardsGroup = make<Group>();
  boardsGroup->name = "racing:brakingBoards";
  static MaterialPtr legMat = lambert({.color = Color(0xd8dde2)});
  std::vector<double> cornerStarts;
  for (size_t i = 0; i < M; i++) {
    const double cPrev = std::abs(samples[(i + M - 1) % M].curvature);
    const double cCur = std::abs(samples[i].curvature);
    if (cCur >= 0.0085 && cPrev < 0.0085) {
      if (cornerStarts.empty() || std::abs(samples[i].s - cornerStarts.back()) > 190.0) {
        cornerStarts.push_back(samples[i].s);
      }
    }
  }
  // Guarantee braking boards on the main straight toward T1 (visible from the grid!)
  if (cornerStarts.empty() || cornerStarts.front() > 260.0) {
    cornerStarts.insert(cornerStarts.begin(), 215.0);
  }
  for (const double sCorner : cornerStarts) {
    for (const int distM : {150, 100, 50}) {
      const TrackSample st = track.atArc(sCorner - static_cast<double>(distM));
      const double hw = st.width * 0.5;
      const double yaw = std::atan2(-st.tx, -st.tz);
      // Place on the left edge of the track before turn-in
      const Vector3 basePt = trackPointAt(st, -hw - 2.35, 0.0);
      auto bGrp = make<Group>();
      bGrp->position.copy(basePt);
      bGrp->rotation.y = yaw;
      auto face = make<Mesh>(planeGeometry(1.35, 0.88), lambert({.color = Color(0xffffff), .map = brakingBoardTex(distM), .side = Side::Double}));
      face->position.set(0, 1.15, 0);
      auto l1 = make<Mesh>(boxGeometry(0.06, 1.45, 0.06), legMat);
      l1->position.set(-0.48, 0.72, -0.04);
      auto l2 = make<Mesh>(boxGeometry(0.06, 1.45, 0.06), legMat);
      l2->position.set(0.48, 0.72, -0.04);
      bGrp->add(face, l1, l2);
      boardsGroup->add(bGrp);
    }
  }
  root->add(boardsGroup);
}

void RaceTrackRenderer::buildEifelTerrainAndForest(const NuerburgringTrack& track) {
  const auto& samples = track.samples;
  if (samples.empty()) return;

  // Compute circuit bounding box + 420 m of Eifel hills on every side to the horizon
  double minX = 1e9, maxX = -1e9, minZ = 1e9, maxZ = -1e9;
  for (const TrackSample& s : samples) {
    minX = std::min(minX, s.x);
    maxX = std::max(maxX, s.x);
    minZ = std::min(minZ, s.z);
    maxZ = std::max(maxZ, s.z);
  }
  const double pad = 420.0;
  const double x0 = minX - pad, x1 = maxX + pad;
  const double z0 = minZ - pad, z1 = maxZ + pad;

  // Smooth natural Eifel terrain height function seamlessly blended into the circuit surface
  auto sampleEifel = [&](double wx, double wz, double& outTrackDist, double& outTrackY) -> double {
    double bestD2 = 1e18;
    size_t bestI = 0;
    for (size_t i = 0; i < samples.size(); i += 2) {
      const double dx = wx - samples[i].x;
      const double dz = wz - samples[i].z;
      const double d2 = dx * dx + dz * dz;
      if (d2 < bestD2) {
        bestD2 = d2;
        bestI = i;
      }
    }
    // Refine against adjacent track stations
    const size_t M = samples.size();
    for (int off = -2; off <= 2; off++) {
      const size_t i = (bestI + M + static_cast<size_t>(off)) % M;
      const double dx = wx - samples[i].x;
      const double dz = wz - samples[i].z;
      const double d2 = dx * dx + dz * dz;
      if (d2 < bestD2) {
        bestD2 = d2;
        bestI = i;
      }
    }
    const TrackSample& st = samples[bestI];
    const double dx = wx - st.x, dz = wz - st.z;
    const double lat = dx * st.rx + dz * st.rz;
    const double along = dx * st.tx + dz * st.tz;
    outTrackDist = std::hypot(lat, std::max(0.0, std::abs(along) - 5.0));

    const double hw = st.width * 0.5;
    const double bLat = std::clamp(lat, -hw, hw);
    outTrackY = st.y + std::sin(st.bankRad) * (bLat + hw * 0.45);

    // Rolling forested Eifel hills and distant ridges
    const double lx = (wx - track.originX) * 0.0055;
    const double lz = (wz - track.originZ) * 0.0055;
    const double rolling = std::sin(lx * 1.7 + 0.4) * std::cos(lz * 1.4 - 0.6) * 24.0 +
                           std::sin(lx * 3.8 - lz * 2.9) * 9.5 +
                           std::cos(lx * 7.2 + lz * 6.1) * 3.2;
    const double cx = 0.5 * (minX + maxX), cz = 0.5 * (minZ + maxZ);
    const double outerDist = std::max(0.0, std::hypot(wx - cx, wz - cz) - 340.0);
    const double mountainRing = std::pow(outerDist / 260.0, 1.38) * 62.0 * (0.68 + 0.32 * std::sin(std::atan2(wz - cz, wx - cx) * 5.0 + 0.8));
    const double naturalY = track.originY + 2.0 + rolling + mountainRing;

    // Seamless blend: strictly below track and gravel (never pokes through asphalt!), smooth transition to hills
    if (outTrackDist <= hw + 9.0) {
      const double underDip = (outTrackDist < hw + 1.5) ? 0.38 : 0.14;
      return outTrackY - underDip;
    }
    const double blend = std::clamp((outTrackDist - (hw + 9.0)) / 52.0, 0.0, 1.0);
    const double smooth = blend * blend * (3.0 - 2.0 * blend);
    return (outTrackY - 0.12) * (1.0 - smooth) + naturalY * smooth;
  };

  // 1. 128x128 Eifel mountain terrain mesh
  constexpr int TN = 128;
  const size_t vc = static_cast<size_t>(TN + 1) * (TN + 1);
  std::vector<float> pos(vc * 3), uv(vc * 2), col(vc * 3);
  std::vector<uint32_t> idx;
  idx.reserve(static_cast<size_t>(TN) * TN * 6);

  for (int gz = 0; gz <= TN; gz++) {
    const double wz = z0 + (z1 - z0) * (static_cast<double>(gz) / TN);
    for (int gx = 0; gx <= TN; gx++) {
      const double wx = x0 + (x1 - x0) * (static_cast<double>(gx) / TN);
      double dTrack = 0.0, trackY = 0.0;
      const double wy = sampleEifel(wx, wz, dTrack, trackY);
      const size_t i = static_cast<size_t>(gz) * (TN + 1) + static_cast<size_t>(gx);
      pos[i * 3 + 0] = static_cast<float>(wx);
      pos[i * 3 + 1] = static_cast<float>(wy);
      pos[i * 3 + 2] = static_cast<float>(wz);
      uv[i * 2 + 0] = static_cast<float>(wx / 16.0);
      uv[i * 2 + 1] = static_cast<float>(wz / 16.0);

      // Eifel biome tint: lush green turf by the track -> deep conifer forest slope -> hazy mountain ridge
      const double elev = std::clamp((wy - track.originY) / 75.0, 0.0, 1.0);
      const double forestMix = std::clamp((dTrack - 18.0) / 48.0, 0.0, 1.0);
      const double var = 0.90 + 0.20 * std::sin(wx * 0.025) * std::cos(wz * 0.023);
      const float r = static_cast<float>((0.24 * (1.0 - forestMix) + 0.14 * forestMix + elev * 0.07) * var);
      const float g = static_cast<float>((0.37 * (1.0 - forestMix) + 0.24 * forestMix + elev * 0.04) * var);
      const float b = static_cast<float>((0.16 * (1.0 - forestMix) + 0.13 * forestMix + elev * 0.07) * var);
      col[i * 3 + 0] = r;
      col[i * 3 + 1] = g;
      col[i * 3 + 2] = b;
    }
  }
  for (int gz = 0; gz < TN; gz++) {
    for (int gx = 0; gx < TN; gx++) {
      const uint32_t a = static_cast<uint32_t>(gz * (TN + 1) + gx);
      const uint32_t b = a + 1;
      const uint32_t c = a + static_cast<uint32_t>(TN + 1);
      const uint32_t d = c + 1;
      idx.insert(idx.end(), {a, c, b, b, c, d});
    }
  }

  auto terrGeo = make<BufferGeometry>();
  terrGeo->setAttribute("position", attr(std::move(pos), 3));
  terrGeo->setAttribute("uv", attr(std::move(uv), 2));
  terrGeo->setAttribute("color", attr(std::move(col), 3));
  terrGeo->setIndex(idx);
  terrGeo->computeVertexNormals();
  terrGeo->computeBoundingSphere();

  const PbrPair phMeadow = loadRtPolyHavenPbr({"grass_ground", "forrest_ground_01", "sparse_grass"}, eifelMeadowTex());
  auto terrMesh = make<Mesh>(terrGeo, makeNormalMappedPhong(phMeadow, "rt-eifel-terrain", Color(0x181c16), 12.0, true));
  terrMesh->name = "racing:eifelTerrain";
  terrMesh->receiveShadow = true;
  root->add(terrMesh);

  // 2. Dense instanced Eifel forest (340+ spruces + 140+ broadleaf beeches/oaks = 480 trees in 4 draw calls!)
  struct ForestTree {
    double x, y, z, h, yaw;
    Color tint;
  };
  std::vector<ForestTree> spruces, broadleafs;
  uint32_t rng = 0xe1fe1f05u;

  const TrackSample sf = track.atArc(0.0);
  auto inStartComplex = [&](double wx, double wz) -> bool {
    const double dx = wx - sf.x;
    const double dz = wz - sf.z;
    const double along = dx * sf.tx + dz * sf.tz;
    const double lat = dx * sf.rx + dz * sf.rz;
    // Keep a clear footprint for the main grandstand (left) and pit complex (right)
    return (along > -48.0 && along < 52.0 && std::abs(lat) < 36.0);
  };

  // A) Dense trackside groves around the whole Nürburgring (bringing the "Green Hell" into frame!)
  for (size_t i = 0; i < samples.size(); i += 2) {
    const TrackSample& st = samples[i];
    const double hw = st.width * 0.5;
    for (const double side : {-1.0, 1.0}) {
      for (int layer = 0; layer < 2; layer++) {
        if (rand01(rng) > (layer == 0 ? 0.62 : 0.45)) continue;
        const double offset = hw + 13.5 + layer * 14.0 + rand01(rng) * 14.0;
        const double wx = st.x + st.rx * side * offset + (rand01(rng) - 0.5) * 8.0;
        const double wz = st.z + st.rz * side * offset + (rand01(rng) - 0.5) * 8.0;
        if (inStartComplex(wx, wz)) continue;
        double dTrack = 0.0, ty = 0.0;
        const double wy = sampleEifel(wx, wz, dTrack, ty);
        if (dTrack < hw + 12.0) continue;
        const double h = 9.5 + rand01(rng) * 9.5;
        const double v = 0.74 + rand01(rng) * 0.36;
        Color c;
        if (rand01(rng) < 0.70) {
          c.setRGB(v * 0.85, v * 0.98, v * 0.84);
          spruces.push_back({wx, wy - 0.25, wz, h, rand01(rng) * 2.0 * PI, c});
        } else {
          c.setRGB(v * (0.92 + rand01(rng) * 0.18), v * 1.02, v * 0.82);
          broadleafs.push_back({wx, wy - 0.20, wz, h * 0.88, rand01(rng) * 2.0 * PI, c});
        }
      }
    }
  }

  // B) Dense woodland across infield hills, behind the pit building, behind the grandstand, and on mountain slopes ("Green Hell"!)
  for (int k = 0; k < 420; k++) {
    const double wx = minX - 240.0 + rand01(rng) * (maxX - minX + 480.0);
    const double wz = minZ - 240.0 + rand01(rng) * (maxZ - minZ + 480.0);
    if (inStartComplex(wx, wz)) continue;
    double dTrack = 0.0, ty = 0.0;
    const double wy = sampleEifel(wx, wz, dTrack, ty);
    if (dTrack < 16.0) continue;
    const double h = 11.5 + rand01(rng) * 12.5;
    const double v = 0.74 + rand01(rng) * 0.36;
    Color c;
    if (rand01(rng) < 0.70) {
      c.setRGB(v * 0.84, v * 0.98, v * 0.84);
      spruces.push_back({wx, wy - 0.35, wz, h, rand01(rng) * 2.0 * PI, c});
    } else {
      c.setRGB(v * 0.96, v * 1.04, v * 0.80);
      broadleafs.push_back({wx, wy - 0.30, wz, h * 0.92, rand01(rng) * 2.0 * PI, c});
    }
  }
  // C) Targeted dense tree canopy on visible hills framing the main straight, grandstand, and control tower
  for (int k = 0; k < 150; k++) {
    const double wx = sf.x - 160.0 + rand01(rng) * 340.0;
    const double wz = sf.z - 280.0 + rand01(rng) * 340.0;
    if (inStartComplex(wx, wz)) continue;
    double dTrack = 0.0, ty = 0.0;
    const double wy = sampleEifel(wx, wz, dTrack, ty);
    if (dTrack < 18.0) continue;
    const double h = 10.5 + rand01(rng) * 11.5;
    const double v = 0.78 + rand01(rng) * 0.34;
    Color c;
    if (rand01(rng) < 0.66) {
      c.setRGB(v * 0.86, v * 1.00, v * 0.84);
      spruces.push_back({wx, wy - 0.30, wz, h, rand01(rng) * 2.0 * PI, c});
    } else {
      c.setRGB(v * 0.98, v * 1.05, v * 0.80);
      broadleafs.push_back({wx, wy - 0.25, wz, h * 0.92, rand01(rng) * 2.0 * PI, c});
    }
  }

  auto emitGlbForest = [&](const std::vector<ForestTree>& list, const RtTreeSpecies& tpl, const char* tag) -> bool {
    if (list.empty() || !tpl.loaded) return false;
    const double invH = 1.0 / std::max(0.8, tpl.nativeHeight);
    for (size_t pi = 0; pi < tpl.parts.size(); pi++) {
      const RtTreePart& part = tpl.parts[pi];
      auto inst = make<InstancedMesh>(part.geo, part.mat, static_cast<int>(list.size()));
      inst->name = std::string("racing:") + tag + "Glb_" + std::to_string(pi);
      inst->castShadow = part.isFoliage;
      inst->receiveShadow = !part.isFoliage;
      Matrix4 m;
      Quaternion q;
      for (size_t i = 0; i < list.size(); i++) {
        const ForestTree& t = list[i];
        const double sc = t.h * invH;
        q.setFromAxisAngle(Vector3(0, 1, 0), t.yaw);
        m.compose(Vector3(t.x, t.y, t.z), q, Vector3(sc, sc, sc));
        inst->setMatrixAt(static_cast<int>(i), m);
        if (part.isFoliage) inst->setColorAt(static_cast<int>(i), t.tint);
      }
      inst->instanceMatrix->needsUpdate();
      if (inst->instanceColor) inst->instanceColor->needsUpdate();
      inst->computeBoundingSphere();
      root->add(inst);
    }
    return true;
  };

  auto emitForestInst = [&](const std::vector<ForestTree>& list, const TreeGeoPair& geo, const MaterialPtr& crownMat, const char* tag) {
    if (list.empty()) return;
    static MaterialPtr barkMat = lambert({.color = Color(0xffffff), .map = eifelBarkTex()});
    auto trk = make<InstancedMesh>(geo.trunk, barkMat, static_cast<int>(list.size()));
    trk->name = std::string("racing:") + tag + "Trunks";
    auto crn = make<InstancedMesh>(geo.crown, crownMat, static_cast<int>(list.size()));
    crn->name = std::string("racing:") + tag + "Crowns";
    crn->castShadow = true;
    crn->receiveShadow = true;
    Matrix4 m;
    Quaternion q;
    for (size_t i = 0; i < list.size(); i++) {
      const ForestTree& t = list[i];
      q.setFromAxisAngle(Vector3(0, 1, 0), t.yaw);
      m.compose(Vector3(t.x, t.y, t.z), q, Vector3(t.h, t.h, t.h));
      trk->setMatrixAt(static_cast<int>(i), m);
      crn->setMatrixAt(static_cast<int>(i), m);
      crn->setColorAt(static_cast<int>(i), t.tint);
    }
    trk->instanceMatrix->needsUpdate();
    trk->computeBoundingSphere();
    crn->instanceMatrix->needsUpdate();
    if (crn->instanceColor) crn->instanceColor->needsUpdate();
    crn->computeBoundingSphere();
    root->add(trk, crn);
  };

  // Prefer real CC0 3D European forest GLBs (tree_conifer / tree_broadleaf / tree_oak); fall back only if unavailable.
  if (!emitGlbForest(spruces, loadRtTreeSpecies("tree_conifer"), "eifelSpruce")) {
    static MaterialPtr spruceMat = makeFoliageMat(eifelSpruceBoughTex(), "rt-eifel-spruce");
    emitForestInst(spruces, eifelSpruceGeo(), spruceMat, "eifelSpruce");
  }
  const RtTreeSpecies& mapleTpl = loadRtTreeSpecies("tree_broadleaf");
  const RtTreeSpecies& oakTpl = loadRtTreeSpecies("tree_oak");
  if (mapleTpl.loaded && oakTpl.loaded && broadleafs.size() >= 2) {
    std::vector<ForestTree> maples, oaks;
    maples.reserve(broadleafs.size() / 2 + 1);
    oaks.reserve(broadleafs.size() / 2 + 1);
    for (size_t i = 0; i < broadleafs.size(); i++) {
      ((i & 1u) == 0 ? maples : oaks).push_back(broadleafs[i]);
    }
    emitGlbForest(maples, mapleTpl, "eifelMaple");
    emitGlbForest(oaks, oakTpl, "eifelOak");
  } else if (!emitGlbForest(broadleafs, mapleTpl, "eifelBroadleaf")) {
    static MaterialPtr leafMat = makeFoliageMat(eifelLeafClusterTex(), "rt-eifel-broadleaf");
    emitForestInst(broadleafs, eifelBroadleafGeo(), leafMat, "eifelBroadleaf");
  }
}

void RaceTrackRenderer::buildStartComplex(const NuerburgringTrack& track) {
  const TrackSample sf = track.atArc(0.0);
  const double sfYaw = std::atan2(-sf.tx, -sf.tz);
  auto complex = make<Group>();
  complex->name = "racing:startComplex";
  complex->position.set(sf.x, sf.y, sf.z);
  complex->rotation.y = sfYaw;

  static MaterialPtr steelDark = phong({.color = Color(0x282d34), .specular = Color(0x606872), .shininess = 45});
  static MaterialPtr steelLight = phong({.color = Color(0xbcc4cc), .specular = Color(0xffffff), .shininess = 60});
  static MaterialPtr concreteMat = lambert({.color = Color(0xb6bac0)});
  static MaterialPtr concreteDark = lambert({.color = Color(0x525860)});
  static MaterialPtr redAccent = lambert({.color = Color(0xc21e24)});
  static MaterialPtr whiteMat = lambert({.color = Color(0xf4f4ef)});
  static MaterialPtr glassMat = phong({.color = Color(0x1f3c58), .transparent = true, .opacity = 0.78, .specular = Color(0xd8ecff), .shininess = 120});
  static MaterialPtr garageDark = lambert({.color = Color(0x181c22)});
  static MaterialPtr bayGlow = basic({.color = Color(0xfff6dc)});

  const double hw = sf.width * 0.5;
  const double span = sf.width + 3.2;

  // --- A. Checkered start/finish line across the track ---
  for (int row = 0; row < 2; row++) {
    for (int c = -6; c <= 5; c++) {
      auto sq = make<Mesh>(boxGeometry(0.98, 0.025, 0.72), ((c + row) % 2 == 0) ? whiteMat : steelDark);
      sq->position.set((c + 0.5) * 0.98, 0.025, (row - 0.5) * 0.72);
      complex->add(sq);
    }
  }

  // --- B. NÜRBURGRING steel truss gantry with 5 hooded F1 start light pods ---
  for (const double sx : {-span * 0.5, span * 0.5}) {
    // Concrete plinth
    auto plinth = make<Mesh>(boxGeometry(1.15, 0.75, 1.45), concreteMat);
    plinth->position.set(sx, 0.375, 0.0);
    complex->add(plinth);
    // 4 vertical space-truss columns + diagonal bracing
    for (const double dx : {-0.32, 0.32}) {
      for (const double dz : {-0.42, 0.42}) {
        auto chord = make<Mesh>(boxGeometry(0.11, 6.7, 0.11), steelLight);
        chord->position.set(sx + dx, 4.0, dz);
        chord->castShadow = true;
        complex->add(chord);
      }
    }
    for (int lvl = 0; lvl < 5; lvl++) {
      const double y0 = 1.2 + lvl * 1.15;
      auto ringX = make<Mesh>(boxGeometry(0.70, 0.08, 0.90), steelDark);
      ringX->position.set(sx, y0, 0.0);
      auto diag = make<Mesh>(boxGeometry(0.07, 1.35, 0.07), steelLight);
      diag->position.set(sx, y0 + 0.55, 0.42);
      diag->rotation.z = (lvl % 2 == 0) ? 0.48 : -0.48;
      complex->add(ringX, diag);
    }
  }
  // Upper main truss + crisp NÜRBURGRING banner on both faces
  auto topChord = make<Mesh>(boxGeometry(span + 1.2, 0.22, 1.05), steelDark);
  topChord->position.set(0, 7.25, 0);
  auto botChord = make<Mesh>(boxGeometry(span + 1.2, 0.22, 1.05), steelDark);
  botChord->position.set(0, 5.55, 0);
  auto bannerCore = make<Mesh>(boxGeometry(span + 0.4, 1.55, 0.92), steelDark);
  bannerCore->position.set(0, 6.40, 0);
  bannerCore->castShadow = true;
  MaterialPtr bannerFaceMat = lambert({.color = Color(0xffffff), .map = nurburgringBannerTex()});
  auto bannerFront = make<Mesh>(planeGeometry(span + 0.3, 1.48), bannerFaceMat);
  bannerFront->position.set(0, 6.40, 0.475);
  auto bannerBack = make<Mesh>(planeGeometry(span + 0.3, 1.48), bannerFaceMat);
  bannerBack->position.set(0, 6.40, -0.475);
  bannerBack->rotation.y = PI;
  complex->add(topChord, botChord, bannerCore, bannerFront, bannerBack);

  // 5 hooded F1/GT start light pods beneath the gantry (2 LED lenses each)
  auto lightRail = make<Mesh>(boxGeometry(5.8, 0.14, 0.18), steelDark);
  lightRail->position.set(0, 5.36, 0.48);
  complex->add(lightRail);
  startLightMats_.clear();
  for (int l = 0; l < 5; l++) {
    const double px = (l - 2) * 1.12;
    auto pod = make<Mesh>(boxGeometry(0.42, 0.78, 0.34), steelDark);
    pod->position.set(px, 4.92, 0.48);
    // Top and side glare hoods for the light pod
    auto visorTop = make<Mesh>(boxGeometry(0.46, 0.05, 0.28), steelDark);
    visorTop->position.set(px, 5.30, 0.66);
    auto visorMid = make<Mesh>(boxGeometry(0.44, 0.04, 0.22), steelDark);
    visorMid->position.set(px, 4.92, 0.64);
    complex->add(pod, visorTop, visorMid);

    std::vector<MaterialPtr> podMats;
    for (const double ly : {5.10, 4.74}) {
      MaterialPtr lMat = basic({.color = Color(0x281212)});
      auto lens = make<Mesh>(cylinderGeometry(0.125, 0.125, 0.05, 14)->rotateX(PI * 0.5).shared_from_this(), lMat);
      lens->position.set(px, ly, 0.65);
      complex->add(lens);
      podMats.push_back(lMat);
    }
    startLightMats_.push_back(std::move(podMats));
  }

  // --- C. Tiered covered main grandstand (left of start/finish) ---
  auto grand = make<Group>();
  grand->name = "racing:grandstand";
  const double gx = -hw - 12.2;
  const double gLen = 68.0;
  const double gzCenter = 8.0;
  grand->position.set(gx, 0.0, gzCenter);

  // Lower concrete concourse wall + signature red safety stripe
  auto baseWall = make<Mesh>(boxGeometry(2.2, 2.2, gLen), concreteMat);
  baseWall->position.set(4.4, 1.1, 0);
  baseWall->receiveShadow = true;
  auto frontTrim = make<Mesh>(boxGeometry(0.24, 0.42, gLen), redAccent);
  frontTrim->position.set(5.55, 2.05, 0);
  auto glassRail = make<Mesh>(boxGeometry(0.08, 0.95, gLen), glassMat);
  glassRail->position.set(5.48, 2.65, 0);
  grand->add(baseWall, frontTrim, glassRail);

  // 8 clean stepped concrete tiers + color-coded seating sectors (zero Z-fighting!)
  static MaterialPtr seatRed = lambert({.color = Color(0xb82428)});
  static MaterialPtr seatBlue = lambert({.color = Color(0x204a84)});
  static MaterialPtr seatSilver = lambert({.color = Color(0xc8cdd4)});
  static MaterialPtr seatGold = lambert({.color = Color(0xc89624)});
  const std::array<MaterialPtr, 4> secMats = {seatRed, seatBlue, seatSilver, seatGold};
  const double secLen = (gLen - 4.0) / 4.0;
  for (int tier = 0; tier < 8; tier++) {
    const double ty = 2.1 + tier * 0.72;
    const double tx = 3.9 - tier * 1.10;
    auto step = make<Mesh>(boxGeometry(1.18, 0.72, gLen - 0.6), concreteDark);
    step->position.set(tx, ty, 0);
    step->castShadow = true;
    step->receiveShadow = true;
    grand->add(step);
    // Bench seating rows across 4 color sectors separated by concrete stair aisles
    for (int sec = 0; sec < 4; sec++) {
      const double sz = -gLen * 0.5 + 2.0 + (sec + 0.5) * secLen;
      const MaterialPtr& sMat = secMats[static_cast<size_t>((sec + tier / 3) % 4)];
      auto seatBench = make<Mesh>(boxGeometry(0.46, 0.24, secLen - 1.15), sMat);
      seatBench->position.set(tx - 0.14, ty + 0.48, sz);
      auto seatBack = make<Mesh>(boxGeometry(0.10, 0.36, secLen - 1.15), sMat);
      seatBack->position.set(tx - 0.36, ty + 0.62, sz);
      grand->add(seatBench, seatBack);
    }
  }

  // Rear wall, end gables, and cantilevered roof steel columns
  auto backWall = make<Mesh>(boxGeometry(0.6, 11.2, gLen), concreteMat);
  backWall->position.set(-5.2, 5.6, 0);
  backWall->castShadow = true;
  grand->add(backWall);
  for (const double ez : {-gLen * 0.5, gLen * 0.5}) {
    auto sideWall = make<Mesh>(boxGeometry(10.6, 8.8, 0.45), concreteMat);
    sideWall->position.set(-0.2, 4.4, ez);
    grand->add(sideWall);
  }
  // 9 steel support columns and cantilevered roof trusses
  for (int p = 0; p < 9; p++) {
    const double pz = -gLen * 0.48 + p * (gLen * 0.96 / 8.0);
    auto colRear = make<Mesh>(boxGeometry(0.38, 12.2, 0.38), steelLight);
    colRear->position.set(-4.9, 6.1, pz);
    auto truss = make<Mesh>(boxGeometry(12.2, 0.42, 0.24), steelLight);
    truss->position.set(0.6, 11.4, pz);
    truss->rotation.z = 0.14;
    // Under-roof floodlights
    auto lamp = make<Mesh>(boxGeometry(0.45, 0.16, 0.95), bayGlow);
    lamp->position.set(5.4, 11.85, pz);
    grand->add(colRear, truss, lamp);
  }
  // Cantilevered roof with red fascia trim
  auto roofDeck = make<Mesh>(boxGeometry(12.6, 0.32, gLen + 1.2), whiteMat);
  roofDeck->position.set(0.7, 11.75, 0);
  roofDeck->rotation.z = 0.14;
  roofDeck->castShadow = true;
  auto roofFascia = make<Mesh>(boxGeometry(0.28, 0.72, gLen + 1.2), redAccent);
  roofFascia->position.set(6.8, 12.45, 0);
  grand->add(roofDeck, roofFascia);
  complex->add(grand);

  // --- D. Pit lane, pit wall, 2-story 8-bay pit building, and glass Race Control Tower ---
  auto pit = make<Group>();
  pit->name = "racing:pitBuilding";
  const double pitWallX = hw + 2.1;
  const double pitBldgX = hw + 15.2;
  const double pitLen = 64.0;
  pit->position.set(0.0, 0.0, 6.0);

  // Concrete pit-lane apron slab (covers gravel and grass cleanly with zero gaps!)
  auto apron = make<Mesh>(boxGeometry(16.5, 0.12, pitLen + 18.0), concreteDark);
  apron->position.set(hw + 10.2, 0.02, 0.0);
  apron->receiveShadow = true;
  // Yellow pit-lane guide stripe
  static MaterialPtr pitLineMat = lambert({.color = Color(0xe8be2e)});
  auto pitLaneLine = make<Mesh>(boxGeometry(0.18, 0.02, pitLen + 12.0), pitLineMat);
  pitLaneLine->position.set(hw + 6.4, 0.09, 0.0);
  // Concrete pit wall with red cap stripe and catch-fence posts
  auto pitWall = make<Mesh>(boxGeometry(0.55, 1.08, pitLen + 4.0), concreteMat);
  pitWall->position.set(pitWallX, 0.54, 0.0);
  pitWall->castShadow = true;
  auto pitWallCap = make<Mesh>(boxGeometry(0.60, 0.14, pitLen + 4.0), redAccent);
  pitWallCap->position.set(pitWallX, 1.12, 0.0);
  pit->add(apron, pitLaneLine, pitWall, pitWallCap);
  for (int fp = -6; fp <= 6; fp++) {
    auto post = make<Mesh>(boxGeometry(0.08, 2.8, 0.08), steelLight);
    post->position.set(pitWallX + 0.18, 2.4, fp * 5.0);
    pit->add(post);
  }

  // Main pit-building structure: ground floor with 8 recessed garage bays
  auto pitRear = make<Mesh>(boxGeometry(7.2, 8.2, pitLen), whiteMat);
  pitRear->position.set(pitBldgX + 1.8, 4.1, 0.0);
  pitRear->castShadow = true;
  pitRear->receiveShadow = true;
  // Recessed dark garage bay cavity + interior ceiling light strips
  auto baysBack = make<Mesh>(boxGeometry(0.3, 3.6, pitLen - 1.2), garageDark);
  baysBack->position.set(pitBldgX - 1.5, 1.85, 0.0);
  auto baysLight = make<Mesh>(boxGeometry(0.5, 0.10, pitLen - 2.0), bayGlow);
  baysLight->position.set(pitBldgX - 2.2, 3.55, 0.0);
  auto headerBeam = make<Mesh>(boxGeometry(0.28, 1.05, pitLen), steelDark);
  headerBeam->position.set(pitBldgX - 3.38, 4.25, 0.0);
  pit->add(pitRear, baysBack, baysLight, headerBeam);

  // 9 concrete pilasters between 8 bays + half-raised sectional doors + crisp BOX 01..08 signage
  for (int b = 0; b <= 8; b++) {
    const double bz = -pitLen * 0.5 + b * (pitLen / 8.0);
    auto pier = make<Mesh>(boxGeometry(2.6, 3.8, 0.65), concreteMat);
    pier->position.set(pitBldgX - 2.2, 1.9, bz);
    pier->castShadow = true;
    pit->add(pier);
    if (b < 8) {
      const double midZ = bz + (pitLen / 16.0);
      auto rollDoor = make<Mesh>(boxGeometry(0.18, 0.85, (pitLen / 8.0) - 0.72), steelLight);
      rollDoor->position.set(pitBldgX - 3.3, 3.32, midZ);
      auto sign = make<Mesh>(planeGeometry(4.0, 0.96), lambert({.color = Color(0xffffff), .map = pitBaySignTex(b + 1)}));
      sign->position.set(pitBldgX - 3.54, 4.25, midZ);
      sign->rotation.y = -PI * 0.5;
      pit->add(rollDoor, sign);
    }
  }
  // 2nd floor: panoramic VIP lounge glazing, balcony slab, and roof canopy
  auto balconySlab = make<Mesh>(boxGeometry(4.4, 0.42, pitLen + 0.6), concreteMat);
  balconySlab->position.set(pitBldgX - 2.4, 4.78, 0.0);
  auto glassFloor2 = make<Mesh>(boxGeometry(0.24, 2.75, pitLen - 0.8), glassMat);
  glassFloor2->position.set(pitBldgX - 2.9, 6.38, 0.0);
  auto pitRoof = make<Mesh>(boxGeometry(12.2, 0.45, pitLen + 1.6), whiteMat);
  pitRoof->position.set(pitBldgX + 0.2, 8.25, 0.0);
  pitRoof->castShadow = true;
  auto pitRoofEdge = make<Mesh>(boxGeometry(0.26, 0.48, pitLen + 1.6), redAccent);
  pitRoofEdge->position.set(pitBldgX - 5.9, 8.25, 0.0);
  pit->add(balconySlab, glassFloor2, pitRoof, pitRoofEdge);
  // Aluminum mullions for 2nd-floor panoramic windows
  for (int m = 0; m <= 12; m++) {
    const double mz = -pitLen * 0.48 + m * (pitLen * 0.96 / 12.0);
    auto mul = make<Mesh>(boxGeometry(0.16, 2.85, 0.12), steelDark);
    mul->position.set(pitBldgX - 3.02, 6.38, mz);
    pit->add(mul);
  }

  // --- E. Multi-story glass Race Control Tower ---
  auto tower = make<Group>();
  tower->name = "racing:controlTower";
  tower->position.set(pitBldgX - 3.2, 0.0, -pitLen * 0.5 - 5.2);
  auto towerCore = make<Mesh>(boxGeometry(4.8, 12.8, 5.2), concreteMat);
  towerCore->position.set(0.6, 6.4, 0.0);
  towerCore->castShadow = true;
  auto deckGlass = make<Mesh>(boxGeometry(6.2, 3.1, 6.4), glassMat);
  deckGlass->position.set(0.0, 11.2, 0.0);
  auto deckFloor = make<Mesh>(boxGeometry(6.6, 0.40, 6.8), concreteDark);
  deckFloor->position.set(0.0, 9.55, 0.0);
  auto deckRoof = make<Mesh>(boxGeometry(6.8, 0.42, 7.0), whiteMat);
  deckRoof->position.set(0.0, 12.95, 0.0);
  auto deckStripe = make<Mesh>(boxGeometry(6.85, 0.26, 7.05), redAccent);
  deckStripe->position.set(0.0, 13.0, 0.0);
  auto antenna = make<Mesh>(cylinderGeometry(0.05, 0.10, 4.8, 8), steelLight);
  antenna->position.set(0.0, 15.5, 0.0);
  tower->add(towerCore, deckGlass, deckFloor, deckRoof, deckStripe, antenna);
  pit->add(tower);

  complex->add(pit);
  root->add(complex);
}

void RaceTrackRenderer::buildSmokePool() {
  smokePool_.assign(MAX_SMOKE, SmokeSlot{});
  smokeLive_ = 0;
  smokeNext_ = 0;

  smokePos_ = attr(std::vector<float>(MAX_SMOKE * 3, 0.0f), 3);
  smokeSize_ = attr(std::vector<float>(MAX_SMOKE, 0.0f), 1);
  smokeAlpha_ = attr(std::vector<float>(MAX_SMOKE, 0.0f), 1);
  smokeRot_ = attr(std::vector<float>(MAX_SMOKE, 0.0f), 1);
  smokePos_->setDynamic();
  smokeSize_->setDynamic();
  smokeAlpha_->setDynamic();
  smokeRot_->setDynamic();

  smokeGeo_ = make<BufferGeometry>();
  smokeGeo_->setAttribute("position", smokePos_);
  smokeGeo_->setAttribute("aSize", smokeSize_);
  smokeGeo_->setAttribute("aAlpha", smokeAlpha_);
  smokeGeo_->setAttribute("aRot", smokeRot_);
  smokeGeo_->setDrawRange(0, 0);

  smokeViewH_ = uniform(720.0);
  const char* const VS = R"GLSL(
attribute float aSize;
attribute float aAlpha;
attribute float aRot;
uniform float uViewH;
varying float vAlpha;
varying float vRot;
#include <fog_pars_vertex>
void main() {
  vec4 mvPosition = modelViewMatrix * vec4(position, 1.0);
  gl_Position = projectionMatrix * mvPosition;
  gl_PointSize = clamp(aSize * projectionMatrix[1][1] * 0.5 * uViewH / max(-mvPosition.z, 0.2), 0.0, 192.0);
  vAlpha = aAlpha;
  vRot = aRot;
  #include <fog_vertex>
}
)GLSL";

  const char* const FS = R"GLSL(
uniform sampler2D uSmokeTex;
varying float vAlpha;
varying float vRot;
#include <fog_pars_fragment>
void main() {
  if (vAlpha <= 0.005) discard;
  vec2 p = gl_PointCoord - 0.5;
  float c = cos(vRot), s = sin(vRot);
  vec2 ruv = vec2(p.x * c - p.y * s, p.x * s + p.y * c) + 0.5;
  if (ruv.x < 0.0 || ruv.x > 1.0 || ruv.y < 0.0 || ruv.y > 1.0) discard;
  vec4 texel = texture2D(uSmokeTex, ruv);
  float a = texel.a * vAlpha;
  if (a < 0.01) discard;
  gl_FragColor = vec4(texel.rgb * vec3(0.94, 0.96, 0.99), a);
  #include <tonemapping_fragment>
  #include <colorspace_fragment>
  #include <fog_fragment>
}
)GLSL";

  MaterialPtr mat = shaderMaterial(VS, FS, {{"uViewH", smokeViewH_}, {"uSmokeTex", uniform(driftSmokeTex())}},
                                   {.transparent = true, .depthWrite = false, .fog = true});
  smokePoints_ = make<Points>(smokeGeo_, mat);
  smokePoints_->name = "racing:driftSmoke";
  smokePoints_->frustumCulled = false;
  smokePoints_->renderOrder = 3;
  smokePoints_->visible = false;
  UniformPtr vh = smokeViewH_;
  smokePoints_->onBeforeRender = [vh](Renderer& renderer, Scene&, Camera&) {
    vh->value = static_cast<double>(renderer.bufferHeight());
  };
  root->add(smokePoints_);
}

void RaceTrackRenderer::updateSmokePool(const RacingSession& session, const Vehicle& v, double dt) {
  if (!smokeGeo_ || !smokePoints_) return;
  const double h = std::clamp(dt, 0.0, 0.1);
  if (session.drift.smokeIntensity > 0.12) {
    smokeAccum_ += h * (22.0 * session.drift.smokeIntensity);
    while (smokeAccum_ >= 1.0) {
      smokeAccum_ -= 1.0;
      for (const int wi : {2, 3}) {
        const WheelState& wh = v.wheels[static_cast<size_t>(wi)];
        if (!wh.contact) continue;
        SmokeSlot* sl = nullptr;
        if (smokeLive_ < MAX_SMOKE) sl = &smokePool_[static_cast<size_t>(smokeLive_++)];
        else {
          sl = &smokePool_[static_cast<size_t>(smokeNext_)];
          smokeNext_ = (smokeNext_ + 1) % MAX_SMOKE;
        }
        sl->x = wh.hx + (rand01(rng_) - 0.5) * 0.22;
        sl->y = wh.hy - v.spec.wheelRadius + 0.16;
        sl->z = wh.hz + (rand01(rng_) - 0.5) * 0.22;
        sl->vx = (rand01(rng_) - 0.5) * 1.8 - v.vel[0] * 0.08;
        sl->vy = 0.85 + rand01(rng_) * 0.95;
        sl->vz = (rand01(rng_) - 0.5) * 1.8 - v.vel[2] * 0.08;
        sl->age = 0.0;
        sl->life = 1.25 + rand01(rng_) * 0.85;
        sl->size0 = 0.55 + 0.25 * session.drift.smokeIntensity;
        sl->size1 = 2.45 + 1.25 * session.drift.smokeIntensity;
        sl->rot = rand01(rng_) * 2.0 * PI;
        sl->rotVel = (rand01(rng_) - 0.5) * 1.4;
      }
    }
  }

  int n = 0;
  for (int i = 0; i < smokeLive_; i++) {
    SmokeSlot& p = smokePool_[static_cast<size_t>(i)];
    p.age += h;
    if (p.age >= p.life) continue;
    const double drag = std::exp(-h * 1.35);
    p.vx *= drag;
    p.vz *= drag;
    p.vy = p.vy * std::exp(-h * 0.65) + 0.18 * h;
    p.x += p.vx * h;
    p.y += p.vy * h;
    p.z += p.vz * h;
    p.rot += p.rotVel * h;
    if (n != i) std::swap(smokePool_[static_cast<size_t>(i)], smokePool_[static_cast<size_t>(n)]);
    n++;
  }
  smokeLive_ = n;
  if (smokeNext_ >= n) smokeNext_ = 0;

  for (int i = 0; i < n; i++) {
    const SmokeSlot& p = smokePool_[static_cast<size_t>(i)];
    const double t = p.age / std::max(0.05, p.life);
    const size_t ui = static_cast<size_t>(i);
    smokePos_->f32[ui * 3 + 0] = static_cast<float>(p.x);
    smokePos_->f32[ui * 3 + 1] = static_cast<float>(p.y);
    smokePos_->f32[ui * 3 + 2] = static_cast<float>(p.z);
    smokeSize_->f32[ui] = static_cast<float>(p.size0 + (p.size1 - p.size0) * std::sqrt(t));
    smokeAlpha_->f32[ui] = static_cast<float>(0.58 * std::min(1.0, t * 6.0) * std::pow(1.0 - t, 1.35));
    smokeRot_->f32[ui] = static_cast<float>(p.rot);
  }
  smokeGeo_->setDrawRange(0, n);
  for (const AttrPtr& a : {smokePos_, smokeSize_, smokeAlpha_, smokeRot_}) a->needsUpdate();
  smokePoints_->visible = n > 0;
}

void RaceTrackRenderer::update(const RacingSession& session, const Vehicle& v, double dt, double now) {
  (void)now;
  if (!session.active) return;

  // 1. Update 5 F1/GT start light pods (1..5 red lights -> green GO!)
  for (size_t i = 0; i < startLightMats_.size(); i++) {
    const int hex = (session.startLightsLit < 0)
                        ? 0x22f04c
                        : (static_cast<int>(i) < session.startLightsLit ? 0xff1c1c : 0x281212);
    for (const MaterialPtr& m : startLightMats_[i]) {
      if (m) m->color.setHex(hex);
    }
  }

  // 2. Synchronize 3D AI rivals (dynamic LOD, real GLBs via VehicleStream::carAssetId,
  //    full 3D orientation with Karussell banking roll and longitudinal grade pitch!)
  const bool useExp = expvehicle::enabled();
  for (size_t i = 0; i < session.bots.size() && i < botCars_.size(); i++) {
    const RaceBot& b = session.bots[i];
    CarExterior& c = *botCars_[i];

    const TrackSample st = session.track.atArc(b.s);
    const TrackSample stPrev = session.track.atArc(b.s - 2.0);
    const TrackSample stNext = session.track.atArc(b.s + 2.0);
    const double dsHoriz = std::max(0.5, std::hypot(stNext.x - stPrev.x, stNext.z - stPrev.z));
    const double slopePitch = std::atan2(stNext.y - stPrev.y, dsHoriz);
    const double trackYaw = std::atan2(-st.tx, -st.tz);
    const double dy = wrapAngle(b.yaw - trackYaw);
    const double pitch = slopePitch * std::cos(dy) - st.bankRad * std::sin(dy);
    const double roll = st.bankRad * std::cos(dy) + slopePitch * std::sin(dy);

    c.group->position.set(b.x, b.y, b.z);
    c.group->rotation.set(pitch, b.yaw, roll, Euler::YXZ);

    const std::vector<double> ws = {b.steer, b.steer, 0.0, 0.0};
    const std::vector<double> wsp = {b.wheelSpin, b.wheelSpin, b.wheelSpin, b.wheelSpin};
    const double wr = c.dims.wheelRadius;
    c.setWheels(ws, wsp, {wr, wr, wr, wr});
    c.setLamps({.low = true, .brake = b.braking});

    if (useExp) {
      const double dist = std::hypot(b.x - v.pos[0], b.z - v.pos[2]);
      const ModelLod lod = VehicleStream::pickLod(dist, false);
      const std::string assetId = VehicleStream::carAssetId(b.modelId);
      const bool ok = c.syncExperimental(assetId, lod, b.paintHex);
      if (ok && c.expRig()) {
        c.expRig()->setShowSchoolBranding(false);
        c.expRig()->setWheels(ws, wsp);
        c.expRig()->setLamps(true, false, b.braking, false, false, false);
      }
    } else if (c.experimentalActive()) {
      c.syncExperimental("", ModelLod::Mid, b.paintHex);
    }
  }

  // 3. Soft textured tire drift smoke (1 draw call)
  updateSmokePool(session, v, dt);
}

}  // namespace fs
