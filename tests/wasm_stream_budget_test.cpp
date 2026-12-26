// SPDX-License-Identifier: AGPL-3.0-only
// LINK: render engine world sim game core platform geo
/**
 * Regression tests for WASM stream performance, predictive prefetch, LRU budget/hysteresis,
 * foliage alpha-test shadow discipline, and CMake WASM memory ceilings.
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "engine/engine.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/landmarks.h"
#include "engine/skinmat.h"
#include "render/tiles.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"

using namespace fs;

namespace {

int failures = 0;

#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

struct QuadSpec {
  float x0, y0, x1, y1;
  std::string matName;
  std::string alphaMode = "OPAQUE";
  bool doubleSided = false;
  double roughness = 0.8;
};

void putU32(Bytes& b, uint32_t v) {
  b.push_back(static_cast<uint8_t>(v & 255));
  b.push_back(static_cast<uint8_t>((v >> 8) & 255));
  b.push_back(static_cast<uint8_t>((v >> 16) & 255));
  b.push_back(static_cast<uint8_t>((v >> 24) & 255));
}

/** Minimal self-contained GLB with one primitive per quad and one material per primitive. */
Bytes buildGlb(const std::vector<QuadSpec>& quads) {
  Bytes bin;
  auto append4 = [&](const void* src, size_t n) -> size_t {
    while (bin.size() % 4 != 0) bin.push_back(0);
    const size_t off = bin.size();
    const auto* p = static_cast<const uint8_t*>(src);
    bin.insert(bin.end(), p, p + n);
    return off;
  };
  struct Acc {
    size_t posOff, posLen, norOff, norLen, uvOff, uvLen, idxOff, idxLen;
    int nVerts, nIdx;
    float minX, minY, maxX, maxY;
  };
  std::vector<Acc> accs;
  for (const QuadSpec& q : quads) {
    std::vector<float> pos = {q.x0, q.y0, 0, q.x1, q.y0, 0, q.x1, q.y1, 0, q.x0, q.y1, 0};
    std::vector<float> nor = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
    std::vector<float> uv = {0, 1, 1, 1, 1, 0, 0, 0};
    std::vector<uint32_t> idx = {0, 1, 2, 0, 2, 3};
    Acc a{};
    a.posOff = append4(pos.data(), pos.size() * 4);
    a.posLen = pos.size() * 4;
    a.norOff = append4(nor.data(), nor.size() * 4);
    a.norLen = nor.size() * 4;
    a.uvOff = append4(uv.data(), uv.size() * 4);
    a.uvLen = uv.size() * 4;
    a.idxOff = append4(idx.data(), idx.size() * 4);
    a.idxLen = idx.size() * 4;
    a.nVerts = 4;
    a.nIdx = 6;
    a.minX = std::min(q.x0, q.x1);
    a.maxX = std::max(q.x0, q.x1);
    a.minY = std::min(q.y0, q.y1);
    a.maxY = std::max(q.y0, q.y1);
    accs.push_back(a);
  }
  while (bin.size() % 4 != 0) bin.push_back(0);

  std::string json = "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[";
  for (size_t i = 0; i < accs.size(); i++) {
    if (i) json += ",";
    char b[256];
    std::snprintf(b, sizeof b,
                  "{\"attributes\":{\"POSITION\":%zu,\"NORMAL\":%zu,\"TEXCOORD_0\":%zu},\"indices\":%zu,\"material\":%zu}",
                  i * 4 + 0, i * 4 + 1, i * 4 + 2, i * 4 + 3, i);
    json += b;
  }
  json += "]}],\"materials\":[";
  for (size_t i = 0; i < quads.size(); i++) {
    if (i) json += ",";
    char b[512];
    std::snprintf(b, sizeof b,
                  "{\"name\":\"%s\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.6,0.6,0.6,1],\"metallicFactor\":0,\"roughnessFactor\":%.2f}%s%s%s}",
                  quads[i].matName.c_str(), quads[i].roughness,
                  quads[i].alphaMode != "OPAQUE" ? ",\"alphaMode\":\"" : "",
                  quads[i].alphaMode != "OPAQUE" ? (quads[i].alphaMode + "\"").c_str() : "",
                  quads[i].doubleSided ? ",\"doubleSided\":true" : "");
    json += b;
  }
  json += "],\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}],\"bufferViews\":[";
  for (size_t i = 0; i < accs.size(); i++) {
    if (i) json += ",";
    const Acc& a = accs[i];
    char b[512];
    std::snprintf(b, sizeof b,
                  "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu},"
                  "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu},"
                  "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu},"
                  "{\"buffer\":0,\"byteOffset\":%zu,\"byteLength\":%zu}",
                  a.posOff, a.posLen, a.norOff, a.norLen, a.uvOff, a.uvLen, a.idxOff, a.idxLen);
    json += b;
  }
  json += "],\"accessors\":[";
  for (size_t i = 0; i < accs.size(); i++) {
    if (i) json += ",";
    const Acc& a = accs[i];
    const size_t base = i * 4;
    char b[1024];
    std::snprintf(b, sizeof b,
                  "{\"bufferView\":%zu,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\",\"min\":[%.3f,%.3f,0],\"max\":[%.3f,%.3f,0]},"
                  "{\"bufferView\":%zu,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
                  "{\"bufferView\":%zu,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
                  "{\"bufferView\":%zu,\"componentType\":5125,\"count\":6,\"type\":\"SCALAR\"}",
                  base + 0, a.minX, a.minY, a.maxX, a.maxY, base + 1, base + 2, base + 3);
    json += b;
  }
  json += "]}";
  while (json.size() % 4 != 0) json.push_back(' ');

  Bytes glb;
  glb.insert(glb.end(), {'g', 'l', 'T', 'F'});
  putU32(glb, 2);
  putU32(glb, static_cast<uint32_t>(12 + 8 + json.size() + 8 + bin.size()));
  putU32(glb, static_cast<uint32_t>(json.size()));
  putU32(glb, 0x4E4F534A);
  glb.insert(glb.end(), json.begin(), json.end());
  putU32(glb, static_cast<uint32_t>(bin.size()));
  putU32(glb, 0x004E4942);
  glb.insert(glb.end(), bin.begin(), bin.end());
  return glb;
}

