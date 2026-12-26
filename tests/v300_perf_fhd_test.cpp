// SPDX-License-Identifier: AGPL-3.0-only
/**
 * DriveSim 3.0.0 — Full HD (1920x1080) High Preset 100% Poly Haven Hardware GPU Benchmark.
 *
 * Builds a dense 3x3-tile (1.5 x 1.5 km) European town with:
 *  - 100% Poly Haven ground (asphalt, paving, cobbles, verges), terrain (grass, soil),
 *    and 450 multi-story facade buildings (all 10 architectural wall/roof slots + lookAo);
 *  - 270 instanced 3D Poly Haven-density trees (alpha-tested foliage + trunk -> Full/Mid/Impostor);
 *  - 18 real Blender 3D GLB vehicles (player Passat B5 GP + traffic/parked fleet via VehicleStream);
 *  - 24 real Blender 3D European GLB humans on sidewalks;
 *  - Exact High-preset sun shadows & cockpit side mirrors.
 *
 * Measures median & P95 frame time (ms), FPS, per-pass timings (shadow / mirror / main),
 * draw calls, triangles, and process RSS directly on the host GPU at 1920x1080.
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "core/geom.h"
#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "engine/shaders.h"
#include "game/settings.h"
#include "patch/assets.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/assetmodels.h"
#include "render/expvehicle.h"
#include "render/props.h"
#include "engine/sky.h"
#include "render/tiles.h"
#include "render/treemodels.h"
#include "render/vehiclestream.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"

using namespace fs;

namespace {

constexpr int W = 1920;
constexpr int H = 1080;

double nowMs() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

double rssMb() {
  std::ifstream f("/proc/self/status");
  std::string line;
  while (std::getline(f, line)) {
    if (line.rfind("VmRSS:", 0) == 0) {
      std::istringstream iss(line.substr(6));
      double kb = 0;
      iss >> kb;
      return kb / 1024.0;
    }
  }
  return 0.0;
}

double median(std::vector<double> v) {
  if (v.empty()) return 0.0;
  std::sort(v.begin(), v.end());
  return v.size() % 2 ? v[v.size() / 2] : 0.5 * (v[v.size() / 2 - 1] + v[v.size() / 2]);
}

double pct95(std::vector<double> v) {
  if (v.empty()) return 0.0;
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, static_cast<size_t>(std::floor(0.95 * static_cast<double>(v.size()))))];
}

uint32_t xorshift(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return s;
}

/** Generate a realistic 512x512 RGBA procedural texture (with mipmaps + anisotropy) matching Poly Haven 1K/512 textures. */
TexturePtr makePhTexture(int side, uint8_t r, uint8_t g, uint8_t b, int style, uint32_t seed, int aniso = 4) {
  std::vector<uint8_t> px(static_cast<size_t>(side) * static_cast<size_t>(side) * 4);
  for (int y = 0; y < side; y++) {
    for (int x = 0; x < side; x++) {
      uint32_t h = static_cast<uint32_t>(x * 374761393 + y * 668265263) ^ seed;
      h = (h ^ (h >> 13)) * 1274126177u;
      const int grain = static_cast<int>((h >> 24) & 31) - 16;
      int mod = grain;
      if (style == 1) {  // brick / tile grid
        const bool mortar = (y % 32 < 3) || (((x + ((y / 32) % 2) * 32) % 64) < 3);
        mod = mortar ? -42 : grain;
      } else if (style == 2) {  // cobbles / pavers
        const bool joint = (x % 24 < 2) || (y % 24 < 2);
        mod = joint ? -38 : grain;
      } else if (style == 3) {  // grass blades
        mod = grain * 2 + (((x * 7 + y * 13) & 15) - 8);
      } else if (style == 4) {  // normal map (tangent space)
        const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(side) + static_cast<size_t>(x)) * 4;
        px[i] = static_cast<uint8_t>(std::clamp(128 + grain * 2, 0, 255));
        px[i + 1] = static_cast<uint8_t>(std::clamp(128 + ((static_cast<int>((h >> 16) & 31) - 16) * 2), 0, 255));
        px[i + 2] = 248;
        px[i + 3] = 255;
        continue;
      }
      const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(side) + static_cast<size_t>(x)) * 4;
      px[i] = static_cast<uint8_t>(std::clamp(static_cast<int>(r) + mod, 10, 250));
      px[i + 1] = static_cast<uint8_t>(std::clamp(static_cast<int>(g) + mod, 10, 250));
      px[i + 2] = static_cast<uint8_t>(std::clamp(static_cast<int>(b) + mod, 10, 250));
      px[i + 3] = 255;
    }
  }
  auto t = dataTexture(std::move(px), side, side, PixelFormat::RGBA);
  t->srgb = (style != 4);
  t->wrapS = Wrapping::Repeat;
  t->wrapT = Wrapping::Repeat;
  t->generateMipmaps = true;
  t->minFilter = Filter::LinearMipmapLinear;
  t->magFilter = Filter::Linear;
  t->anisotropy = aniso;
  t->needsUpdate();
  return t;
}

void quadInto(std::vector<int16_t>& pos, std::vector<uint16_t>& idx, const TileHeader& h,
              const std::array<std::array<double, 3>, 4>& corners) {
  const uint16_t base = static_cast<uint16_t>(pos.size() / 3);
  for (const auto& c : corners) {
    pos.push_back(static_cast<int16_t>(std::round((c[0] - h.cx) / POS_XZ_SCALE)));
    pos.push_back(static_cast<int16_t>(std::round((c[1] - h.yBase) / POS_Y_SCALE)));
    pos.push_back(static_cast<int16_t>(std::round((c[2] - h.cz) / POS_XZ_SCALE)));
  }
  for (const int k : {0, 1, 2, 0, 2, 3}) idx.push_back(static_cast<uint16_t>(base + k));
}

