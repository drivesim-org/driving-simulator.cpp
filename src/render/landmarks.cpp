// SPDX-License-Identifier: AGPL-3.0-only
#include "render/landmarks.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <unordered_set>

#include "engine/gltf.h"
#include "platform/json.h"
#include "render/props.h"
#include "render/skinmat.h"
#include "render/tiles.h"
#include "render/transit.h"
#include "render/vehiclestream.h"
#include "world/tilefmt.h"

namespace fs {

struct LandmarkRenderer::MaskHook {
  std::function<bool(const std::string&, double, double, double)> prev;
  std::weak_ptr<MaskState> state;

  bool operator()(const std::string& layer, double x, double y, double z) const {
    if (prev && prev(layer, x, y, z)) return true;
    if (const std::shared_ptr<MaskState> s = state.lock()) {
      if (layer == "bldg") return s->contains(x, z);
      if (layer == "ground" || layer == "mark") return s->containsGround(x, z);
      if (layer == "struct") return s->containsStruct(x, y, z);
    }
    return false;
  }
};

struct LandmarkRenderer::DetailMaskHook {
  std::function<bool(double, double, double, double, double, double)> prev;
  std::weak_ptr<MaskState> state;

  bool operator()(double x, double y, double z, double nx, double ny, double nz) const {
    if (prev && prev(x, y, z, nx, ny, nz)) return true;
    if (const std::shared_ptr<MaskState> s = state.lock()) return s->contains(x, z);
    return false;
  }
};

namespace {

constexpr double DEG_TO_RAD = 3.14159265358979323846 / 180.0;
constexpr double ZIGZAG_STROKE_W = 0.15;
constexpr double ZIGZAG_LIFT_Y = 0.016;
constexpr double TACTILE_LIFT_Y = 0.012;

bool isAbsoluteUrl(const std::string& s) {
  return s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0;
}

std::string ensureTrailingSlash(std::string s) {
  if (!s.empty() && s.back() != '/') s.push_back('/');
  return s;
}

std::string joinUrl(const std::string& base, const std::string& rel) {
  if (rel.empty() || isAbsoluteUrl(rel)) return rel;
  if (base.empty()) return rel;
  std::string out = base;
  if (out.back() == '/' && rel.front() == '/') out.pop_back();
  else if (out.back() != '/' && rel.front() != '/') out.push_back('/');
  out += rel;
  return out;
}

#ifndef __EMSCRIPTEN__
bool readLocalFileBytes(const std::string& path, Bytes& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open()) return false;
  const std::streamsize sz = in.tellg();
  if (sz <= 12 || sz > 64 * 1024 * 1024) return false;
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(sz));
  return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz));
}
#endif

using SharedTexMap = std::unordered_map<uint64_t, std::weak_ptr<Texture>>;

uint64_t hashImageBytes(const Bytes& b, bool srgb) {
  uint64_t h = 14695981039346656037ull;
  for (uint8_t byte : b) {
    h ^= static_cast<uint64_t>(byte);
    h *= 1099511628211ull;
  }
  h ^= static_cast<uint64_t>(b.size()) * 0x9e3779b97f4a7c15ull;
  if (srgb) h ^= 0xa5a5a5a55a5a5a5aull;
  return h;
}

TexturePtr getOrMakeSharedTex(const std::shared_ptr<SharedTexMap>& cache, const gltf::Image& img, bool srgb,
                              const TexturePtr& fallback = nullptr) {
  if (!cache || img.bytes.empty()) return fallback;
  const uint64_t key = hashImageBytes(img.bytes, srgb);
  if (auto it = cache->find(key); it != cache->end()) {
    if (TexturePtr existing = it->second.lock()) return existing;
  }
  TexturePtr t = fallback ? fallback : gltf::mapTexture(img);
  if (t) {
    t->srgb = srgb;
    t->anisotropy = 4;
    t->releaseSourceAfterUpload = true;
    (*cache)[key] = t;
  }
  return t;
}

/** Clean PBR material builder matching AssetModels / VehicleStream sRGB, linear and roughness discipline. */
gltf::MaterialMaker makeLandmarkMaterialMaker(const std::shared_ptr<const gltf::Model>& kept,
                                              const std::shared_ptr<std::vector<TexturePtr>>& maps,
                                              const std::shared_ptr<SharedTexMap>& sharedTex) {
  return [maps, kept, sharedTex](const MaterialParams& plain, const gltf::Material& of) -> MaterialPtr {
    // Deduplicate baseColor and emissive textures across landmarks before uploading to GL.
    MaterialParams dedup = plain;
    if (dedup.map && of.baseTex >= 0 && static_cast<size_t>(of.baseTex) < kept->images.size()) {
      TexturePtr shared = getOrMakeSharedTex(sharedTex, kept->images[static_cast<size_t>(of.baseTex)], true, dedup.map);
      if (shared && shared != dedup.map) {
        dedup.map->dispose();
        dedup.map = std::move(shared);
      }
    }
    if (dedup.emissiveMap && of.emissiveTex >= 0 && static_cast<size_t>(of.emissiveTex) < kept->images.size()) {
      TexturePtr shared = getOrMakeSharedTex(sharedTex, kept->images[static_cast<size_t>(of.emissiveTex)], true, dedup.emissiveMap);
      if (shared && shared != dedup.emissiveMap) {
        dedup.emissiveMap->dispose();
        dedup.emissiveMap = std::move(shared);
      }
    }

    const bool isBlend = of.alphaMode == "BLEND";
    const bool hasEmissive = of.emissive[0] > 0.25 || of.emissive[1] > 0.25 || of.emissive[2] > 0.25 || of.emissiveTex >= 0;
    const bool wantPbr = !isBlend && !hasEmissive && (of.normalTex >= 0 || of.roughTex >= 0 || of.roughness <= 0.96 || of.metallic > 0.05);
    if (!wantPbr) {
      MaterialPtr m = lambert(dedup);
      if (m && m->name.empty()) m->name = of.name;
      return m;
    }

    const int normal = of.normalTex;
    const int rough = of.roughTex;
    const bool occlusion = of.occlusionTex >= 0 && of.occlusionTex == of.roughTex;
    const double roughness = std::clamp(of.roughness, 0.04, 1.0);
    // Match AssetModels / Blender convention: omit metallicFactor=1 fallback when no metallicRoughness texture exists.
    const double metallic = of.roughTex >= 0 ? std::clamp(of.metallic, 0.0, 1.0)
                                             : (of.metallic < 0.999 ? std::clamp(of.metallic, 0.0, 1.0) : 0.0);

    MaterialPtr m = skinmat::make(dedup, [maps, kept, sharedTex, normal, rough, occlusion, roughness, metallic] {
      const auto tex = [&](int i) -> TexturePtr {
        if (i < 0 || static_cast<size_t>(i) >= kept->images.size()) return nullptr;
        if (!(*maps)[static_cast<size_t>(i)]) {
          (*maps)[static_cast<size_t>(i)] = getOrMakeSharedTex(sharedTex, kept->images[static_cast<size_t>(i)], false);
        }
        return (*maps)[static_cast<size_t>(i)];
      };
      skinmat::Maps out;
      out.normal = tex(normal);
      out.arm = tex(rough);
      out.occlusion = occlusion;
      out.gltf = true;
      out.roughness = roughness;
      out.metallic = metallic;
      out.allowNoMap = true;
      return out;
    });
    if (m && m->name.empty()) m->name = of.name;
    return m;
  };
}

/** Estimate GPU buffer + texture memory footprint for LRU budget control (no double-counting; shared textures amortized). */
size_t estimateLandmarkBytes(Object3D& root, const std::shared_ptr<std::vector<TexturePtr>>& pbrMaps, const gltf::Model& model) {
  size_t bytes = 0;
  std::unordered_set<const BufferGeometry*> seenGeo;
  std::unordered_set<const Texture*> seenTex;
  auto addTexBytes = [&](const TexturePtr& t) {
    if (!t || !seenTex.insert(t.get()).second) return;
    size_t tb = 0;
    if (t->width > 0 && t->height > 0) {
      tb = static_cast<size_t>(t->width) * static_cast<size_t>(t->height) * 4u * 4u / 3u;
    } else {
      tb = 512u * 512u * 4u;  // conservative fallback until async decode populates dimensions
    }
    // Amortize textures shared across multiple live landmarks via sharedTextures_.
    const long refs = std::max<long>(1, t.use_count() - 1);
    bytes += tb / static_cast<size_t>(refs);
  };
  root.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    const auto& mesh = static_cast<const Mesh&>(o);
    if (mesh.geometry && seenGeo.insert(mesh.geometry.get()).second) {
      if (const AttrPtr p = mesh.geometry->position()) bytes += p->count() * 12u;
      if (const AttrPtr n = mesh.geometry->normal()) bytes += n->count() * 12u;
      if (const AttrPtr u = mesh.geometry->uv()) bytes += u->count() * 8u;
      if (mesh.geometry->index) bytes += mesh.geometry->index->count() * 4u;
    }
    if (mesh.material) {
      addTexBytes(mesh.material->map);
      addTexBytes(mesh.material->emissiveMap);
      addTexBytes(mesh.material->alphaMap);
    }
  });
  if (pbrMaps) {
    for (const TexturePtr& t : *pbrMaps) addTexBytes(t);
  }
  if (seenTex.empty() && !model.images.empty()) {
    for (const gltf::Image& img : model.images) {
      int w = 0, h = 0;
      if (!img.bytes.empty() && gltf::imageSize(img.bytes, w, h)) {
        bytes += static_cast<size_t>(w) * static_cast<size_t>(h) * 4u * 4u / 3u;
      }
    }
  }
  return std::max<size_t>(bytes, 64u * 1024u);
}

