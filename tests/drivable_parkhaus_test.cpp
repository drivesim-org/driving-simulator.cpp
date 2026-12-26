// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Multi-level drivable Parkhaus & garage physics verification test:
 *
 * Builds a synthetic 3-story Parkhaus (EG y=0, Ramp 0->1, OG1 y=3.0, Ramp 1->2, OG2 y=6.0,
 * Ramp 2->3, Rooftop y=9.0) WITHOUT any `groundMask` (declarative `drivableDecks` +
 * `FS_DRIVABLE*` GLB mesh extraction + per-floor `minY`/`maxY` `collisionBoxes` +
 * `FS_COLLIDER*` GLB box extraction) and verifies:
 *
 *  1. Vertical floor selection via `yRef`:
 *     - EG (yRef=0.3) samples y=0.0 and NEVER snaps up to OG1 y=3.0.
 *     - OG1 (yRef=3.3) samples y=3.0 (neither drops to EG nor snaps to OG2 y=6.0).
 *     - OG2 (yRef=6.3) samples y=6.0.
 *     - Rooftop (yRef=9.3) samples y=9.0.
 *  2. Sloped ramps:
 *     - Ramp 0->1 midpoint samples y=1.8 with tilted normal ny < 1.0 and nx < 0.
 *     - Continuous sweep up Ramp 0->1 transitions smoothly from y=0.0 -> y=3.0.
 *     - Real 6-DOF `Vehicle` drives up Ramp 0->1 onto OG1 landing staying in contact and upright.
 *  3. `WorldGround::hard` returns true on drivable garage decks even without `groundMask`.
 *  4. Per-floor `minY/maxY` collision boxes:
 *     - OG1 pillar (minY=3.0, maxY=6.0) blocks car at OG1 while letting car pass freely at EG.
 *     - Overhang beam (minY=2.7, maxY=3.2) blocks car at OG1 while allowing EG passage under.
 *     - Open entrance portal flanked by walls allows driving straight into EG.
 *     - Stock unbounded building ring inside landmark `mask` is suppressed when the landmark
 *       defines its own `collisionBoxes`/`drivableDecks`.
 *  5. `FS_DRIVABLE*` and `FS_COLLIDER*` GLB node/mesh extraction works automatically.
 */
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/gltf.h"
#include "platform/native/native.h"
#include "render/landmarks.h"
#include "render/tiles.h"
#include "physics/collision.h"
#include "sim/ground.h"
#include "physics/vehicle/spec.h"
#include "physics/vehicle/vehicle.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"
#include "world/world.h"

using namespace fs;

namespace {

int gFails = 0;
#define CHECK(cond, ...)                                                     \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d] %s: ", __FILE__, __LINE__, #cond); \
      std::fprintf(stderr, __VA_ARGS__);                                     \
      std::fprintf(stderr, "\n");                                            \
      gFails++;                                                              \
    }                                                                        \
  } while (0)

class FlatTileTerrain : public TerrainSource {
 public:
  explicit FlatTileTerrain(TileManager& t) : tiles(t) {}
  double heightAt(double x, double z) override { return tiles.heightAt(x, z); }
  int coverAt(double x, double z) override { return tiles.coverAt(x, z); }
  TileManager& tiles;
};

/** Build a minimal valid glTF 2.0 binary (GLB) with 4 independent meshes and named nodes. */
Bytes makeDrivableGarageGlb() {
  auto packGlb = [](const std::vector<std::vector<float>>& posList,
                    const std::vector<std::vector<uint16_t>>& idxList,
                    const std::string& nodesJson, const std::string& meshesJson) -> Bytes {
    Bytes bin;
    std::vector<size_t> posOff(posList.size()), posLen(posList.size()), idxOff(idxList.size()), idxLen(idxList.size());
    for (size_t i = 0; i < posList.size(); i++) {
      while (bin.size() % 4 != 0) bin.push_back(0);
      posOff[i] = bin.size();
      posLen[i] = posList[i].size() * sizeof(float);
      const uint8_t* p = reinterpret_cast<const uint8_t*>(posList[i].data());
      bin.insert(bin.end(), p, p + posLen[i]);

      while (bin.size() % 4 != 0) bin.push_back(0);
      idxOff[i] = bin.size();
      idxLen[i] = idxList[i].size() * sizeof(uint16_t);
      const uint8_t* q = reinterpret_cast<const uint8_t*>(idxList[i].data());
      bin.insert(bin.end(), q, q + idxLen[i]);
    }
    while (bin.size() % 4 != 0) bin.push_back(0);

    std::string bvs, accs;
    for (size_t i = 0; i < posList.size(); i++) {
      if (i) { bvs += ","; accs += ","; }
      bvs += R"({"buffer":0,"byteOffset":)" + std::to_string(posOff[i]) +
             R"(,"byteLength":)" + std::to_string(posLen[i]) + R"(,"target":34962})";
      bvs += R"(,{"buffer":0,"byteOffset":)" + std::to_string(idxOff[i]) +
             R"(,"byteLength":)" + std::to_string(idxLen[i]) + R"(,"target":34963})";
      float minx = 1e9, miny = 1e9, minz = 1e9, maxx = -1e9, maxy = -1e9, maxz = -1e9;
      for (size_t k = 0; k + 2 < posList[i].size(); k += 3) {
        minx = std::min(minx, posList[i][k]); maxx = std::max(maxx, posList[i][k]);
        miny = std::min(miny, posList[i][k + 1]); maxy = std::max(maxy, posList[i][k + 1]);
        minz = std::min(minz, posList[i][k + 2]); maxz = std::max(maxz, posList[i][k + 2]);
      }
      accs += R"({"bufferView":)" + std::to_string(i * 2) + R"(,"componentType":5126,"count":)" +
              std::to_string(posList[i].size() / 3) + R"(,"type":"VEC3","min":[)" +
              std::to_string(minx) + "," + std::to_string(miny) + "," + std::to_string(minz) +
              R"(],"max":[)" + std::to_string(maxx) + "," + std::to_string(maxy) + "," + std::to_string(maxz) + R"(]})";
      accs += R"(,{"bufferView":)" + std::to_string(i * 2 + 1) + R"(,"componentType":5123,"count":)" +
              std::to_string(idxList[i].size()) + R"(,"type":"SCALAR"})";
    }
    std::string json =
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1,2,3]}],)"
        R"("nodes":[{"name":"Shell","mesh":0},{"name":"FS_DRIVABLE_OG1","mesh":1},)"
        R"({"name":"FS_DRIVABLE_Ramp","mesh":2},{"name":"FS_COLLIDER_Pillar","mesh":3}],)"
        R"("materials":[{"name":"Concrete"},{"name":"GarageAsphalt"}],)"
        R"("meshes":[)" + meshesJson + R"(],)"
        R"("buffers":[{"byteLength":)" + std::to_string(bin.size()) + R"(}],)"
        R"("bufferViews":[)" + bvs + R"(],"accessors":[)" + accs + R"(]})";
    while (json.size() % 4 != 0) json.push_back(' ');
    const uint32_t totalLen = static_cast<uint32_t>(12 + 8 + json.size() + 8 + bin.size());
    Bytes glb;
    glb.reserve(totalLen);
    auto pushU32 = [&](uint32_t v) {
      glb.push_back(static_cast<uint8_t>(v & 0xFF));
      glb.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
      glb.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
      glb.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    };
    pushU32(0x46546C67u);  // "glTF"
    pushU32(2u);
    pushU32(totalLen);
    pushU32(static_cast<uint32_t>(json.size()));
    pushU32(0x4E4F534Au);  // "JSON"
    glb.insert(glb.end(), json.begin(), json.end());
    pushU32(static_cast<uint32_t>(bin.size()));
    pushU32(0x004E4942u);  // "BIN\0"
    glb.insert(glb.end(), bin.begin(), bin.end());
    return glb;
  };

  // Shell: vertical quad at x=0..1, y=0..3
  const std::vector<float> shell = {0, 0, 0, 1, 0, 0, 1, 3, 0, 0, 3, 0};
  // FS_DRIVABLE_OG1: flat 10m x 10m concrete patch at y=3.0
  const std::vector<float> og1 = {-5, 3, -5, 5, 3, -5, 5, 3, 5, -5, 3, 5};
  // FS_DRIVABLE_Ramp: sloped from (5, 3.0) to (15, 4.5), z in [-5, 5]
  const std::vector<float> ramp = {5, 3, -5, 15, 4.5f, -5, 15, 4.5f, 5, 5, 3, 5};
  // FS_COLLIDER_Pillar: box min [-2, 3, -1], max [-1, 6, 0] (1m x 1m x 3m)
  const std::vector<float> pillar = {-2, 3, -1, -1, 3, -1, -1, 6, 0, -2, 6, 0};
  const std::vector<uint16_t> quadIdx = {0, 2, 1, 0, 3, 2};

  const std::string meshesJson =
      R"({"name":"Shell","primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]},)"
      R"({"name":"FS_DRIVABLE_OG1","primitives":[{"attributes":{"POSITION":2},"indices":3,"material":0}]},)"
      R"({"name":"FS_DRIVABLE_Ramp","primitives":[{"attributes":{"POSITION":4},"indices":5,"material":1}]},)"
      R"({"name":"FS_COLLIDER_Pillar","primitives":[{"attributes":{"POSITION":6},"indices":7,"material":0}]})";
  return packGlb({shell, og1, ramp, pillar}, {quadIdx, quadIdx, quadIdx, quadIdx}, "", meshesJson);
}