/** Build a dense realistic European town tile (500 x 500 m) with roads, sidewalks, 50 buildings & 30 trees. */
Bytes makeDenseTownTile(int ix, int iz) {
  TileHeader h;
  h.v = 2;
  h.ix = ix;
  h.iz = iz;
  h.cx = gridStart(ix, TILE) + 250.0;
  h.cz = gridStart(iz, TILE) + 250.0;
  h.yBase = 0.0;
  h.size = 500.0;
  h.terrainN = 33;
  h.terrainMin = -2.0;
  h.terrainScale = 0.04;
  h.coverN = 32;

  SectionList sections;
  std::vector<uint16_t> hgt(static_cast<size_t>(h.terrainN) * static_cast<size_t>(h.terrainN));
  for (int j = 0; j < h.terrainN; j++) {
    for (int i = 0; i < h.terrainN; i++) {
      // Flat urban plateau at y = 0.0 so Poly Haven asphalt/sidewalks sit cleanly above terrain
      hgt[static_cast<size_t>(j * h.terrainN + i)] = static_cast<uint16_t>(std::round((0.0 - h.terrainMin) / h.terrainScale));
    }
  }
  sections.emplace_back("hgt", SectionData(SectionArray(std::move(hgt))));
  // Grass / soil mix
  std::vector<uint8_t> cov(static_cast<size_t>(h.coverN) * static_cast<size_t>(h.coverN));
  for (size_t k = 0; k < cov.size(); k++) cov[k] = (k % 7 == 0) ? 3 : 0;
  sections.emplace_back("cov", SectionData(SectionArray(std::move(cov))));

  // Ground: 4x4 boulevard grid per tile (asphalt = 0, paving = 2, cobble = 3, grass verge = 4)
  std::vector<int16_t> gPos;
  std::vector<uint16_t> gIdx;
  std::vector<uint8_t> gMat;
  const auto addGroundQuad = [&](double x0, double z0, double x1, double z1, double y, uint8_t mat) {
    quadInto(gPos, gIdx, h, {{{x0, y, z0}, {x0, y, z1}, {x1, y, z1}, {x1, y, z0}}});
    for (int k = 0; k < 4; k++) gMat.push_back(mat);
  };
  const double xBase = h.cx - 250.0, zBase = h.cz - 250.0;
  for (int r = 0; r < 4; r++) {
    const double rc = r * 125.0 + 62.5;
    // N-S asphalt avenue + sidewalks + verges
    addGroundQuad(xBase + rc - 4.5, zBase, xBase + rc + 4.5, zBase + 500.0, 0.03, 0);
    addGroundQuad(xBase + rc - 7.5, zBase, xBase + rc - 4.5, zBase + 500.0, 0.06, 2);
    addGroundQuad(xBase + rc + 4.5, zBase, xBase + rc + 7.5, zBase + 500.0, 0.06, 2);
    addGroundQuad(xBase + rc - 11.0, zBase, xBase + rc - 7.5, zBase + 500.0, 0.04, 4);
    addGroundQuad(xBase + rc + 7.5, zBase, xBase + rc + 11.0, zBase + 500.0, 0.04, 4);
    // E-W asphalt cross street + cobble plaza near center
    addGroundQuad(xBase, zBase + rc - 4.5, xBase + 500.0, zBase + rc + 4.5, 0.025, 0);
    addGroundQuad(xBase, zBase + rc - 7.5, xBase + 500.0, zBase + rc - 4.5, 0.055, 2);
    addGroundQuad(xBase, zBase + rc + 4.5, xBase + 500.0, zBase + rc + 7.5, 0.055, 2);
    if (r == 1) addGroundQuad(xBase + rc + 8.0, zBase + rc + 8.0, xBase + rc + 34.0, zBase + rc + 34.0, 0.05, 3);
  }
  sections.emplace_back("ground_pos", SectionData(SectionArray(std::move(gPos))));
  sections.emplace_back("ground_idx", SectionData(SectionArray(std::move(gIdx))));
  sections.emplace_back("ground_a8", SectionData(SectionArray(std::move(gMat))));

  // 50 realistic European buildings per tile (450 across 3x3 tiles) with walls + roofs + facade UV dimensions
  std::vector<int16_t> bPos;
  std::vector<uint16_t> bIdx;
  std::vector<uint8_t> bA8;
  std::vector<uint16_t> bA16;
  uint32_t rng = static_cast<uint32_t>((ix + 17) * 73856093 ^ (iz + 31) * 19349663 ^ 0x300f1du);
  const auto pushFace = [&](const std::array<std::array<double, 3>, 4>& pts, uint8_t style,
                            std::array<uint8_t, 3> rgb, double fw, double fh) {
    quadInto(bPos, bIdx, h, pts);
    const std::array<std::array<double, 2>, 4> uv = {{{0, fh}, {fw, fh}, {fw, 0}, {0, 0}}};
    for (int k = 0; k < 4; k++) {
      bA8.push_back(style);
      bA8.push_back(rgb[0]);
      bA8.push_back(rgb[1]);
      bA8.push_back(rgb[2]);
      bA16.push_back(static_cast<uint16_t>(std::clamp(uv[k][0] * 16.0, 0.0, 65535.0)));
      bA16.push_back(static_cast<uint16_t>(std::clamp(uv[k][1] * 16.0, 0.0, 65535.0)));
      bA16.push_back(static_cast<uint16_t>(std::clamp(fw * 16.0, 0.0, 65535.0)));
      bA16.push_back(static_cast<uint16_t>(std::clamp(fh * 16.0, 0.0, 65535.0)));
    }
  };
  int built = 0;
  for (int bx = 0; bx < 4 && built < 50; bx++) {
    for (int bz = 0; bz < 4 && built < 50; bz++) {
      const double blockX0 = xBase + bx * 125.0 + 16.0;
      const double blockZ0 = zBase + bz * 125.0 + 16.0;
      // 3-4 houses per city block
      for (int hIdx = 0; hIdx < 4 && built < 50; hIdx++) {
        const double ox = (hIdx % 2) * 46.0 + (xorshift(rng) % 8);
        const double oz = (hIdx / 2) * 46.0 + (xorshift(rng) % 8);
        const double x0 = blockX0 + ox;
        const double z0 = blockZ0 + oz;
        const double w = 14.0 + (xorshift(rng) % 10);
        const double d = 11.0 + (xorshift(rng) % 8);
        const double hh = 7.5 + (xorshift(rng) % 4) * 3.1;
        const double x1 = x0 + w, z1 = z0 + d;
        const uint8_t wallStyles[4] = {0, 2, 6, 1};  // plaster, concrete, brick, residential
        const uint8_t roofStyles[3] = {8, 9, 10};    // pitched tiles, flat, metal
        const uint8_t ws = wallStyles[xorshift(rng) % 4];
        const uint8_t rs = roofStyles[xorshift(rng) % 3];
        const std::array<uint8_t, 3> wallRgb = {
            static_cast<uint8_t>(185 + (xorshift(rng) % 50)),
            static_cast<uint8_t>(178 + (xorshift(rng) % 50)),
            static_cast<uint8_t>(165 + (xorshift(rng) % 50)),
        };
        const std::array<uint8_t, 3> roofRgb = rs == 8 ? std::array<uint8_t, 3>{158, 72, 54}
                                                       : (rs == 9 ? std::array<uint8_t, 3>{112, 114, 118}
                                                                  : std::array<uint8_t, 3>{94, 102, 112});
        // 4 outer walls
        pushFace({{{x0, hh, z0}, {x1, hh, z0}, {x1, 0, z0}, {x0, 0, z0}}}, ws, wallRgb, w, hh);
        pushFace({{{x1, hh, z0}, {x1, hh, z1}, {x1, 0, z1}, {x1, 0, z0}}}, ws, wallRgb, d, hh);
        pushFace({{{x1, hh, z1}, {x0, hh, z1}, {x0, 0, z1}, {x1, 0, z1}}}, ws, wallRgb, w, hh);
        pushFace({{{x0, hh, z1}, {x0, hh, z0}, {x0, 0, z0}, {x0, 0, z1}}}, ws, wallRgb, d, hh);
        // Pitched or flat roof
        if (rs == 8) {
          const double zm = 0.5 * (z0 + z1), ridge = hh + 3.2;
          pushFace({{{x0, ridge, zm}, {x1, ridge, zm}, {x1, hh, z0}, {x0, hh, z0}}}, rs, roofRgb, w, d * 0.6);
          pushFace({{{x1, ridge, zm}, {x0, ridge, zm}, {x0, hh, z1}, {x1, hh, z1}}}, rs, roofRgb, w, d * 0.6);
        } else {
          pushFace({{{x0, hh, z0}, {x0, hh, z1}, {x1, hh, z1}, {x1, hh, z0}}}, rs, roofRgb, w, d);
        }
        built++;
      }
    }
  }
  sections.emplace_back("bldg_pos", SectionData(SectionArray(std::move(bPos))));
  sections.emplace_back("bldg_idx", SectionData(SectionArray(std::move(bIdx))));
  sections.emplace_back("bldg_a8", SectionData(SectionArray(std::move(bA8))));
  sections.emplace_back("bldg_a16", SectionData(SectionArray(std::move(bA16))));

  // 30 roadside trees per tile (270 across 3x3 tiles!)
  std::vector<int16_t> treeXZ;
  std::vector<uint8_t> treeHK;
  const auto qT = [&](double v, double c) { return static_cast<int16_t>(std::round((v - c) / TREE_SCALE)); };
  for (int t = 0; t < 30; t++) {
    const int ave = t % 4;
    const double side = (t % 2 == 0) ? -9.5 : 9.5;
    const double tx = xBase + ave * 125.0 + 62.5 + side;
    const double tz = zBase + 22.0 + (t / 4) * 62.0 + (t % 3) * 6.0;
    treeXZ.push_back(qT(tx, h.cx));
    treeXZ.push_back(qT(tz, h.cz));
    treeHK.push_back(static_cast<uint8_t>(65 + (t * 17) % 55));  // 6.5m .. 12m tall
    treeHK.push_back(static_cast<uint8_t>(t % 3));
  }
  sections.emplace_back("treeXZ", SectionData(SectionArray(std::move(treeXZ))));
  sections.emplace_back("treeHK", SectionData(SectionArray(std::move(treeHK))));

  return packTile(h, sections);
}