/** Collect unique BufferGeometry and Texture handles owned by a landmark subtree so unshared ones can be disposed safely. */
void collectLandmarkResources(Object3D& root, const std::shared_ptr<std::vector<TexturePtr>>& pbrMaps,
                              std::vector<GeometryPtr>& geos, std::vector<TexturePtr>& texs) {
  std::unordered_set<const BufferGeometry*> seenG;
  std::unordered_set<const Texture*> seenT;
  root.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    auto& mesh = static_cast<Mesh&>(o);
    if (mesh.geometry && seenG.insert(mesh.geometry.get()).second) geos.push_back(mesh.geometry);
    if (mesh.material) {
      for (const TexturePtr& t : {mesh.material->map, mesh.material->emissiveMap, mesh.material->alphaMap}) {
        if (t && seenT.insert(t.get()).second) texs.push_back(t);
      }
    }
  });
  if (pbrMaps) {
    for (const TexturePtr& t : *pbrMaps) {
      if (t && seenT.insert(t.get()).second) texs.push_back(t);
    }
  }
}

/** Crisp white German thermoplastic paint material for StVO Zeichen 299 zig-zag markings. */
const MaterialPtr& zigzagMaterial() {
  static const auto* mat = new MaterialPtr([] {
    MaterialParams p;
    p.color = Color(0xeeede8);
    p.polygonOffset = true;
    p.polygonOffsetFactor = -2.0;
    p.polygonOffsetUnits = -4.0;
    p.side = Side::Front;
    p.name = "landmark:zigzag299";
    return lambert(p);
  }());
  return *mat;
}

/**
 * Shared procedural ribbed concrete material for DIN 32984 dropped-kerb tactile ramps
 * (`Bordsteinabsenkung` ribbed slabs + flush concrete `Rinnensteine` gutter stones).
 */
const MaterialPtr& tactileRampMaterial() {
  static const auto* mat = new MaterialPtr([] {
    constexpr int W = 128;
    constexpr int H = 128;
    std::vector<uint8_t> albedo(static_cast<size_t>(W) * static_cast<size_t>(H) * 4u, 255);
    std::vector<double> height(static_cast<size_t>(W) * static_cast<size_t>(H), 0.0);

    const auto noise = [](int x, int y) -> double {
      uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u;
      h = (h ^ (h >> 13)) * 1274126177u;
      h ^= (h >> 16);
      return static_cast<double>(h & 0xffffu) / 65535.0;
    };

    for (int y = 0; y < H; y++) {
      const double v = static_cast<double>(y) / static_cast<double>(H - 1);
      const bool gutter = v >= 0.72;
      for (int x = 0; x < W; x++) {
        const double u = static_cast<double>(x) / static_cast<double>(W);
        const double grain = (noise(x, y) - 0.5) * 10.0;
        double lum = 0.0;
        double hVal = 0.5;
        if (!gutter) {
          // Ribbed tactile slab (DIN 32984 Rippenplatte): 10 parallel ribs per 60 cm tile
          const double ribPhase = std::fmod(u * 10.0, 1.0);
          const double rib = (ribPhase > 0.22 && ribPhase < 0.72) ? 1.0 : 0.0;
          // Bevel transitions for crisp normal slope
          double bevel = rib;
          if (ribPhase >= 0.14 && ribPhase <= 0.22) bevel = (ribPhase - 0.14) / 0.08;
          else if (ribPhase >= 0.72 && ribPhase <= 0.80) bevel = 1.0 - (ribPhase - 0.72) / 0.08;
          hVal = 0.35 + 0.60 * bevel;
          lum = 172.0 + 38.0 * bevel + grain;

          // 30 cm concrete slab joint lines
          const bool jointU = (x < 2 || x >= W - 1 || std::abs(x - W / 2) <= 1);
          const bool jointV = (y < 2 || std::abs(y - static_cast<int>(0.36 * H)) <= 1 || std::abs(y - static_cast<int>(0.72 * H)) <= 1);
          if (jointU || jointV) {
            lum -= 42.0;
            hVal = 0.08;
          }
        } else {
          // Flush concrete gutter stones (Rinnensteine) along the road edge
          const double gv = (v - 0.72) / 0.28;
          const double channelDip = std::sin(gv * 3.14159265358979323846);
          hVal = 0.45 - 0.14 * channelDip;
          lum = 166.0 - 16.0 * channelDip + grain * 1.15;

          // Stone joints every ~24 cm along kerb
          const double stonePhase = std::fmod(u * 2.5, 1.0);
          const bool jointStone = (stonePhase < 0.04 || stonePhase > 0.96 || y >= H - 2);
          if (jointStone) {
            lum -= 36.0;
            hVal = 0.10;
          }
        }

        const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(W) + static_cast<size_t>(x);
        height[idx] = hVal;
        const auto clampByte = [](double val) -> uint8_t {
          return static_cast<uint8_t>(std::clamp(std::lround(val), 0l, 255l));
        };
        albedo[idx * 4 + 0] = clampByte(lum);
        albedo[idx * 4 + 1] = clampByte(lum + 1.5);
        albedo[idx * 4 + 2] = clampByte(lum - 2.5);
        albedo[idx * 4 + 3] = 255;
      }
    }

    // Derive tangent-space normal map from heightfield so sunlight catches the tactile ribs
    std::vector<uint8_t> normalPx(static_cast<size_t>(W) * static_cast<size_t>(H) * 4u, 255);
    const auto sampleH = [&](int x, int y) -> double {
      const int wx = (x % W + W) % W;
      const int wy = std::clamp(y, 0, H - 1);
      return height[static_cast<size_t>(wy) * static_cast<size_t>(W) + static_cast<size_t>(wx)];
    };
    for (int y = 0; y < H; y++) {
      for (int x = 0; x < W; x++) {
        const double dx = (sampleH(x + 1, y) - sampleH(x - 1, y)) * 2.4;
        const double dy = (sampleH(x, y + 1) - sampleH(x, y - 1)) * 2.4;
        double nx = -dx, ny = -dy, nz = 1.0;
        const double inv = 1.0 / std::sqrt(nx * nx + ny * ny + nz * nz);
        nx *= inv;
        ny *= inv;
        nz *= inv;
        const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(W) + static_cast<size_t>(x)) * 4u;
        normalPx[idx + 0] = static_cast<uint8_t>(std::clamp(std::lround((nx * 0.5 + 0.5) * 255.0), 0l, 255l));
        normalPx[idx + 1] = static_cast<uint8_t>(std::clamp(std::lround((ny * 0.5 + 0.5) * 255.0), 0l, 255l));
        normalPx[idx + 2] = static_cast<uint8_t>(std::clamp(std::lround((nz * 0.5 + 0.5) * 255.0), 0l, 255l));
        normalPx[idx + 3] = 255;
      }
    }

    TexturePtr colTex = dataTexture(std::move(albedo), W, H, PixelFormat::RGBA);
    colTex->srgb = true;
    colTex->wrapS = Wrapping::Repeat;
    colTex->wrapT = Wrapping::ClampToEdge;
    colTex->anisotropy = 4;

    TexturePtr norTex = dataTexture(std::move(normalPx), W, H, PixelFormat::RGBA);
    norTex->srgb = false;
    norTex->wrapS = Wrapping::Repeat;
    norTex->wrapT = Wrapping::ClampToEdge;
    norTex->anisotropy = 4;

    MaterialParams p;
    p.color = Color(0xffffff);
    p.map = colTex;
    p.polygonOffset = true;
    p.polygonOffsetFactor = -1.5;
    p.polygonOffsetUnits = -3.0;
    p.side = Side::Front;
    p.name = "landmark:tactileRamp";
    return skinmat::make(p, [norTex] {
      skinmat::Maps maps;
      maps.normal = norTex;
      maps.roughness = 0.84;
      maps.metallic = 0.0;
      return maps;
    });
  }());
  return *mat;
}