/** Build a minimal valid GLB with a single dummy triangle (for landmark entries that use manifest drivableDecks). */
Bytes makeDummyBuildingGlb() {
  const std::vector<float> pos = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 3.0f, 0.0f};
  const std::vector<uint16_t> idx = {0, 2, 1};
  Bytes bin;
  const size_t posBytes = pos.size() * sizeof(float);
  const size_t idxBytes = idx.size() * sizeof(uint16_t);
  bin.resize(posBytes + idxBytes);
  std::memcpy(bin.data(), pos.data(), posBytes);
  std::memcpy(bin.data() + posBytes, idx.data(), idxBytes);
  while (bin.size() % 4 != 0) bin.push_back(0);
  const std::string json =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
      R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],)"
      R"("buffers":[{"byteLength":)" + std::to_string(bin.size()) +
      R"(}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":)" + std::to_string(posBytes) +
      R"(,"target":34962},{"buffer":0,"byteOffset":)" + std::to_string(posBytes) +
      R"(,"byteLength":)" + std::to_string(idxBytes) +
      R"(,"target":34963}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,3,0]},)"
      R"({"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}]})";
  std::string jsonPad = json;
  while (jsonPad.size() % 4 != 0) jsonPad.push_back(' ');
  const uint32_t totalLen = static_cast<uint32_t>(12 + 8 + jsonPad.size() + 8 + bin.size());
  Bytes glb;
  glb.reserve(totalLen);
  auto pushU32 = [&](uint32_t v) {
    glb.push_back(static_cast<uint8_t>(v & 0xFF));
    glb.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    glb.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    glb.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
  };
  pushU32(0x46546C67u);
  pushU32(2u);
  pushU32(totalLen);
  pushU32(static_cast<uint32_t>(jsonPad.size()));
  pushU32(0x4E4F534Au);
  glb.insert(glb.end(), jsonPad.begin(), jsonPad.end());
  pushU32(static_cast<uint32_t>(bin.size()));
  pushU32(0x004E4942u);
  glb.insert(glb.end(), bin.begin(), bin.end());
  return glb;
}