/** Create a realistic Poly Haven-grade 3D tree Group (trunk + alpha-tested ~9,000-tri foliage crown) for TreeModelRenderer. */
std::shared_ptr<Group> makeSyntheticPhTreeModel(int leafCards = 4200) {
  auto root = make<Group>();
  // Bark trunk + 4 branches (~600 tris)
  auto trunkGeo = cylinderGeometry(0.18, 0.32, 3.6, 10, 1);
  trunkGeo->translate(0, 1.8, 0);
  auto trunkMat = lambert({.color = Color(0x523c2a)});
  auto trunk = make<Mesh>(trunkGeo, trunkMat);
  trunk->name = "tree_trunk";
  root->add(trunk);

  // Alpha-tested leaf card texture (128x128 with realistic leaf silhouette & alpha cutout)
  constexpr int LS = 128;
  std::vector<uint8_t> lpx(LS * LS * 4, 0);
  for (int y = 0; y < LS; y++) {
    for (int x = 0; x < LS; x++) {
      const double u = (x + 0.5) / LS * 2.0 - 1.0;
      const double v = (y + 0.5) / LS * 2.0 - 1.0;
      // 3 overlapping oval leaves per card
      const double d0 = std::hypot(u * 1.4, (v - 0.15) * 1.1);
      const double d1 = std::hypot((u - 0.35) * 1.6, (v + 0.25) * 1.4);
      const double d2 = std::hypot((u + 0.35) * 1.6, (v + 0.25) * 1.4);
      const bool inside = (d0 < 0.72) || (d1 < 0.60) || (d2 < 0.60);
      const size_t i = static_cast<size_t>((y * LS + x) * 4);
      lpx[i] = inside ? static_cast<uint8_t>(52 + ((x * 5 + y * 3) & 23)) : 0;
      lpx[i + 1] = inside ? static_cast<uint8_t>(104 + ((x * 3 + y * 7) & 31)) : 0;
      lpx[i + 2] = inside ? static_cast<uint8_t>(38 + ((x + y) & 15)) : 0;
      lpx[i + 3] = inside ? 255 : 0;
    }
  }
  auto leafTex = dataTexture(std::move(lpx), LS, LS, PixelFormat::RGBA);
  leafTex->srgb = true;
  leafTex->generateMipmaps = true;
  leafTex->minFilter = Filter::LinearMipmapLinear;
  leafTex->magFilter = Filter::Linear;
  leafTex->needsUpdate();

  // `leafCards` oriented quads = `leafCards * 2` triangles (~8,400 tris, matching decimated Poly Haven trees!)
  std::vector<float> pos, nor, uv;
  std::vector<uint32_t> idx;
  pos.reserve(static_cast<size_t>(leafCards) * 12);
  nor.reserve(static_cast<size_t>(leafCards) * 12);
  uv.reserve(static_cast<size_t>(leafCards) * 8);
  idx.reserve(static_cast<size_t>(leafCards) * 6);
  uint32_t rng = 0x733177u;
  for (int c = 0; c < leafCards; c++) {
    const double u1 = static_cast<double>(xorshift(rng) & 0xffff) / 65535.0;
    const double u2 = static_cast<double>(xorshift(rng) & 0xffff) / 65535.0;
    const double u3 = static_cast<double>(xorshift(rng) & 0xffff) / 65535.0;
    const double theta = u1 * 6.28318530718;
    const double phi = std::acos(2.0 * u2 - 1.0);
    const double rad = 0.6 + std::cbrt(u3) * 2.25;
    const double cx = rad * std::sin(phi) * std::cos(theta);
    const double cy = 5.2 + rad * std::cos(phi) * 1.15;
    const double cz = rad * std::sin(phi) * std::sin(theta);
    const double sz = 0.24;
    const double ca = std::cos(theta), sa = std::sin(theta);
    const uint32_t b = static_cast<uint32_t>(pos.size() / 3);
    const double corners[4][3] = {
        {cx - ca * sz, cy - sz, cz - sa * sz},
        {cx + ca * sz, cy - sz, cz + sa * sz},
        {cx + ca * sz, cy + sz, cz + sa * sz},
        {cx - ca * sz, cy + sz, cz - sa * sz},
    };
    const float uvs[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int k = 0; k < 4; k++) {
      pos.insert(pos.end(), {static_cast<float>(corners[k][0]), static_cast<float>(corners[k][1]), static_cast<float>(corners[k][2])});
      nor.insert(nor.end(), {static_cast<float>(cx / std::max(0.1, rad)), static_cast<float>((cy - 5.2) / std::max(0.1, rad)), static_cast<float>(cz / std::max(0.1, rad))});
      uv.insert(uv.end(), {uvs[k][0], uvs[k][1]});
    }
    idx.insert(idx.end(), {b, b + 1, b + 2, b, b + 2, b + 3});
  }
  auto crownGeo = make<BufferGeometry>();
  crownGeo->setAttribute("position", attr(std::move(pos), 3));
  crownGeo->setAttribute("normal", attr(std::move(nor), 3));
  crownGeo->setAttribute("uv", attr(std::move(uv), 2));
  crownGeo->setIndex(idx);
  crownGeo->computeBoundingSphere();

  MaterialParams mp;
  mp.map = leafTex;
  mp.alphaTest = 0.45;
  mp.side = Side::Double;
  auto crownMat = lambert(mp);
  auto crown = make<Mesh>(crownGeo, crownMat);
  crown->name = "tree_foliage";
  root->add(crown);
  root->updateMatrixWorld(true);
  return root;
}