/** Emit one upward-facing quad into `(pos, nor, uv, idx)` with automatic CCW +Y winding. */
void emitUpQuad(const Vector3& a, const Vector3& b, const Vector3& c, const Vector3& d,
                double ua, double va, double ub, double vb, double uc, double vc, double ud, double vd,
                std::vector<float>& pos, std::vector<float>& nor, std::vector<float>& uv, std::vector<uint32_t>& idx) {
  const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
  const Vector3 pts[4] = {a, b, c, d};
  const double uvs[4][2] = {{ua, va}, {ub, vb}, {uc, vc}, {ud, vd}};
  for (int k = 0; k < 4; k++) {
    pos.insert(pos.end(), {static_cast<float>(pts[k].x), static_cast<float>(pts[k].y), static_cast<float>(pts[k].z)});
    nor.insert(nor.end(), {0.0f, 1.0f, 0.0f});
    uv.insert(uv.end(), {static_cast<float>(uvs[k][0]), static_cast<float>(uvs[k][1])});
  }
  const double ux = b.x - a.x, uz = b.z - a.z;
  const double vx = c.x - a.x, vz = c.z - a.z;
  const double crossY = uz * vx - ux * vz;
  if (crossY >= 0.0) {
    idx.insert(idx.end(), {base, base + 1, base + 2, base, base + 2, base + 3});
  } else {
    idx.insert(idx.end(), {base, base + 2, base + 1, base, base + 3, base + 2});
  }
}

double sampleDecalY(double x, double z, TileManager& tiles, const std::function<double(double, double)>& surfaceFn) {
  const double th = tiles.heightAt(x, z);
  const double sh = surfaceFn ? surfaceFn(x, z) : std::numeric_limits<double>::quiet_NaN();
  if (std::isfinite(th) && std::isfinite(sh)) return std::max(th, sh);
  return std::isfinite(sh) ? sh : th;
}

/** Append a terrain-conformed flat ribbon segment from `(ax, az)` to `(bx, bz)`. */
bool appendRibbonSegment(double ax, double az, double bx, double bz, double halfWidth, double liftY,
                         TileManager& tiles, const std::function<double(double, double)>& surfaceFn,
                         std::vector<float>& pos, std::vector<float>& nor,
                         std::vector<float>& uv, std::vector<uint32_t>& idx) {
  const double dx = bx - ax, dz = bz - az;
  const double len = std::hypot(dx, dz);
  if (len < 1e-4) return true;
  const double rx = -dz / len, rz = dx / len;
  const int steps = std::max(1, static_cast<int>(std::ceil(len / 0.6)));
  std::vector<Vector3> left(static_cast<size_t>(steps) + 1u);
  std::vector<Vector3> right(static_cast<size_t>(steps) + 1u);
  for (int i = 0; i <= steps; i++) {
    const double t = static_cast<double>(i) / static_cast<double>(steps);
    const double cx = ax + dx * t, cz = az + dz * t;
    const double lx = cx - rx * halfWidth, lz = cz - rz * halfWidth;
    const double px = cx + rx * halfWidth, pz = cz + rz * halfWidth;
    const double yl = sampleDecalY(lx, lz, tiles, surfaceFn);
    const double yr = sampleDecalY(px, pz, tiles, surfaceFn);
    if (!std::isfinite(yl) || !std::isfinite(yr)) return false;
    left[static_cast<size_t>(i)].set(lx, yl + liftY, lz);
    right[static_cast<size_t>(i)].set(px, yr + liftY, pz);
  }
  for (int i = 0; i < steps; i++) {
    const double v0 = static_cast<double>(i) / static_cast<double>(steps);
    const double v1 = static_cast<double>(i + 1) / static_cast<double>(steps);
    emitUpQuad(left[static_cast<size_t>(i)], right[static_cast<size_t>(i)],
               right[static_cast<size_t>(i + 1)], left[static_cast<size_t>(i + 1)],
               0.0, v0, 1.0, v0, 1.0, v1, 0.0, v1, pos, nor, uv, idx);
  }
  return true;
}

/** Build StVO Zeichen 299 open white zig-zag no-parking road marking conformed onto terrain/road. */
std::shared_ptr<Mesh> buildZigzag299Mesh(const LandmarkDecalDef& d, TileManager& tiles,
                                         const std::function<double(double, double)>& surfaceFn) {
  const double dx = d.x1 - d.x0, dz = d.z1 - d.z0;
  const double len = std::hypot(dx, dz);
  if (len < 0.4) return nullptr;
  const double tx = dx / len, tz = dz / len;
  const double nx = -tz, nz = tx;
  const double hw = std::clamp(d.width, 0.3, 6.0) * 0.5;
  const int cycles = std::clamp(d.cycles, 1, 32);
  const double halfSw = ZIGZAG_STROKE_W * 0.5;

  const auto pt = [&](double s, double across) -> std::pair<double, double> {
    return {d.x0 + tx * s + nx * across, d.z0 + tz * s + nz * across};
  };

  std::vector<float> pos, nor, uv;
  std::vector<uint32_t> idx;

  // 1. Solid transverse start bar and closing end bar
  {
    const auto [s0x, s0z] = pt(0.0, -hw - halfSw);
    const auto [s1x, s1z] = pt(0.0, hw + halfSw);
    if (!appendRibbonSegment(s0x, s0z, s1x, s1z, halfSw, ZIGZAG_LIFT_Y, tiles, surfaceFn, pos, nor, uv, idx)) return nullptr;
    const auto [e0x, e0z] = pt(len, -hw - halfSw);
    const auto [e1x, e1z] = pt(len, hw + halfSw);
    if (!appendRibbonSegment(e0x, e0z, e1x, e1z, halfSw, ZIGZAG_LIFT_Y, tiles, surfaceFn, pos, nor, uv, idx)) return nullptr;
  }

  // 2. N sharp zig-zag strokes (2*N mitered diagonal legs from s = 0 to s = len)
  const int nPts = cycles * 2 + 1;
  std::vector<std::pair<double, double>> spine(static_cast<size_t>(nPts));
  for (int i = 0; i < nPts; i++) {
    const double s = len * (static_cast<double>(i) / static_cast<double>(cycles * 2));
    const double side = (i % 2 == 0) ? -hw : hw;
    spine[static_cast<size_t>(i)] = pt(s, side);
  }

  // Compute clean mitered left/right corner offsets at each zig-zag vertex
  std::vector<std::pair<double, double>> leftV(static_cast<size_t>(nPts));
  std::vector<std::pair<double, double>> rightV(static_cast<size_t>(nPts));
  for (int i = 0; i < nPts; i++) {
    double n0x = 0.0, n0z = 0.0, n1x = 0.0, n1z = 0.0;
    if (i > 0) {
      const double sx = spine[static_cast<size_t>(i)].first - spine[static_cast<size_t>(i - 1)].first;
      const double sz = spine[static_cast<size_t>(i)].second - spine[static_cast<size_t>(i - 1)].second;
      const double sl = std::max(1e-6, std::hypot(sx, sz));
      n0x = -sz / sl;
      n0z = sx / sl;
    }
    if (i + 1 < nPts) {
      const double sx = spine[static_cast<size_t>(i + 1)].first - spine[static_cast<size_t>(i)].first;
      const double sz = spine[static_cast<size_t>(i + 1)].second - spine[static_cast<size_t>(i)].second;
      const double sl = std::max(1e-6, std::hypot(sx, sz));
      n1x = -sz / sl;
      n1z = sx / sl;
    }
    double ox = 0.0, oz = 0.0;
    if (i == 0) {
      ox = n1x * halfSw;
      oz = n1z * halfSw;
    } else if (i == nPts - 1) {
      ox = n0x * halfSw;
      oz = n0z * halfSw;
    } else {
      double mx = n0x + n1x, mz = n0z + n1z;
      const double ml = std::hypot(mx, mz);
      if (ml > 1e-4) {
        mx /= ml;
        mz /= ml;
        const double denom = std::max(0.45, mx * n0x + mz * n0z);
        const double miterLen = std::min(halfSw * 2.1, halfSw / denom);
        ox = mx * miterLen;
        oz = mz * miterLen;
      } else {
        ox = n0x * halfSw;
        oz = n0z * halfSw;
      }
    }
    leftV[static_cast<size_t>(i)] = {spine[static_cast<size_t>(i)].first - ox, spine[static_cast<size_t>(i)].second - oz};
    rightV[static_cast<size_t>(i)] = {spine[static_cast<size_t>(i)].first + ox, spine[static_cast<size_t>(i)].second + oz};
  }

  for (int i = 0; i + 1 < nPts; i++) {
    const auto [alx, alz] = leftV[static_cast<size_t>(i)];
    const auto [arx, arz] = rightV[static_cast<size_t>(i)];
    const auto [blx, blz] = leftV[static_cast<size_t>(i + 1)];
    const auto [brx, brz] = rightV[static_cast<size_t>(i + 1)];
    const double legLen = std::hypot(spine[static_cast<size_t>(i + 1)].first - spine[static_cast<size_t>(i)].first,
                                     spine[static_cast<size_t>(i + 1)].second - spine[static_cast<size_t>(i)].second);
    const int steps = std::max(1, static_cast<int>(std::ceil(legLen / 0.6)));
    std::vector<Vector3> lPts(static_cast<size_t>(steps) + 1u), rPts(static_cast<size_t>(steps) + 1u);
    for (int k = 0; k <= steps; k++) {
      const double f = static_cast<double>(k) / static_cast<double>(steps);
      const double lx = alx + (blx - alx) * f, lz = alz + (blz - alz) * f;
      const double rx = arx + (brx - arx) * f, rz = arz + (brz - arz) * f;
      const double yl = sampleDecalY(lx, lz, tiles, surfaceFn);
      const double yr = sampleDecalY(rx, rz, tiles, surfaceFn);
      if (!std::isfinite(yl) || !std::isfinite(yr)) return nullptr;
      lPts[static_cast<size_t>(k)].set(lx, yl + ZIGZAG_LIFT_Y, lz);
      rPts[static_cast<size_t>(k)].set(rx, yr + ZIGZAG_LIFT_Y, rz);
    }
    for (int k = 0; k < steps; k++) {
      const double v0 = static_cast<double>(k) / static_cast<double>(steps);
      const double v1 = static_cast<double>(k + 1) / static_cast<double>(steps);
      emitUpQuad(lPts[static_cast<size_t>(k)], rPts[static_cast<size_t>(k)],
                 rPts[static_cast<size_t>(k + 1)], lPts[static_cast<size_t>(k + 1)],
                 0.0, v0, 1.0, v0, 1.0, v1, 0.0, v1, pos, nor, uv, idx);
    }
  }

  if (idx.empty()) return nullptr;
  auto geo = make<BufferGeometry>();
  geo->setAttribute("position", attr(std::move(pos), 3));
  geo->setAttribute("normal", attr(std::move(nor), 3));
  geo->setAttribute("uv", attr(std::move(uv), 2));
  geo->setIndex(idx);
  geo->computeBoundingSphere();

  auto mesh = make<Mesh>(geo, zigzagMaterial());
  mesh->name = "landmark:decal:" + d.id;
  mesh->renderOrder = 2;
  mesh->receiveShadow = true;
  mesh->castShadow = false;
  mesh->frustumCulled = true;
  return mesh;
}

