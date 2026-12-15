// SPDX-License-Identifier: AGPL-3.0-only
/*
 * RaceTrackRenderer -- 3D Nuerburgring GP + Nordschleife & Drift Render Pipeline
 * =============================================================================
 *
 * PIPELINE ROLE & CALLERS
 *   Pillar 9 3D circuit renderer under root ("racing:nuerburgring") for Circuit
 *   and Drift modes (RaceKind::Circuit, RaceKind::Drift). Builds Poly Haven PBR
 *   track ribbons (asphalt + racing groove, Caracciola-Karussell banked concrete
 *   slabs, FIA runoffs, gravel traps, beveled red/white kerbs), Thrie-Beam Armco
 *   barriers, tire walls, 150/100/50 m braking boards, Streckenposten marshal
 *   posts, horizon Eifel terrain + instanced woodland, Start/Finish complex
 *   (truss gantry, LED timing board, 5 hooded F1/GT start light pods + glow
 *   halos, 8-tier grandstand, 8-bay pit building, Race Control Tower), AI
 *   rivals, live skid marks, and smoke. Driven by Game (src/game/game_drive.cpp):
 *   openRacing() mounts root, starts RacingSession +95 m above lastGood, calls
 *   build(); PHYS_DT ticks run racing->step() + update(); stopSpecialModes()
 *   calls clear(). setPolyHavenDir() overrides native local PBR cache paths.
 *
 * SPLINE PARAMETERIZATION, BANKING, COORDINATES & FLOATING-ORIGIN ALIGNMENT
 *   - Spline & frame: consumes NuerburgringTrack::build() (sim/racing.cpp: 30
 *     Catmull-Rom points x SUB = 14 = 420 stations, ~3.2 km, 12.0 m width, 3
 *     sectors). Right-handed Y-up metres: forward tangent (tx, tz) is (0, -1) at
 *     s = 0 (-Z), right (rx, rz) = (-tz, tx) (lat < 0 left, > 0 right), yaw =
 *     atan2(-tx, -tz); StripBuf::quad() enforces +Y upward face winding.
 *   - Banking & elevation: trackPointAt(s, lat, yOff) queries shared surfaceY()
 *     pivoted at REF_LAT = -1.6 m -- Karussell inner concrete [-hw, +0.4 m]
 *     banks at sin(bankRad) (up to 16.5 deg), splitting at SPLIT_LAT = +0.4 m
 *     onto outer asphalt [+0.4 m, +hw] at sin(bankRad * 0.24), clamping bLat
 *     outside [-hw, +hw] so outer kerbs, gravel, and Armco step cleanly.
 *   - Floating-origin alignment: root keeps identity while Renderer subtracts
 *     its 500 m camera-snapped origin in relativeModel()/viewRel. Local-origin
 *     subtrees (startComplex, marshalPosts, brakingBoards, botCars_) and
 *     InstancedMesh transforms retain double translations before origin shift;
 *     baked ribbon/terrain/effect buffers cast world coords to float32, while
 *     sampleEifel() evaluates hill waves relative to (originX, originZ).
 *
 * MATERIAL, BATCHING, INSTANCING & LOD STRUCTURE
 *   loadRtPolyHavenPbr() resolves patch::Assets/AssetModels (polyhaven:<slug>),
 *   native 1K/2K caches, then 256x256 tileable FBM fallbacks. makeNormalMappedPhong()
 *   adds derivative TBN (fsRtTangentFrame), dual-scale anti-tiling (or Karussell
 *   slab joints), and roughness-modulated specular. Static batching: 6 StripBuf
 *   track meshes + 1 Armco + 1 128x128 terrain; InstancedMesh pools for posts,
 *   2x3 tire walls, and Eifel forest (CC0 GLBs tree_conifer/broadleaf/oak/birch
 *   + SSS foliage, else 4-draw procedural). Dynamic pools: 720-quad skidMesh_
 *   (order 2), 280-slot smokePoints_ (order 3), 768x128 timing board (>= 0.22 s);
 *   botCars_ swap Blender GLBs (passat3bg/golf4/bora/e39/a4) via pickLod().
 *
 * SIMULATION, COLLISION & SURFACE-GRIP SYNCHRONIZATION
 *   Game::driveGround() and groundHeight() delegate to NuerburgringTrack::sample()
 *   while racing->active. Rendered lateral spans match project()/sample() 1:1
 *   (asphalt grip 1.09, Karussell concrete 0.97 + 3.6 m rumble, kerbs 0.92,
 *   gravel 0.48 / rolling 5.4, grass 0.56, banked normals); grid boxes mirror
 *   gridPose(). update() projects grade (b.s +/- 2.0 m) + surfaceBankAt() by
 *   heading delta dy into bot Euler::YXZ; skid/smoke read WheelState + drift.
 */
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

// Apply tangent-space normal map + micro-roughness + anti-tiling macro detail to track/terrain Phong material
MaterialPtr makeNormalMappedPhong(const PbrPair& pbr, const std::string& patchKey,
                                  const Color& specCol, double shininess, bool vertexColors = true,
                                  bool karussellJoints = false) {
  MaterialPtr mat = phong({
      .color = Color(0xffffff),
      .map = pbr.albedo,
      .vertexColors = vertexColors,
      .specular = specCol,
      .shininess = shininess,
  });
  const bool hasSepRough = static_cast<bool>(pbr.roughMap);
  auto patch = std::make_shared<ShaderPatch>();
  std::string key = patchKey;
  if (hasSepRough) key += "-sep";
  if (karussellJoints) key += "-kjoints";
  patch->key = key;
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
  if (karussellJoints) {
    // Authentic Caracciola-Karussell weathered concrete expansion slab seams & trough tire wear over real PolyHaven concrete
    patch->after(ShaderPatch::Fragment, "map_fragment", R"GLSL(
{
  vec2 uvMacro = vMapUv * 0.27 + vec2(0.41, 0.19);
  vec3 macroCol = texture2D(map, uvMacro).rgb;
  diffuseColor.rgb = mix(diffuseColor.rgb, macroCol, 0.24);
  // Crisp transverse slab expansion joints every ~3.2 m (v) and 2 longitudinal panel rows across the banked trough (u)
  float fV = fract(vMapUv.y * 1.55);
  float fU = fract(vMapUv.x * 2.0);
  float dV = min(fV, 1.0 - fV);
  float dU = min(fU, 1.0 - fU);
  float seamV = smoothstep(0.018, 0.048, dV);
  float seamU = smoothstep(0.012, 0.036, dU);
  float jointMask = min(seamV, 0.25 + 0.75 * seamU);
  // Subtle panel-to-panel tonal weathering variation between concrete slabs
  float slabId = floor(vMapUv.y * 1.55) * 13.0 + floor(vMapUv.x * 2.0) * 7.0;
  float slabTone = 0.90 + 0.18 * fract(sin(slabId * 91.37) * 43758.5453);
  diffuseColor.rgb *= slabTone * (0.28 + 0.72 * jointMask);
}
)GLSL");
  } else {
    // Subtle dual-scale anti-tiling macro variation so large PolyHaven asphalt/gravel/meadow spans never look repetitive
    patch->after(ShaderPatch::Fragment, "map_fragment", R"GLSL(
{
  vec2 uvMacro = vMapUv * 0.21 + vec2(0.37, 0.71);
  vec3 macroCol = texture2D(map, uvMacro).rgb;
  diffuseColor.rgb = mix(diffuseColor.rgb, macroCol, 0.22);
}
)GLSL");
  }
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
  material.specularStrength *= clamp(1.40 - rgh, 0.22, 1.30);
}
)GLSL" : R"GLSL(
{
  float rgh = texture2D(uRtNormRough, vMapUv).a;
  material.specularStrength *= clamp(1.40 - rgh, 0.22, 1.30);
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
    Canvas cv(256, 160);
    Ctx2D g = cv.getContext2D();
    g.fillStyle("#f6f6f0");
    g.fillRect(0, 0, 256, 160);
    g.strokeStyle("#181c22");
    g.lineWidth(10);
    g.strokeRect(5, 5, 246, 150);
    // Crisp vertical FIA braking bars (3 for 150 m, 2 for 100 m, 1 for 50 m)
    const int bars = (m >= 150) ? 3 : (m >= 100 ? 2 : 1);
    g.fillStyle("#15181d");
    for (int i = 0; i < bars; i++) {
      g.fillRect(18 + i * 24, 20, 14, 120);
    }
    g.font("700 84px system-ui, -apple-system, sans-serif");
    g.textAlign("center");
    g.textBaseline("middle");
    g.fillStyle("#14171c");
    g.fillText(std::to_string(m), 174, 84);
    TexturePtr t = canvasTexture(cv);
    t->srgb = true;
    t->anisotropy = 4;
    return t;
  };
  static const auto* b150 = new TexturePtr(makeBoard(150));
  static const auto* b100 = new TexturePtr(makeBoard(100));
  static const auto* b50 = new TexturePtr(makeBoard(50));
  return (meters >= 150) ? *b150 : (meters >= 100 ? *b100 : *b50);
}