void testSyntheticThreeStoryParkhaus() {
  std::printf("1. Synthetic 3-story Parkhaus (EG 0m, OG1 3m, OG2 6m, Rooftop 9m) drivable decks & ramps\n");

  TileHeader th;
  th.cx = 0.0;
  th.cz = 0.0;
  th.size = 500.0;
  th.yBase = 200.0;
  th.terrainN = 11;
  th.terrainMin = 200.0;
  th.terrainScale = 0.04;
  th.coverN = 2;
  std::vector<uint16_t> hgt(static_cast<size_t>(th.terrainN * th.terrainN), 0);
  SectionList secs;
  secs.emplace_back("hgt", SectionData(SectionArray(std::move(hgt))));
  secs.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(4, 0))));
  const Bytes tileBytes = packTile(th, secs);

  TileGrid grid;
  grid.x0 = -250.0;
  grid.z0 = -250.0;
  grid.size = 500.0;
  grid.has = [](int x, int z) { return x == 0 && z == 0; };
  TileManager tiles(grid, "http://test/map/");
  tiles.fetch = [tileBytes](std::string) -> Task<plat::Response> {
    plat::Response r;
    r.status = 200;
    r.body = tileBytes;
    co_return r;
  };
  tiles.update(0.0, 0.0);
  for (int i = 0; i < 40 && !tiles.tiles.count("0_0"); i++) plat::native::wait(plat::sleep(5));
  CHECK(std::abs(tiles.heightAt(0.0, 0.0) - 200.0) < 1e-4, "synthetic DEM tile loaded at 200.0 m");

  WorldJson wj;
  World world(wj);
  FlatTileTerrain terr(tiles);
  WorldGround ground(world, terr);

  // Parkhaus manifest: NO groundMask! Uses drivableDecks + collisionBoxes.
  // Main decks (EG, OG1, OG2, Roof): x in [-20..20], z in [-15..15]
  // Ramp 0->1: x in [20..30], z in [8..15], rising y 200..203
  // OG1 ramp top landing: x in [30..36], z in [8..15], y = 203
  // Ramp 1->2: x in [-32..-20], z in [-15..-5], rising y 203..206 (climbing West)
  // Ramp 2->3: x in [20..30], z in [-15..-8], rising y 206..209
  const std::string manifest = R"JSON({
    "version": 1,
    "buildings": [
      {
        "id": "city_parkhaus_zob",
        "glb": "dummy.glb",
        "x": 0.0,
        "z": 0.0,
        "yOffset": 0.0,
        "yawDeg": 0.0,
        "scale": 1.0,
        "radius": 240.0,
        "mask": { "minX": -45.0, "maxX": 45.0, "minZ": -25.0, "maxZ": 25.0 },
        "collisionBoxes": [
          { "minX": 5.0, "maxX": 6.0, "minZ": -1.0, "maxZ": 1.0, "minY": 203.0, "maxY": 206.0 },
          { "minX": -12.0, "maxX": -2.0, "minZ": 10.0, "maxZ": 12.0, "minY": 202.7, "maxY": 203.2 },
          { "minX": -40.0, "maxX": -38.0, "minZ": -23.0, "maxZ": -19.5, "minY": 200.0, "maxY": 203.0 },
          { "minX": -40.0, "maxX": -38.0, "minZ": -12.5, "maxZ": -9.0, "minY": 200.0, "maxY": 203.0 },
          { "minX": 56.5, "maxX": 57.5, "minZ": 7.0, "maxZ": 16.0, "minY": 200.0, "maxY": 206.0 }
        ],
        "drivableDecks": [
          { "surface": "concrete", "v": [[-20, 200, -15], [20, 200, -15], [20, 200, 15], [-20, 200, 15]] },
          { "surface": "concrete", "v": [[-20, 203, -15], [20, 203, -15], [20, 203, 15], [-20, 203, 15]] },
          { "surface": "concrete", "v": [[-20, 206, -15], [20, 206, -15], [20, 206, 15], [-20, 206, 15]] },
          { "surface": "asphalt",  "v": [[-20, 209, -15], [20, 209, -15], [20, 209, 15], [-20, 209, 15]] },
          { "surface": "asphalt",  "v": [[26, 200, 8], [44, 203, 8], [44, 203, 15], [26, 200, 15]] },
          { "surface": "concrete", "v": [[44, 203, 8], [55, 203, 8], [55, 203, 15], [44, 203, 15]] },
          { "surface": "asphalt",  "v": [[-20, 203, -15], [-30, 206, -15], [-30, 206, -5], [-20, 203, -5]] },
          { "surface": "asphalt",  "v": [[20, 206, -15], [30, 209, -15], [30, 209, -8], [20, 206, -8]] }
        ]
      }
    ]
  })JSON";

  LandmarkRenderer lr;
  CHECK(lr.setManifestJson(manifest, ""), "Parkhaus manifest with drivableDecks & collisionBoxes parsed");
  CHECK(lr.buildings().size() == 1, "parsed 1 building");
  CHECK(lr.buildings()[0].drivableDecks.size() == 16, "8 quads expanded to 16 triangles (got %zu)",
        lr.buildings()[0].drivableDecks.size());
  CHECK(lr.buildings()[0].collisionBoxes.size() == 5, "parsed 5 collisionBoxes (got %zu)",
        lr.buildings()[0].collisionBoxes.size());
  CHECK(lr.registerBuildingGlb("city_parkhaus_zob", makeDummyBuildingGlb(), &tiles), "dummy GLB registered");
  lr.update(0.0, 0.0, tiles, true, 1.0);
  CHECK(lr.isBuildingReady("city_parkhaus_zob"), "Parkhaus placed and ready");
  CHECK(lr.drivableDeckTriangleCount() == 16, "16 drivable deck triangles active (got %zu)", lr.drivableDeckTriangleCount());

  ground.landmarkGround = [&](double x, double z, double yRef, double baseY, GroundSample& out) {
    LandmarkRenderer::GroundHit lh;
    if (!lr.sampleGround(x, z, yRef, baseY, lh)) return false;
    out.y = lh.y;
    out.nx = lh.nx;
    out.ny = lh.ny;
    out.nz = lh.nz;
    out.surface = lh.surface;
    return true;
  };

  // --- 1. Multi-level vertical selection via yRef ---
  GroundSample gs;
  // EG at (0, 0), yRef = 200.3 -> must sample EG y=200.0 (NOT OG1 y=203.0)
  ground.sample(0.0, 0.0, 200.3, gs);
  CHECK(std::abs(gs.y - 200.0) < 1e-4, "EG (yRef=200.3) samples y=200.0, does not snap to OG1 (got %.4f)", gs.y);
  CHECK(gs.ny > 0.999, "EG flat normal vertical (ny=%.4f)", gs.ny);
  CHECK(gs.surface == SURF_CONCRETE, "EG surface kind concrete (got %d)", gs.surface);
  CHECK(ground.hard(0.0, 0.0, 200.3), "WorldGround::hard() true on drivable garage deck without groundMask");

  // OG1 at (0, 0), yRef = 203.3 -> must sample OG1 y=203.0 (NOT EG 200 or OG2 206)
  ground.sample(0.0, 0.0, 203.3, gs);
  CHECK(std::abs(gs.y - 203.0) < 1e-4, "OG1 (yRef=203.3) samples y=203.0 (got %.4f)", gs.y);

  // OG2 at (0, 0), yRef = 206.3 -> must sample OG2 y=206.0
  ground.sample(0.0, 0.0, 206.3, gs);
  CHECK(std::abs(gs.y - 206.0) < 1e-4, "OG2 (yRef=206.3) samples y=206.0 (got %.4f)", gs.y);

  // Rooftop at (0, 0), yRef = 209.3 -> must sample Rooftop y=209.0
  ground.sample(0.0, 0.0, 209.3, gs);
  CHECK(std::abs(gs.y - 209.0) < 1e-4, "Rooftop (yRef=209.3) samples y=209.0 (got %.4f)", gs.y);
  CHECK(gs.surface == SURF_ASPHALT, "Rooftop surface kind asphalt (got %d)", gs.surface);

  // Outside Parkhaus footprint -> falls back to DEM y=200.0 (no landmark hit)
  LandmarkRenderer::GroundHit lhOut;
  CHECK(!lr.sampleGround(80.0, 80.0, 200.3, 200.0, lhOut), "outside Parkhaus falls back cleanly");

  // --- 2. Sloped Ramp 0->1 (x 26..44, z 8..15, y 200..203) ---
  // Midpoint (x=35, z=11.5): surface y = 201.5; normal tilts toward -X (nx < 0) and ny < 1.0
  lr.sampleGround(35.0, 11.5, 201.8, 200.0, lhOut);
  CHECK(std::abs(lhOut.y - 201.5) < 1e-3, "Ramp 0->1 midpoint y=201.5 (got %.4f)", lhOut.y);
  CHECK(lhOut.ny < 0.999 && lhOut.nx < -0.1, "Ramp 0->1 normal tilted (nx=%.4f, ny=%.4f)", lhOut.nx, lhOut.ny);
  CHECK(lhOut.surface == SURF_ASPHALT, "Ramp surface kind asphalt (got %d)", lhOut.surface);

  // Continuous sweep up Ramp 0->1 across EG -> Ramp -> OG1 landing (x=22..48, z=11.5)
  double prevY = 200.0;
  double maxStep = 0.0;
  double yRef = 200.3;
  for (double x = 22.0; x <= 48.0; x += 0.25) {
    ground.sample(x, 11.5, yRef, gs);
    maxStep = std::max(maxStep, std::abs(gs.y - prevY));
    prevY = gs.y;
    yRef = gs.y + 0.3;
  }
  CHECK(std::abs(prevY - 203.0) < 1e-3, "Sweep up Ramp 0->1 reaches OG1 y=203.0 (got %.4f)", prevY);
  CHECK(maxStep < 0.12, "Sweep up Ramp 0->1 smooth step < 0.12m (got %.4f)", maxStep);

  // --- 2b. Real 6-DOF Vehicle drives continuously up Ramp 0->1 onto OG1 landing ---
  {
    VehicleSpec spec = COMPACT_CAR_AUTOCLUTCH;
    Vehicle veh(spec, ground);
    // Start on EG at (x=22, z=11.5), heading East (+X => yaw = -pi/2)
    ground.sample(22.0, 11.5, 200.6, gs);
    veh.teleport(22.0, gs.y, 11.5, -1.57079632679);
    veh.resetDrivetrain(true);
    veh.gear = 1;
    DriverInput ctl{};
    ctl.throttle = 0.70;
    ctl.gear = 1;
    double maxY = -1e9, minY = 1e9, minUpright = 1.0;
    int airSteps = 0;
    const double dt = 1.0 / 60.0;
    for (int i = 0; i < 420; i++) {
      if (veh.rpm > 5200.0 && veh.gear < static_cast<int>(veh.spec.gearRatios.size())) veh.gear++;
      ctl.gear = veh.gear;
      // brake gently once on OG1 landing so the car parks on OG1
      ctl.brake = veh.pos[0] > 48.0 ? 0.55 : 0.0;
      ctl.throttle = veh.pos[0] > 48.0 ? 0.0 : 0.70;
      veh.step(dt, ctl);
      if (i > 10) {
        maxY = std::max(maxY, veh.pos[1]);
        minY = std::min(minY, veh.pos[1]);
        minUpright = std::min(minUpright, veh.upright);
        int contacts = 0;
        for (int w = 0; w < 4; w++)
          if (veh.wheels[w].contact) contacts++;
        if (contacts < 4) airSteps++;
      }
    }
    std::printf("  [Vehicle ramp climb] endX=%.1f endY=%.2f (OG1=203.0) upright=%.4f air=%d\n",
                veh.pos[0], veh.pos[1], minUpright, airSteps);
    CHECK(veh.pos[0] > 46.0, "Vehicle climbed off ramp onto OG1 landing (endX=%.1f)", veh.pos[0]);
    CHECK(std::abs(veh.pos[1] - (203.0 + spec.cgHeight)) < 0.25,
          "Vehicle settled at OG1 height y≈203.54 (got %.3f)", veh.pos[1]);
    CHECK(airSteps <= 3, "Vehicle kept wheel contact climbing ramp (air=%d/409)", airSteps);
    CHECK(minUpright > 0.90, "Vehicle stayed upright on ramp (minUpright=%.4f)", minUpright);
  }

  // --- 3. Per-floor minY/maxY collision boxes ---
  {
    SceneryCollider coll;
    coll.bodyHeight = 1.6;
    LandmarkRenderer::CollisionPrims prims;
    lr.collectCollisions(prims);
    CHECK(prims.tallWalls.size() == 20 * 6, "5 collisionBoxes -> 20 tall wall segments (got %zu)",
          prims.tallWalls.size() / 6);
    coll.add({.key = "landmarks",
              .rings = nullptr,
              .ringCounts = nullptr,
              .ringSkip = nullptr,
              .segments = nullptr,
              .discs = {},
              .tallWalls = prims.tallWalls,
              .tallPosts = {}});

    // OG1 pillar at x in [5,6], z in [-1,1], minY=203.0, maxY=206.0:
    // - At EG (y=200.0): car passes freely UNDER/around the OG1-only pillar!
    CHECK(!coll.blocked(5.5, 200.0, 0.0, 0.0, 0.0),
          "OG1-only pillar (minY=203, maxY=206) does NOT block car on EG (y=200)");
    // - At OG1 (y=203.0): car is BLOCKED by the pillar!
    CHECK(coll.blocked(5.5, 203.0, 0.0, 0.0, 0.0),
          "OG1 pillar blocks car on OG1 (y=203)");

    // Overhang beam x in [-12,-2], z in [10,12], minY=202.7, maxY=203.2:
    // - Car on EG (y=200.0) passes freely below beam (200+1.6=201.6 <= 202.72)
    CHECK(!coll.blocked(-7.0, 200.0, 11.0, 0.0, 0.0),
          "Overhang beam (minY=202.7) lets car drive under on EG (y=200)");
    // - Car on OG1 (y=203.0) is blocked by beam
    CHECK(coll.blocked(-7.0, 203.0, 11.0, 0.0, 0.0),
          "Overhang beam blocks car on OG1 (y=203)");

    // Open entrance portal at x=-39, z in [-19.5..-12.5] (7m wide) flanked by walls:
    // Car driving straight through portal center z=-16 on EG (y=200.0) is NOT blocked!
    CHECK(!coll.blocked(-39.0, 200.0, -16.0, 0.0, 0.0),
          "Open entrance portal between flanking walls is 100%% drivable on EG");
    // Walking into flanking wall at z=-21 IS blocked
    CHECK(coll.blocked(-39.0, 200.0, -21.0, 0.0, 0.0),
          "Flanking wall beside entrance portal blocks on EG");
  }

  // --- 4. Stock building ring suppression inside landmark mask ---
  {
    SceneryCollider coll;
    coll.bodyHeight = 1.6;
    coll.buildingRingSuppressed = [&](double x, double z) { return lr.inCollisionReplacement(x, z); };
    // Narrow stock building ring spanning the portal line x in [-39..-37.5], z in [-22..-10]
    const float ringPts[] = {-39.0f, -22.0f, -37.5f, -22.0f, -37.5f, -10.0f, -39.0f, -10.0f};
    const uint16_t ringCnt[] = {4};
    std::vector<float> rv(ringPts, ringPts + 8);
    std::vector<uint16_t> rc(ringCnt, ringCnt + 1);
    coll.add({.key = "tile",
              .rings = &rv,
              .ringCounts = &rc,
              .ringSkip = nullptr,
              .segments = nullptr,
              .discs = {}});
    // Inside Parkhaus mask: stock ring at (-38, -16) is suppressed -> portal is free!
    CHECK(!coll.blocked(-38.0, 200.0, -16.0, 0.0, 0.0),
          "Stock FSB building ring inside landmark mask is suppressed for open portal");
    CHECK(lr.inCollisionReplacement(-38.0, -16.0), "inCollisionReplacement true inside Parkhaus mask");
    CHECK(!lr.inCollisionReplacement(100.0, 100.0), "inCollisionReplacement false outside Parkhaus mask");
  }

  // --- 5. FS_DRIVABLE* and FS_COLLIDER* GLB mesh extraction ---
  {
    const std::string glbManifest = R"JSON({
      "version": 1,
      "buildings": [
        {
          "id": "glb_garage",
          "glb": "glb_garage.glb",
          "x": 0.0,
          "z": 0.0,
          "yOffset": 0.0,
          "yawDeg": 0.0,
          "scale": 1.0,
          "radius": 240.0,
          "mask": { "minX": -20.0, "maxX": 20.0, "minZ": -20.0, "maxZ": 20.0 }
        }
      ]
    })JSON";
    LandmarkRenderer lrGlb;
    CHECK(lrGlb.setManifestJson(glbManifest, ""), "GLB extraction manifest parsed");
    CHECK(lrGlb.registerBuildingGlb("glb_garage", makeDrivableGarageGlb(), &tiles), "FS_DRIVABLE GLB registered");
    lrGlb.update(0.0, 0.0, tiles, true, 1.0);
    CHECK(lrGlb.isBuildingReady("glb_garage"), "GLB garage placed");
    std::printf("  [GLB extraction] drivableDeckTris=%zu\n", lrGlb.drivableDeckTriangleCount());
    CHECK(lrGlb.drivableDeckTriangleCount() == 4, "FS_DRIVABLE OG1 (2 tris) + Ramp (2 tris) = 4 tris (got %zu)",
          lrGlb.drivableDeckTriangleCount());

    LandmarkRenderer::GroundHit h1, h2, h3;
    // FS_DRIVABLE_OG1 patch at y=203.0 (z in [-5, 5], x in [-5, 5])
    CHECK(lrGlb.sampleGround(0.0, 0.0, 203.3, 200.0, h1) && std::abs(h1.y - 203.0) < 1e-3,
          "FS_DRIVABLE_OG1 sampled at y=203.0 (got %.3f)", h1.y);
    // FS_DRIVABLE_Ramp sloped from (5, 203) to (15, 204.5): midpoint (10, 0) -> y=203.75, ny < 1.0
    CHECK(lrGlb.sampleGround(10.0, 0.0, 204.05, 200.0, h2) && std::abs(h2.y - 203.75) < 1e-3,
          "FS_DRIVABLE_Ramp sampled at y=203.75 (got %.3f)", h2.y);
    CHECK(h2.ny < 0.999 && h2.nx < -0.05,
          "FS_DRIVABLE_Ramp normal tilted (nx=%.4f ny=%.4f)", h2.nx, h2.ny);
    // Under FS_DRIVABLE_OG1 at EG yRef=200.3: must NOT hit OG1 203.0
    CHECK(!lrGlb.sampleGround(0.0, 0.0, 200.3, 200.0, h3),
          "EG yRef=200.3 does not snap up to FS_DRIVABLE_OG1 y=203.0");

    LandmarkRenderer::CollisionPrims cp;
    lrGlb.collectCollisions(cp);
    CHECK(cp.tallWalls.size() == 4 * 6, "FS_COLLIDER_Pillar extracted 4 tall walls (got %zu)", cp.tallWalls.size() / 6);
    SceneryCollider coll;
    coll.bodyHeight = 1.6;
    coll.add({.key = "glb_garage",
              .rings = nullptr,
              .ringCounts = nullptr,
              .ringSkip = nullptr,
              .segments = nullptr,
              .discs = {},
              .tallWalls = cp.tallWalls,
              .tallPosts = {}});
    // Pillar local [-2..-1, 3..6, -1..0] at origin: on EG y=200 free; on OG1 y=203 blocked
    CHECK(!coll.blocked(-1.5, 200.0, -0.5, 0.0, 0.0), "FS_COLLIDER pillar does not block EG (y=200)");
    CHECK(coll.blocked(-1.5, 203.0, -0.5, 0.0, 0.0), "FS_COLLIDER pillar blocks OG1 (y=203)");
  }
}