/** Build a terrain/road-conformed DIN 32984 grooved tactile dropped-kerb ramp + flush gutter stone mesh. */
std::shared_ptr<Mesh> buildTactileRampMesh(const LandmarkDecalDef& d, TileManager& tiles,
                                           const std::function<double(double, double)>& surfaceFn) {
  const double length = std::clamp(d.length, 0.4, 20.0);
  const double width = std::clamp(d.width, 0.25, 6.0);
  const double yaw = d.yawDeg * DEG_TO_RAD;
  const double tx = std::cos(yaw), tz = -std::sin(yaw);
  const double wx = std::sin(yaw), wz = std::cos(yaw);

  const int segU = std::max(2, static_cast<int>(std::ceil(length / 0.30)));
  const int segV = std::max(2, static_cast<int>(std::ceil(width / 0.22)));

  std::vector<float> pos, nor, uv;
  std::vector<uint32_t> idx;
  pos.reserve(static_cast<size_t>(segU + 1) * static_cast<size_t>(segV + 1) * 3u);
  uv.reserve(static_cast<size_t>(segU + 1) * static_cast<size_t>(segV + 1) * 2u);
  idx.reserve(static_cast<size_t>(segU) * static_cast<size_t>(segV) * 6u);

  const double uRepeats = length / 0.60;
  for (int iv = 0; iv <= segV; iv++) {
    const double fv = static_cast<double>(iv) / static_cast<double>(segV);
    const double lv = (fv - 0.5) * width;
    // Slight concrete slab profile: gentle 4 mm crown on the tactile slab, flush gutter lip
    const double slabLift = fv < 0.72 ? 0.004 * std::sin((fv / 0.72) * 3.14159265358979323846) : 0.0;
    for (int iu = 0; iu <= segU; iu++) {
      const double fu = static_cast<double>(iu) / static_cast<double>(segU);
      const double lu = (fu - 0.5) * length;
      const double px = d.x + tx * lu + wx * lv;
      const double pz = d.z + tz * lu + wz * lv;
      const double py = sampleDecalY(px, pz, tiles, surfaceFn);
      if (!std::isfinite(py)) return nullptr;
      pos.insert(pos.end(), {static_cast<float>(px), static_cast<float>(py + TACTILE_LIFT_Y + slabLift), static_cast<float>(pz)});
      uv.insert(uv.end(), {static_cast<float>(fu * uRepeats), static_cast<float>(fv)});
    }
  }

  // Verify winding against +Y once on the first cell so normals always point skyward.
  const int stride = segU + 1;
  const double ux = static_cast<double>(pos[3]) - static_cast<double>(pos[0]);
  const double uz = static_cast<double>(pos[5]) - static_cast<double>(pos[2]);
  const double vx = static_cast<double>(pos[static_cast<size_t>(stride) * 3]) - static_cast<double>(pos[0]);
  const double vz = static_cast<double>(pos[static_cast<size_t>(stride) * 3 + 2]) - static_cast<double>(pos[2]);
  const bool flip = (uz * vx - ux * vz) < 0.0;

  for (int iv = 0; iv < segV; iv++) {
    for (int iu = 0; iu < segU; iu++) {
      const uint32_t a = static_cast<uint32_t>(iv * stride + iu);
      const uint32_t b = a + 1u;
      const uint32_t c = a + static_cast<uint32_t>(stride);
      const uint32_t e = c + 1u;
      if (!flip) idx.insert(idx.end(), {a, b, e, a, e, c});
      else idx.insert(idx.end(), {a, e, b, a, c, e});
    }
  }

  auto geo = make<BufferGeometry>();
  geo->setAttribute("position", attr(std::move(pos), 3));
  geo->setAttribute("uv", attr(std::move(uv), 2));
  geo->setIndex(idx);
  geo->computeVertexNormals();
  geo->computeBoundingSphere();

  auto mesh = make<Mesh>(geo, tactileRampMaterial());
  mesh->name = "landmark:decal:" + d.id;
  mesh->renderOrder = 1;
  mesh->receiveShadow = true;
  mesh->castShadow = false;
  mesh->frustumCulled = true;
  return mesh;
}

}  // namespace

LandmarkRenderer::LandmarkRenderer() {
  group->name = "landmarks";
  group->visible = false;
}

LandmarkRenderer::~LandmarkRenderer() {
  *alive_ = false;
  if (maskState_) maskState_->boxes.clear();
  for (BuildingSlot& slot : buildings_) disposeBuilding(slot);
  for (DecalSlot& slot : decals_) disposeDecal(slot);
  buildings_.clear();
  decals_.clear();
}

void LandmarkRenderer::setLayerVisible(bool on) {
  layerVisible_ = on;
  group->visible = lastActive_ && layerVisible_;
}

bool LandmarkRenderer::setManifestJson(const std::string& json, const std::string& baseUrl) {
  manifestOverride_ = true;
  manifestAsked_ = true;
  manifestGen_++;
  inflightFetches_ = 0;

  // Release any previous buildings/decals and mark masks dirty for the next update()
  for (BuildingSlot& slot : buildings_) disposeBuilding(slot);
  for (DecalSlot& slot : decals_) disposeDecal(slot);
  buildings_.clear();
  decals_.clear();
  buildingDefs_.clear();
  decalDefs_.clear();
  manifestLoaded_ = false;
  masksDirty_ = true;

  if (!baseUrl.empty()) baseUrl_ = ensureTrailingSlash(baseUrl);
  else baseUrl_ = plat::locationBase() + "game_assets/";

  if (!parseManifest(json)) return false;
  manifestLoaded_ = true;
  return true;
}