// Radial glowing LED halo sprite for live F1/GT starting lights
const TexturePtr& ledGlowHaloTex() {
  static const auto* tex = new TexturePtr([] {
    constexpr int S = 64;
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = (y + 0.5) / S * 2.0 - 1.0;
      for (int x = 0; x < S; x++) {
        const double u = (x + 0.5) / S * 2.0 - 1.0;
        const double r = std::hypot(u, v);
        const double core = std::exp(-r * r * 9.0);
        const double bloom = std::pow(std::max(0.0, 1.0 - r), 2.2) * 0.82;
        const double a = std::clamp(core + bloom, 0.0, 1.0);
        const size_t i = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
        px[i + 0] = 255;
        px[i + 1] = 255;
        px[i + 2] = 255;
        px[i + 3] = toByte(a);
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

// Trackside Nürburgring Marshal Post (Streckenposten) numbered sign texture
TexturePtr makeMarshalSignTex(int postNum, const char* sectionName) {
  Canvas cv(256, 96);
  Ctx2D g = cv.getContext2D();
  g.fillStyle("#f2f3ee");
  g.fillRect(0, 0, 256, 96);
  g.fillStyle("#e45a16");
  g.fillRect(0, 0, 256, 22);
  g.strokeStyle("#1a1e24");
  g.lineWidth(6);
  g.strokeRect(3, 3, 250, 90);
  g.textAlign("center");
  g.textBaseline("middle");
  g.font("700 15px system-ui, -apple-system, sans-serif");
  g.fillStyle("#ffffff");
  g.fillText("STRECKENPOSTEN", 128, 12);
  g.font("700 34px system-ui, -apple-system, sans-serif");
  g.fillStyle("#15181c");
  char label[32];
  std::snprintf(label, sizeof label, "MP %d", postNum);
  g.fillText(label, 128, 48);
  g.font("700 16px system-ui, -apple-system, sans-serif");
  g.fillStyle("#c41e24");
  g.fillText(sectionName, 128, 78);
  TexturePtr t = canvasTexture(cv);
  t->srgb = true;
  t->anisotropy = 4;
  return t;
}

// Soft multi-lobe volumetric cloud texture for tire drift smoke (128x128 RGBA)
const TexturePtr& driftSmokeTex() {
  static const auto* tex = new TexturePtr([] {
    constexpr int S = 128;
    std::vector<uint8_t> px(static_cast<size_t>(S) * S * 4, 255);
    for (int y = 0; y < S; y++) {
      const double v = (y + 0.5) / S * 2.0 - 1.0;
      for (int x = 0; x < S; x++) {
        const double u = (x + 0.5) / S * 2.0 - 1.0;
        const double r = std::hypot(u, v);
        // Overlapping billowing cloud lobes for authentic volumetric tire-smoke tufts
        const double n1 = tileFbm((u + 1.0) * 0.5, (v + 1.0) * 0.5, 4, 4, 7711u);
        const double n2 = tileFbm((u + 1.3) * 0.5, (v + 0.7) * 0.5, 8, 3, 9137u);
        const double billow = 0.62 * n1 + 0.38 * n2;
        const double radial = std::max(0.0, 1.0 - r * (0.90 + (0.5 - billow) * 0.48));
        const double alpha = std::pow(radial, 1.45) * (0.76 + 0.36 * billow);
        // Top-lit white-grey rim shading + soft cool grey turbulent underside
        const double topLit = 0.76 + 0.24 * std::clamp(0.5 - v * 0.55 + (billow - 0.5) * 0.35, 0.0, 1.0);
        const size_t i = (static_cast<size_t>(y) * S + static_cast<size_t>(x)) * 4;
        px[i + 0] = toByte(std::clamp(topLit * 0.95, 0.48, 1.0));
        px[i + 1] = toByte(std::clamp(topLit * 0.96, 0.49, 1.0));
        px[i + 2] = toByte(std::clamp(topLit * 0.99, 0.52, 1.0));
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
  const double y = NuerburgringTrack::surfaceY(s, lat) + yOff;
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
  startLightHaloMats_.clear();
  timingBoardCanvas_.reset();
  timingBoardTex_.reset();
  lastTimingText_.clear();
  lastTimingUpdate_ = -10.0;
  botCars_.clear();
  smokePool_.clear();
  smokeLive_ = 0;
  smokeNext_ = 0;
  smokeGeo_.reset();
  smokePos_.reset();
  smokeSize_.reset();
  smokeAlpha_.reset();
  smokeRot_.reset();
  smokeShade_.reset();
  smokeViewH_.reset();
  smokePoints_.reset();
  smokeAccum_ = 0.0;
  skidGeo_.reset();
  skidPos_.reset();
  skidCol_.reset();
  skidMesh_.reset();
  skidQuads_ = 0;
  skidHead_ = 0;
  skidPrev_ = {};
}

void RaceTrackRenderer::build(const RacingSession& session) {
  clear();
  if (session.track.samples.size() < 4) return;

  // 1. Separate UV-mapped PolyHaven PBR track layers (asphalt + rubbered racing line, Karussell banked concrete slabs,
  //    outer green FIA astroturf runoffs, gravel traps, and 2.2 m beveled red-and-white kerbs)
  buildTrackLayers(session.track);

  // 2. Triple-wave corrugated steel ARMCO barriers + I-beam posts + 2-row red/white tire walls + 150/100/50 m boards
  buildBarriersAndMarkers(session.track);

  // 3. Trackside Nürburgring Streckenposten (marshal shelters + numbered signs + digital flag panels)
  buildMarshalPosts(session.track);

  // 4. Continuous Eifel mountain terrain to the horizon + dense instanced 3D GLB conifer & broadleaf forest
  buildEifelTerrainAndForest(session.track);

  // 5. Architectural start complex (NÜRBURGRING gantry, 5 glowing LED start light pods, overhead timing board,
  //    grandstand, concrete pit wall with team canopies, 8-bay pit building, and Race Control Tower)
  buildStartComplex(session.track);

  // 6. AI rivals sized to actual carModelDims(b.modelId) (Blender GLBs passat3bg/golf4/bora/e39/a4)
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

  // 7. Dynamic live rubber drift skid-mark ribbon + volumetric white-grey tire smoke pool
  buildSkidMarkPool();
  buildSmokePool();
}

/*
 * Transverse Track-Ribbon Tessellation, Karussell Split & Kerb Subdivision
 *   - Asphalt & racing groove: regular segments subdivide [-hw, +hw] into
 *     ASPH_STRIPS = 10 transverse quads so vertex-shaded rubber groove
 *     (racingLineLat, +/- 0.78 m dual tire tracks), curvature-jump braking skids
 *     (lookahead i + 4 / i + 5), and apex darkening interpolate smoothly.
 *   - Caracciola-Karussell banking split: whenever s0/s1.concreteInner is set,
 *     the cross-section splits at SPLIT = +0.4 m (matching NuerburgringTrack::
 *     surfaceY() and project() in sim/racing.cpp) into 4 banked concrete trough
 *     strips [-hw, +0.4 m], a 0.32 m raised white rim lip, and 4 outer asphalt
 *     bypass strips [+0.4 m, +hw].
 *   - Vertical yOff depth budget (above the -0.52/-0.18 m Eifel terrain dip):
 *     gravel (-0.095..-0.025 m) < green runoff (-0.025..-0.010 m) < asphalt
 *     (+0.012 m) < Karussell concrete (+0.016 m) < edge/grid/rim lines
 *     (+0.028..+0.036 m, polygonOffset -1/-2), eliminating coplanar z-fighting.
 *   - Beveled kerbs: station spans (~8-9 m) resample via track.atArc() into
 *     ~2.25 m red/white blocks, each extruding 3 facets (-0.015/+0.090/+0.016 m).
 */
void RaceTrackRenderer::buildTrackLayers(const NuerburgringTrack& track) {
  const auto& samples = track.samples;
  const size_t M = samples.size();

  StripBuf asphalt, karussell, gravel, runoffGreen, curbs, lines;

  // 10-strip transverse asphalt profile for crisp rubbered-in racing line & heavy dual-track braking zones
  constexpr int ASPH_STRIPS = 10;
  auto racingLineShade = [&](const TrackSample& st, const TrackSample& nextSt, double lat) -> std::array<float, 3> {
    const double lineLat = st.racingLineLat;
    const double dLine = std::abs(lat - lineLat);
    // Dark rubbered-in racing groove (~2.3 m wide) + dual left/right tire tracks (+/- 0.78 m)
    const double rubber = std::exp(-std::pow(dLine / 1.40, 2.0)) * 0.20 +
                          std::exp(-std::pow((dLine - 0.78) / 0.34, 2.0)) * 0.14;
    // Heavy twin-track braking skid streaks approaching sharp corners
    const double curvJump = std::clamp((std::abs(nextSt.curvature) - std::abs(st.curvature)) * 55.0, 0.0, 1.0);
    const double brakeWeight = st.brakeZone ? std::max(0.65, curvJump) : curvJump;
    const double brakeSkids = std::exp(-std::pow((dLine - 0.80) / 0.28, 2.0)) * brakeWeight * 0.26;
    // Subtle apex rubber buildup right next to inside kerbs
    const double hw = st.width * 0.5;
    const double edgeDark = (st.curbLeft && lat < -hw + 2.2) ? 0.08 : ((st.curbRight && lat > hw - 2.2) ? 0.08 : 0.0);
    const float k = static_cast<float>(std::clamp(0.95 - rubber - brakeSkids - edgeDark, 0.44, 1.00));
    return {k, k, static_cast<float>(k * 1.015f)};
  };

  for (size_t i = 0; i < M; i++) {
    const TrackSample& s0 = samples[i];
    const TrackSample& s1 = samples[(i + 1) % M];
    const TrackSample& sAhead0 = samples[(i + 4) % M];
    const TrackSample& sAhead1 = samples[(i + 5) % M];
    const double hw0 = s0.width * 0.5;
    const double hw1 = s1.width * 0.5;
    const float v0 = static_cast<float>(s0.s / 5.2);
    const double s1Eff = (i + 1 == M) ? track.totalLength : s1.s;
    const float v1 = static_cast<float>(s1Eff / 5.2);

    // 1. FIA outer green astroturf / concrete runoffs behind apex kerbs + gravel traps beyond
    const bool hasGreenL = s0.curbLeft || s0.clipZone || s0.concreteInner;
    const bool hasGreenR = s0.curbRight || s0.clipZone;
    const double grvStartL0 = hasGreenL ? (hw0 + 3.45) : (hw0 + 1.05);
    const double grvStartL1 = hasGreenL ? (hw1 + 3.45) : (hw1 + 1.05);
    const double grvStartR0 = hasGreenR ? (hw0 + 3.45) : (hw0 + 1.05);
    const double grvStartR1 = hasGreenR ? (hw1 + 3.45) : (hw1 + 1.05);

    if (hasGreenL) {
      runoffGreen.quadFlat(trackPointAt(s0, -hw0 - 3.55, -0.025), trackPointAt(s0, -hw0 - 1.05, -0.010),
                           trackPointAt(s1, -hw1 - 3.55, -0.025), trackPointAt(s1, -hw1 - 1.05, -0.010),
                           0.0f, v0 * 0.9f, 0.9f, v1 * 0.9f, 0.30f, 0.62f, 0.28f);
    }
    if (hasGreenR) {
      runoffGreen.quadFlat(trackPointAt(s0, hw0 + 1.05, -0.010), trackPointAt(s0, hw0 + 3.55, -0.025),
                           trackPointAt(s1, hw1 + 1.05, -0.010), trackPointAt(s1, hw1 + 3.55, -0.025),
                           0.0f, v0 * 0.9f, 0.9f, v1 * 0.9f, 0.30f, 0.62f, 0.28f);
    }

    gravel.quadFlat(trackPointAt(s0, -hw0 - 8.4, -0.095), trackPointAt(s0, -grvStartL0, -0.025),
                    trackPointAt(s1, -hw1 - 8.4, -0.095), trackPointAt(s1, -grvStartL1, -0.025),
                    0.0f, v0 * 0.85f, 1.8f, v1 * 0.85f, 0.96f, 0.94f, 0.90f);
    gravel.quadFlat(trackPointAt(s0, grvStartR0, -0.025), trackPointAt(s0, hw0 + 8.4, -0.095),
                    trackPointAt(s1, grvStartR1, -0.025), trackPointAt(s1, hw1 + 8.4, -0.095),
                    0.0f, v0 * 0.85f, 1.8f, v1 * 0.85f, 0.96f, 0.94f, 0.90f);

    // 2. Caracciola-Karussell banked concrete slab apron [-hw, +0.4] + upper outer asphalt ring [+0.4, +hw].
    //    Driven by the continuous `concreteBlend` ramp so entry/exit transitions stay C1 continuous (zero cliff!).
    if (s0.concreteBlend > 0.01 || s1.concreteBlend > 0.01) {
      constexpr int K_STRIPS = 4;
      constexpr double SPLIT = NuerburgringTrack::KARUSSELL_SPLIT_LAT;
      const float kv0 = static_cast<float>(s0.s / 5.0);
      const float kv1 = static_cast<float>(s1Eff / 5.0);
      for (int ks = 0; ks < K_STRIPS; ks++) {
        const double uA = static_cast<double>(ks) / K_STRIPS;
        const double uB = static_cast<double>(ks + 1) / K_STRIPS;
        const double l0a = -hw0 + uA * (SPLIT + hw0);
        const double l0b = -hw0 + uB * (SPLIT + hw0);
        const double l1a = -hw1 + uA * (SPLIT + hw1);
        const double l1b = -hw1 + uB * (SPLIT + hw1);
        // Darkened tire trough along center of concrete slabs, bright weathered upper concrete edge
        auto kShade = [](double u) -> std::array<float, 3> {
          const double troughWear = std::exp(-std::pow((u - 0.44) * 3.4, 2.0)) * 0.22;
          const float v = static_cast<float>(std::clamp(1.06 - troughWear, 0.72, 1.08));
          return {v * 1.02f, v * 1.00f, v * 0.95f};
        };
        karussell.quad(trackPointAt(s0, l0a, 0.016), trackPointAt(s0, l0b, 0.016),
                       trackPointAt(s1, l1a, 0.016), trackPointAt(s1, l1b, 0.016),
                       static_cast<float>(uA), kv0, static_cast<float>(uB), kv1,
                       kShade(uA), kShade(uB), kShade(uA), kShade(uB));
      }
      // Iconic stepped white concrete rim lip separating the banked trough from the outer asphalt bypass
      // (fades out cleanly at the Karussell entry/exit limits where the dish blends back into flat asphalt)
      const float rimVis0 = static_cast<float>(std::clamp((s0.concreteBlend - 0.25) / 0.45, 0.0, 1.0));
      const float rimVis1 = static_cast<float>(std::clamp((s1.concreteBlend - 0.25) / 0.45, 0.0, 1.0));
      if (rimVis0 > 0.02f || rimVis1 > 0.02f) {
        lines.quadFlat(trackPointAt(s0, SPLIT - 0.16, 0.036), trackPointAt(s0, SPLIT + 0.16, 0.036),
                       trackPointAt(s1, SPLIT - 0.16, 0.036), trackPointAt(s1, SPLIT + 0.16, 0.036),
                       0.0f, 0.0f, 1.0f, 1.0f, 0.92f * rimVis0, 0.91f * rimVis0, 0.86f * rimVis0);
      }
      // Outer upper asphalt bypass ring around the Karussell [+0.4, +hw]
      constexpr int OUT_STRIPS = 4;
      for (int os = 0; os < OUT_STRIPS; os++) {
        const double tA = static_cast<double>(os) / OUT_STRIPS;
        const double tB = static_cast<double>(os + 1) / OUT_STRIPS;
        const double l0a = SPLIT + tA * (hw0 - SPLIT);
        const double l0b = SPLIT + tB * (hw0 - SPLIT);
        const double l1a = SPLIT + tA * (hw1 - SPLIT);
        const double l1b = SPLIT + tB * (hw1 - SPLIT);
        asphalt.quad(trackPointAt(s0, l0a, 0.012), trackPointAt(s0, l0b, 0.012),
                     trackPointAt(s1, l1a, 0.012), trackPointAt(s1, l1b, 0.012),
                     static_cast<float>(0.9 + tA * 1.3), v0, static_cast<float>(0.9 + tB * 1.3), v1,
                     racingLineShade(s0, sAhead0, l0a), racingLineShade(s0, sAhead0, l0b),
                     racingLineShade(s1, sAhead1, l1a), racingLineShade(s1, sAhead1, l1b));
      }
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
                     static_cast<float>(tA * 2.6), v0, static_cast<float>(tB * 2.6), v1,
                     racingLineShade(s0, sAhead0, l0a), racingLineShade(s0, sAhead0, l0b),
                     racingLineShade(s1, sAhead1, l1a), racingLineShade(s1, sAhead1, l1b));
      }
    }

    // 3. Crisp white FIA track-limit edge lines
    lines.quadFlat(trackPointAt(s0, -hw0 + 0.04, 0.028), trackPointAt(s0, -hw0 + 0.22, 0.028),
                   trackPointAt(s1, -hw1 + 0.04, 0.028), trackPointAt(s1, -hw1 + 0.22, 0.028),
                   0.0f, 0.0f, 1.0f, 1.0f, 0.94f, 0.94f, 0.92f);
    lines.quadFlat(trackPointAt(s0, hw0 - 0.22, 0.028), trackPointAt(s0, hw0 - 0.04, 0.028),
                   trackPointAt(s1, hw1 - 0.22, 0.028), trackPointAt(s1, hw1 - 0.04, 0.028),
                   0.0f, 0.0f, 1.0f, 1.0f, 0.94f, 0.94f, 0.92f);

    // 4. High-detail FIA red-and-white chamfered apex kerbs (subdivided into authentic ~2.2 m blocks!)
    const bool wantL = s0.curbLeft || s0.clipZone;
    const bool wantR = s0.curbRight || s0.clipZone;
    if (wantL || wantR) {
      const double segLen = std::max(1.0, s1Eff - s0.s);
      const int subBlocks = std::max(2, static_cast<int>(std::round(segLen / 2.25)));
      for (int sb = 0; sb < subBlocks; sb++) {
        const double sa = s0.s + segLen * (static_cast<double>(sb) / subBlocks);
        const double sbArc = s0.s + segLen * (static_cast<double>(sb + 1) / subBlocks);
        const TrackSample ka = track.atArc(sa);
        const TrackSample kb = track.atArc(sbArc);
        const double hwa = ka.width * 0.5;
        const double hwb = kb.width * 0.5;
        const bool red = (static_cast<int>(std::floor(sa / 2.25)) % 2 == 0);
        const float cr = red ? 0.88f : 0.96f;
        const float cg = red ? 0.13f : 0.95f;
        const float cb = red ? 0.14f : 0.91f;
        const float cv0 = static_cast<float>(sa / 2.25);
        const float cv1 = static_cast<float>(sbArc / 2.25);

        if (wantL) {
          // Outer bevel drop -> flat chamfered crest (+9 cm) -> sloped rumble entry onto asphalt
          curbs.quadFlat(trackPointAt(ka, -hwa - 1.16, -0.015), trackPointAt(ka, -hwa - 0.94, 0.090),
                         trackPointAt(kb, -hwb - 1.16, -0.015), trackPointAt(kb, -hwb - 0.94, 0.090),
                         0.0f, cv0, 0.22f, cv1, cr * 0.70f, cg * 0.70f, cb * 0.70f);
          curbs.quadFlat(trackPointAt(ka, -hwa - 0.94, 0.090), trackPointAt(ka, -hwa - 0.26, 0.090),
                         trackPointAt(kb, -hwb - 0.94, 0.090), trackPointAt(kb, -hwb - 0.26, 0.090),
                         0.22f, cv0, 0.78f, cv1, cr, cg, cb);
          curbs.quadFlat(trackPointAt(ka, -hwa - 0.26, 0.090), trackPointAt(ka, -hwa, 0.016),
                         trackPointAt(kb, -hwb - 0.26, 0.090), trackPointAt(kb, -hwb, 0.016),
                         0.78f, cv0, 1.0f, cv1, cr * 0.86f, cg * 0.86f, cb * 0.86f);
        }
        if (wantR) {
          curbs.quadFlat(trackPointAt(ka, hwa, 0.016), trackPointAt(ka, hwa + 0.26, 0.090),
                         trackPointAt(kb, hwb, 0.016), trackPointAt(kb, hwb + 0.26, 0.090),
                         0.0f, cv0, 0.22f, cv1, cr * 0.86f, cg * 0.86f, cb * 0.86f);
          curbs.quadFlat(trackPointAt(ka, hwa + 0.26, 0.090), trackPointAt(ka, hwa + 0.94, 0.090),
                         trackPointAt(kb, hwb + 0.26, 0.090), trackPointAt(kb, hwb + 0.94, 0.090),
                         0.22f, cv0, 0.78f, cv1, cr, cg, cb);
          curbs.quadFlat(trackPointAt(ka, hwa + 0.94, 0.090), trackPointAt(ka, hwa + 1.16, -0.015),
                         trackPointAt(kb, hwb + 0.94, 0.090), trackPointAt(kb, hwb + 1.16, -0.015),
                         0.78f, cv0, 1.0f, cv1, cr * 0.70f, cg * 0.70f, cb * 0.70f);
        }
      }
    }
  }

  // White starting grid boxes (exact 1:1 match with NuerburgringTrack::gridPose)
  for (int slot = 0; slot < 6; slot++) {
    const double sBack = NuerburgringTrack::gridArc(slot, track.totalLength);
    const TrackSample sf = track.atArc(sBack + 2.3);
    const TrackSample sb = track.atArc(sBack - 2.3);
    const double lat = NuerburgringTrack::gridLat(slot);
    const double bw = 1.25;
    // Front bar (closest to start/finish line)
    lines.quadFlat(trackPointAt(sf, lat - bw, 0.030), trackPointAt(sf, lat + bw, 0.030),
                   trackPointAt(track.atArc(sBack + 2.62), lat - bw, 0.030), trackPointAt(track.atArc(sBack + 2.62), lat + bw, 0.030),
                   0, 0, 1, 1, 0.95f, 0.95f, 0.92f);
    // Side lines from sb to sf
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
  const PbrPair phCurb = loadRtPolyHavenPbr({"concrete_floor_02", "concrete_pavement"},
                                            PbrPair{curbPaintTex(), karussellConcreteTex().normRough, nullptr, false});
  const PbrPair phGravel = loadRtPolyHavenPbr({"gravel_road", "rocky_trail"}, gravelTrapTex());
  const PbrPair phTurf = loadRtPolyHavenPbr({"grass_ground", "sparse_grass"}, eifelMeadowTex());
  addLayer(asphalt, makeNormalMappedPhong(phAsphalt, "rt-asphalt-pbr", Color(0x525864), 34.0, true, false), "racing:asphalt");
  addLayer(karussell, makeNormalMappedPhong(phConcrete, "rt-karussell-pbr", Color(0x404448), 22.0, true, true), "racing:karussellConcrete");
  addLayer(gravel, makeNormalMappedPhong(phGravel, "rt-gravel-pbr", Color(0x1c1c18), 10.0, true, false), "racing:gravel");
  addLayer(runoffGreen, makeNormalMappedPhong(phTurf, "rt-runoff-green", Color(0x1e281c), 12.0, true, false), "racing:runoffGreen");
  addLayer(curbs, makeNormalMappedPhong(phCurb, "rt-curbs-pbr", Color(0x383838), 24.0, true, false), "racing:curbs");
  addLayer(lines, lambert({.color = Color(0xffffff), .vertexColors = true, .polygonOffset = true, .polygonOffsetFactor = -1, .polygonOffsetUnits = -2}), "racing:lines");
}

/*
 * Thrie-Beam Armco Extrusion, Banking-Aligned Posts & Sightline Markers
 *   - Corrugated Armco sweep: extrudes a 9-point (8-segment, y = 0.24..1.03 m)
 *     triple-wave steel profile at side * (hw + 8.05 m) via trackPointAt(),
 *     inheriting clamped edge height from surfaceY(). Right-hand quads (side > 0)
 *     flip vertex order (b, a, d, c) so normals always face inward toward the
 *     track, with alternating crest/valley vertex shading (0.99 / 0.76).
 *   - Shared 1:1 barrier line: EVERY barrier mesh queries NuerburgringTrack::
 *     barrierLatAt() with the exact station, so rendered Armco (hw + 8.05 m),
 *     red/white tire walls (funnel to hw + 6.0 m via smooth tirePresenceL/R),
 *     and the concrete pit wall across the pit opening (isPitOpening -> right
 *     side skipped for Armco & posts) match the physics collision line 1:1.
 *   - Banking & curvature placement: I-beam posts (3.5 m) and high-risk catch-
 *     fence posts (7.0 m) roll by surfaceBankAt(st, side * hw); 2-row x 3-high
 *     alternating red/white tire stacks sit flush on the physical tire wall line
 *     wherever barrierLatAt() reports isTire; 150/100/50 m braking boards and
 *     apex chevron boards anchor to cornerStarts on the outside sightline while
 *     skipping banked Karussell arcs (|bankRad| > 0.08) and pit-opening walls.
 */
void RaceTrackRenderer::buildBarriersAndMarkers(const NuerburgringTrack& track) {
  const auto& samples = track.samples;
  const size_t M = samples.size();

  // 1. Authentic 3D Triple-Wave (Thrie-Beam) galvanized corrugated steel ARMCO guardrail along both sides.
  //    Uses NuerburgringTrack::barrierLatAt() so the rendered rail follows the exact physical collision line
  //    1:1 (funneling smoothly inward into tire-wall corners and skipping the pit-lane opening).
  StripBuf armco;
  struct ProfilePt {
    double dOut;
    double y;
    float v;
  };
  // 8-segment triple-wave Nordschleife galvanized steel Armco profile (height 0.24..1.03 m)
  const std::array<ProfilePt, 9> prof = {{
      {0.09, 0.24, 0.00f},
      {0.01, 0.34, 0.14f},
      {0.10, 0.46, 0.30f},
      {0.00, 0.58, 0.46f},
      {0.09, 0.70, 0.62f},
      {0.01, 0.82, 0.78f},
      {0.10, 0.94, 0.92f},
      {0.04, 1.03, 0.97f},
      {0.16, 1.03, 1.00f},
  }};

  for (size_t i = 0; i < M; i++) {
    const TrackSample& s0 = samples[i];
    const TrackSample& s1 = samples[(i + 1) % M];
    const double s1Eff = (i + 1 == M) ? track.totalLength : s1.s;
    const float u0 = static_cast<float>(s0.s / 3.8);
    const float u1 = static_cast<float>(s1Eff / 3.8);

    for (const double side : {-1.0, 1.0}) {
      bool isPit0 = false, isPit1 = false;
      const double bLat0 = NuerburgringTrack::barrierLatAt(s0, side, track.totalLength, nullptr, &isPit0);
      const double bLat1 = NuerburgringTrack::barrierLatAt(s1, side, track.totalLength, nullptr, &isPit1);
      if (isPit0 && isPit1) continue;
      const double baseLat0 = side * bLat0;
      const double baseLat1 = side * bLat1;
      for (size_t p = 0; p + 1 < prof.size(); p++) {
        const Vector3 a = trackPointAt(s0, baseLat0 + side * prof[p].dOut, prof[p].y);
        const Vector3 b = trackPointAt(s0, baseLat0 + side * prof[p + 1].dOut, prof[p + 1].y);
        const Vector3 c = trackPointAt(s1, baseLat1 + side * prof[p].dOut, prof[p].y);
        const Vector3 d = trackPointAt(s1, baseLat1 + side * prof[p + 1].dOut, prof[p + 1].y);
        const float shade = (p % 2 == 1) ? 0.76f : 0.99f;
        if (side < 0.0) {
          armco.quadFlat(a, b, c, d, u0, prof[p].v, u1, prof[p + 1].v, shade, shade, shade * 1.03f);
        } else {
          armco.quadFlat(b, a, d, c, u0, prof[p + 1].v, u1, prof[p].v, shade, shade, shade * 1.03f);
        }
      }
    }
  }
  if (!armco.idx.empty()) {
    static MaterialPtr armcoMat = phong({
        .color = Color(0xdce3eb),
        .map = armcoSteelTex(),
        .vertexColors = true,
        .side = Side::Double,
        .specular = Color(0xb2becb),
        .shininess = 85.0,
    });
    auto armcoMesh = make<Mesh>(armco.buildGeo(), armcoMat);
    armcoMesh->name = "racing:armco";
    armcoMesh->castShadow = true;
    armcoMesh->receiveShadow = true;
    root->add(armcoMesh);
  }

  // 2. Galvanized I-beam ARMCO posts every 3.5 m + tall FIA catch-fence posts at corners & Karussell
  std::vector<Matrix4> postMats;
  std::vector<Matrix4> fencePostMats;
  for (double s = 0.0; s < track.totalLength; s += 3.5) {
    const TrackSample st = track.atArc(s);
    const double yaw = std::atan2(-st.tx, -st.tz);
    const bool highRisk = st.concreteInner || st.corridorCurvature > 0.0075 || s < 140.0 || s > track.totalLength - 90.0;
    for (const double side : {-1.0, 1.0}) {
      bool isPit = false;
      const double bLat = NuerburgringTrack::barrierLatAt(st, side, track.totalLength, nullptr, &isPit);
      if (isPit) continue;
      const Vector3 pt = trackPointAt(st, side * (bLat + 0.22), 0.50);
      Matrix4 m;
      Quaternion q;
      q.setFromEuler(Euler(0.0, yaw, NuerburgringTrack::surfaceBankAt(st, side * st.width * 0.5), Euler::YXZ));
      m.compose(pt, q, Vector3(1.0, 1.0, 1.0));
      postMats.push_back(m);
      if (highRisk && static_cast<int>(s / 3.5) % 2 == 0) {
        const Vector3 fpt = trackPointAt(st, side * (bLat + 0.55), 1.75);
        Matrix4 fm;
        fm.compose(fpt, q, Vector3(1.0, 1.0, 1.0));
        fencePostMats.push_back(fm);
      }
    }
  }
  if (!postMats.empty()) {
    static GeometryPtr postGeo = boxGeometry(0.11, 1.16, 0.14);
    static MaterialPtr postMat = phong({.color = Color(0x8a95a0), .specular = Color(0xd0dae4), .shininess = 62});
    auto postInst = make<InstancedMesh>(postGeo, postMat, static_cast<int>(postMats.size()));
    postInst->name = "racing:armcoPosts";
    postInst->castShadow = true;
    for (size_t i = 0; i < postMats.size(); i++) postInst->setMatrixAt(static_cast<int>(i), postMats[i]);
    postInst->instanceMatrix->needsUpdate();
    postInst->computeBoundingSphere();
    root->add(postInst);
  }
  if (!fencePostMats.empty()) {
    static GeometryPtr fPostGeo = boxGeometry(0.07, 3.5, 0.07);
    static MaterialPtr fPostMat = phong({.color = Color(0x7c8690), .specular = Color(0xb8c2cc), .shininess = 50});
    auto fInst = make<InstancedMesh>(fPostGeo, fPostMat, static_cast<int>(fencePostMats.size()));
    fInst->name = "racing:catchFencePosts";
    for (size_t i = 0; i < fencePostMats.size(); i++) fInst->setMatrixAt(static_cast<int>(i), fencePostMats[i]);
    fInst->instanceMatrix->needsUpdate();
    fInst->computeBoundingSphere();
    root->add(fInst);
  }

  // 3. Dense 2-row x 3-high FIA red-and-white stacked tire barriers placed EXACTLY on the
  //    physical collision barrier line (`barrierLatAt` + 0.45 m = torus outer face flush with collision wall!).
  std::vector<Matrix4> redTires, whiteTires;
  for (double s = 0.0; s < track.totalLength; s += 1.05) {
    const TrackSample st = track.atArc(s);
    for (const double side : {-1.0, 1.0}) {
      bool isTire = false, isPit = false;
      const double barLat = NuerburgringTrack::barrierLatAt(st, side, track.totalLength, &isTire, &isPit);
      if (!isTire || isPit) continue;
      const bool isRed = (static_cast<int>(s / 3.15) % 2 == 0);
      auto& target = isRed ? redTires : whiteTires;
      for (int row = 0; row < 2; row++) {
        const double latOff = side * (barLat + 0.45 + row * NuerburgringTrack::TIRE_BARRIER_ROW_STEP);
        for (int stack = 0; stack < 3; stack++) {
          const Vector3 pt = trackPointAt(st, latOff, 0.16 + stack * 0.29);
          Matrix4 m;
          m.makeTranslation(pt.x, pt.y, pt.z);
          target.push_back(m);
        }
      }
    }
  }
  static GeometryPtr tireRingGeo = torusGeometry(0.32, 0.135, 8, 16)->rotateX(PI * 0.5).shared_from_this();
  if (!redTires.empty()) {
    static MaterialPtr redTireMat = phong({.color = Color(0xc82022), .specular = Color(0x301818), .shininess = 18});
    auto inst = make<InstancedMesh>(tireRingGeo, redTireMat, static_cast<int>(redTires.size()));
    inst->name = "racing:tireBarriersRed";
    inst->castShadow = true;
    for (size_t i = 0; i < redTires.size(); i++) inst->setMatrixAt(static_cast<int>(i), redTires[i]);
    inst->instanceMatrix->needsUpdate();
    inst->computeBoundingSphere();
    root->add(inst);
  }
  if (!whiteTires.empty()) {
    static MaterialPtr whiteTireMat = phong({.color = Color(0xeeeee8), .specular = Color(0x383834), .shininess = 16});
    auto inst = make<InstancedMesh>(tireRingGeo, whiteTireMat, static_cast<int>(whiteTires.size()));
    inst->name = "racing:tireBarriersWhite";
    inst->castShadow = true;
    for (size_t i = 0; i < whiteTires.size(); i++) inst->setMatrixAt(static_cast<int>(i), whiteTires[i]);
    inst->instanceMatrix->needsUpdate();
    inst->computeBoundingSphere();
    root->add(inst);
  }

  // 4. Numbered 150 m / 100 m / 50 m FIA braking distance boards ahead of major braking zones (including T1 & Karussell!)
  auto boardsGroup = make<Group>();
  boardsGroup->name = "racing:brakingBoards";
  static MaterialPtr legMat = phong({.color = Color(0x9aa4ae), .specular = Color(0xd8e2ec), .shininess = 55});
  static MaterialPtr frameMat = lambert({.color = Color(0x20242a)});
  std::vector<double> cornerStarts;
  for (size_t i = 0; i < M; i++) {
    const double cPrev = std::abs(samples[(i + M - 1) % M].curvature);
    const double cCur = std::abs(samples[i].curvature);
    if ((cCur >= 0.0085 && cPrev < 0.0085) || (samples[i].concreteInner && !samples[(i + M - 1) % M].concreteInner)) {
      if (cornerStarts.empty() || std::abs(samples[i].s - cornerStarts.back()) > 175.0) {
        cornerStarts.push_back(samples[i].s);
      }
    }
  }
  // Guarantee braking boards on the main straight toward T1 (visible from the grid!)
  if (cornerStarts.empty() || cornerStarts.front() > 260.0) {
    cornerStarts.insert(cornerStarts.begin(), 210.0);
  }
  for (const double sCorner : cornerStarts) {
    const TrackSample sc = track.atArc(sCorner + 12.0);
    // Place on the outside/driver sightline side before turn-in (left for right-hander, right for left-hander)
    const double boardSide = (sc.curvature > 0.003) ? 1.0 : -1.0;
    for (const int distM : {150, 100, 50}) {
      const TrackSample st = track.atArc(sCorner - static_cast<double>(distM));
      // Never place a braking board inside the banked Karussell concrete bowl, pit opening, or overlapping a tire wall
      if (st.concreteInner || std::abs(st.bankRad) > 0.08) continue;
      if (boardSide > 0.0 && NuerburgringTrack::isPitOpening(st.s, track.totalLength)) continue;
      const double hw = st.width * 0.5;
      const double yaw = std::atan2(-st.tx, -st.tz);
      bool isTire = false, isPit = false;
      const double barLat = NuerburgringTrack::barrierLatAt(st, boardSide, track.totalLength, &isTire, &isPit);
      if (isPit || barLat - hw < 3.2) continue;  // keep markers clear of the concrete pit wall / funnel
      const double boardOff = isTire ? std::min(2.55, barLat - hw - 1.15) : 2.55;
      const Vector3 basePt = trackPointAt(st, boardSide * (hw + boardOff), 0.0);
      auto bGrp = make<Group>();
      bGrp->position.copy(basePt);
      bGrp->rotation.y = yaw;
      auto backing = make<Mesh>(boxGeometry(1.48, 0.96, 0.05), frameMat);
      backing->position.set(0, 1.20, -0.028);
      auto face = make<Mesh>(planeGeometry(1.42, 0.90), lambert({.color = Color(0xffffff), .map = brakingBoardTex(distM), .side = Side::Double}));
      face->position.set(0, 1.20, 0.004);
      auto l1 = make<Mesh>(boxGeometry(0.06, 1.50, 0.06), legMat);
      l1->position.set(-0.52, 0.75, -0.05);
      auto l2 = make<Mesh>(boxGeometry(0.06, 1.50, 0.06), legMat);
      l2->position.set(0.52, 0.75, -0.05);
      bGrp->add(backing, face, l1, l2);
      boardsGroup->add(bGrp);
    }
  }
  root->add(boardsGroup);

  // 5. Black/amber apex turn-in chevron boards on the outside approach to sharp corners (extra braking visibility!)
  auto chevronsGroup = make<Group>();
  chevronsGroup->name = "racing:cornerChevrons";
  static MaterialPtr chevBackMat = lambert({.color = Color(0x14171c)});
  static MaterialPtr chevAmberMat = basic({.color = Color(0xf5b418)});
  static MaterialPtr chevRedMat = basic({.color = Color(0xe62020)});
  for (const double sCorner : cornerStarts) {
    const TrackSample sc = track.atArc(sCorner + 8.0);
    const double side = (sc.curvature > 0.003) ? 1.0 : -1.0;
    for (const double back : {26.0, 14.0}) {
      const TrackSample st = track.atArc(sCorner - back);
      if (st.concreteInner || std::abs(st.bankRad) > 0.08) continue;
      if (side > 0.0 && NuerburgringTrack::isPitOpening(st.s, track.totalLength)) continue;
      const double hw = st.width * 0.5;
      const double yaw = std::atan2(-st.tx, -st.tz);
      bool isTire = false, isPit = false;
      const double barLat = NuerburgringTrack::barrierLatAt(st, side, track.totalLength, &isTire, &isPit);
      if (isPit || barLat - hw < 3.2) continue;  // keep markers clear of the concrete pit wall / funnel
      const double off = isTire ? std::min(1.65, std::max(0.9, barLat - hw - 1.35)) : 1.65;
      auto cGrp = make<Group>();
      cGrp->position.copy(trackPointAt(st, side * (hw + off), 0.0));
      cGrp->rotation.y = yaw;
      auto post = make<Mesh>(boxGeometry(0.08, 1.35, 0.08), legMat);
      post->position.set(0, 0.67, -0.04);
      auto board = make<Mesh>(boxGeometry(1.15, 0.62, 0.05), chevBackMat);
      board->position.set(0, 1.05, 0.0);
      // 3 angled direction chevrons pointing inward toward the turn
      for (int c = -1; c <= 1; c++) {
        auto stripe = make<Mesh>(boxGeometry(0.10, 0.44, 0.03), (c == 0) ? chevRedMat : chevAmberMat);
        stripe->position.set(c * 0.30, 1.05, 0.032);
        stripe->rotation.z = (side > 0.0) ? 0.55 : -0.55;
        cGrp->add(stripe);
      }
      cGrp->add(post, board);
      chevronsGroup->add(cGrp);
    }
  }
  root->add(chevronsGroup);
}

void RaceTrackRenderer::buildMarshalPosts(const NuerburgringTrack& track) {
  if (track.samples.empty()) return;
  auto grp = make<Group>();
  grp->name = "racing:marshalPosts";

  static MaterialPtr steelPostMat = phong({.color = Color(0xa6b0ba), .specular = Color(0xe0e8f0), .shininess = 60});
  static MaterialPtr orangeMat = lambert({.color = Color(0xe85a14)});
  static MaterialPtr whiteMat = lambert({.color = Color(0xf4f4ee)});
  static MaterialPtr darkFrame = lambert({.color = Color(0x1c2026)});
  static MaterialPtr ledGreenMat = basic({.color = Color(0x28f058)});
  static MaterialPtr flagYellowMat = lambert({.color = Color(0xf2cf1d), .side = Side::Double});
  static MaterialPtr flagGreenMat = lambert({.color = Color(0x20b848), .side = Side::Double});

  // Find Karussell entry & apex arc positions so MP 14 / MP 15 sit authentically at Caracciola-Karussell!
  double sKarStart = track.totalLength * 0.52;
  double sKarMid = track.totalLength * 0.56;
  for (size_t i = 0; i < track.samples.size(); i++) {
    if (track.samples[i].concreteInner) {
      sKarStart = track.samples[i].s;
      size_t j = i;
      while (j + 1 < track.samples.size() && track.samples[j + 1].concreteInner) j++;
      sKarMid = 0.5 * (track.samples[i].s + track.samples[j].s);
      break;
    }
  }

  struct PostSpec {
    double s;
    double side;
    int num;
    const char* name;
    bool yellowFlag;
  };
  const std::array<PostSpec, 8> posts = {{
      {58.0, -1.0, 1, "START-ZIEL", false},
      {track.totalLength * 0.12, 1.0, 3, "HATZENBACH", false},
      {track.totalLength * 0.25, -1.0, 6, "FLUGPLATZ", true},
      {track.totalLength * 0.36, 1.0, 9, "SCHWEDENKREUZ", false},
      {sKarStart - 16.0, 1.0, 14, "KARUSSELL", true},
      {sKarMid, -1.0, 15, "KARUSSELL APEX", true},
      {track.totalLength * 0.72, -1.0, 18, "BRUENNCHEN", false},
      {track.totalLength * 0.88, -1.0, 21, "DOETTINGER", false},
  }};

  for (const PostSpec& ps : posts) {
    const TrackSample st = track.atArc(ps.s);
    const double hw = st.width * 0.5;
    const double yaw = std::atan2(-st.tx, -st.tz);
    const Vector3 pt = trackPointAt(st, ps.side * (hw + 9.45), 0.0);

    auto post = make<Group>();
    post->position.copy(pt);
    // Face cleanly toward the track centerline
    post->rotation.y = yaw + (ps.side < 0.0 ? -PI * 0.5 : PI * 0.5);

    // Concrete base platform + steel shelter posts + FIA orange/white angled canopy roof
    auto pad = make<Mesh>(boxGeometry(2.6, 0.36, 1.8), darkFrame);
    pad->position.set(0, 0.18, 0);
    auto rearWall = make<Mesh>(boxGeometry(2.4, 2.35, 0.14), whiteMat);
    rearWall->position.set(0, 1.48, -0.78);
    auto orangeBand = make<Mesh>(boxGeometry(2.44, 0.42, 0.18), orangeMat);
    orangeBand->position.set(0, 1.15, -0.78);
    auto safetyRail = make<Mesh>(boxGeometry(2.45, 0.92, 0.10), orangeMat);
    safetyRail->position.set(0, 0.82, 0.76);
    auto roof = make<Mesh>(boxGeometry(2.85, 0.14, 2.15), orangeMat);
    roof->position.set(0, 2.74, 0.05);
    roof->rotation.x = 0.08;
    roof->castShadow = true;
    for (const double px : {-1.12, 1.12}) {
      auto col = make<Mesh>(boxGeometry(0.10, 2.55, 0.10), steelPostMat);
      col->position.set(px, 1.48, 0.74);
      post->add(col);
    }

    // Numbered STRECKENPOSTEN placard mounted high on the fascia facing oncoming traffic
    auto placard = make<Mesh>(planeGeometry(2.10, 0.76),
                              lambert({.color = Color(0xffffff), .map = makeMarshalSignTex(ps.num, ps.name), .side = Side::Double}));
    placard->position.set(0, 2.74, 1.14);
    post->add(pad, rearWall, orangeBand, safetyRail, roof, placard);

    // Digital LED FIA flag light panel + waving marshal flag pole
    auto ledBox = make<Mesh>(boxGeometry(0.66, 0.56, 0.14), darkFrame);
    ledBox->position.set(1.58, 2.15, 0.45);
    auto ledFace = make<Mesh>(planeGeometry(0.56, 0.44), ps.yellowFlag ? basic({.color = Color(0xffd020)}) : ledGreenMat);
    ledFace->position.set(1.58, 2.15, 0.53);
    auto pole = make<Mesh>(cylinderGeometry(0.025, 0.03, 2.9, 8), steelPostMat);
    pole->position.set(-1.38, 2.05, 0.65);
    auto flag = make<Mesh>(planeGeometry(0.86, 0.56), ps.yellowFlag ? flagYellowMat : flagGreenMat);
    flag->position.set(-1.38, 3.16, 1.05);
    flag->rotation.y = PI * 0.42;
    post->add(ledBox, ledFace, pole, flag);

    grp->add(post);
  }
  root->add(grp);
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
    // Refine against adjacent track stations (signed offset wrap-safe for negative off)
    const int64_t M = static_cast<int64_t>(samples.size());
    for (int off = -2; off <= 2; off++) {
      int64_t ii = (static_cast<int64_t>(bestI) + off) % M;
      if (ii < 0) ii += M;
      const size_t i = static_cast<size_t>(ii);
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
    outTrackY = NuerburgringTrack::surfaceY(st, lat);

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

    // Seamless blend: strictly below track and gravel (never pokes through Karussell dish!), smooth rise to Eifel hills
    if (outTrackDist <= hw + 9.4) {
      const double underDip = (outTrackDist < hw + 1.8) ? 0.52 : 0.18;
      return outTrackY - underDip;
    }
    const double blend = std::clamp((outTrackDist - (hw + 9.4)) / 50.0, 0.0, 1.0);
    const double smooth = blend * blend * (3.0 - 2.0 * blend);
    return (outTrackY - 0.16) * (1.0 - smooth) + naturalY * smooth;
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
    // Keep a clear footprint for the main grandstand (left) and pit complex (right) along the entire grid
    return (along > -76.0 && along < 54.0 && std::abs(lat) < 38.0);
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
  // C) Targeted dense Eifel conifer & broadleaf groves framing BOTH Start/Finish and Caracciola-Karussell ("Grüne Hölle"!)
  for (int k = 0; k < 170; k++) {
    const double wx = sf.x - 170.0 + rand01(rng) * 350.0;
    const double wz = sf.z - 290.0 + rand01(rng) * 350.0;
    if (inStartComplex(wx, wz)) continue;
    double dTrack = 0.0, ty = 0.0;
    const double wy = sampleEifel(wx, wz, dTrack, ty);
    if (dTrack < 18.0) continue;
    const double h = 11.0 + rand01(rng) * 12.0;
    const double v = 0.78 + rand01(rng) * 0.34;
    Color c;
    if (rand01(rng) < 0.68) {
      c.setRGB(v * 0.85, v * 1.00, v * 0.84);
      spruces.push_back({wx, wy - 0.30, wz, h, rand01(rng) * 2.0 * PI, c});
    } else {
      c.setRGB(v * 0.98, v * 1.05, v * 0.80);
      broadleafs.push_back({wx, wy - 0.25, wz, h * 0.92, rand01(rng) * 2.0 * PI, c});
    }
  }
  // D) Lush tall Eifel spruce wall hugging the Caracciola-Karussell inner & outer hillsides
  for (size_t i = 0; i < samples.size(); i++) {
    if (!samples[i].concreteInner) continue;
    const TrackSample& st = samples[i];
    const double hw = st.width * 0.5;
    for (const double side : {-1.0, 1.0}) {
      for (int layer = 0; layer < 3; layer++) {
        const double offset = hw + 13.0 + layer * 10.5 + rand01(rng) * 7.5;
        const double wx = st.x + st.rx * side * offset + (rand01(rng) - 0.5) * 7.0;
        const double wz = st.z + st.rz * side * offset + (rand01(rng) - 0.5) * 7.0;
        double dTrack = 0.0, ty = 0.0;
        const double wy = sampleEifel(wx, wz, dTrack, ty);
        if (dTrack < hw + 11.5) continue;
        const double h = 12.5 + rand01(rng) * 10.5;
        const double v = 0.74 + rand01(rng) * 0.34;
        Color c;
        if (rand01(rng) < 0.76) {
          c.setRGB(v * 0.82, v * 0.98, v * 0.82);
          spruces.push_back({wx, wy - 0.35, wz, h, rand01(rng) * 2.0 * PI, c});
        } else {
          c.setRGB(v * 0.96, v * 1.04, v * 0.78);
          broadleafs.push_back({wx, wy - 0.30, wz, h * 0.90, rand01(rng) * 2.0 * PI, c});
        }
      }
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

  // Prefer real CC0 3D European forest GLBs (tree_conifer / tree_broadleaf / tree_oak / tree_birch); fall back only if unavailable.
  if (!emitGlbForest(spruces, loadRtTreeSpecies("tree_conifer"), "eifelSpruce")) {
    static MaterialPtr spruceMat = makeFoliageMat(eifelSpruceBoughTex(), "rt-eifel-spruce");
    emitForestInst(spruces, eifelSpruceGeo(), spruceMat, "eifelSpruce");
  }
  const RtTreeSpecies& mapleTpl = loadRtTreeSpecies("tree_broadleaf");
  const RtTreeSpecies& oakTpl = loadRtTreeSpecies("tree_oak");
  const RtTreeSpecies& birchTpl = loadRtTreeSpecies("tree_birch");
  if (mapleTpl.loaded && oakTpl.loaded && broadleafs.size() >= 3) {
    std::vector<ForestTree> maples, oaks, birches;
    for (size_t i = 0; i < broadleafs.size(); i++) {
      const size_t bucket = birchTpl.loaded ? (i % 3u) : (i & 1u);
      if (bucket == 0) maples.push_back(broadleafs[i]);
      else if (bucket == 1) oaks.push_back(broadleafs[i]);
      else birches.push_back(broadleafs[i]);
    }
    emitGlbForest(maples, mapleTpl, "eifelMaple");
    emitGlbForest(oaks, oakTpl, "eifelOak");
    if (!birches.empty() && birchTpl.loaded) emitGlbForest(birches, birchTpl, "eifelBirch");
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

  const PbrPair phConcrete = loadRtPolyHavenPbr({"concrete_floor_02", "concrete_pavement"}, karussellConcreteTex());
  const PbrPair phPitAsph = loadRtPolyHavenPbr({"asphalt_04", "clean_asphalt"}, racingAsphaltTex());

  static MaterialPtr steelDark = phong({.color = Color(0x242a32), .specular = Color(0x707884), .shininess = 52});
  static MaterialPtr steelLight = phong({.color = Color(0xc2cad2), .specular = Color(0xffffff), .shininess = 68});
  // Architectural concrete with crisp micro-grain for walls/grandstand (avoid stretched muddy noise on tall vertical faces)
  MaterialPtr concreteMat = phong({.color = Color(0xd0d4da), .map = phConcrete.albedo, .specular = Color(0x282c30), .shininess = 16.0});
  MaterialPtr concreteDark = makeNormalMappedPhong(phPitAsph, "rt-pit-apron", Color(0x363b42), 20.0, false, false);
  static MaterialPtr archWallMat = phong({.color = Color(0xdce0e5), .specular = Color(0x30343a), .shininess = 22.0});
  static MaterialPtr redAccent = phong({.color = Color(0xc81e24), .specular = Color(0x552222), .shininess = 32});
  static MaterialPtr whiteMat = phong({.color = Color(0xf2f2ec), .specular = Color(0x40403c), .shininess = 26});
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

  // --- B. NÜRBURGRING steel truss gantry + Overhead Digital Lap/Sector Board + 5 Glowing LED Start Light Pods ---
  for (const double sx : {-span * 0.5, span * 0.5}) {
    auto plinth = make<Mesh>(boxGeometry(1.18, 0.78, 1.48), concreteMat);
    plinth->position.set(sx, 0.39, 0.0);
    auto plinthTrim = make<Mesh>(boxGeometry(1.22, 0.14, 1.52), redAccent);
    plinthTrim->position.set(sx, 0.76, 0.0);
    complex->add(plinth, plinthTrim);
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

  // Overhead Digital Lap / Sector LED Matrix Board mounted atop the Start/Finish gantry!
  timingBoardCanvas_ = std::make_unique<Canvas>(768, 128);
  timingBoardTex_ = canvasTexture(*timingBoardCanvas_);
  timingBoardTex_->srgb = true;
  timingBoardTex_->anisotropy = 4;
  auto boardHousing = make<Mesh>(boxGeometry(7.6, 1.28, 0.38), steelDark);
  boardHousing->position.set(0, 8.05, 0.12);
  boardHousing->castShadow = true;
  auto boardRedTrim = make<Mesh>(boxGeometry(7.66, 0.08, 0.42), redAccent);
  boardRedTrim->position.set(0, 8.68, 0.12);
  MaterialPtr boardScreenMat = basic({.color = Color(0xffffff), .map = timingBoardTex_});
  auto boardFront = make<Mesh>(planeGeometry(7.32, 1.12), boardScreenMat);
  boardFront->position.set(0, 8.05, 0.325);
  auto boardBack = make<Mesh>(planeGeometry(7.32, 1.12), boardScreenMat);
  boardBack->position.set(0, 8.05, -0.085);
  boardBack->rotation.y = PI;
  complex->add(boardHousing, boardRedTrim, boardFront, boardBack);

  // 5 hooded F1/GT starting-light pods beneath the gantry (2 bright LED lenses + additive radial glow halos each!)
  auto lightRail = make<Mesh>(boxGeometry(6.2, 0.16, 0.22), steelDark);
  lightRail->position.set(0, 5.36, 0.48);
  complex->add(lightRail);
  startLightMats_.clear();
  startLightHaloMats_.clear();
  for (int l = 0; l < 5; l++) {
    const double px = (l - 2) * 1.18;
    auto pod = make<Mesh>(boxGeometry(0.46, 0.84, 0.36), steelDark);
    pod->position.set(px, 4.90, 0.48);
    auto visorTop = make<Mesh>(boxGeometry(0.50, 0.05, 0.30), steelDark);
    visorTop->position.set(px, 5.32, 0.67);
    auto visorMid = make<Mesh>(boxGeometry(0.48, 0.04, 0.24), steelDark);
    visorMid->position.set(px, 4.90, 0.65);
    complex->add(pod, visorTop, visorMid);

    std::vector<MaterialPtr> podMats;
    std::vector<MaterialPtr> podHaloMats;
    for (const double ly : {5.10, 4.70}) {
      MaterialPtr lMat = basic({.color = Color(0x281212)});
      auto lens = make<Mesh>(cylinderGeometry(0.135, 0.135, 0.05, 16)->rotateX(PI * 0.5).shared_from_this(), lMat);
      lens->position.set(px, ly, 0.665);
      // Additive luminous LED bloom halo right in front of each starting light lens
      MaterialPtr hMat = basic({
          .color = Color(0x000000),
          .map = ledGlowHaloTex(),
          .transparent = true,
          .opacity = 0.0,
          .depthWrite = false,
          .blending = Blending::Additive,
      });
      auto halo = make<Mesh>(planeGeometry(0.68, 0.68), hMat);
      halo->position.set(px, ly, 0.705);
      halo->renderOrder = 4;
      complex->add(lens, halo);
      podMats.push_back(lMat);
      podHaloMats.push_back(hMat);
    }
    startLightMats_.push_back(std::move(podMats));
    startLightHaloMats_.push_back(std::move(podHaloMats));
  }

  // --- C. Tiered covered main grandstand (left of start/finish & full starting grid) ---
  auto grand = make<Group>();
  grand->name = "racing:grandstand";
  const double gx = -hw - 12.2;
  const double gLen = 86.0;
  const double gzCenter = 24.0;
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

  // Rear wall, architectural ribbed end gables with tinted VIP glass fascia band, and cantilevered roof steel columns
  auto backWall = make<Mesh>(boxGeometry(0.6, 11.2, gLen), archWallMat);
  backWall->position.set(-5.2, 5.6, 0);
  backWall->castShadow = true;
  grand->add(backWall);
  for (const double ez : {-gLen * 0.5, gLen * 0.5}) {
    const double outSign = (ez > 0.0) ? 1.0 : -1.0;
    // Lower structural wall up to VIP lounge sill (6.6 m) + upper spandrel beam (8.4..9.4 m)
    auto sideLower = make<Mesh>(boxGeometry(10.6, 6.6, 0.42), archWallMat);
    sideLower->position.set(-0.2, 3.3, ez);
    auto sideUpper = make<Mesh>(boxGeometry(10.6, 1.05, 0.44), archWallMat);
    sideUpper->position.set(-0.2, 8.75, ez);
    auto sideRed = make<Mesh>(boxGeometry(10.72, 0.38, 0.48), redAccent);
    sideRed->position.set(-0.2, 6.45, ez);
    auto sideRedTop = make<Mesh>(boxGeometry(10.72, 0.28, 0.48), redAccent);
    sideRedTop->position.set(-0.2, 9.20, ez);
    // Narrow tinted panoramic VIP glass fascia band near the top (6.6..8.25 m) with recessed dark interior backing
    auto vipBacking = make<Mesh>(boxGeometry(10.1, 1.62, 0.16), garageDark);
    vipBacking->position.set(-0.2, 7.42, ez - outSign * 0.12);
    auto vipGlass = make<Mesh>(boxGeometry(10.2, 1.56, 0.08), glassMat);
    vipGlass->position.set(-0.2, 7.42, ez + outSign * 0.14);
    auto vipGlow = make<Mesh>(boxGeometry(9.6, 0.14, 0.12), bayGlow);
    vipGlow->position.set(-0.2, 8.05, ez - outSign * 0.02);
    grand->add(sideLower, sideUpper, sideRed, sideRedTop, vipBacking, vipGlass, vipGlow);

    // 6 crisp vertical structural concrete ribs/columns breaking up the side gable wall + glass mullions!
    for (int r = 0; r < 6; r++) {
      const double rx = -5.1 + r * (9.8 / 5.0);
      auto rib = make<Mesh>(boxGeometry(0.36, 9.35, 0.64), concreteMat);
      rib->position.set(rx, 4.68, ez);
      rib->castShadow = true;
      auto mullion = make<Mesh>(boxGeometry(0.10, 1.62, 0.14), steelDark);
      mullion->position.set(rx, 7.42, ez + outSign * 0.20);
      grand->add(rib, mullion);
    }
    // Mid-height architectural concrete shadow reveal molding
    auto midLedge = make<Mesh>(boxGeometry(10.70, 0.22, 0.56), concreteMat);
    midLedge->position.set(-0.2, 3.45, ez);
    grand->add(midLedge);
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
  const double pitWallX = hw + NuerburgringTrack::PIT_WALL_INNER + 0.29;
  const double pitBldgX = hw + 15.2;
  const double pitLen = 76.0;
  pit->position.set(0.0, 0.0, 20.0);

  // Concrete pit-lane apron slab (covers gravel and grass cleanly with zero gaps!)
  auto apron = make<Mesh>(boxGeometry(16.5, 0.12, pitLen + 18.0), concreteDark);
  apron->position.set(hw + 10.2, 0.02, 0.0);
  apron->receiveShadow = true;
  // Yellow pit-lane guide stripe
  static MaterialPtr pitLineMat = lambert({.color = Color(0xe8be2e)});
  auto pitLaneLine = make<Mesh>(boxGeometry(0.18, 0.02, pitLen + 12.0), pitLineMat);
  pitLaneLine->position.set(hw + 6.4, 0.09, 0.0);
  // Concrete pit wall with red/white safety cap + catch-fence posts + 3 team telemetry pit-wall canopies
  auto pitWall = make<Mesh>(boxGeometry(0.58, 1.10, pitLen + 4.0), concreteMat);
  pitWall->position.set(pitWallX, 0.55, 0.0);
  pitWall->castShadow = true;
  auto pitWallCap = make<Mesh>(boxGeometry(0.62, 0.14, pitLen + 4.0), redAccent);
  pitWallCap->position.set(pitWallX, 1.14, 0.0);
  pit->add(apron, pitLaneLine, pitWall, pitWallCap);
  for (int fp = -6; fp <= 6; fp++) {
    auto post = make<Mesh>(boxGeometry(0.08, 2.9, 0.08), steelLight);
    post->position.set(pitWallX + 0.18, 2.45, fp * 5.0);
    pit->add(post);
  }
  // Horizontal catch-fence tension cables along the pit wall
  for (const double cy : {1.75, 2.45, 3.15, 3.75}) {
    auto cable = make<Mesh>(boxGeometry(0.025, 0.025, pitLen + 2.0), steelLight);
    cable->position.set(pitWallX + 0.18, cy, 0.0);
    pit->add(cable);
  }
  // 3 race-engineer pit-wall timing stands with glowing telemetry monitors
  static MaterialPtr monitorGlow = basic({.color = Color(0x40d4ff)});
  for (const double standZ : {-16.0, 2.0, 20.0}) {
    auto desk = make<Mesh>(boxGeometry(1.15, 1.12, 3.6), steelDark);
    desk->position.set(pitWallX + 1.05, 0.56, standZ);
    auto canopy = make<Mesh>(boxGeometry(1.65, 0.12, 4.1), redAccent);
    canopy->position.set(pitWallX + 1.15, 2.45, standZ);
    for (const double dz : {-1.8, 1.8}) {
      auto leg = make<Mesh>(boxGeometry(0.08, 2.4, 0.08), steelLight);
      leg->position.set(pitWallX + 1.75, 1.20, standZ + dz);
      pit->add(leg);
    }
    for (int m = -1; m <= 1; m++) {
      auto mon = make<Mesh>(boxGeometry(0.06, 0.34, 0.54), monitorGlow);
      mon->position.set(pitWallX + 0.85, 1.38, standZ + m * 0.95);
      pit->add(mon);
    }
    pit->add(desk, canopy);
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
  auto towerCore = make<Mesh>(boxGeometry(4.8, 12.8, 5.2), archWallMat);
  towerCore->position.set(0.6, 6.4, 0.0);
  towerCore->castShadow = true;
  // Architectural vertical corner pilasters + horizontal tinted ribbon windows on Race Control Tower shaft
  for (const double cx : {-1.85, 3.05}) {
    for (const double cz : {-2.65, 2.65}) {
      auto pil = make<Mesh>(boxGeometry(0.38, 12.6, 0.38), concreteMat);
      pil->position.set(cx, 6.3, cz);
      tower->add(pil);
    }
  }
  for (const double wy : {4.2, 6.8}) {
    auto tWin = make<Mesh>(boxGeometry(4.92, 1.15, 4.4), glassMat);
    tWin->position.set(0.6, wy, 0.0);
    tower->add(tWin);
  }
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

void RaceTrackRenderer::buildSkidMarkPool() {
  skidQuads_ = 0;
  skidHead_ = 0;
  skidPrev_ = {};
  skidPos_ = attr(std::vector<float>(MAX_SKID_QUADS * 4 * 3, 0.0f), 3);
  skidCol_ = attr(std::vector<float>(MAX_SKID_QUADS * 4 * 4, 0.0f), 4);
  skidPos_->setDynamic();
  skidCol_->setDynamic();

  std::vector<uint32_t> idx;
  idx.reserve(MAX_SKID_QUADS * 6);
  for (int q = 0; q < MAX_SKID_QUADS; q++) {
    const uint32_t b = static_cast<uint32_t>(q * 4);
    idx.insert(idx.end(), {b, b + 1, b + 2, b + 1, b + 3, b + 2});
  }

  skidGeo_ = make<BufferGeometry>();
  skidGeo_->setAttribute("position", skidPos_);
  skidGeo_->setAttribute("aCol", skidCol_);
  skidGeo_->setIndex(idx);
  skidGeo_->setDrawRange(0, 0);

  const char* const VS = R"GLSL(
attribute vec4 aCol;
varying vec4 vCol;
#include <fog_pars_vertex>
void main() {
  vec4 mvPosition = modelViewMatrix * vec4(position, 1.0);
  gl_Position = projectionMatrix * mvPosition;
  vCol = aCol;
  #include <fog_vertex>
}
)GLSL";
  const char* const FS = R"GLSL(
varying vec4 vCol;
#include <fog_pars_fragment>
void main() {
  if (vCol.a <= 0.01) discard;
  gl_FragColor = vCol;
  #include <tonemapping_fragment>
  #include <colorspace_fragment>
  #include <fog_fragment>
}
)GLSL";

  MaterialPtr mat = shaderMaterial(VS, FS, {}, {
      .transparent = true,
      .side = Side::Double,
      .depthWrite = false,
      .fog = true,
      .polygonOffset = true,
      .polygonOffsetFactor = -2,
      .polygonOffsetUnits = -4,
  });
  skidMesh_ = make<Mesh>(skidGeo_, mat);
  skidMesh_->name = "racing:skidMarks";
  skidMesh_->frustumCulled = false;
  skidMesh_->renderOrder = 2;
  skidMesh_->visible = false;
  root->add(skidMesh_);
}

void RaceTrackRenderer::updateSkidMarks(const RacingSession& session, const Vehicle& v) {
  if (!skidGeo_ || !skidMesh_) return;
  const double rightX = std::cos(v.yaw);
  const double rightZ = -std::sin(v.yaw);
  const double fwdX = -std::sin(v.yaw);
  const double fwdZ = -std::cos(v.yaw);
  const double halfT = v.spec.track * 0.5;
  const double halfWb = v.spec.wheelbase * 0.5;
  const double stripHalfW = 0.168;
  bool dirty = false;

  for (int i = 0; i < 4; i++) {
    const size_t wi = static_cast<size_t>(i);
    const WheelState& wh = v.wheels[wi];
    const double wheelIntensity = std::max(
        (i >= 2 ? session.drift.skidIntensity : session.drift.skidIntensity * 0.42),
        (wh.skid > 0.25 && v.speed > 3.0) ? std::clamp((wh.skid - 0.20) * 1.25, 0.0, 1.0) : 0.0);

    if (wheelIntensity < 0.14 || (!wh.contact && session.drift.skidIntensity < 0.20)) {
      skidPrev_[wi].active = false;
      continue;
    }

    // Compute world tire contact patch (prefer WheelState::hx/hz if populated, otherwise derive from vehicle pose)
    double wx = wh.hx;
    double wz = wh.hz;
    if (std::hypot(wx - v.pos[0], wz - v.pos[2]) > 4.5 || (wx == 0.0 && wz == 0.0)) {
      const double sx = (i % 2 == 0) ? -halfT : halfT;
      const double sz = (i < 2) ? halfWb : -halfWb;
      wx = v.pos[0] + rightX * sx + fwdX * sz;
      wz = v.pos[2] + rightZ * sx + fwdZ * sz;
    }
    const TrackProjection proj = session.track.project(wx, wz, session.playerHint);
    const double wy = proj.y + 0.028;
    const double alpha = std::clamp(wheelIntensity * 0.92, 0.22, 0.92);

    WheelSkidPrev& prev = skidPrev_[wi];
    if (!prev.active) {
      prev = {true, wx, wy, wz, rightX, rightZ, alpha};
      continue;
    }
    const double segDist = std::hypot(wx - prev.x, wz - prev.z);
    if (segDist < 0.22) continue;
    if (segDist > 4.5) {
      prev = {true, wx, wy, wz, rightX, rightZ, alpha};
      continue;
    }

    // Perpendicular to tire travel direction for crisp ribbon edges
    const double dirX = (wx - prev.x) / segDist;
    const double dirZ = (wz - prev.z) / segDist;
    const double pRx = -dirZ;
    const double pRz = dirX;

    const int q = skidHead_;
    skidHead_ = (skidHead_ + 1) % MAX_SKID_QUADS;
    skidQuads_ = std::min(MAX_SKID_QUADS, skidQuads_ + 1);

    const size_t vBase = static_cast<size_t>(q) * 4;
    const std::array<std::array<double, 3>, 4> pts = {{
        {prev.x - prev.rx * stripHalfW, prev.y, prev.z - prev.rz * stripHalfW},
        {prev.x + prev.rx * stripHalfW, prev.y, prev.z + prev.rz * stripHalfW},
        {wx - pRx * stripHalfW, wy, wz - pRz * stripHalfW},
        {wx + pRx * stripHalfW, wy, wz + pRz * stripHalfW},
    }};
    const std::array<double, 4> alphas = {prev.alpha, prev.alpha, alpha, alpha};
    for (size_t k = 0; k < 4; k++) {
      const size_t pi = (vBase + k) * 3;
      const size_t ci = (vBase + k) * 4;
      skidPos_->f32[pi + 0] = static_cast<float>(pts[k][0]);
      skidPos_->f32[pi + 1] = static_cast<float>(pts[k][1]);
      skidPos_->f32[pi + 2] = static_cast<float>(pts[k][2]);
      skidCol_->f32[ci + 0] = 0.035f;
      skidCol_->f32[ci + 1] = 0.035f;
      skidCol_->f32[ci + 2] = 0.040f;
      skidCol_->f32[ci + 3] = static_cast<float>(alphas[k]);
    }

    prev = {true, wx, wy, wz, pRx, pRz, alpha};
    dirty = true;
  }

  if (dirty) {
    skidGeo_->setDrawRange(0, skidQuads_ * 6);
    skidPos_->needsUpdate();
    skidCol_->needsUpdate();
    skidMesh_->visible = skidQuads_ > 0;
  }
}

void RaceTrackRenderer::buildSmokePool() {
  smokePool_.assign(MAX_SMOKE, SmokeSlot{});
  smokeLive_ = 0;
  smokeNext_ = 0;

  smokePos_ = attr(std::vector<float>(MAX_SMOKE * 3, 0.0f), 3);
  smokeSize_ = attr(std::vector<float>(MAX_SMOKE, 0.0f), 1);
  smokeAlpha_ = attr(std::vector<float>(MAX_SMOKE, 0.0f), 1);
  smokeRot_ = attr(std::vector<float>(MAX_SMOKE, 0.0f), 1);
  smokeShade_ = attr(std::vector<float>(MAX_SMOKE, 0.92f), 1);
  smokePos_->setDynamic();
  smokeSize_->setDynamic();
  smokeAlpha_->setDynamic();
  smokeRot_->setDynamic();
  smokeShade_->setDynamic();

  smokeGeo_ = make<BufferGeometry>();
  smokeGeo_->setAttribute("position", smokePos_);
  smokeGeo_->setAttribute("aSize", smokeSize_);
  smokeGeo_->setAttribute("aAlpha", smokeAlpha_);
  smokeGeo_->setAttribute("aRot", smokeRot_);
  smokeGeo_->setAttribute("aShade", smokeShade_);
  smokeGeo_->setDrawRange(0, 0);

  smokeViewH_ = uniform(720.0);
  const char* const VS = R"GLSL(
attribute float aSize;
attribute float aAlpha;
attribute float aRot;
attribute float aShade;
uniform float uViewH;
varying float vAlpha;
varying float vRot;
varying float vShade;
#include <fog_pars_vertex>
void main() {
  vec4 mvPosition = modelViewMatrix * vec4(position, 1.0);
  gl_Position = projectionMatrix * mvPosition;
  gl_PointSize = clamp(aSize * projectionMatrix[1][1] * 0.5 * uViewH / max(-mvPosition.z, 0.2), 0.0, 540.0);
  vAlpha = aAlpha;
  vRot = aRot;
  vShade = aShade;
  #include <fog_vertex>
}
)GLSL";

  const char* const FS = R"GLSL(
uniform sampler2D uSmokeTex;
varying float vAlpha;
varying float vRot;
varying float vShade;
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
  vec3 tint = mix(vec3(0.84, 0.86, 0.90), vec3(0.99, 0.99, 1.00), vShade);
  gl_FragColor = vec4(texel.rgb * tint, a);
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
  const double rightX = std::cos(v.yaw);
  const double rightZ = -std::sin(v.yaw);
  const double fwdX = -std::sin(v.yaw);
  const double fwdZ = -std::cos(v.yaw);
  const double halfT = v.spec.track * 0.5;
  const double halfWb = v.spec.wheelbase * 0.5;

  if (session.drift.smokeIntensity > 0.10) {
    smokeAccum_ += h * (56.0 * session.drift.smokeIntensity);
    while (smokeAccum_ >= 1.0) {
      smokeAccum_ -= 1.0;
      for (const int wi : {2, 3, 0, 1}) {
        const double wSmoke = session.drift.wheelSmoke[static_cast<size_t>(wi)];
        if (wi < 2 && wSmoke < 0.25) continue;
        if (wi >= 2 && wSmoke < 0.10) continue;
        const WheelState& wh = v.wheels[static_cast<size_t>(wi)];
        double wx = wh.hx, wy = wh.hy - v.spec.wheelRadius + 0.20, wz = wh.hz;
        if (std::hypot(wx - v.pos[0], wz - v.pos[2]) > 4.5 || (wx == 0.0 && wz == 0.0)) {
          const double sx = (wi % 2 == 0) ? -halfT : halfT;
          const double sz = (wi < 2) ? halfWb : -halfWb;
          wx = v.pos[0] + rightX * sx + fwdX * sz;
          wz = v.pos[2] + rightZ * sx + fwdZ * sz;
          wy = session.track.project(wx, wz, session.playerHint).y + 0.20;
        }
        // Spawn 2 layered volumetric puffs per rear tire (dense bright tire-arch core + billowing trailing plume!)
        const int layers = (wi >= 2) ? 2 : 1;
        for (int ly = 0; ly < layers; ly++) {
          SmokeSlot* sl = nullptr;
          if (smokeLive_ < MAX_SMOKE) sl = &smokePool_[static_cast<size_t>(smokeLive_++)];
          else {
            sl = &smokePool_[static_cast<size_t>(smokeNext_)];
            smokeNext_ = (smokeNext_ + 1) % MAX_SMOKE;
          }
          const bool plume = (ly == 1);
          sl->x = wx + (rand01(rng_) - 0.5) * (plume ? 0.52 : 0.22);
          sl->y = wy + (plume ? (0.14 + rand01(rng_) * 0.26) : (0.04 + rand01(rng_) * 0.12));
          sl->z = wz + (rand01(rng_) - 0.5) * (plume ? 0.52 : 0.22);
          sl->vx = (rand01(rng_) - 0.5) * 1.6 - v.vel[0] * (plume ? 0.04 : 0.01);
          sl->vy = (plume ? 0.95 : 0.45) + rand01(rng_) * 0.85;
          sl->vz = (rand01(rng_) - 0.5) * 1.6 - v.vel[2] * (plume ? 0.04 : 0.01);
          sl->age = 0.0;
          sl->life = (plume ? 1.55 : 0.95) + rand01(rng_) * 0.75;
          sl->size0 = (plume ? 0.92 : 0.62) + 0.38 * wSmoke;
          sl->size1 = (plume ? 4.30 : 2.35) + 1.55 * wSmoke;
          sl->rot = rand01(rng_) * 2.0 * PI;
          sl->rotVel = (rand01(rng_) - 0.5) * 1.1;
          sl->shade = 0.65 + rand01(rng_) * 0.35;
        }
      }
    }
  }

  int n = 0;
  for (int i = 0; i < smokeLive_; i++) {
    SmokeSlot& p = smokePool_[static_cast<size_t>(i)];
    p.age += h;
    if (p.age >= p.life) continue;
    const double drag = std::exp(-h * 1.25);
    p.vx *= drag;
    p.vz *= drag;
    p.vy = p.vy * std::exp(-h * 0.60) + 0.24 * h;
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
    smokeSize_->f32[ui] = static_cast<float>(p.size0 + (p.size1 - p.size0) * std::pow(t, 0.55));
    smokeAlpha_->f32[ui] = static_cast<float>(0.84 * std::min(1.0, t * 9.0) * std::pow(1.0 - t, 1.15));
    smokeRot_->f32[ui] = static_cast<float>(p.rot);
    smokeShade_->f32[ui] = static_cast<float>(p.shade);
  }
  smokeGeo_->setDrawRange(0, n);
  for (const AttrPtr& a : {smokePos_, smokeSize_, smokeAlpha_, smokeRot_, smokeShade_}) a->needsUpdate();
  smokePoints_->visible = n > 0;
}

void RaceTrackRenderer::updateTimingBoard(const RacingSession& session, double now) {
  if (!timingBoardCanvas_ || !timingBoardTex_) return;
  if (now - lastTimingUpdate_ < 0.22 && !lastTimingText_.empty()) return;

  char topLine[96];
  char botLine[96];
  if (session.countdown > 0.0) {
    std::snprintf(topLine, sizeof topLine, "START SEQUENCE | LIGHTS %d/5", std::clamp(session.startLightsLit, 0, 5));
    std::snprintf(botLine, sizeof botLine, "LAP 1/%d   S1 --.--   S2 --.--   S3 --.--", session.totalLaps);
  } else if (session.kind == RaceKind::Drift) {
    std::snprintf(topLine, sizeof topLine, "DRIFT MODE | %.0f PTS | x%.1f", session.drift.totalScore, session.drift.multiplier);
    std::snprintf(botLine, sizeof botLine, "ANGLE %.0f DEG   BEST %.0f   NORDSCHLEIFE", session.drift.angleDeg, session.drift.bestChain);
  } else {
    const int mins = static_cast<int>(session.raceTime) / 60;
    const double rem = session.raceTime - mins * 60.0;
    std::snprintf(topLine, sizeof topLine, "P%d   LAP %d/%d   TIME %d:%05.2f%s",
                  session.playerPosition, std::min(session.playerLap, session.totalLaps), session.totalLaps, mins, rem,
                  session.playerDrafting ? "  SLIP!" : "");
    std::snprintf(botLine, sizeof botLine, "SECTOR S%d   S1 %.1f   S2 %.1f   S3 %.1f",
                  session.currentSector + 1, session.sectorTimes[0], session.sectorTimes[1], session.sectorTimes[2]);
  }
  const std::string combined = std::string(topLine) + "|" + botLine;
  if (combined == lastTimingText_) return;
  lastTimingText_ = combined;
  lastTimingUpdate_ = now;

  Ctx2D g = timingBoardCanvas_->getContext2D();
  g.fillStyle("#090c10");
  g.fillRect(0, 0, 768, 128);
  g.strokeStyle("#c41e24");
  g.lineWidth(5);
  g.strokeRect(4, 4, 760, 120);
  g.textAlign("center");
  g.textBaseline("middle");
  g.font("700 38px monospace");
  g.fillStyle(session.countdown <= 0.0 && session.goDisplayTimer > 0.0 ? "#36f06a" :
              (session.countdown > 0.0 ? "#ff3028" : "#ffbe28"));
  g.fillText(topLine, 384, 44);
  g.font("700 26px monospace");
  g.fillStyle("#36f06a");
  g.fillText(botLine, 384, 92);
  timingBoardTex_->needsUpdate();
}

void RaceTrackRenderer::update(const RacingSession& session, const Vehicle& v, double dt, double now) {
  if (!session.active) return;

  // 1. Update 5 F1/GT start light pods + glowing additive halos (1..5 blazing red lights -> crisp green GO flash!)
  const bool goActive = (session.startLightsLit < 0) && (session.countdown <= 0.0);
  const bool greenFlash = goActive && (session.goDisplayTimer > 0.0);
  for (size_t i = 0; i < startLightMats_.size(); i++) {
    const bool isRed = (session.startLightsLit > 0) && (static_cast<int>(i) < session.startLightsLit);
    const int hex = isRed ? 0xff1e16 : (greenFlash ? 0x26f552 : 0x241010);
    const int haloHex = isRed ? 0xff2818 : (greenFlash ? 0x22ff55 : 0x000000);
    const double haloOp = isRed ? 0.95 : (greenFlash ? 0.90 : 0.0);
    for (const MaterialPtr& m : startLightMats_[i]) {
      if (m) m->color.setHex(hex);
    }
    if (i < startLightHaloMats_.size()) {
      for (const MaterialPtr& hm : startLightHaloMats_[i]) {
        if (hm) {
          hm->color.setHex(haloHex);
          hm->opacity = haloOp;
        }
      }
    }
  }
  updateTimingBoard(session, now);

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
    const double localBank = NuerburgringTrack::surfaceBankAt(st, b.targetLat);
    const double pitch = slopePitch * std::cos(dy) - localBank * std::sin(dy);
    const double roll = localBank * std::cos(dy) + slopePitch * std::sin(dy);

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

  // 3. Dynamic dark rubber drift skid marks + volumetric white-grey tire smoke plumes
  updateSkidMarks(session, v);
  updateSmokePool(session, v, dt);
}

}  // namespace fs