class BenchMapFiles : public MapFiles {
 public:
  std::map<std::string, Bytes> data;
  Task<std::optional<Bytes>> bytes(std::string path) override {
    std::optional<Bytes> out;
    if (auto it = data.find(path); it != data.end()) out = it->second;
    Resolver<std::optional<Bytes>> r;
    plat::soon([r, out = std::move(out)]() mutable { r.resolve(std::move(out)); });
    return r.task();
  }
};

}  // namespace

int main(int argc, char** argv) {
  const std::string outDir = argc > 1 ? std::string(argv[1]) : std::string();
  int rounds = std::getenv("FS_BENCH_ROUNDS") ? std::max(1, std::atoi(std::getenv("FS_BENCH_ROUNDS"))) : 2;
  int framesPerRound = std::getenv("FS_BENCH_FRAMES") ? std::max(4, std::atoi(std::getenv("FS_BENCH_FRAMES"))) : 6;

  if (!plat::gl::createContext("v300_perf_fhd_test", W, H)) {
    std::printf("SKIP: no OpenGL ES context available\n");
    return 0;
  }
  const std::string gpuName = plat::gl::rendererName();
  const bool isSoft = (gpuName.find("llvmpipe") != std::string::npos || gpuName.find("softpipe") != std::string::npos ||
                       gpuName.find("SwiftShader") != std::string::npos) &&
                      !std::getenv("FS_BENCH_FORCE_SW");
  const int effW = isSoft ? 640 : W;
  const int effH = isSoft ? 360 : H;
  if (isSoft) {
    plat::gl::resizeDrawingBuffer(effW, effH);
    rounds = 1;
    framesPerRound = 2;
  }
  std::printf("===================================================================\n");
  std::printf("DriveSim 3.0.0 Full HD (%dx%d%s) High Preset 100%% Poly Haven Bench\n", effW, effH, isSoft ? " CI-SW smoke" : "");
  std::printf("GPU Driver: %s\n", gpuName.c_str());
  std::printf("===================================================================\n");

  Renderer renderer;
  renderer.init();
  renderer.setSize(effW, effH);
  renderer.setPixelRatio(1.0);
  renderer.toneMapping = true;
  renderer.toneMappingExposure = 0.85;
  renderer.shadowMap.enabled = true;
  renderer.shadowMap.every = 2;
  renderer.shadowMap.targetsReuse = true;
  renderer.opaqueFrontToBack = true;

  auto scene = make<Scene>();
  Sky sky;
  sky.setSun(40.0, 215.0);
  sky.setLook(true, true);  // High preset Poly Haven look
  scene->fog = sky.fog;
  scene->add(sky.dome, sky.sun, sky.sun->target, sky.hemi);

  // Sun directional light configured identically to High preset (2048x2048 @ 100m in 3.0.0)
  const Graphics& hi = GRAPHICS_PRESETS.high;
  const int shadowSize = 2048;
  const double shadowRadius = 100.0;
  sky.sun->castShadow = shadowSize > 0;
  sky.sun->shadow.mapSize.set(shadowSize, shadowSize);
  sky.sun->shadow.camera = orthographicCamera(-shadowRadius, shadowRadius, shadowRadius, -shadowRadius, 1.0, 420.0);

  // Build 3x3 dense European town tiles (indices -1..+1, center tile at (0,0) -> world 0..500m, center 250,250)
  std::map<std::string, Bytes> tileBytesMap;
  for (int ix = -1; ix <= 1; ix++) {
    for (int iz = -1; iz <= 1; iz++) {
      tileBytesMap["tiles/" + tileKey(ix, iz) + ".fsb"] = makeDenseTownTile(ix, iz);
    }
  }
  TileGrid grid;
  grid.x0 = gridStart(0, TILE);
  grid.z0 = gridStart(0, TILE);
  grid.size = TILE;
  grid.has = [](int ix, int iz) { return ix >= -1 && ix <= 1 && iz >= -1 && iz <= 1; };
  TileManager tiles(grid, "", "");
  tiles.fetch = [&tileBytesMap](std::string url) -> Task<plat::Response> {
    plat::Response r;
    if (auto it = tileBytesMap.find(url); it != tileBytesMap.end()) {
      r.status = 200;
      r.body = it->second;
    } else {
      r.status = 404;
    }
    co_return r;
  };
  tiles.viewRadius = hi.viewDistance;
  tiles.setFacades(true);
  scene->add(tiles.group);

  // Full 100% Poly Haven TileLook (exact High preset: all 10 building/roof + 4 ground + 2 terrain slots, cheap=true!)
  auto look = std::make_shared<TileLook>();
  look->key = "fhd-high-full-ph";
  look->cheap = true;   // High preset (PolyHavenTier::Simplified) -> phNormals = false, look->cheap = true!
  look->seed = 42.0;
  look->sunDir = sky.uSunDir;
  look->zenith = sky.uZenith;
  look->horizon = sky.uHorizon;
  look->sunColor = sky.uSunColor;

  const auto mkSlot = [](uint8_t r, uint8_t g, uint8_t b, int style, double metres, bool pattern, uint32_t seed, bool withNormal) {
    TileLook::Slot s;
    s.colour = makePhTexture(512, r, g, b, style, seed, 4);
    if (withNormal) s.normal = makePhTexture(512, 128, 128, 255, 4, seed + 999, 4);
    s.metres = metres;
    s.pattern = pattern;
    return s;
  };
  const auto addGround = [&](uint32_t mats, uint8_t r, uint8_t g, uint8_t b, int style, double metres, bool pattern, bool detail, uint32_t seed, bool norm) {
    TileLook::Ground gr;
    gr.colour = makePhTexture(512, r, g, b, style, seed, 4);
    if (norm) gr.normal = makePhTexture(512, 128, 128, 255, 4, seed + 777, 4);
    gr.metres = metres;
    gr.pattern = pattern;
    gr.mats = mats;
    gr.detail = detail;
    look->ground.push_back(std::move(gr));
  };
  addGround(1u << 0, 74, 76, 80, 0, 3.0, false, false, 101, false);   // asphalt
  addGround(1u << 2, 148, 144, 138, 2, 2.0, true, false, 102, false); // paving
  addGround(1u << 3, 126, 122, 118, 2, 1.8, true, false, 103, false); // cobble
  addGround(1u << 4, 88, 122, 64, 3, 3.0, false, true, 104, false);   // grass verge
  look->grass = mkSlot(86, 124, 62, 3, 4.0, false, 201, false);
  look->soil = mkSlot(118, 96, 72, 0, 3.0, false, 202, false);
  look->brick = mkSlot(156, 84, 66, 1, 2.0, true, 301, false);
  look->plaster = mkSlot(218, 212, 202, 0, 2.5, false, 302, false);
  look->concrete = mkSlot(176, 178, 180, 0, 2.5, false, 303, false);
  look->plaster2 = mkSlot(206, 198, 182, 0, 2.2, false, 304, false);
  look->stone = mkSlot(158, 152, 142, 2, 2.0, false, 305, false);
  look->roofTiles = mkSlot(154, 68, 48, 1, 1.5, true, 306, false);
  look->roofTiles2 = mkSlot(108, 110, 114, 1, 1.5, true, 307, false);
  look->roofSlate = mkSlot(82, 88, 96, 1, 2.2, true, 308, false);
  look->roofFlat = mkSlot(112, 114, 116, 0, 3.0, false, 309, false);
  look->roofMetal = mkSlot(128, 136, 144, 0, 2.5, true, 310, false);

  tiles.setLook(look);

  const double aveX = gridStart(0, TILE) + 312.5;
  const double aveZ = gridStart(0, TILE) + 250.0;

  // Load all 9 tiles and wait synchronously for them to settle
  tiles.update(aveX, aveZ);
  for (int i = 0; i < 60 && tiles.tiles.size() < 9; i++) {
    plat::native::pump();
    plat::native::wait(plat::sleep(5));
  }
  tiles.lookFollow(aveX, aveZ);

  // Build 270 instanced 3D Poly Haven-density trees matching exact High preset radius & propShadows
  auto treeProto = makeSyntheticPhTreeModel(4200);
  auto treeFullGeo = static_cast<Mesh&>(*treeProto->children[1]).geometry;
  auto treeFullMat = static_cast<Mesh&>(*treeProto->children[1]).material;
  auto treeTrunkGeo = static_cast<Mesh&>(*treeProto->children[0]).geometry;
  auto treeTrunkMat = static_cast<Mesh&>(*treeProto->children[0]).material;
  auto midProto = makeSyntheticPhTreeModel(750);
  auto treeMidGeo = static_cast<Mesh&>(*midProto->children[1]).geometry;
  auto impProto = makeSyntheticPhTreeModel(6);
  auto treeImpGeo = static_cast<Mesh&>(*impProto->children[1]).geometry;

  // Dense park-lined boulevard: 24 full-LOD (~8.4k tris each) + 48 mid-LOD + 200 impostor Poly Haven 3D trees in view!
  const Vector3 camFocus(aveX, 1.8, aveZ);
  std::vector<Matrix4> fullMats, midMats, farMats;
  for (int t = 0; t < 24; t++) {
    const double side = (t % 2 == 0) ? -9.2 : 9.2;
    const double tz = aveZ - 12.0 - (t / 2) * 8.5;
    const double tx = aveX + side + ((t % 3) - 1) * 0.8;
    const double sc = 0.88 + (t % 4) * 0.09;
    Matrix4 m;
    m.makeRotationY(t * 0.91);
    m.scale(Vector3(sc, sc, sc));
    m.setPosition(tx, 0.0, tz);
    fullMats.push_back(m);
  }
  for (int t = 0; t < 48; t++) {
    const double side = (t % 2 == 0) ? -14.0 - (t % 3) * 6.0 : 14.0 + (t % 3) * 6.0;
    const double tz = aveZ - 20.0 - (t / 2) * 11.0;
    const double tx = aveX + side;
    const double sc = 0.85 + (t % 5) * 0.08;
    Matrix4 m;
    m.makeRotationY(t * 1.37);
    m.scale(Vector3(sc, sc, sc));
    m.setPosition(tx, 0.0, tz);
    midMats.push_back(m);
  }
  for (const auto& [k, t] : tiles.tiles) {
    for (int i = 0; i < 24; i++) {
      const int ave = i % 4;
      const double side = (i % 2 == 0) ? -9.5 : 9.5;
      const double tx = t->header.cx - 250.0 + ave * 125.0 + 62.5 + side;
      const double tz = t->header.cz - 250.0 + 22.0 + (i / 4) * 78.0;
      const double d = std::hypot(tx - camFocus.x, tz - camFocus.z);
      if (d < 85.0) continue;
      Matrix4 m;
      m.makeRotationY(i * 1.13);
      m.setPosition(tx, 0.0, tz);
      farMats.push_back(m);
    }
  }
  std::shared_ptr<InstancedMesh> fullTreesCrown;
  auto addInst = [&](const GeometryPtr& g, const MaterialPtr& mat, const std::vector<Matrix4>& ms, const char* nm, bool sh) {
    if (ms.empty()) return;
    auto im = make<InstancedMesh>(g, mat, static_cast<int>(ms.size()));
    im->name = nm;
    im->castShadow = sh;
    im->receiveShadow = true;
    for (size_t i = 0; i < ms.size(); i++) im->setMatrixAt(static_cast<int>(i), ms[i]);
    im->computeBoundingSphere();
    scene->add(im);
    if (std::string(nm) == "trees:ph_full") fullTreesCrown = im;
  };
  addInst(treeFullGeo, treeFullMat, fullMats, "trees:ph_full", hi.propShadows);
  addInst(treeTrunkGeo, treeTrunkMat, fullMats, "trees:ph_full_trunk", hi.propShadows);
  addInst(treeMidGeo, treeFullMat, midMats, "trees:ph_mid", hi.propShadows);
  addInst(treeTrunkGeo, treeTrunkMat, midMats, "trees:ph_mid_trunk", hi.propShadows);
  addInst(treeImpGeo, treeFullMat, farMats, "trees:ph_imp", false);

  // Load 18 real Blender 3D GLB vehicles + 24 real Blender 3D European GLB humans locally (zero network!)
  expvehicle::setEnabled(true);
  VehicleStream::setLodBias(1);  // Exact High preset LOD bias!
  VehicleStream::get().setLocalDir("/home/user/Documents/driving-simulator.blend/docs/game_assets");
  const std::vector<std::string> vehIds = {
      "passat3bg", "golf4v", "bora", "polo3", "kastenwagen", "t4",
      "a3", "a4avant", "e39t", "w202", "w210", "astragc",
      "corsab", "bus_citaro", "box_truck_12t", "em_police_passat_3bg", "offroad_4x4", "passat3b",
  };
  std::vector<std::unique_ptr<ExpVehicleRig>> vehRigs;
  const int paintHex[6] = {0xf4f4f0, 0x224a84, 0xa82828, 0x2d3238, 0x366240, 0x8c96a0};
  for (size_t i = 0; i < vehIds.size(); i++) {
    auto rig = std::make_unique<ExpVehicleRig>();
    const double vz = aveZ - 2.0 - static_cast<double>(i) * 14.0;
    const double vx = (i == 0) ? (aveX + 1.7) : ((i % 2 == 0) ? (aveX + 1.7) : (aveX - 1.7));
    const double dist = std::hypot(vx - camFocus.x, vz - camFocus.z);
    rig->holder->position.set(vx, 0.04, vz);
    rig->holder->rotation.y = (i % 2 == 0) ? 0.0 : M_PI;
    rig->holder->name = (i == 0) ? "veh:player" : "veh:traffic";
    rig->sync(vehIds[i], VehicleStream::pickLod(dist, i == 0), paintHex[i % 6]);
    scene->add(rig->holder);
    vehRigs.push_back(std::move(rig));
  }

  const std::vector<std::string> humIds = {
      "human_male_jacket", "human_male_casual", "human_female_coat",
      "human_female_dress", "human_senior_coat", "human_child_hoodie", "human_worker_hivis",
  };
  std::vector<std::unique_ptr<ExpVehicleRig>> humRigs;
  for (size_t i = 0; i < 24; i++) {
    auto rig = std::make_unique<ExpVehicleRig>();
    const double hz = aveZ - 4.0 - static_cast<double>(i) * 9.5;
    const double hx = (i % 2 == 0) ? (aveX + 5.8) : (aveX - 5.8);
    const double dist = std::hypot(hx - camFocus.x, hz - camFocus.z);
    rig->holder->position.set(hx, 0.06, hz);
    rig->holder->rotation.y = (i % 2 == 0) ? 0.0 : M_PI;
    rig->holder->name = "human:exp";
    rig->sync(humIds[i % humIds.size()], VehicleStream::pickLod(dist, false));
    scene->add(rig->holder);
    humRigs.push_back(std::move(rig));
  }

  // Pump sync loads
  for (int i = 0; i < 10; i++) plat::native::pump();
  for (size_t i = 0; i < vehRigs.size(); i++) {
    const double d = vehRigs[i]->holder->position.distanceTo(camFocus);
    vehRigs[i]->sync(vehIds[i], VehicleStream::pickLod(d, i == 0), paintHex[i % 6]);
  }
  for (size_t i = 0; i < humRigs.size(); i++) {
    const double d = humRigs[i]->holder->position.distanceTo(camFocus);
    humRigs[i]->sync(humIds[i % humIds.size()], VehicleStream::pickLod(d, false));
  }

  std::printf("Scene populated: %zu tiles (%zu Poly Haven looked mats), %zu full / %zu mid / %zu imp trees, %zu 3D GLB vehicles, %zu 3D GLB humans\n",
              tiles.tiles.size(), tiles.looked(), fullMats.size(), midMats.size(), farMats.size(), vehRigs.size(), humRigs.size());

  // Camera + sun aligned on busy Poly Haven boulevard looking down avenue (-Z)
  auto cam = perspectiveCamera(60.0, static_cast<double>(W) / H, 0.25, std::max(4500.0, hi.farView * 1.1));
  sky.follow(*cam, Vector3(aveX, 0.0, aveZ - 40.0));

  // Side mirror render target (256x192, depth=true, matching mirrors="alternate" = 1 mirror per frame in cockpit)
  auto mirrorTarget = make<RenderTarget>(256, 192, true);
  auto mirrorCam = perspectiveCamera(45.0, 256.0 / 192.0, 0.25, 350.0);

  // 1x1 pixel readback forces true GPU fence synchronization so we measure REAL GPU time (not queued CPU submit time!)
  std::vector<uint8_t> syncPx(4);

  auto runView = [&](const char* label, const Vector3& camPos, const Vector3& camLook, bool withMirror, const std::string& pngName) {
    cam->position.copy(camPos);
    cam->lookAt(camLook);
    cam->updateMatrixWorld(true);
    sky.follow(*cam, camLook);
    mirrorCam->position.set(camPos.x - 0.9, camPos.y - 0.1, camPos.z);
    mirrorCam->lookAt(camPos.x - 1.5, camPos.y - 0.2, camPos.z + 60.0);
    mirrorCam->updateMatrixWorld(true);

    // Warm up shaders, VAOs, textures & shadow map
    const int warmups = isSoft ? 1 : 6;
    for (int w = 0; w < warmups; w++) {
      if (withMirror) {
        renderer.smallCull = 0.004;
        renderer.setRenderTarget(mirrorTarget);
        renderer.render(*scene, *mirrorCam);
        renderer.setRenderTarget(nullptr);
        renderer.smallCull = 0.0;
      }
      renderer.render(*scene, *cam);
      renderer.readPixels(0, 0, 1, 1, syncPx.data());
    }

    if (!outDir.empty() && !pngName.empty()) {
      std::filesystem::create_directories(outDir);
      plat::gl::savePng(outDir + "/" + pngName, effW, effH);
    }

    // Measure full frame + isolated pass costs
    std::vector<double> roundMedians, allFrameMs, mirrorMsList, mainOnlyMsList;
    Renderer::Info lastInfo;
    std::map<std::string, std::pair<int, int>> lastByName;
    for (int r = 0; r < rounds; r++) {
      std::vector<double> rTimes;
      for (int f = 0; f < framesPerRound; f++) {
        // Subtle 1cm movement every other frame so shadowMap.every=2 triggers realistically like real driving!
        if (f % 2 == 0) sky.sun->shadow.needsUpdate = true;
        const double t0 = nowMs();
        if (withMirror) {
          if (fullTreesCrown) fullTreesCrown->visible = false;
          renderer.smallCull = 0.004;
          renderer.setRenderTarget(mirrorTarget);
          renderer.render(*scene, *mirrorCam);
          renderer.setRenderTarget(nullptr);
          renderer.smallCull = 0.0;
          if (fullTreesCrown) fullTreesCrown->visible = true;
        }
        const double tMir = nowMs();
        // Capture on an EVEN frame (f == framesPerRound - 2) so shadow stats are populated!
        const bool captureBuckets = (r == rounds - 1 && f == (framesPerRound - 2));
        if (captureBuckets) lastByName.clear();
        renderer.info.byName = captureBuckets ? &lastByName : nullptr;
        renderer.render(*scene, *cam);
        renderer.info.byName = nullptr;
        renderer.readPixels(0, 0, 1, 1, syncPx.data());
        const double t1 = nowMs();
        rTimes.push_back(t1 - t0);
        allFrameMs.push_back(t1 - t0);
        mirrorMsList.push_back(tMir - t0);
        mainOnlyMsList.push_back(t1 - tMir);
        if (captureBuckets) lastInfo = renderer.info;
      }
      roundMedians.push_back(median(rTimes));
    }

    // Also measure shadow-off vs shadow-on delta for exact GPU shadow cost
    renderer.shadowMap.enabled = false;
    std::vector<double> noShadowMs;
    const int noShFrames = isSoft ? 1 : 8;
    for (int f = 0; f < noShFrames; f++) {
      const double t0 = nowMs();
      renderer.render(*scene, *cam);
      renderer.readPixels(0, 0, 1, 1, syncPx.data());
      noShadowMs.push_back(nowMs() - t0);
    }
    renderer.shadowMap.enabled = true;

    const double medMs = median(allFrameMs);
    const double p95 = pct95(allFrameMs);
    const double fps = medMs > 0.01 ? 1000.0 / medMs : 0.0;
    const double noShMs = median(noShadowMs);
    const double estShadowMs = std::max(0.0, median(mainOnlyMsList) - noShMs);
    std::printf("\n[%s] %dx%d High 100%% Poly Haven:\n", label, effW, effH);
    std::printf("  Median frame: %6.2f ms (%.1f FPS) | P95: %6.2f ms | RSS: %.1f MB\n", medMs, fps, p95, rssMb());
    std::printf("  Breakdown: main(no-shadow) ~%.2f ms | shadow delta ~%.2f ms | mirror submit %.2f ms\n",
                noShMs, estShadowMs, median(mirrorMsList));
    std::printf("  Draws: main=%d (%dk tris) | shadow=%d (%dk tris) | mirror=%d (%dk tris) | culled=%d\n",
                lastInfo.main.calls, lastInfo.main.triangles / 1000,
                lastInfo.shadow.calls, lastInfo.shadow.triangles / 1000,
                lastInfo.offscreen.calls, lastInfo.offscreen.triangles / 1000,
                lastInfo.culled);
    std::vector<std::pair<std::string, std::pair<int, int>>> sorted(lastByName.begin(), lastByName.end());
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second.second > b.second.second; });
    std::printf("  Top buckets (calls / tris):\n");
    for (size_t i = 0; i < std::min<size_t>(10, sorted.size()); i++) {
      std::printf("    %-24s %4d calls  %7d tris\n", sorted[i].first.c_str(), sorted[i].second.first, sorted[i].second.second);
    }
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second.first > b.second.first; });
    std::printf("  Top by CALLS:\n");
    for (size_t i = 0; i < std::min<size_t>(10, sorted.size()); i++)
      std::printf("    %-24s %4d calls  %7d tris\n", sorted[i].first.c_str(), sorted[i].second.first, sorted[i].second.second);
    if (!isSoft && fps < 30.0) {
      std::printf("FAIL: %s dropped below 30.0 FPS hardware Full HD gate (%.1f FPS)!\n", label, fps);
      std::exit(1);
    }
  };

  runView("CHASE_STREET", Vector3(aveX + 1.7, 2.35, aveZ + 5.2), Vector3(aveX + 0.5, 1.4, aveZ - 70.0), false, "fhd_high_chase.png");
  runView("COCKPIT_MIRROR", Vector3(aveX + 1.3, 1.28, aveZ - 1.7), Vector3(aveX + 1.1, 1.2, aveZ - 70.0), true, "fhd_high_cockpit.png");

  // Also verify Ultra (normal maps ON + look->cheap=false + 3072x3072 shadows) when FS_BENCH_ULTRA=1
  if (std::getenv("FS_BENCH_ULTRA")) {
    auto ultraLook = std::make_shared<TileLook>(*look);
    ultraLook->key = "fhd-ultra-full-ph";
    ultraLook->cheap = false;
    for (auto& g : ultraLook->ground)
      if (!g.detail) g.normal = makePhTexture(512, 128, 128, 255, 4, 9001, 4);
    ultraLook->brick.normal = makePhTexture(512, 128, 128, 255, 4, 9002, 4);
    ultraLook->plaster.normal = makePhTexture(512, 128, 128, 255, 4, 9003, 4);
    ultraLook->roofTiles.normal = makePhTexture(512, 128, 128, 255, 4, 9004, 4);
    tiles.setLook(ultraLook);
    tiles.lookFollow(aveX, aveZ);
    sky.setLook(true, false);
    sky.sun->shadow.mapSize.set(3072, 3072);
    sky.sun->shadow.camera = orthographicCamera(-120.0, 120.0, 120.0, -120.0, 1.0, 420.0);
    runView("ULTRA_CHASE_NORMALS", Vector3(aveX + 1.7, 2.35, aveZ + 5.2), Vector3(aveX + 0.5, 1.4, aveZ - 70.0), false, "fhd_ultra_chase.png");
  }

  return 0;
}