bool LandmarkRenderer::parseManifest(const std::string& json) {
  Json root;
  if (!Json::parse(json, root) || !root.isObject()) return false;

  std::vector<LandmarkBuildingDef> parsedBuildings;
  if (const Json& arr = root.at("buildings"); arr.isArray()) {
    parsedBuildings.reserve(arr.array.size());
    for (size_t i = 0; i < arr.array.size(); i++) {
      const Json& item = arr.array[i];
      if (!item.isObject()) continue;
      const Json& jGlb = item.at("glb");
      const Json& jX = item.at("x");
      const Json& jZ = item.at("z");
      if (!jGlb.isString() || jGlb.str.empty() || !jX.isNumber() || !jZ.isNumber()) continue;
      if (!std::isfinite(jX.number) || !std::isfinite(jZ.number)) continue;

      LandmarkBuildingDef b;
      b.id = (item.at("id").isString() && !item.at("id").str.empty()) ? item.at("id").str : ("landmark_" + std::to_string(i));
      b.glb = jGlb.str;
      b.x = jX.number;
      b.z = jZ.number;
      if (item.at("yOffset").isNumber() && std::isfinite(item.at("yOffset").number)) b.yOffset = item.at("yOffset").number;
      if (item.at("yawDeg").isNumber() && std::isfinite(item.at("yawDeg").number)) b.yawDeg = item.at("yawDeg").number;
      if (item.at("scale").isNumber() && std::isfinite(item.at("scale").number) && item.at("scale").number > 0.0)
        b.scale = std::clamp(item.at("scale").number, 0.01, 100.0);
      if (item.at("radius").isNumber() && std::isfinite(item.at("radius").number) && item.at("radius").number > 0.0)
        b.radius = std::clamp(item.at("radius").number, 20.0, 5000.0);
      if (const Json& ga = item.at("groundAnchor"); ga.isArray() && ga.array.size() >= 2 &&
          ga.array[0].isNumber() && ga.array[1].isNumber() &&
          std::isfinite(ga.array[0].number) && std::isfinite(ga.array[1].number)) {
        b.hasGroundAnchor = true;
        b.groundAnchorX = ga.array[0].number;
        b.groundAnchorZ = ga.array[1].number;
      }

      auto parseBox = [](const Json& obj, LandmarkMaskBox& out) -> bool {
        if (!obj.isObject()) return false;
        const Json& x0 = obj.at("minX");
        const Json& x1 = obj.at("maxX");
        const Json& z0 = obj.at("minZ");
        const Json& z1 = obj.at("maxZ");
        if (x0.isNumber() && x1.isNumber() && z0.isNumber() && z1.isNumber() &&
            std::isfinite(x0.number) && std::isfinite(x1.number) && std::isfinite(z0.number) && std::isfinite(z1.number)) {
          out.minX = std::min(x0.number, x1.number);
          out.maxX = std::max(x0.number, x1.number);
          out.minZ = std::min(z0.number, z1.number);
          out.maxZ = std::max(z0.number, z1.number);
          const Json& y0 = obj.at("minY");
          const Json& y1 = obj.at("maxY");
          if (y0.isNumber() && std::isfinite(y0.number)) {
            out.hasY = true;
            out.minY = y0.number;
          }
          if (y1.isNumber() && std::isfinite(y1.number)) {
            out.hasY = true;
            out.maxY = y1.number;
          }
          if (out.hasY && out.minY > out.maxY) std::swap(out.minY, out.maxY);
          return out.valid();
        }
        return false;
      };
      parseBox(item.at("mask"), b.mask);
      if (const Json& ms = item.at("masks"); ms.isArray()) {
        for (const Json& mbox : ms.array) {
          LandmarkMaskBox mb;
          if (parseBox(mbox, mb)) b.masks.push_back(mb);
        }
      }
      parseBox(item.at("groundMask"), b.groundMask);
      if (const Json& ct = item.at("clearTrees"); ct.isArray()) {
        for (const Json& cbox : ct.array) {
          LandmarkMaskBox tb;
          if (parseBox(cbox, tb)) b.clearTrees.push_back(tb);
        }
      }
      if (const Json& cs = item.at("clearStops"); cs.isArray()) {
        for (const Json& cbox : cs.array) {
          LandmarkMaskBox sb;
          if (parseBox(cbox, sb)) b.clearStops.push_back(sb);
        }
      }
      for (const char* key : {"clearStruct", "clearBridgePiers"}) {
        if (const Json& cstr = item.at(key); cstr.isArray()) {
          for (const Json& cbox : cstr.array) {
            LandmarkMaskBox sb;
            if (parseBox(cbox, sb)) b.clearStruct.push_back(sb);
          }
        }
      }
      parsedBuildings.push_back(std::move(b));
    }
  }

  std::vector<LandmarkDecalDef> parsedDecals;
  if (const Json& arr = root.at("decals"); arr.isArray()) {
    parsedDecals.reserve(arr.array.size());
    for (size_t i = 0; i < arr.array.size(); i++) {
      const Json& item = arr.array[i];
      if (!item.isObject()) continue;
      const Json& jKind = item.at("kind");
      if (!jKind.isString()) continue;
      const std::string& kind = jKind.str;
      if (kind != "zigzag299" && kind != "tactileRamp") continue;

      LandmarkDecalDef d;
      d.id = (item.at("id").isString() && !item.at("id").str.empty()) ? item.at("id").str : ("decal_" + std::to_string(i));
      d.kind = kind;
      if (kind == "zigzag299") {
        const Json& x0 = item.at("x0");
        const Json& z0 = item.at("z0");
        const Json& x1 = item.at("x1");
        const Json& z1 = item.at("z1");
        if (!x0.isNumber() || !z0.isNumber() || !x1.isNumber() || !z1.isNumber()) continue;
        if (!std::isfinite(x0.number) || !std::isfinite(z0.number) || !std::isfinite(x1.number) || !std::isfinite(z1.number)) continue;
        d.x0 = x0.number;
        d.z0 = z0.number;
        d.x1 = x1.number;
        d.z1 = z1.number;
        d.x = 0.5 * (d.x0 + d.x1);
        d.z = 0.5 * (d.z0 + d.z1);
        d.width = (item.at("width").isNumber() && std::isfinite(item.at("width").number)) ? std::clamp(item.at("width").number, 0.3, 6.0) : 1.8;
        d.cycles = (item.at("cycles").isNumber() && std::isfinite(item.at("cycles").number))
                       ? std::clamp(static_cast<int>(std::lround(item.at("cycles").number)), 1, 32)
                       : 4;
        d.radius = (item.at("radius").isNumber() && std::isfinite(item.at("radius").number)) ? std::clamp(item.at("radius").number, 20.0, 1200.0) : 220.0;
      } else {
        const Json& x = item.at("x");
        const Json& z = item.at("z");
        if (!x.isNumber() || !z.isNumber() || !std::isfinite(x.number) || !std::isfinite(z.number)) continue;
        d.x = x.number;
        d.z = z.number;
        d.yawDeg = (item.at("yawDeg").isNumber() && std::isfinite(item.at("yawDeg").number)) ? item.at("yawDeg").number : 0.0;
        d.length = (item.at("length").isNumber() && std::isfinite(item.at("length").number)) ? std::clamp(item.at("length").number, 0.4, 20.0) : 2.2;
        d.width = (item.at("width").isNumber() && std::isfinite(item.at("width").number)) ? std::clamp(item.at("width").number, 0.25, 6.0) : 0.9;
        d.radius = (item.at("radius").isNumber() && std::isfinite(item.at("radius").number)) ? std::clamp(item.at("radius").number, 20.0, 1200.0) : 180.0;
      }
      parsedDecals.push_back(std::move(d));
    }
  }

  buildingDefs_ = std::move(parsedBuildings);
  decalDefs_ = std::move(parsedDecals);
  buildings_.clear();
  buildings_.reserve(buildingDefs_.size());
  for (const LandmarkBuildingDef& def : buildingDefs_) {
    BuildingSlot slot;
    slot.def = def;
    buildings_.push_back(std::move(slot));
  }
  decals_.clear();
  decals_.reserve(decalDefs_.size());
  for (const LandmarkDecalDef& def : decalDefs_) {
    DecalSlot slot;
    slot.def = def;
    decals_.push_back(std::move(slot));
  }
  return true;
}

Task<void> LandmarkRenderer::fetchManifestAsync(uint64_t gen) {
  const std::shared_ptr<bool> alive = alive_;
#ifndef __EMSCRIPTEN__
  // Prefer local bundled game_assets/ on native builds (matching VehicleStream search order).
  std::vector<std::string> localDirs;
  if (!VehicleStream::get().localDir().empty()) localDirs.push_back(VehicleStream::get().localDir());
  localDirs.push_back("game_assets");
  localDirs.push_back("../driving-simulator.blend/docs/game_assets");
  localDirs.push_back("../driving-simulator.blend/game_assets");
  if (const char* home = std::getenv("HOME"); home && *home) {
    localDirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/docs/game_assets");
    localDirs.push_back(std::string(home) + "/Documents/driving-simulator.blend/game_assets");
  }
  for (const std::string& dir : localDirs) {
    Bytes raw;
    const std::string base = ensureTrailingSlash(dir);
    if (readLocalFileBytes(base + "landmarks.json", raw) && !raw.empty()) {
      std::string text(reinterpret_cast<const char*>(raw.data()), raw.size());
      if (parseManifest(text)) {
        baseUrl_ = base;
        manifestLoaded_ = true;
        masksDirty_ = true;
        co_return;
      }
    }
  }
#endif
  // Try site-local game_assets/ first, then fall back to VehicleStream's configured CDN baseUrl.
  std::vector<std::string> bases = {plat::locationBase() + "game_assets/"};
  const std::string cdn = ensureTrailingSlash(VehicleStream::get().baseUrl());
  if (!cdn.empty() && cdn != bases[0]) bases.push_back(cdn);

  for (const std::string& base : bases) {
    const plat::Response res = co_await plat::within(plat::fetch(base + "landmarks.json"), 15000);
    if (!*alive || gen != manifestGen_) co_return;
    if (res.ok() && !res.body.empty()) {
      baseUrl_ = base;
      if (parseManifest(res.text())) {
        manifestLoaded_ = true;
        masksDirty_ = true;
      }
      co_return;
    }
  }
}