// -----------------------------------------------------------------------------
// 6. Live Engine Test: Real bz_zob_parkhaus_interior.glb + zob_visviva_sports
//    from docs/game_assets/landmarks.json (continuous South -> EG -> West Ramp
//    -> SW-EG -> SE Ramp -> OG1 -> Roof drive loop + collisionBoxes checks).
// -----------------------------------------------------------------------------
static bool readFileBytes(const std::string& path, Bytes& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return !out.empty();
}

void testRealZobParkhausManifest() {
  std::printf("6. Real bz_zob_parkhaus_interior.glb + zob_visviva_sports (Baunatal ZOB Parkhaus)\n");
  const std::string lmPath = "/home/user/Documents/driving-simulator.blend/docs/game_assets/landmarks.json";
  const std::string glbDir = "/home/user/Documents/driving-simulator.blend/docs/game_assets/";
  std::ifstream lmIn(lmPath);
  if (!lmIn) {
    std::printf("  [skip] %s not present\n", lmPath.c_str());
    return;
  }
  std::string lmRaw((std::istreambuf_iterator<char>(lmIn)), std::istreambuf_iterator<char>());
  Json lmJson;
  CHECK(Json::parse(lmRaw, lmJson) && lmJson.isObject(), "Real landmarks.json parsed");

  std::string manifest = "{\"version\":1,\"buildings\":[";
  bool first = true;
  bool haveVs = false, havePh = false;
  for (const Json& b : lmJson.at("buildings").array) {
    const std::string id = b.at("id").isString() ? b.at("id").str : "";
    if (id != "bz_zob_parkhaus_interior" && id != "zob_visviva_sports") continue;
    if (!first) manifest += ",";
    first = false;
    if (id == "bz_zob_parkhaus_interior") havePh = true;
    if (id == "zob_visviva_sports") haveVs = true;
    manifest += "{";
    manifest += "\"id\":\"" + id + "\",";
    manifest += "\"glb\":\"" + b.at("glb").str + "\",";
    manifest += "\"x\":641.7,\"z\":-86.9,";
    // Synthetic tile ground is 208.0; shift +1.6304 so placedBaseY == 209.6304
    manifest += "\"yOffset\":1.6304,\"yawDeg\":0.0,\"scale\":1.0,\"radius\":220.0";
    if (b.at("groundAnchor").isArray()) {
      manifest += ",\"groundAnchor\":[641.7,-86.9]";
    }
    if (b.at("masks").isArray()) {
      manifest += ",\"masks\":[";
      bool mf = true;
      for (const Json& m : b.at("masks").array) {
        if (!mf) manifest += ",";
        mf = false;
        manifest += "{\"minX\":" + std::to_string(m.at("minX").number) +
                    ",\"maxX\":" + std::to_string(m.at("maxX").number) +
                    ",\"minZ\":" + std::to_string(m.at("minZ").number) +
                    ",\"maxZ\":" + std::to_string(m.at("maxZ").number) + "}";
      }
      manifest += "]";
    }
    const char* arrKeys[] = {"collisionBoxes", "drivableDecks"};
    for (const char* key : arrKeys) {
      const Json& arr = b.at(key);
      if (!arr.isArray() || arr.array.empty()) continue;
      manifest += std::string(",\"") + key + "\":[";
      bool af = true;
      for (const Json& item : arr.array) {
        if (!af) manifest += ",";
        af = false;
        if (std::strcmp(key, "collisionBoxes") == 0) {
          manifest += "{\"minX\":" + std::to_string(item.at("minX").number) +
                      ",\"maxX\":" + std::to_string(item.at("maxX").number) +
                      ",\"minZ\":" + std::to_string(item.at("minZ").number) +
                      ",\"maxZ\":" + std::to_string(item.at("maxZ").number) +
                      ",\"minY\":" + std::to_string(item.at("minY").number) +
                      ",\"maxY\":" + std::to_string(item.at("maxY").number) + "}";
        } else {
          manifest += "{\"surface\":\"" + (item.at("surface").isString() ? item.at("surface").str : std::string("concrete")) + "\",\"points\":[";
          bool pf = true;
          for (const Json& pt : item.at("points").array) {
            if (!pf) manifest += ",";
            pf = false;
            manifest += "[" + std::to_string(pt.array[0].number) + "," +
                        std::to_string(pt.array[1].number) + "," +
                        std::to_string(pt.array[2].number) + "]";
          }
          manifest += "]}";
        }
      }
      manifest += "]";
    }
    manifest += "}";
  }
  manifest += "]}";
  CHECK(havePh && haveVs, "Both bz_zob_parkhaus_interior and zob_visviva_sports found in landmarks.json");

  // Load real GLB files
  Bytes vsGlb, phGlb;
  CHECK(readFileBytes(glbDir + "landmarks/zob_visviva_sports.glb", vsGlb), "Read zob_visviva_sports.glb");
  CHECK(readFileBytes(glbDir + "landmarks/bz_zob_parkhaus_interior.glb", phGlb), "Read bz_zob_parkhaus_interior.glb");

  // Tile covering ZOB (x 441.7..841.7, z -286.9..113.1; center 641.7,-86.9 size 400)
  TileHeader th;
  th.cx = 641.7;
  th.cz = -86.9;
  th.size = 400.0;
  th.yBase = 208.0;
  th.terrainN = 9;
  th.terrainMin = 208.0;
  th.terrainScale = 0.01;
  th.coverN = 2;
  std::vector<uint16_t> hgt(81, 0);
  SectionList secs;
  secs.emplace_back("hgt", SectionData(SectionArray(std::move(hgt))));
  secs.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(4, 0))));
  const Bytes tileBytes = packTile(th, secs);

  TileGrid grid;
  grid.x0 = 641.7 - 200.0;
  grid.z0 = -86.9 - 200.0;
  grid.size = 400.0;
  grid.has = [](int x, int z) { return x == 0 && z == 0; };
  TileManager tiles(grid, "http://test/map/");
  tiles.fetch = [tileBytes](std::string) -> Task<plat::Response> {
    plat::Response r;
    r.status = 200;
    r.body = tileBytes;
    co_return r;
  };
  tiles.update(641.7, -86.9);
  for (int i = 0; i < 40 && !tiles.tiles.count("0_0"); i++) plat::native::wait(plat::sleep(5));
  CHECK(std::abs(tiles.heightAt(641.7, -86.9) - 208.0) < 1e-4, "ZOB synthetic tile loaded");

  LandmarkRenderer lr;
  CHECK(lr.setManifestJson(manifest, ""), "Real Parkhaus manifest parsed");
  CHECK(lr.registerBuildingGlb("zob_visviva_sports", vsGlb, &tiles), "zob_visviva_sports.glb registered");
  CHECK(lr.registerBuildingGlb("bz_zob_parkhaus_interior", phGlb, &tiles), "bz_zob_parkhaus_interior.glb registered");
  lr.update(641.7, -86.9, tiles, true, 1.0);
  CHECK(lr.isBuildingReady("bz_zob_parkhaus_interior"), "bz_zob_parkhaus_interior placed & ready");
  CHECK(lr.isBuildingReady("zob_visviva_sports"), "zob_visviva_sports placed & ready");
  CHECK(lr.drivableDeckTriangleCount() > 80, "drivableDeckTriangles built (got %zu)", lr.drivableDeckTriangleCount());

  // Verify no invisible FS_COLLIDER* meshes extracted (bz_zob_parkhaus_interior has 0 collider tags)
  const double EG = 208.6504 + 0.012;
  const double SW_EG = 209.8504 + 0.012;
  const double OG1 = 211.0904 + 0.012;
  const double SW_OG1 = 212.3104 + 0.012;
  const double RF = 213.5304 + 0.012;
  const double SW_RF = 214.7304 + 0.012;

  auto sampleAt = [&](double x, double z, double yRef, double& outY, LandmarkRenderer::GroundHit& h) -> bool {
    if (!lr.sampleGround(x, z, yRef, 208.0, h)) return false;
    outY = h.y;
    return true;
  };

  // Continuous drive loop waypoints:
  // South street -> Portal -> Central EG -> N-EG -> West Ramp -> West Landing -> SW-EG -> SE Ramp 1 -> N-OG1 -> West Ramp OG1 -> SW-OG1 -> SE Ramp 2 -> N-Roof -> SW-Roof
  struct WP { double x, z, yRef, expY; const char* name; };
  const WP wps[] = {
      {650.90, -45.00, 209.50, 209.42, "south_entry_ramp_top"},
      {650.90, -48.50, 209.20, 209.10, "south_entry_ramp_mid"},
      {650.90, -52.20, 208.70, EG, "south_portal_eg"},
      {650.90, -58.00, 208.70, EG, "central_lane_eg"},
      {650.90, -81.00, 208.70, EG, "north_eg_aisle"},
      {617.50, -78.50, 208.70, EG, "west_ramp_entry_eg"},
      {617.50, -71.20, 209.50, 209.25, "west_cross_ramp_mid"},
      {617.50, -64.20, 209.90, SW_EG, "west_landing_eg"},
      {636.00, -65.00, 209.90, SW_EG, "sw_eg_deck"},
      {650.00, -71.25, 209.90, SW_EG, "sw_eg_connector"},
      {660.30, -71.25, 210.80, 210.47, "se_ramp1_mid"},
      {669.50, -76.00, 211.15, OG1, "north_og1_landing"},
      {636.00, -78.50, 211.15, OG1, "north_og1_west"},
      {617.50, -71.20, 211.90, 211.71, "west_cross_ramp_og1_mid"},
      {617.50, -64.20, 212.35, SW_OG1, "west_landing_og1"},
      {636.00, -65.00, 212.35, SW_OG1, "sw_og1_deck"},
      {650.00, -71.25, 212.35, SW_OG1, "sw_og1_connector"},
      {660.30, -71.25, 213.25, 212.92, "se_ramp2_mid"},
      {669.50, -76.00, 213.60, RF, "north_roof_landing"},
      {636.00, -65.00, 214.80, SW_RF, "sw_roof_deck"},
  };
  for (const WP& w : wps) {
    LandmarkRenderer::GroundHit h;
    double y = 0.0;
    bool ok = sampleAt(w.x, w.z, w.yRef, y, h);
    CHECK(ok, "sampleGround hit at %s (%.2f, %.2f)", w.name, w.x, w.z);
    if (ok) {
      CHECK(std::abs(y - w.expY) < 0.14, "%s elevation %.3f near expected %.3f", w.name, y, w.expY);
      CHECK(h.ny > 0.95, "%s drivable normal (ny=%.3f)", w.name, h.ny);
    }
  }

  // Verify collisionBoxes: open South portal + open central lane + open West ramp + open SE ramp, walls/pillars block
  LandmarkRenderer::CollisionPrims prims;
  lr.collectCollisions(prims);
  CHECK(!prims.tallWalls.empty(), "Real collisionBoxes collected (%zu wall segments)", prims.tallWalls.size());

  SceneryCollider coll;
  coll.bodyHeight = 1.6;
  coll.add({.key = "landmarks",
            .rings = nullptr,
            .ringCounts = nullptr,
            .ringSkip = nullptr,
            .segments = nullptr,
            .discs = {},
            .tallWalls = prims.tallWalls,
            .tallPosts = {}});
  // Unobstructed South portal at EG (former bx=8.35 pier was at wx=650.05, wz=-52.1!)
  CHECK(!coll.blocked(650.90, EG, -52.10, 0.0, 0.0), "South entry portal center unobstructed at EG");
  CHECK(!coll.blocked(650.05, EG, -52.10, 0.0, 0.0), "Former center pier position wx=650.05 unobstructed at EG");
  CHECK(!coll.blocked(650.90, EG, -65.00, 0.0, 0.0), "Central entry lane unobstructed at EG");
  CHECK(!coll.blocked(617.50, 209.2, -71.20, 0.0, 0.0), "West cross-ramp unobstructed mid-climb");
  CHECK(!coll.blocked(660.30, 210.5, -71.25, 0.0, 0.0), "SE internal ramp 1 unobstructed mid-climb");
  CHECK(!coll.blocked(660.30, 212.9, -71.25, 0.0, 0.0), "SE internal ramp 2 unobstructed mid-climb");
  // Solid walls must block (south facade beside portal & north outer wall & column)
  CHECK(coll.blocked(640.00, EG, -52.05, 0.0, 0.0), "South facade wall beside portal blocks at EG");
  CHECK(coll.blocked(640.00, EG, -90.00, 0.0, 0.0), "North outer wall blocks at EG");
  CHECK(coll.blocked(631.30, EG, -81.90, 0.0, 0.0), "Interior column blocks at EG");
  // Stock FSB ring suppression active inside zob_visviva_sports mask
  CHECK(lr.inCollisionReplacement(650.0, -80.0), "zob_visviva_sports collisionBoxes suppress stock rings");
}