void writeFile(const std::filesystem::path& p, const Bytes& b) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

void insertFlatTile(TileManager& tiles) {
  const int ix = gridIndex(250.0, TILE);
  const int iz = gridIndex(250.0, TILE);
  TileHeader h;
  h.v = 2;
  h.ix = ix;
  h.iz = iz;
  h.cx = gridStart(ix, TILE) + TILE * 0.5;
  h.cz = gridStart(iz, TILE) + TILE * 0.5;
  h.yBase = 100.0;
  h.size = TILE;
  h.terrainN = 2;
  h.terrainMin = 100.0;
  h.terrainScale = 0.01;
  h.coverN = 1;
  auto tile = std::make_unique<LoadedTile>();
  tile->key = tileKey(ix, iz);
  tile->header = h;
  tile->group = make<Group>();
  tile->heights.assign(4, 100.0f);
  tiles.tiles[tile->key] = std::move(tile);
}

std::unique_ptr<TileManager> makeTilesPtr() {
  TileGrid grid;
  grid.x0 = -GRID_OFFSET;
  grid.z0 = -GRID_OFFSET;
  grid.size = TILE;
  grid.has = [](int, int) { return false; };
  return std::make_unique<TileManager>(grid, "http://test/map/");
}

}  // namespace

int main() {
  // 1. Budget constants & CMake WASM memory flags.
  {
    CHECK(LandmarkRenderer::DEFAULT_MAX_ACTIVE >= 650, "DEFAULT_MAX_ACTIVE raised to 650 (got %zu)", LandmarkRenderer::DEFAULT_MAX_ACTIVE);
    CHECK(LandmarkRenderer::DEFAULT_MAX_BYTES >= 1536ull * 1024ull * 1024ull,
          "DEFAULT_MAX_BYTES raised to 1536 MiB (got %zu)", LandmarkRenderer::DEFAULT_MAX_BYTES);
    CHECK(LandmarkRenderer::DEFAULT_MAX_PARSES_PER_FRAME == 1, "default max parses per frame is 1");
    CHECK(LandmarkRenderer::WASM_INITIAL_MEMORY_BYTES == 256ull * 1024ull * 1024ull, "WASM initial memory constant is 256 MiB");
    CHECK(LandmarkRenderer::WASM_MAX_MEMORY_BYTES == 3584ull * 1024ull * 1024ull, "WASM max memory constant is 3.5 GiB");
    std::ifstream cm("CMakeLists.txt");
    std::string cmText((std::istreambuf_iterator<char>(cm)), std::istreambuf_iterator<char>());
    CHECK(cmText.find("INITIAL_MEMORY=268435456") != std::string::npos, "CMakeLists sets WASM INITIAL_MEMORY=256 MiB");
    CHECK(cmText.find("MAXIMUM_MEMORY=3758096384") != std::string::npos, "CMakeLists sets WASM MAXIMUM_MEMORY=3.5 GiB");
  }

  // 2. Predictive look-ahead & priority math.
  {
    CHECK(LandmarkRenderer::lookAheadMeters(0, 0) == 0.0, "stationary look-ahead = 0");
    CHECK(LandmarkRenderer::lookAheadMeters(1.0, 0) == 0.0, "crawling speed look-ahead = 0");
    CHECK(std::abs(LandmarkRenderer::lookAheadMeters(10.0, 0) - 120.0) < 1e-6, "10 m/s clamps look-ahead to 120 m");
    CHECK(std::abs(LandmarkRenderer::lookAheadMeters(30.0, 0) - 240.0) < 1e-6, "30 m/s -> speed*8s = 240 m");
    CHECK(std::abs(LandmarkRenderer::lookAheadMeters(100.0, 0) - 450.0) < 1e-6, "100 m/s clamps look-ahead to 450 m");
    CHECK(LandmarkRenderer::inPrefetchCorridor(250, 250, 350, 250, 30, 1.0, 20, 0), "ahead landmark within look-ahead corridor");
    CHECK(!LandmarkRenderer::inPrefetchCorridor(250, 250, 150, 250, 30, 1.0, 20, 0), "behind landmark outside corridor");
    CHECK(!LandmarkRenderer::inPrefetchCorridor(250, 250, 350, 250, 30, 1.0, 0, 0), "stationary does not prefetch distant ahead");
    const double aheadScore = LandmarkRenderer::prefetchPriority(250, 250, 350, 250, 30, 1.0, 20, 0, false);
    const double behindScore = LandmarkRenderer::prefetchPriority(250, 250, 150, 250, 30, 1.0, 20, 0, false);
    const double treeScore = LandmarkRenderer::prefetchPriority(250, 250, 350, 250, 30, 1.0, 20, 0, true);
    CHECK(aheadScore < behindScore, "ahead priority score < behind (%f vs %f)", aheadScore, behindScore);
    CHECK(aheadScore + 10000.0 < treeScore, "custom building priority outranks trees (%f vs %f)", aheadScore, treeScore);

    // Streaming order: 4 ahead buildings + 1 behind building queued; only ahead parsed first under 1/frame cap.
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "fs_wasm_stream_budget_test";
    std::filesystem::create_directories(dir);
    const Bytes glbA = buildGlb({{ -1, 0, 1, 2, "WallA" }});
    writeFile(dir / "a.glb", glbA);
    writeFile(dir / "tree_test.glb", glbA);
    const std::string manifest = R"JSON({
      "buildings": [
        {"id": "ahead_0", "glb": "a.glb", "x": 300.0, "z": 250.0, "radius": 30.0},
        {"id": "ahead_1", "glb": "a.glb", "x": 320.0, "z": 250.0, "radius": 30.0},
        {"id": "ahead_2", "glb": "a.glb", "x": 340.0, "z": 250.0, "radius": 30.0},
        {"id": "ahead_3", "glb": "a.glb", "x": 360.0, "z": 250.0, "radius": 30.0},
        {"id": "behind_0", "glb": "a.glb", "x": 225.0, "z": 250.0, "radius": 30.0}
      ]
    })JSON";
    // Use distinct URLs per slot to avoid URL dedup, so each slot enters the pending queue independently.
    const std::string manifest2 = R"JSON({
      "buildings": [
        {"id": "ahead_0", "glb": "a0.glb", "x": 300.0, "z": 250.0, "radius": 30.0},
        {"id": "ahead_1", "glb": "a1.glb", "x": 320.0, "z": 250.0, "radius": 30.0},
        {"id": "ahead_2", "glb": "a2.glb", "x": 340.0, "z": 250.0, "radius": 30.0},
        {"id": "ahead_3", "glb": "a3.glb", "x": 360.0, "z": 250.0, "radius": 30.0},
        {"id": "behind_0", "glb": "behind_0.glb", "x": 225.0, "z": 250.0, "radius": 30.0}
      ]
    })JSON";
    (void)manifest;
    for (const char* nm : {"a0.glb", "a1.glb", "a2.glb", "a3.glb", "behind_0.glb"}) writeFile(dir / nm, glbA);

    auto tilesPtr = makeTilesPtr();
    TileManager& tiles = *tilesPtr;
    insertFlatTile(tiles);
    LandmarkRenderer lr;
    CHECK(lr.setManifestJson(manifest2, dir.string() + "/"), "predictive manifest parsed");
    lr.setInteractive(true);
    lr.setMaxParsesPerFrame(1);
    lr.setFrameBudgetMs(1000.0);
    auto stepLandmarkInstall = [&](LandmarkRenderer& r, double vx) {
      const size_t before = r.stats().loadedBuildings + r.stats().loadedTrees;
      for (int tries = 0; tries < 200; tries++) {
        r.update(250.0, 250.0, tiles, true, 1.0, vx, 0.0, true);
        const size_t after = r.stats().loadedBuildings + r.stats().loadedTrees;
        CHECK(after <= before + 1, "interactive frame installs at most 1 building (before=%zu after=%zu)", before, after);
        if (after > before) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
    };
    lr.update(250.0, 250.0, tiles, true, 1.0, 20.0, 0.0, true);
    CHECK(lr.stats().pendingParses == 5, "all 5 requested slots queued as raw bodies (got %zu)", lr.stats().pendingParses);
    // One parse/install per frame; ahead landmarks (lower corridor score) must come out first.
    for (int i = 0; i < 4; i++) stepLandmarkInstall(lr, 20.0);
    CHECK(lr.isBuildingReady("ahead_0") && lr.isBuildingReady("ahead_1") &&
              lr.isBuildingReady("ahead_2") && lr.isBuildingReady("ahead_3"),
          "four ahead landmarks parsed & installed first");
    CHECK(!lr.isBuildingReady("behind_0"), "behind landmark deferred until ahead landmarks finish");
    stepLandmarkInstall(lr, 20.0);
    CHECK(lr.isBuildingReady("behind_0"), "behind landmark installed on next budgeted frame");

    // Interactive budget caps installs to 1/frame while settle mode loads all in one frame.
    LandmarkRenderer lrI;
    CHECK(lrI.setManifestJson(manifest2, dir.string() + "/"), "budget manifest parsed");
    lrI.setInteractive(true);
    lrI.setMaxParsesPerFrame(1);
    lrI.setFrameBudgetMs(1000.0);
    lrI.update(250.0, 250.0, tiles, true, 1.0, 20.0, 0.0, true);
    CHECK(lrI.stats().loadedBuildings == 0 && lrI.stats().pendingParses == 5,
          "interactive fetch completion queues raw bytes without synchronous parsing (loaded=%zu pending=%zu)",
          lrI.stats().loadedBuildings, lrI.stats().pendingParses);
    stepLandmarkInstall(lrI, 20.0);
    CHECK(lrI.stats().loadedBuildings == 1 && lrI.stats().parsesThisFrame == 1,
          "interactive frame installs at most 1 GLB (got %zu)", lrI.stats().loadedBuildings);
    stepLandmarkInstall(lrI, 20.0);
    CHECK(lrI.stats().loadedBuildings == 2, "next interactive frame installs second GLB (got %zu)", lrI.stats().loadedBuildings);

    LandmarkRenderer lrS;
    CHECK(lrS.setManifestJson(manifest2, dir.string() + "/"), "settle manifest parsed");
    lrS.setInteractive(false);
    lrS.update(250.0, 250.0, tiles, true, 1.0, 20.0, 0.0, false);
    CHECK(lrS.stats().loadedBuildings == 5 && lrS.stats().pendingParses == 0,
          "settle mode preserves synchronous unlimited loading (got %zu loaded, %zu pending)",
          lrS.stats().loadedBuildings, lrS.stats().pendingParses);

    // Stationary vs moving prefetch gating at 150 m with radius 30.
    const std::string farManifest = R"JSON({
      "buildings": [{"id": "far_ahead", "glb": "far.glb", "x": 400.0, "z": 250.0, "radius": 30.0}]
    })JSON";
    writeFile(dir / "far.glb", glbA);
    LandmarkRenderer lrStill;
    CHECK(lrStill.setManifestJson(farManifest, dir.string() + "/"), "far manifest parsed");
    lrStill.setInteractive(true);
    lrStill.setMaxParsesPerFrame(1);
    lrStill.setFrameBudgetMs(1000.0);
    lrStill.update(250.0, 250.0, tiles, true, 1.0, 0.0, 0.0, true);
    lrStill.update(250.0, 250.0, tiles, true, 1.0, 0.0, 0.0, true);
    CHECK(lrStill.stats().pendingParses == 0 && lrStill.stats().loadedBuildings == 0,
          "stationary vehicle does not fetch a landmark 150 m away");
    LandmarkRenderer lrMove;
    CHECK(lrMove.setManifestJson(farManifest, dir.string() + "/"), "moving far manifest parsed");
    lrMove.setInteractive(true);
    lrMove.setMaxParsesPerFrame(1);
    lrMove.setFrameBudgetMs(1000.0);
    lrMove.update(250.0, 250.0, tiles, true, 1.0, 20.0, 0.0, true);
    CHECK(lrMove.stats().pendingParses == 1, "moving vehicle prefetches 150 m ahead into pending queue (got %zu)", lrMove.stats().pendingParses);
    stepLandmarkInstall(lrMove, 20.0);
    CHECK(lrMove.isBuildingReady("far_ahead"), "prefetched landmark parsed and placed ahead of vehicle");
  }

  // 3. Template cache sharing + URL dedup for shared tree GLB, and LRU hysteresis/tree-first eviction.
  {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "fs_wasm_stream_budget_test";
    const Bytes glb = buildGlb({{ -1, 0, 1, 2, "TreeLeafMask", "MASK", true, 0.78 }});
    writeFile(dir / "tree_shared.glb", glb);
    const std::string manifest = R"JSON({
      "buildings": [
        {"id": "tree_0", "glb": "tree_shared.glb", "x": 240.0, "z": 250.0, "radius": 200.0},
        {"id": "tree_1", "glb": "tree_shared.glb", "x": 242.0, "z": 250.0, "radius": 200.0},
        {"id": "tree_2", "glb": "tree_shared.glb", "x": 244.0, "z": 250.0, "radius": 200.0}
      ]
    })JSON";
    auto tilesPtr = makeTilesPtr();
    TileManager& tiles = *tilesPtr;
    insertFlatTile(tiles);
    LandmarkRenderer lr;
    CHECK(lr.setManifestJson(manifest, dir.string() + "/"), "shared tree manifest parsed");
    lr.setInteractive(true);
    lr.setMaxParsesPerFrame(1);
    lr.setFrameBudgetMs(1000.0);
    lr.update(250.0, 250.0, tiles, true, 1.0);
    CHECK(lr.stats().pendingParses == 1, "three shared-URL trees dedup into one fetch/parse body (got %zu)", lr.stats().pendingParses);
    for (int i = 0; i < 200 && (lr.stats().loadedTrees < 3 || lr.stats().pendingParses > 0); i++) {
      lr.update(250.0, 250.0, tiles, true, 1.0);
      if (lr.stats().loadedTrees < 3 || lr.stats().pendingParses > 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(lr.stats().loadedTrees == 3 && lr.stats().pendingParses == 0,
          "all three shared trees installed across frames (trees=%zu pending=%zu)", lr.stats().loadedTrees, lr.stats().pendingParses);
    std::vector<std::shared_ptr<InstancedMesh>> batches;
    for (const ObjectPtr& ch : lr.group->children) {
      if (!ch || ch->name != "landmark:tree-batch") continue;
      if (ch->type == ObjectType::InstancedMesh) {
        if (auto im = std::dynamic_pointer_cast<InstancedMesh>(ch); im && im->geometry) batches.push_back(im);
      }
    }
    CHECK(batches.size() == 1 && batches[0]->count == 3,
          "three nearby shared tree slots collapse into one InstancedMesh batch of 3 (batches=%zu count=%d)",
          batches.size(), batches.empty() ? 0 : batches[0]->count);
    LandmarkRenderer::CollisionPrims treeCp;
    lr.collectCollisions(treeCp);
    CHECK(treeCp.tallPosts.size() == 15, "batched InstancedMesh trees preserve all 3 trunk post colliders (got %zu doubles)",
          treeCp.tallPosts.size());
  }

  // 4. Foliage MASK material & shadow optimization.
  {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "fs_wasm_stream_budget_test";
    const Bytes glb = buildGlb({
        { -2, 0, 2, 3, "WallPlaster", "OPAQUE", false, 0.85 },
        { -2, 0, 2, 3, "BotanicalLeafMaskDE", "MASK", true, 0.78 },
    });
    const std::string manifest = R"JSON({
      "buildings": [{"id": "house_leaf", "glb": "house_leaf.glb", "x": 250.0, "z": 250.0, "radius": 200.0}]
    })JSON";
    LandmarkRenderer lr;
    CHECK(lr.setManifestJson(manifest, dir.string() + "/"), "foliage manifest parsed");
    CHECK(lr.registerBuildingGlb("house_leaf", glb), "registered foliage GLB");
    int leafMeshes = 0, wallMeshes = 0;
    for (const ObjectPtr& ch : lr.group->children) {
      if (!ch) continue;
      ch->traverse([&](Object3D& o) {
        if (o.type != ObjectType::Mesh) return;
        auto& mesh = static_cast<Mesh&>(o);
        if (!mesh.material) return;
        if (mesh.material->name == "BotanicalLeafMaskDE") {
          leafMeshes++;
          CHECK(mesh.material->alphaTest > 0.0, "foliage keeps alphaTest");
          CHECK(!skinmat::isDetailed(*mesh.material) && mesh.material->type == MaterialType::Lambert,
                "foliage MASK uses cheap Lambert instead of PBR skinmat (type=%d)", static_cast<int>(mesh.material->type));
          CHECK(!mesh.castShadow, "foliage MASK card does not cast alpha-test shadow");
          CHECK(!mesh.receiveShadow, "foliage MASK card does not receive self-shadow");
        } else if (mesh.material->name == "WallPlaster") {
          wallMeshes++;
          CHECK(mesh.castShadow && mesh.receiveShadow, "opaque wall keeps shadow cast/receive");
        }
      });
    }
    CHECK(leafMeshes == 1 && wallMeshes == 1, "found both wall and foliage meshes (%d/%d)", wallMeshes, leafMeshes);
  }

  // 5. LRU hysteresis & building-over-tree eviction priority.
  {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "fs_wasm_stream_budget_test";
    const Bytes glb = buildGlb({{ -1, 0, 1, 2, "Plain" }});
    writeFile(dir / "bld.glb", glb);
    writeFile(dir / "tree_gen.glb", glb);
    std::string m = "{\"buildings\":[";
    for (int i = 0; i < 4; i++) {
      if (i) m += ",";
      m += "{\"id\":\"b" + std::to_string(i) + "\",\"glb\":\"bld.glb\",\"x\":" + std::to_string(200.0 + i * 15) +
           ",\"z\":250.0,\"radius\":300.0}";
    }
    for (int i = 0; i < 8; i++) {
      m += ",{\"id\":\"tr" + std::to_string(i) + "\",\"glb\":\"tree_gen.glb\",\"x\":" + std::to_string(200.0 + i * 5) +
           ",\"z\":260.0,\"radius\":300.0}";
    }
    m += "]}";
    auto tilesPtr = makeTilesPtr();
    TileManager& tiles = *tilesPtr;
    insertFlatTile(tiles);
    LandmarkRenderer lr;
    CHECK(lr.setManifestJson(m, dir.string() + "/"), "lru manifest parsed");
    lr.setInteractive(false);
    lr.setMaxActive(100);
    lr.update(250.0, 250.0, tiles, true, 1.0);
    CHECK(lr.stats().loadedBuildings == 4 && lr.stats().loadedTrees == 8,
          "all 4 buildings + 8 trees loaded (b=%zu t=%zu)", lr.stats().loadedBuildings, lr.stats().loadedTrees);
    lr.setMaxActive(8);
    lr.update(250.0, 250.0, tiles, true, 1.0);
    const auto st = lr.stats();
    CHECK(st.loadedBuildings + st.loadedTrees <= 7,
          "hysteresis evicts beyond cap down to ~87.5%% (%zu)", st.loadedBuildings + st.loadedTrees);
    CHECK(st.loadedBuildings == 4 && st.loadedTrees <= 3,
          "all 4 custom buildings survive; trees evicted first (b=%zu t=%zu)", st.loadedBuildings, st.loadedTrees);
  }

  // 6. TileManager interactive streaming budget (max 1 tile unpack/build per update; settle drains all).
  {
    TileHeader h;
    h.v = 2;
    h.ix = gridIndex(250.0, TILE);
    h.iz = gridIndex(250.0, TILE);
    h.cx = gridStart(h.ix, TILE) + 250.0;
    h.cz = gridStart(h.iz, TILE) + 250.0;
    h.yBase = 100.0;
    h.size = TILE;
    h.terrainN = 2;
    h.terrainMin = 100.0;
    h.terrainScale = 0.01;
    h.coverN = 1;
    SectionList sec;
    sec.emplace_back("hgt", SectionData(SectionArray(std::vector<uint16_t>(4, 0))));
    sec.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(1, 0))));
    const Bytes tb = packTile(h, sec);
    TileGrid g;
    g.x0 = -GRID_OFFSET;
    g.z0 = -GRID_OFFSET;
    g.size = TILE;
    g.has = [&](int ix, int iz) {
      return iz == h.iz && (ix == h.ix || ix == h.ix + 1);
    };
    auto ptrI = std::make_unique<TileManager>(g, "http://test/map/");
    ptrI->viewRadius = 800.0;
    ptrI->setInteractiveBudget(true);
    ptrI->fetch = [tb](std::string) -> Task<plat::Response> {
      plat::Response r;
      r.body = tb;
      r.status = 200;
      co_return r;
    };
    ptrI->update(h.cx, h.cz);
    // Both tile fetches completed synchronously, but interactive mode must NOT build them in the fetch callback.
    CHECK(ptrI->tiles.empty(), "interactive TileManager defers unpack/build out of fetch callback");
    auto stepTileInstall = [&]() {
      const size_t before = ptrI->tiles.size();
      for (int tries = 0; tries < 200; tries++) {
        ptrI->update(h.cx, h.cz);
        const size_t after = ptrI->tiles.size();
        CHECK(after <= before + 1, "interactive TileManager installs at most one tile per update (before=%zu after=%zu)", before, after);
        if (after > before) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
    };
    stepTileInstall();
    CHECK(ptrI->tiles.size() == 1, "interactive TileManager builds at most one tile per update (got %zu)", ptrI->tiles.size());
    stepTileInstall();
    CHECK(ptrI->tiles.size() == 2, "second tile built on the next update (got %zu)", ptrI->tiles.size());
    CHECK(ptrI->settled(), "TileManager settles after pending builds drain");

    auto ptrS = std::make_unique<TileManager>(g, "http://test/map/");
    ptrS->viewRadius = 800.0;
    ptrS->setInteractiveBudget(false);
    ptrS->fetch = [tb](std::string) -> Task<plat::Response> {
      plat::Response r;
      r.body = tb;
      r.status = 200;
      co_return r;
    };
    ptrS->update(h.cx, h.cz);
    CHECK(ptrS->tiles.size() == 2, "settle TileManager builds fetched tiles immediately (got %zu)", ptrS->tiles.size());
  }

  // 6. Rotated OBB collisionBoxes emit exact 4-edge rotated tallWalls & replace stock OSM colliders.
  {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "fs_wasm_obb_collision_test";
    std::filesystem::create_directories(dir);
    writeFile(dir / "obb_bldg.glb", buildGlb({{-4, 0, 4, 8, "FacadeMat"}}));
    const std::string obbManifest = R"JSON({
      "buildings": [
        {
          "id": "obb_test_house",
          "glb": "obb_bldg.glb",
          "x": 250.0,
          "z": 250.0,
          "radius": 120.0,
          "mask": {"minX": 230.0, "maxX": 270.0, "minZ": 230.0, "maxZ": 270.0},
          "collisionBoxes": [
            {"cx": 250.0, "cz": 250.0, "length": 10.0, "width": 4.0, "yawDeg": 30.0, "minY": 99.5, "maxY": 108.0}
          ]
        }
      ]
    })JSON";
    auto tiles = makeTilesPtr();
    insertFlatTile(*tiles);
    LandmarkRenderer lr;
    CHECK(lr.setManifestJson(obbManifest, dir.string() + "/"), "OBB manifest parsed");
    lr.setInteractive(false);
    for (int i = 0; i < 4; i++) {
      lr.update(250.0, 250.0, *tiles, true, 1.0, 0.0, 0.0, false);
      plat::native::pump();
    }
    CHECK(lr.inCollisionReplacement(250.0, 250.0), "OBB collisionBoxes enables inCollisionReplacement inside mask");
    CHECK(!lr.inCollisionReplacement(290.0, 250.0), "inCollisionReplacement stays false outside mask");
    LandmarkRenderer::CollisionPrims cp;
    lr.collectCollisions(cp);
    CHECK(cp.tallWalls.size() == 24, "one OBB emits 4 tallWall edges (24 doubles, got %zu)", cp.tallWalls.size());
    if (cp.tallWalls.size() == 24) {
      const double rad = 30.0 * (3.14159265358979323846 / 180.0);
      const double ca = std::cos(rad), sa = std::sin(rad);
      const double ex0 = 250.0 + (-5.0) * ca + (-2.0) * sa;
      const double ez0 = 250.0 - (-5.0) * sa + (-2.0) * ca;
      const double ex1 = 250.0 + (5.0) * ca + (-2.0) * sa;
      const double ez1 = 250.0 - (5.0) * sa + (-2.0) * ca;
      CHECK(std::abs(cp.tallWalls[0] - ex0) < 1e-4 && std::abs(cp.tallWalls[1] - ez0) < 1e-4 &&
                std::abs(cp.tallWalls[2] - ex1) < 1e-4 && std::abs(cp.tallWalls[3] - ez1) < 1e-4,
            "first OBB wall edge matches rotated corners");
      CHECK(std::abs(cp.tallWalls[4] - 99.5) < 1e-4 && std::abs(cp.tallWalls[5] - 108.0) < 1e-4,
            "OBB wall edge preserves minY/maxY bounds");
    }
  }

  // 7. Strict groundAnchor deferral prevents floating placement before anchor tile loads,
  //    plus non-shadow-caster material filtering and planar reflection micro-detail hiding.
  {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "fs_wasm_anchor_gpu_test";
    std::filesystem::create_directories(dir);
    const Bytes glb = buildGlb({
        { -2, 0, 2, 3, "WallPlaster", "OPAQUE", false, 0.85 },
        { -2, 0, 2, 3, "THA7WindowAtlasDE", "OPAQUE", false, 0.25 },
        { -2, 0, 2, 3, "CourtyardAsphaltDE", "OPAQUE", false, 0.90 },
    });
    writeFile(dir / "streetscape.glb", glb);
    // Anchor lies in neighboring tile (ix+1, iz) at (750, 250) while origin is in (ix, iz) at (250, 250).
    const std::string anchorManifest = R"JSON({
      "buildings": [
        {
          "id": "bz_z4_streetscape_roundabouts",
          "glb": "streetscape.glb",
          "x": 250.0,
          "z": 250.0,
          "groundAnchor": [750.0, 250.0],
          "radius": 600.0
        }
      ]
    })JSON";
    auto tiles = makeTilesPtr();
    insertFlatTile(*tiles);  // Only tile (250, 250) at y = 100.0 is loaded; anchor tile (750, 250) is still missing.
    LandmarkRenderer lr;
    CHECK(lr.setManifestJson(anchorManifest, dir.string() + "/"), "anchor manifest parsed");
    lr.setInteractive(false);
    lr.update(250.0, 250.0, *tiles, true, 1.0, 0.0, 0.0, false);
    CHECK(!lr.isBuildingReady("bz_z4_streetscape_roundabouts"),
          "groundAnchor landmark waits for anchor tile instead of placing at wrong corner elevation");

    // Now load the anchor tile at y = 112.0 m and verify exact elevation placement.
    {
      const int ix = gridIndex(750.0, TILE);
      const int iz = gridIndex(250.0, TILE);
      TileHeader h;
      h.v = 2; h.ix = ix; h.iz = iz;
      h.cx = gridStart(ix, TILE) + TILE * 0.5;
      h.cz = gridStart(iz, TILE) + TILE * 0.5;
      h.yBase = 112.0; h.size = TILE; h.terrainN = 2; h.terrainMin = 112.0; h.terrainScale = 0.01; h.coverN = 1;
      auto tile = std::make_unique<LoadedTile>();
      tile->key = tileKey(ix, iz);
      tile->header = h;
      tile->group = make<Group>();
      tile->heights.assign(4, 112.0f);
      tiles->tiles[tile->key] = std::move(tile);
    }
    lr.update(250.0, 250.0, *tiles, true, 1.0, 0.0, 0.0, false);
    CHECK(lr.isBuildingReady("bz_z4_streetscape_roundabouts"),
          "groundAnchor landmark places immediately once anchor tile is loaded");

    ObjectPtr placedNode;
    int shadowWall = 0, nonShadowWin = 0, nonShadowAsph = 0;
    for (const ObjectPtr& ch : lr.group->children) {
      if (!ch || ch->name != "landmark:bz_z4_streetscape_roundabouts") continue;
      placedNode = ch;
      CHECK(std::abs(ch->position.y - 112.0) < 1e-3,
            "groundAnchor landmark placed at exact anchor elevation 112.0 m (got %.3f)", ch->position.y);
      ch->traverse([&](Object3D& o) {
        if (o.type != ObjectType::Mesh) return;
        const auto& m = static_cast<const Mesh&>(o);
        if (!m.material) return;
        if (m.material->name == "WallPlaster" && m.castShadow) shadowWall++;
        if (m.material->name == "THA7WindowAtlasDE" && !m.castShadow) nonShadowWin++;
        if (m.material->name == "CourtyardAsphaltDE" && !m.castShadow) nonShadowAsph++;
      });
    }
    CHECK(shadowWall == 1 && nonShadowWin == 1 && nonShadowAsph == 1,
          "wall keeps castShadow while flush window/asphalt skip shadow pass (%d/%d/%d)",
          shadowWall, nonShadowWin, nonShadowAsph);
    CHECK(placedNode && placedNode->visible, "streetscape node visible in main pass");
    lr.setReflectionMode(true, true);
    CHECK(placedNode && !placedNode->visible, "micro-detail streetscape node hidden during planar reflection pass");
    lr.setReflectionMode(false, true);
    CHECK(placedNode && placedNode->visible, "micro-detail streetscape node restored after planar reflection pass");
  }

  std::printf("wasm_stream_budget_test: %s (failures=%d)\n", failures ? "FAILED" : "ok", failures);
  return failures ? 1 : 0;
}