bool LandmarkRenderer::buildSlotFromGlb(BuildingSlot& slot, const Bytes& bytes) {
  if (!gltf::isGlb(bytes)) return false;
  auto model = std::make_shared<gltf::Model>();
  if (!gltf::parseGlb(bytes, *model)) return false;

  auto maps = std::make_shared<std::vector<TexturePtr>>(model->images.size());
  ObjectPtr built = gltf::buildObject(*model, makeLandmarkMaterialMaker(model, maps, sharedTextures_));
  if (!built) return false;

  auto root = make<Group>();
  root->name = "landmark:" + slot.def.id;
  root->visible = false;
  built->traverse([](Object3D& o) {
    if (o.type != ObjectType::Mesh) return;
    auto& mesh = static_cast<Mesh&>(o);
    mesh.castShadow = true;
    mesh.receiveShadow = true;
    mesh.frustumCulled = true;
    if (mesh.material) {
      for (const TexturePtr& t : {mesh.material->map, mesh.material->emissiveMap, mesh.material->alphaMap}) {
        if (t) {
          t->anisotropy = 4;
          t->releaseSourceAfterUpload = true;
        }
      }
    }
  });
  root->add(built);

  disposeBuilding(slot);
  slot.node = root;
  slot.pbrMaps = maps;
  slot.localBox = model->box;
  slot.estimatedBytes = estimateLandmarkBytes(*root, maps, *model);
  slot.lastUsedTick = ++lruClock_;
  slot.loaded = true;
  slot.placed = false;
  slot.failed = false;
  group->add(root);
  return true;
}

bool LandmarkRenderer::registerBuildingGlb(const std::string& id, const Bytes& glb, TileManager* tiles) {
  for (BuildingSlot& slot : buildings_) {
    if (slot.def.id != id) continue;
    slot.loading = false;
    if (!buildSlotFromGlb(slot, glb)) {
      slot.failed = true;
      return false;
    }
    if (tiles && lastActive_) {
      if (tryPlaceBuilding(slot, *tiles)) syncMasks(*tiles, true);
    }
    return true;
  }
  return false;
}

Task<void> LandmarkRenderer::fetchBuildingAsync(size_t index, std::string url, std::string rawGlb, uint64_t gen) {
  const std::shared_ptr<bool> alive = alive_;
  Bytes bytes;
#ifndef __EMSCRIPTEN__
  if (!isAbsoluteUrl(url)) {
    readLocalFileBytes(url, bytes);
    if (bytes.empty() && !rawGlb.empty() && !isAbsoluteUrl(rawGlb)) readLocalFileBytes(rawGlb, bytes);
  }
#endif
  if (bytes.empty()) {
    const plat::Response res = co_await plat::within(plat::fetch(url), 25000);
    if (!*alive || gen != manifestGen_) co_return;
    if (res.ok() && !res.body.empty()) {
      bytes = res.body;
    }
  }
#ifdef __EMSCRIPTEN__
  (void)rawGlb;
#endif
  inflightFetches_ = std::max(0, inflightFetches_ - 1);
  if (index >= buildings_.size()) co_return;
  BuildingSlot& slot = buildings_[index];
  slot.loading = false;
  if (!lastActive_) co_return;
  if (bytes.empty() || !buildSlotFromGlb(slot, bytes)) {
    slot.failed = true;
    co_return;
  }
  masksDirty_ = true;
}

bool LandmarkRenderer::tryPlaceBuilding(BuildingSlot& slot, TileManager& tiles) {
  if (!slot.loaded || !slot.node) return false;
  const LandmarkBuildingDef& d = slot.def;
  std::vector<double> ys;
  ys.reserve(5);

  const auto sample = [&](double sx, double sz) {
    const double y = tiles.heightAt(sx, sz);
    if (std::isfinite(y)) ys.push_back(y);
  };
  sample(d.x, d.z);

  // Sample the four footprint corners so the plinth never floats on gently sloped terrain.
  const double bx0 = slot.localBox[0] * d.scale;
  const double bx1 = slot.localBox[3] * d.scale;
  const double bz0 = slot.localBox[2] * d.scale;
  const double bz1 = slot.localBox[5] * d.scale;
  const double glbSpan = std::max(bx1 - bx0, bz1 - bz0);
  if (glbSpan >= 1.0) {
    const double yaw = d.yawDeg * DEG_TO_RAD;
    const double c = std::cos(yaw), s = std::sin(yaw);
    const std::array<std::pair<double, double>, 4> corners = {{{bx0, bz0}, {bx1, bz0}, {bx1, bz1}, {bx0, bz1}}};
    for (const auto& [lx, lz] : corners) {
      double wx = d.x + lx * c + lz * s;
      double wz = d.z - lx * s + lz * c;
      if (d.mask.valid()) {
        wx = std::clamp(wx, d.mask.minX, d.mask.maxX);
        wz = std::clamp(wz, d.mask.minZ, d.mask.maxZ);
      }
      sample(wx, wz);
    }
  } else if (d.mask.valid()) {
    const double padX = std::min(0.75, (d.mask.maxX - d.mask.minX) * 0.15);
    const double padZ = std::min(0.75, (d.mask.maxZ - d.mask.minZ) * 0.15);
    sample(d.mask.minX + padX, d.mask.minZ + padZ);
    sample(d.mask.maxX - padX, d.mask.minZ + padZ);
    sample(d.mask.maxX - padX, d.mask.maxZ - padZ);
    sample(d.mask.minX + padX, d.mask.maxZ - padZ);
  }

  double groundY = std::numeric_limits<double>::quiet_NaN();
  if (d.hasGroundAnchor) {
    groundY = tiles.heightAt(d.groundAnchorX, d.groundAnchorZ);
  }
  if (!std::isfinite(groundY)) {
    if (ys.empty()) return false;
    std::sort(ys.begin(), ys.end());
    // Use median footprint elevation (not minY) so uphill entrance stairs never sink underground on sloped streets.
    groundY = ys[ys.size() / 2];
  }

  slot.node->position.set(d.x, groundY + d.yOffset, d.z);
  slot.node->rotation.set(0.0, d.yawDeg * DEG_TO_RAD, 0.0);
  slot.node->scale.set(d.scale, d.scale, d.scale);
  slot.node->visible = true;
  slot.node->updateMatrixWorld(true);
  const bool newlyPlaced = !slot.placed;
  slot.placed = true;
  if (newlyPlaced) masksDirty_ = true;
  return true;
}

void LandmarkRenderer::disposeBuilding(BuildingSlot& slot) {
  std::vector<GeometryPtr> geos;
  std::vector<TexturePtr> texs;
  if (slot.node) {
    group->remove(slot.node);
    collectLandmarkResources(*slot.node, slot.pbrMaps, geos, texs);
    slot.node.reset();
  }
  slot.pbrMaps.reset();
  for (GeometryPtr& g : geos) {
    if (g && g.use_count() == 1) g->dispose();
  }
  for (TexturePtr& t : texs) {
    if (t && t.use_count() == 1) t->dispose();
  }
  slot.estimatedBytes = 0;
  slot.loaded = false;
  if (slot.placed) masksDirty_ = true;
  slot.placed = false;
}

void LandmarkRenderer::disposeDecal(DecalSlot& slot) {
  if (slot.mesh) {
    group->remove(slot.mesh);
    if (slot.mesh->geometry) slot.mesh->geometry->dispose();
    slot.mesh.reset();
  }
  slot.dirty = false;
}

void LandmarkRenderer::evictExcess(double camX, double camZ) {
  auto measure = [&]() -> std::pair<size_t, size_t> {
    size_t count = 0, bytes = 0;
    for (const BuildingSlot& s : buildings_) {
      if (s.loaded) {
        count++;
        bytes += s.estimatedBytes;
      }
    }
    return {count, bytes};
  };

  auto [loadedCount, totalBytes] = measure();
  while (loadedCount > maxActive_ || (totalBytes > maxBytes_ && loadedCount > 1)) {
    size_t victim = buildings_.size();
    uint64_t oldestTick = UINT64_MAX;
    double farthestDist = -1.0;
    for (size_t i = 0; i < buildings_.size(); i++) {
      const BuildingSlot& s = buildings_[i];
      if (!s.loaded) continue;
      const double dist = std::hypot(s.def.x - camX, s.def.z - camZ);
      // Evict farthest landmarks first (breaking ties by oldest LRU tick) so the hero building right in front of the player is never evicted.
      if (dist > farthestDist + 1.0 || (std::abs(dist - farthestDist) <= 1.0 && s.lastUsedTick < oldestTick)) {
        oldestTick = s.lastUsedTick;
        farthestDist = dist;
        victim = i;
      }
    }
    if (victim >= buildings_.size()) break;
    disposeBuilding(buildings_[victim]);
    std::tie(loadedCount, totalBytes) = measure();
  }
}

void LandmarkRenderer::updateDecals(double camX, double camZ, TileManager& tiles, double radiusScale) {
  const double scale = std::clamp(radiusScale, 0.25, 2.0);
  for (DecalSlot& slot : decals_) {
    const double d = std::hypot(slot.def.x - camX, slot.def.z - camZ);
    const double effR = slot.def.radius * scale;
    if (d > effR * 1.5) {
      if (slot.mesh) disposeDecal(slot);
      continue;
    }
    if (d > effR) continue;
    if (slot.mesh && !slot.dirty) continue;

    std::shared_ptr<Mesh> built;
    if (slot.def.kind == "zigzag299") built = buildZigzag299Mesh(slot.def, tiles, surfaceHeight_);
    else if (slot.def.kind == "tactileRamp") built = buildTactileRampMesh(slot.def, tiles, surfaceHeight_);
    if (!built) continue;  // Terrain tiles not ready yet; retry on subsequent frame

    if (slot.mesh) disposeDecal(slot);
    slot.mesh = std::move(built);
    slot.dirty = false;
    group->add(slot.mesh);
  }
}