/** Build a minimal untagged streetscape GLB with a solid brick wall, an overhead canopy, and a raised granite curb. */
Bytes makeAutoStreetscapeGlb() {
  std::vector<std::vector<float>> posList = {
      // [0] Solid wall along z = 5, x in [-4, 4], y in [0, 2.4] (BrickWall material)
      {-4.0f, 0.0f, 5.0f, 4.0f, 0.0f, 5.0f, 4.0f, 2.4f, 5.0f, -4.0f, 2.4f, 5.0f},
      // [1] Overhead canopy fascia along z = -5, x in [-4, 4], y in [2.7, 3.3] (ShelterRed material)
      {-4.0f, 2.7f, -5.0f, 4.0f, 2.7f, -5.0f, 4.0f, 3.3f, -5.0f, -4.0f, 3.3f, -5.0f},
      // [2] Raised granite curb top at y = 0.14, x in [-4, 4], z in [-1, 1] (UF2_WestGraniteCurb material, CCW upward +Y)
      {-4.0f, 0.14f, -1.0f, 4.0f, 0.14f, -1.0f, 4.0f, 0.14f, 1.0f, -4.0f, 0.14f, 1.0f},
  };
  std::vector<std::vector<uint16_t>> idxList = {
      {0, 1, 2, 0, 2, 3},
      {0, 1, 2, 0, 2, 3},
      {0, 2, 1, 0, 3, 2},
  };
  Bytes bin;
  std::vector<size_t> posOff(posList.size()), posLen(posList.size()), idxOff(idxList.size()), idxLen(idxList.size());
  for (size_t i = 0; i < posList.size(); i++) {
    while (bin.size() % 4 != 0) bin.push_back(0);
    posOff[i] = bin.size();
    posLen[i] = posList[i].size() * sizeof(float);
    const uint8_t* p = reinterpret_cast<const uint8_t*>(posList[i].data());
    bin.insert(bin.end(), p, p + posLen[i]);
    while (bin.size() % 4 != 0) bin.push_back(0);
    idxOff[i] = bin.size();
    idxLen[i] = idxList[i].size() * sizeof(uint16_t);
    const uint8_t* q = reinterpret_cast<const uint8_t*>(idxList[i].data());
    bin.insert(bin.end(), q, q + idxLen[i]);
  }
  while (bin.size() % 4 != 0) bin.push_back(0);
  std::string bvs, accs;
  for (size_t i = 0; i < posList.size(); i++) {
    if (i) { bvs += ","; accs += ","; }
    bvs += R"({"buffer":0,"byteOffset":)" + std::to_string(posOff[i]) + R"(,"byteLength":)" + std::to_string(posLen[i]) + R"(,"target":34962})";
    bvs += R"(,{"buffer":0,"byteOffset":)" + std::to_string(idxOff[i]) + R"(,"byteLength":)" + std::to_string(idxLen[i]) + R"(,"target":34963})";
    float minx = 1e9f, miny = 1e9f, minz = 1e9f, maxx = -1e9f, maxy = -1e9f, maxz = -1e9f;
    for (size_t k = 0; k + 2 < posList[i].size(); k += 3) {
      minx = std::min(minx, posList[i][k]); maxx = std::max(maxx, posList[i][k]);
      miny = std::min(miny, posList[i][k + 1]); maxy = std::max(maxy, posList[i][k + 1]);
      minz = std::min(minz, posList[i][k + 2]); maxz = std::max(maxz, posList[i][k + 2]);
    }
    accs += R"({"bufferView":)" + std::to_string(i * 2) + R"(,"componentType":5126,"count":)" +
            std::to_string(posList[i].size() / 3) + R"(,"type":"VEC3","min":[)" +
            std::to_string(minx) + "," + std::to_string(miny) + "," + std::to_string(minz) +
            R"(],"max":[)" + std::to_string(maxx) + "," + std::to_string(maxy) + "," + std::to_string(maxz) + R"(]})";
    accs += R"(,{"bufferView":)" + std::to_string(i * 2 + 1) + R"(,"componentType":5123,"count":)" +
            std::to_string(idxList[i].size()) + R"(,"type":"SCALAR"})";
  }
  std::string json =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1,2]}],)"
      R"("nodes":[{"name":"GardenWall","mesh":0},{"name":"CanopyFascia","mesh":1},{"name":"GraniteCurb","mesh":2}],)"
      R"("materials":[{"name":"BrickWall"},{"name":"ShelterRed"},{"name":"UF2_WestGraniteCurb"}],)"
      R"("meshes":[)"
      R"({"name":"WallM","primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]},)"
      R"({"name":"CanopyM","primitives":[{"attributes":{"POSITION":2},"indices":3,"material":1}]},)"
      R"({"name":"CurbM","primitives":[{"attributes":{"POSITION":4},"indices":5,"material":2}]}],)"
      R"("buffers":[{"byteLength":)" + std::to_string(bin.size()) + R"(}],)"
      R"("bufferViews":[)" + bvs + R"(],"accessors":[)" + accs + R"(]})";
  while (json.size() % 4 != 0) json.push_back(' ');
  const uint32_t totalLen = static_cast<uint32_t>(12 + 8 + json.size() + 8 + bin.size());
  Bytes glb;
  glb.reserve(totalLen);
  auto pushU32 = [&](uint32_t v) {
    glb.push_back(static_cast<uint8_t>(v & 0xFF));
    glb.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    glb.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    glb.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
  };
  pushU32(0x46546C67u);
  pushU32(2u);
  pushU32(totalLen);
  pushU32(static_cast<uint32_t>(json.size()));
  pushU32(0x4E4F534Au);
  glb.insert(glb.end(), json.begin(), json.end());
  pushU32(static_cast<uint32_t>(bin.size()));
  pushU32(0x004E4942u);
  glb.insert(glb.end(), bin.begin(), bin.end());
  return glb;
}