void LandmarkRenderer::unmaskAll(TileManager& tiles) {
  if (maskState_) {
    maskState_->boxes.clear();
    maskState_->groundBoxes.clear();
    maskState_->treeBoxes.clear();
    maskState_->stopBoxes.clear();
    maskState_->structBoxes.clear();
  }

  for (const auto& [key, ptr] : maskedTiles_) {
    const auto it = tiles.tiles.find(key);
    if (it == tiles.tiles.end() || !it->second) continue;
    tiles.remask(key, "bldg");
    tiles.remask(key, "ground");
    tiles.remask(key, "mark");
    tiles.remask(key, "struct");
    LoadedTile& tile = *it->second;
    if (auto* dm = tile.detailGone.target<DetailMaskHook>(); dm && dm->state.lock() == maskState_) {
      auto prev = std::move(dm->prev);
      tiles.maskFaces(key, "fdet", prev);
    }
  }
  maskedTiles_.clear();

  if (props_) {
    props_->treeSkip = {};
    for (const auto& [key, ptr] : treeMaskedTiles_) {
      const auto it = tiles.tiles.find(key);
      if (it == tiles.tiles.end() || !it->second) continue;
      props_->remove(*it->second);
      props_->add(*it->second);
    }
  }
  treeMaskedTiles_.clear();

  if (transit_) {
    const bool hadSkip = static_cast<bool>(transit_->skipStopFurniture);
    transit_->skipStopFurniture = {};
    if (hadSkip) transit_->rebuildStops();
  }

  if (auto* hook = tiles.maskAlso.target<MaskHook>(); hook && hook->state.lock() == maskState_) {
    auto prev = std::move(hook->prev);
    tiles.maskAlso = std::move(prev);
  }
  masksDirty_ = false;
}

void LandmarkRenderer::syncMasks(TileManager& tiles, bool active) {
  std::vector<LandmarkMaskBox> activeBoxes;
  std::vector<LandmarkMaskBox> activeGroundBoxes;
  std::vector<LandmarkMaskBox> activeTreeBoxes;
  std::vector<LandmarkMaskBox> activeStopBoxes;
  std::vector<LandmarkMaskBox> activeStructBoxes;
  if (active) {
    for (const BuildingSlot& slot : buildings_) {
      if (slot.loaded && slot.placed && slot.node && slot.node->visible) {
        if (!slot.def.masks.empty()) {
          for (const LandmarkMaskBox& mb : slot.def.masks) {
            if (mb.valid()) activeBoxes.push_back(mb);
          }
        } else if (slot.def.mask.valid()) {
          activeBoxes.push_back(slot.def.mask);
        }
        if (slot.def.groundMask.valid()) activeGroundBoxes.push_back(slot.def.groundMask);
        for (const LandmarkMaskBox& tb : slot.def.clearTrees) {
          if (tb.valid()) activeTreeBoxes.push_back(tb);
        }
        for (const LandmarkMaskBox& sb : slot.def.clearStops) {
          if (sb.valid()) activeStopBoxes.push_back(sb);
        }
        for (const LandmarkMaskBox& sb : slot.def.clearStruct) {
          if (sb.valid()) activeStructBoxes.push_back(sb);
        }
      }
    }
  }

  if (activeBoxes.empty() && activeGroundBoxes.empty() && activeTreeBoxes.empty() && activeStopBoxes.empty() &&
      activeStructBoxes.empty()) {
    if (!maskedTiles_.empty() || !treeMaskedTiles_.empty() ||
        !maskState_->boxes.empty() || !maskState_->groundBoxes.empty() || !maskState_->treeBoxes.empty() ||
        !maskState_->stopBoxes.empty() || !maskState_->structBoxes.empty()) {
      unmaskAll(tiles);
    } else {
      if (auto* hook = tiles.maskAlso.target<MaskHook>(); hook && hook->state.lock() == maskState_) {
        auto prev = std::move(hook->prev);
        tiles.maskAlso = std::move(prev);
      }
      masksDirty_ = false;
    }
    return;
  }

  const bool boxesChanged = (activeBoxes != maskState_->boxes);
  const bool groundChanged = (activeGroundBoxes != maskState_->groundBoxes);
  const bool treesChanged = (activeTreeBoxes != maskState_->treeBoxes);
  const bool stopsChanged = (activeStopBoxes != maskState_->stopBoxes);
  const bool structChanged = (activeStructBoxes != maskState_->structBoxes);
  maskState_->boxes = std::move(activeBoxes);
  maskState_->groundBoxes = std::move(activeGroundBoxes);
  maskState_->treeBoxes = std::move(activeTreeBoxes);
  maskState_->stopBoxes = std::move(activeStopBoxes);
  maskState_->structBoxes = std::move(activeStructBoxes);

  // Ensure our non-destructive MaskHook is chained onto TileManager::maskAlso
  // (preserving RailPicture's "struct" mask if active).
  auto* existingHook = tiles.maskAlso.target<MaskHook>();
  const bool hookValid = existingHook && existingHook->state.lock() == maskState_;
  if (!hookValid) {
    auto prev = std::move(tiles.maskAlso);
    tiles.maskAlso = MaskHook{std::move(prev), maskState_};
    masksDirty_ = true;
  }

  // Drop stale entries for unloaded tiles.
  for (auto it = maskedTiles_.begin(); it != maskedTiles_.end();) {
    const auto found = tiles.tiles.find(it->first);
    if (found == tiles.tiles.end() || !found->second) it = maskedTiles_.erase(it);
    else ++it;
  }
  for (auto it = treeMaskedTiles_.begin(); it != treeMaskedTiles_.end();) {
    const auto found = tiles.tiles.find(it->first);
    if (found == tiles.tiles.end() || !found->second) it = treeMaskedTiles_.erase(it);
    else ++it;
  }

  // Find every currently loaded tile overlapping any active landmark building or ground mask AABB.
  std::unordered_set<std::string> wantTiles;
  std::unordered_set<std::string> wantGroundTiles;
  std::unordered_set<std::string> wantStructTiles;
  std::unordered_set<std::string> wantTreeTiles;
  for (const auto& [key, tilePtr] : tiles.tiles) {
    if (!tilePtr) continue;
    const TileHeader& h = tilePtr->header;
    const double half = h.size * 0.5;
    const double tx0 = h.cx - half, tz0 = h.cz - half;
    const double tx1 = h.cx + half, tz1 = h.cz + half;
    for (const LandmarkMaskBox& b : maskState_->boxes) {
      if (b.overlaps(tx0, tz0, tx1, tz1)) {
        wantTiles.insert(key);
        break;
      }
    }
    for (const LandmarkMaskBox& b : maskState_->groundBoxes) {
      if (b.overlaps(tx0, tz0, tx1, tz1)) {
        wantTiles.insert(key);
        wantGroundTiles.insert(key);
        break;
      }
    }
    for (const LandmarkMaskBox& b : maskState_->structBoxes) {
      if (b.overlaps(tx0, tz0, tx1, tz1)) {
        wantTiles.insert(key);
        wantStructTiles.insert(key);
        break;
      }
    }
    for (const LandmarkMaskBox& b : maskState_->treeBoxes) {
      if (b.overlaps(tx0, tz0, tx1, tz1)) {
        wantTreeTiles.insert(key);
        break;
      }
    }
  }

  // 1. Unmask tiles that are no longer overlapped by any active landmark.
  std::vector<std::string> toUnmask;
  for (const auto& [key, ptr] : maskedTiles_) {
    if (!wantTiles.count(key)) toUnmask.push_back(key);
  }
  for (const std::string& key : toUnmask) {
    if (const auto it = tiles.tiles.find(key); it != tiles.tiles.end() && it->second) {
      tiles.remask(key, "bldg");
      tiles.remask(key, "ground");
      tiles.remask(key, "mark");
      tiles.remask(key, "struct");
      LoadedTile& tile = *it->second;
      if (auto* dm = tile.detailGone.target<DetailMaskHook>(); dm && dm->state.lock() == maskState_) {
        auto prev = std::move(dm->prev);
        tiles.maskFaces(key, "fdet", prev);
      }
    }
    maskedTiles_.erase(key);
  }

  // 2. Mask newly loaded, reloaded, or dirty tiles overlapped by active landmarks.
  for (const std::string& key : wantTiles) {
    const auto it = tiles.tiles.find(key);
    if (it == tiles.tiles.end() || !it->second) continue;
    LoadedTile& tile = *it->second;
    const auto prevEntry = maskedTiles_.find(key);
    const bool tileNewOrReloaded = (prevEntry == maskedTiles_.end() || prevEntry->second != &tile);
    const auto* dm = tile.detailGone.target<DetailMaskHook>();
    const bool detailHookMissing = !(dm && dm->state.lock() == maskState_);

    if (tileNewOrReloaded || boxesChanged || groundChanged || structChanged || masksDirty_ || detailHookMissing) {
      tiles.remask(key, "bldg");
      if (wantGroundTiles.count(key) || groundChanged || tileNewOrReloaded) {
        tiles.remask(key, "ground");
        tiles.remask(key, "mark");
      }
      if (wantStructTiles.count(key) || structChanged || tileNewOrReloaded) {
        tiles.remask(key, "struct");
      }
      if (detailHookMissing) {
        auto prevDetail = tile.detailGone;
        tiles.maskFaces(key, "fdet", DetailMaskHook{std::move(prevDetail), maskState_});
      } else {
        auto copyFn = tile.detailGone;
        tiles.maskFaces(key, "fdet", copyFn);
      }
      maskedTiles_[key] = &tile;
    }
  }

  // 3. Synchronize PropRenderer tree suppression inside active custom plazas/turning islands.
  if (props_) {
    const std::weak_ptr<MaskState> wState = maskState_;
    if (maskState_->treeBoxes.empty()) {
      props_->treeSkip = {};
    } else {
      props_->treeSkip = [wState](double x, double z) {
        if (const std::shared_ptr<MaskState> s = wState.lock()) return s->containsTree(x, z);
        return false;
      };
    }
    std::vector<std::string> treeUnmask;
    for (const auto& [key, ptr] : treeMaskedTiles_) {
      if (!wantTreeTiles.count(key)) treeUnmask.push_back(key);
    }
    for (const std::string& key : treeUnmask) {
      if (const auto it = tiles.tiles.find(key); it != tiles.tiles.end() && it->second) {
        props_->remove(*it->second);
        props_->add(*it->second);
      }
      treeMaskedTiles_.erase(key);
    }
    for (const std::string& key : wantTreeTiles) {
      const auto it = tiles.tiles.find(key);
      if (it == tiles.tiles.end() || !it->second) continue;
      LoadedTile& tile = *it->second;
      const auto prev = treeMaskedTiles_.find(key);
      const bool tileNew = (prev == treeMaskedTiles_.end() || prev->second != &tile);
      if (tileNew || treesChanged || masksDirty_) {
        props_->remove(tile);
        props_->add(tile);
        treeMaskedTiles_[key] = &tile;
      }
    }
  }

  // 4. Synchronize TransitScene stop-furniture suppression inside active custom transit hubs.
  if (transit_ && (stopsChanged || masksDirty_)) {
    const std::weak_ptr<MaskState> wState = maskState_;
    if (maskState_->stopBoxes.empty()) {
      const bool hadSkip = static_cast<bool>(transit_->skipStopFurniture);
      transit_->skipStopFurniture = {};
      if (hadSkip) transit_->rebuildStops();
    } else {
      transit_->skipStopFurniture = [wState](double x, double z) {
        if (const std::shared_ptr<MaskState> s = wState.lock()) return s->containsStop(x, z);
        return false;
      };
      transit_->rebuildStops();
    }
  }

  masksDirty_ = false;
}

void LandmarkRenderer::update(double camX, double camZ, TileManager& tiles, bool active, double radiusScale) {
  if (!active) {
    group->visible = false;
    if (lastActive_ || !maskedTiles_.empty() || !maskState_->boxes.empty()) {
      unmaskAll(tiles);
      for (BuildingSlot& slot : buildings_) {
        if (slot.loaded) disposeBuilding(slot);
      }
      for (DecalSlot& slot : decals_) {
        if (slot.mesh) disposeDecal(slot);
      }
    }
    lastActive_ = false;
    return;
  }

  lastActive_ = true;
  group->visible = layerVisible_;

  // Fetch game_assets/landmarks.json once on first activation unless overridden.
  if (!manifestAsked_ && !manifestOverride_) {
    manifestAsked_ = true;
    fetchManifestAsync(manifestGen_).detach();
  }

  if (!manifestLoaded_) {
    if (!maskedTiles_.empty() || !maskState_->boxes.empty()) unmaskAll(tiles);
    return;
  }

  const double rScale = std::clamp(radiusScale, 0.25, 2.0);
  struct Candidate {
    double dist;
    size_t index;
  };
  std::vector<Candidate> toLoad;

  for (size_t i = 0; i < buildings_.size(); i++) {
    BuildingSlot& slot = buildings_[i];
    const double d = std::hypot(slot.def.x - camX, slot.def.z - camZ);
    const double effR = slot.def.radius * rScale;

    if (slot.loaded) {
      if (d > effR * 1.5) {
        disposeBuilding(slot);
        continue;
      }
      if (d <= effR) slot.lastUsedTick = ++lruClock_;
      if (!slot.placed) tryPlaceBuilding(slot, tiles);
    } else if (!slot.loading && !slot.failed && d <= effR) {
      toLoad.push_back({d, i});
    }
  }

  // Stream nearest landmarks first within concurrent fetch cap (max 2).
  if (!toLoad.empty() && inflightFetches_ < MAX_CONCURRENT_FETCHES) {
    std::sort(toLoad.begin(), toLoad.end(), [](const Candidate& a, const Candidate& b) { return a.dist < b.dist; });
    for (const Candidate& c : toLoad) {
      if (inflightFetches_ >= MAX_CONCURRENT_FETCHES) break;
      BuildingSlot& slot = buildings_[c.index];
      slot.loading = true;
      inflightFetches_++;
      const std::string url = joinUrl(baseUrl_, slot.def.glb);
      fetchBuildingAsync(c.index, url, slot.def.glb, manifestGen_).detach();
    }
  }

  // Enforce active count & memory LRU budget.
  evictExcess(camX, camZ);

  // Build / maintain ground-conformed German street decals.
  updateDecals(camX, camZ, tiles, rScale);

  // Synchronize stock "bldg" and "fdet" tile masks ONLY for ready & placed landmarks.
  syncMasks(tiles, true);
}

void LandmarkRenderer::onTile(TileManager& tiles, const std::string& key, bool loaded) {
  if (!loaded) {
    maskedTiles_.erase(key);
    return;
  }
  if (!lastActive_ || !manifestLoaded_) return;

  const auto it = tiles.tiles.find(key);
  if (it == tiles.tiles.end() || !it->second) return;
  const TileHeader& h = it->second->header;
  const double half = h.size * 0.5;
  const double tx0 = h.cx - half, tz0 = h.cz - half;
  const double tx1 = h.cx + half, tz1 = h.cz + half;

  bool needMaskSync = false;
  for (BuildingSlot& slot : buildings_) {
    if (!slot.loaded) continue;
    const bool inTile = (slot.def.x >= tx0 && slot.def.x <= tx1 && slot.def.z >= tz0 && slot.def.z <= tz1);
    const bool anchorInTile = slot.def.hasGroundAnchor &&
                              slot.def.groundAnchorX >= tx0 && slot.def.groundAnchorX <= tx1 &&
                              slot.def.groundAnchorZ >= tz0 && slot.def.groundAnchorZ <= tz1;
    if (inTile || anchorInTile) tryPlaceBuilding(slot, tiles);
    if (slot.placed) {
      if (slot.def.mask.overlaps(tx0, tz0, tx1, tz1) || slot.def.groundMask.overlaps(tx0, tz0, tx1, tz1)) {
        needMaskSync = true;
      } else {
        for (const LandmarkMaskBox& sb : slot.def.clearStruct) {
          if (sb.overlaps(tx0, tz0, tx1, tz1)) {
            needMaskSync = true;
            break;
          }
        }
      }
    }
  }
  for (DecalSlot& slot : decals_) {
    if (slot.mesh && slot.def.x >= tx0 - 15.0 && slot.def.x <= tx1 + 15.0 && slot.def.z >= tz0 - 15.0 && slot.def.z <= tz1 + 15.0) {
      slot.dirty = true;
    }
  }
  if (needMaskSync) {
    masksDirty_ = true;
    syncMasks(tiles, true);
  }
}

void LandmarkRenderer::clear(TileManager* tiles) {
  manifestGen_++;
  inflightFetches_ = 0;
  for (BuildingSlot& slot : buildings_) disposeBuilding(slot);
  for (DecalSlot& slot : decals_) disposeDecal(slot);
  if (tiles) unmaskAll(*tiles);
  else {
    maskState_->boxes.clear();
    maskedTiles_.clear();
  }
  lastActive_ = false;
  group->visible = false;
}

LandmarkRenderer::Stats LandmarkRenderer::stats() const {
  Stats st;
  st.manifestBuildings = buildingDefs_.size();
  st.manifestDecals = decalDefs_.size();
  st.inflightFetches = static_cast<size_t>(std::max(0, inflightFetches_));
  st.maskedTiles = maskedTiles_.size();
  for (const BuildingSlot& s : buildings_) {
    if (s.loaded) {
      st.loadedBuildings++;
      st.estimatedBytes += s.estimatedBytes;
      if (s.placed && s.node && s.node->visible) st.visibleBuildings++;
    }
  }
  for (const DecalSlot& d : decals_) {
    if (d.mesh && d.mesh->visible) st.loadedDecals++;
  }
  return st;
}

bool LandmarkRenderer::isBuildingReady(const std::string& id) const {
  for (const BuildingSlot& s : buildings_) {
    if (s.def.id == id) return s.loaded && s.placed && s.node && s.node->visible;
  }
  return false;
}

}  // namespace fs