void testAutoGlbPhysicsAndMaskGrid() {
  std::printf("[drivable_parkhaus_test] auto GLB hitboxes, curb surfaces, tree trunks, and sequential mask grid\n");
  auto makeFlatTileBytes = [](double cx, double cz) -> Bytes {
    TileHeader th;
    th.cx = cx;
    th.cz = cz;
    th.size = 100.0;
    th.yBase = 200.0;
    th.terrainN = 5;
    th.terrainMin = 200.0;
    th.terrainScale = 0.04;
    th.coverN = 2;
    std::vector<uint16_t> hgt(static_cast<size_t>(th.terrainN * th.terrainN), 0);
    SectionList secs;
    secs.emplace_back("hgt", SectionData(SectionArray(std::move(hgt))));
    secs.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(4, 0))));
    return packTile(th, secs);
  };
  const Bytes tile0Bytes = makeFlatTileBytes(0.0, 0.0);
  const Bytes tile1Bytes = makeFlatTileBytes(100.0, 0.0);

  TileGrid grid;
  grid.x0 = -50.0;
  grid.z0 = -50.0;
  grid.size = 100.0;
  grid.has = [](int x, int z) { return z == 0 && (x == 0 || x == 1); };
  TileManager tiles(grid, "http://test/map/");
  tiles.fetch = [tile0Bytes, tile1Bytes](std::string url) -> Task<plat::Response> {
    plat::Response r;
    r.status = 200;
    r.body = (url.find("1_0") != std::string::npos) ? tile1Bytes : tile0Bytes;
    co_return r;
  };
  tiles.update(50.0, 0.0);
  for (int i = 0; i < 40 && (!tiles.tiles.count("0_0") || !tiles.tiles.count("1_0")); i++) {
    plat::native::wait(plat::sleep(5));
  }
  CHECK(tiles.tiles.count("0_0") && tiles.tiles.count("1_0"), "both synthetic tiles loaded");

  auto attachProcBuilding = [](LoadedTile& tile) -> std::pair<std::shared_ptr<Mesh>, std::shared_ptr<Mesh>> {
    auto mkTri = [](const char* name) {
      auto g = make<BufferGeometry>();
      std::vector<float> p = {-1.0f, 0.0f, -1.0f, 1.0f, 0.0f, -1.0f, 0.0f, 3.0f, 1.0f};
      g->setAttribute("position", attr(std::move(p), 3));
      g->setIndex(std::vector<uint32_t>{0, 1, 2});
      auto m = make<Mesh>(g, basic({.color = Color(0xffffff)}));
      m->name = name;
      return m;
    };
    auto bldg = mkTri("bldg");
    tile.group->add(bldg);
    auto fdet = mkTri("fdet");
    auto lod = make<LOD>();
    lod->addLevel(fdet, 0.0);
    auto detGrp = make<Group>();
    detGrp->name = "fdet";
    detGrp->add(lod);
    tile.detail = detGrp;
    tile.group->add(detGrp);
    return {bldg, fdet};
  };
  auto [bldg0, fdet0] = attachProcBuilding(*tiles.tiles["0_0"]);
  auto [bldg1, fdet1] = attachProcBuilding(*tiles.tiles["1_0"]);

  const std::string manifest = R"JSON({
    "version": 1,
    "buildings": [
      {
        "id": "auto_streetscape",
        "glb": "auto_streetscape.glb",
        "x": 0.0,
        "z": 0.0,
        "radius": 240.0,
        "mask": { "minX": -10.0, "maxX": 10.0, "minZ": -10.0, "maxZ": 10.0 }
      },
      {
        "id": "second_landmark",
        "glb": "second_landmark.glb",
        "x": 100.0,
        "z": 0.0,
        "radius": 240.0,
        "mask": { "minX": 90.0, "maxX": 110.0, "minZ": -10.0, "maxZ": 10.0 }
      },
      {
        "id": "tree_oak_01",
        "glb": "tree_oak_lod1.glb",
        "x": 20.0,
        "z": 0.0,
        "radius": 180.0
      }
    ]
  })JSON";

  LandmarkRenderer lr;
  lr.setInteractive(true);
  CHECK(lr.setManifestJson(manifest, ""), "auto-physics manifest parsed");
  CHECK(lr.registerBuildingGlb("auto_streetscape", makeAutoStreetscapeGlb(), &tiles), "streetscape GLB registered");
  lr.update(0.0, 0.0, tiles, true, 1.0);
  // Register second landmark sequentially: gridCells MUST immediately include second_landmark's mask (no 1-gen lag)
  // AND deferred interactive frame MUST remask BOTH `bldg` AND `fdet` on 1_0.
  CHECK(lr.registerBuildingGlb("second_landmark", makeDummyBuildingGlb(), &tiles), "second landmark GLB registered");
  CHECK(lr.registerBuildingGlb("tree_oak_01", makeDummyBuildingGlb(), &tiles), "tree GLB registered");
  for (int f = 0; f < 4; f++) lr.update(50.0, 0.0, tiles, true, 1.0);

  // Verify Bug B fix: both tiles have 0 visible procedural `bldg` AND `fdet` indices after sequential + deferred sync.
  CHECK(bldg0->geometry->index->count() == 0, "0_0 procedural bldg masked by first landmark (got %zu)", bldg0->geometry->index->count());
  CHECK(fdet0->geometry->index->count() == 0, "0_0 procedural fdet masked by first landmark (got %zu)", fdet0->geometry->index->count());
  CHECK(bldg1->geometry->index->count() == 0,
        "1_0 procedural bldg masked immediately by second landmark (got %zu)",
        bldg1->geometry->index->count());
  CHECK(fdet1->geometry->index->count() == 0,
        "1_0 procedural fdet masked after deferred interactive frame (got %zu)",
        fdet1->geometry->index->count());

  // Verify Bug C fix: auto-extracted wall blocks, overhead canopy allows passage under, tree emits trunk post,
  // and raised granite curb lifts wheels smoothly without emitting a blocking wall.
  LandmarkRenderer::CollisionPrims prims;
  lr.collectCollisions(prims);
  CHECK(!prims.tallWalls.empty(), "untagged GLB auto-extracted solid wall segments (%zu)", prims.tallWalls.size());
  CHECK(!prims.tallPosts.empty(), "landmark tree emitted trunk collider post (%zu)", prims.tallPosts.size());

  SceneryCollider coll;
  coll.bodyHeight = 1.6;
  coll.add({.key = "landmarks",
            .rings = nullptr,
            .ringCounts = nullptr,
            .ringSkip = nullptr,
            .segments = nullptr,
            .discs = {},
            .tallWalls = prims.tallWalls,
            .tallPosts = prims.tallPosts});
  CHECK(coll.blocked(0.0, 200.0, 5.0, 0.0, 0.0), "auto-extracted brick wall at z=5 blocks vehicle");
  CHECK(!coll.blocked(0.0, 200.0, -5.0, 0.0, 0.0), "overhead canopy fascia at y=2.7..3.3 allows vehicle underneath");
  CHECK(!coll.blocked(0.0, 200.0, 0.0, 0.0, 0.0), "raised granite curb at z=0 is drivable, not a blocking wall");
  CHECK(coll.blocked(20.0, 200.0, 0.0, 0.0, 0.0), "landmark tree trunk at (20, 0) blocks vehicle");

  LandmarkRenderer::GroundHit curbHit;
  CHECK(lr.sampleGround(0.0, 0.0, 200.3, 200.0, curbHit) && std::abs(curbHit.y - 200.14) < 1e-3,
        "raised granite curb auto-extracted as drivable surface at y=200.14 (got %.3f)", curbHit.y);
}

}  // namespace

int main() {
  testSyntheticThreeStoryParkhaus();
  testRealZobParkhausManifest();
  testAutoGlbPhysicsAndMaskGrid();
  if (gFails > 0) {
    std::fprintf(stderr, "FAILED: %d check(s)\n", gFails);
    return 1;
  }
  std::printf("OK: all multi-level drivable Parkhaus checks passed!\n");
  return 0;
}
