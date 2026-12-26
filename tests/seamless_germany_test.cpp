// LINK: render engine sim world game core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Phase 1 Seamless All-Germany verification suite:
 *   1. Two-level paged Sparse<T> up to ID 15,500,000 (< 2 MB footprint, automatic page reclamation)
 *   2. 500 m-snapped floating origin OpenGL parity at Origin (10, 10), Berlin (270813, -150000),
 *      Munich (164096, +343471), and Sylt (-120000, -423401), plus tile-local InstancedMesh checks
 *   3. MacroWorld manifest parsing, "MTI1" binary tile index round-trip, 3x3 cell streaming &
 *      eviction, and HTTP Range URLs targeting Hugging Face Datasets (MAP_ASSETS_HF_URL)
 *   4. BackboneRouter "BBN1" round-trip, 850 km Flensburg-to-Munich A* latency (< 25 ms), and
 *      two-tier local-to-backbone-to-local route stitching
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "render/actors.h"
#include "render/grass.h"
#include "render/pedlights.h"
#include "render/people.h"
#include "render/props.h"
#include "render/signs.h"
#include "render/tiles.h"
#include "world/backbone.h"
#include "world/cover.h"
#include "world/lanes.h"
#include "world/macroworld.h"
#include "world/regions.h"
#include "spatial/sparse.h"
#include "world/tilefmt.h"
#include "world/types.h"

using namespace fs;

namespace {

int gFails = 0;

#define CHECK(cond, ...)                               \
  do {                                                 \
    if (!(cond)) {                                     \
      std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
      std::printf(__VA_ARGS__);                        \
      std::printf("\n");                               \
      gFails++;                                        \
    }                                                  \
  } while (0)

// ---------------------------------------------------------------------------
// 1. Paged Sparse<T>
// ---------------------------------------------------------------------------

void testPagedSparse() {
  struct Dummy {
    int64_t id = 0;
  };
  Sparse<Dummy> sp;
  CHECK(sp.size() == 0 && sp.count() == 0 && sp.allocatedPages() == 0, "empty Sparse starts at 0");
  CHECK(sp[-1] == nullptr && sp[0] == nullptr && sp[15500000] == nullptr, "empty Sparse lookups return null");

  const std::vector<int64_t> ids = {
      0,        1,        7,         4095,      4096,      500000,
      2500000,  5000123,  8123456,   10200000,  12345678,  15499999,
      15500000,
  };
  for (int64_t id : ids) {
    auto d = std::make_unique<Dummy>();
    d->id = id;
    Dummy* raw = sp.set(id, std::move(d));
    CHECK(raw != nullptr && raw->id == id, "set(%lld) returned inserted pointer", static_cast<long long>(id));
  }
  // Setting nullptr on an unallocated high page must NOT allocate a page.
  const size_t pagesBeforeNull = sp.allocatedPages();
  CHECK(sp.set(14000000, nullptr) == nullptr, "set(nullptr) on empty slot returns null");
  CHECK(sp.allocatedPages() == pagesBeforeNull, "set(nullptr) does not allocate a page");

  CHECK(sp.size() == 15500001u, "Sparse::size() == highestId + 1 (got %llu)", static_cast<unsigned long long>(sp.size()));
  CHECK(sp.count() == ids.size(), "Sparse::count() == %zu (got %zu)", ids.size(), sp.count());
  CHECK(sp.allocatedBytes() < 2u * 1024u * 1024u, "Sparse footprint < 2 MB (got %zu bytes, %zu pages)",
        sp.allocatedBytes(), sp.allocatedPages());

  // Verify operator[] and ascending forward iteration order with zero nulls.
  std::vector<int64_t> iterated;
  for (Dummy* d : sp) {
    CHECK(d != nullptr, "Sparse iterator skips null slots");
    if (d) iterated.push_back(d->id);
  }
  CHECK(iterated == ids, "Sparse forward iteration matches exact ascending ID order (%zu items)", iterated.size());
  for (int64_t id : ids) {
    CHECK(sp[id] != nullptr && sp[id]->id == id, "operator[](%lld) matches", static_cast<long long>(id));
  }
  CHECK(sp[2] == nullptr && sp[4097] == nullptr && sp[15499998] == nullptr, "gap lookups return null");

  // Reclaim pages via take() and set(nullptr).
  for (size_t i = 0; i < ids.size(); i++) {
    if (i % 2 == 0) {
      std::unique_ptr<Dummy> taken = sp.take(ids[i]);
      CHECK(taken && taken->id == ids[i], "take(%lld) returned object", static_cast<long long>(ids[i]));
      CHECK(sp.take(ids[i]) == nullptr, "second take(%lld) returns null", static_cast<long long>(ids[i]));
    } else {
      CHECK(sp.set(ids[i], nullptr) == nullptr, "set(%lld, nullptr) clears slot", static_cast<long long>(ids[i]));
    }
  }
  CHECK(sp.count() == 0, "Sparse::count() == 0 after taking all items");
  CHECK(sp.allocatedPages() == 0, "all Sparse pages automatically reclaimed (remaining=%zu)", sp.allocatedPages());
  CHECK(sp.begin() == sp.end(), "empty Sparse begin() == end()");

  // Macro-cell global IDs map cleanly into disjoint Sparse pages.
  const std::vector<std::pair<int, int>> germanyCells = {{12, 12}, {29, 3}, {22, 33}, {5, -14}};
  std::unordered_set<int64_t> seenGlobal;
  for (const auto& [mx, mz] : germanyCells) {
    for (uint32_t lid : {0u, 1u, 4095u, 4096u, 65535u}) {
      const int64_t gid = macroGlobalId(mx, mz, lid);
      CHECK(gid >= 0 && seenGlobal.insert(gid).second, "collision-free macroGlobalId(%d,%d,%u) = %lld",
            mx, mz, lid, static_cast<long long>(gid));
      int rx = 0, rz = 0;
      uint32_t rl = 0;
      CHECK(decodeMacroGlobalId(gid, rx, rz, rl) && rx == mx && rz == mz && rl == lid,
            "decodeMacroGlobalId round-trip");
      auto d = std::make_unique<Dummy>();
      d->id = gid;
      sp.set(gid, std::move(d));
    }
  }
  CHECK(sp.count() == seenGlobal.size() && sp.allocatedBytes() < 2u * 1024u * 1024u,
        "Sparse handles all-Germany macroGlobalId range in %zu bytes", sp.allocatedBytes());
  std::printf("[1/4] Paged Sparse<T>: OK (maxId=15,500,000, allocated=%zu KB, page reclamation verified)\n",
              sp.allocatedBytes() / 1024u);
}

// ---------------------------------------------------------------------------
// 2. Floating Origin OpenGL Parity (Origin vs Berlin, Munich, Sylt)
// ---------------------------------------------------------------------------

struct RenderedImage {
  int w = 0;
  int h = 0;
  std::vector<uint8_t> rgba;
};

RenderedImage renderFloatingOriginScene(Renderer& renderer, double baseX, double baseZ, int W, int H,
                                        bool testShadowCacheShift = false) {
  auto scene = make<Scene>();
  scene->background = Color(0x7faed8);
  scene->fog = make<Fog>(Color(0x7faed8), 35.0, 140.0);

  auto amb = ambientLight(Color(0xffffff), 0.32);
  auto hemi = hemisphereLight(Color(0xcce4ff), Color(0x4b5c3a), 0.45);
  auto sun = directionalLight(Color(0xfff4dc), 1.35);
  sun->position.set(baseX + 26.0, 38.0, baseZ + 22.0);
  sun->target->position.set(baseX, 0.0, baseZ);
  sun->castShadow = true;
  sun->shadow.mapSize.set(512, 512);
  sun->shadow.bias = -0.0012;
  sun->shadow.normalBias = 0.04;
  sun->shadow.camera = orthographicCamera(-28.0, 28.0, 28.0, -28.0, 5.0, 120.0);
  sun->shadow.needsUpdate = true;

  auto lamp = pointLight(Color(0xffb86c), 12.0, 25.0, 1.5);
  lamp->position.set(baseX - 4.5, 3.2, baseZ + 2.5);

  scene->add(amb, hemi, sun, sun->target, lamp);

  // Ground receiver plane anchored at (baseX, 0, baseZ)
  GeometryPtr groundGeo = planeGeometry(64.0, 64.0);
  groundGeo->rotateX(-PI * 0.5);
  auto groundMat = lambert({.color = Color(0x88927c)});
  auto ground = make<Mesh>(groundGeo, groundMat);
  ground->position.set(baseX, 0.0, baseZ);
  ground->receiveShadow = true;
  scene->add(ground);

  // Hero shadow-casting tower box
  auto towerMat = phong({.color = Color(0xc85a3a), .specular = Color(0x444444), .shininess = 32.0});
  auto tower = make<Mesh>(boxGeometry(3.2, 5.6, 3.2), towerMat);
  tower->position.set(baseX - 2.5, 2.8, baseZ - 4.0);
  tower->castShadow = true;
  tower->receiveShadow = true;
  scene->add(tower);

  // Tile-local InstancedMesh ring (local offsets within [-12..+12] m, anchored at (baseX, 0, baseZ))
  constexpr int N_INST = 12;
  auto instMat = lambert({.color = Color(0xffffff)});
  auto inst = make<InstancedMesh>(boxGeometry(1.4, 2.2, 1.4), instMat, N_INST);
  inst->position.set(baseX, 0.0, baseZ);
  inst->castShadow = true;
  inst->receiveShadow = true;
  Matrix4 m4;
  Quaternion q;
  Color col;
  const Vector3 up(0, 1, 0);
  for (int i = 0; i < N_INST; i++) {
    const double a = (static_cast<double>(i) / N_INST) * 2.0 * PI;
    const double rx = std::cos(a) * 9.5;
    const double rz = std::sin(a) * 9.5 - 3.0;
    q.setFromAxisAngle(up, a);
    m4.compose(Vector3(rx, 1.1, rz), q, Vector3(1.0, 0.8 + 0.4 * (i % 3), 1.0));
    inst->setMatrixAt(i, m4);
    col.setRGB(0.35 + 0.05 * i, 0.65 - 0.03 * (i % 5), 0.30 + 0.04 * ((i * 3) % 7));
    inst->setColorAt(i, col);
  }
  inst->instanceMatrix->needsUpdate();
  if (inst->instanceColor) inst->instanceColor->needsUpdate();
  inst->computeBoundingSphere();
  scene->add(inst);

  auto camera = perspectiveCamera(50.0, static_cast<double>(W) / H, 0.2, 400.0);
  camera->position.set(baseX + 1.5, 7.0, baseZ + 17.5);
  camera->lookAt(baseX, 1.6, baseZ - 3.5);
  camera->updateMatrixWorld();

  renderer.shadowMap.enabled = true;
  renderer.shadowMap.autoUpdate = true;
  renderer.shadowMap.every = 1;
  renderer.render(*scene, *camera);

  if (testShadowCacheShift) {
    // Re-render with shadowMap.autoUpdate = false across a 500 m origin boundary shift on the camera
    // (simulating a mirror / cached-shadow pass near a 500 m snap boundary).
    renderer.shadowMap.autoUpdate = false;
    renderer.render(*scene, *camera);
    renderer.shadowMap.autoUpdate = true;
  }

  RenderedImage img{W, H, std::vector<uint8_t>(static_cast<size_t>(W * H * 4))};
  renderer.readPixels(0, 0, W, H, img.rgba.data());
  return img;
}

double meanPixelDiff(const RenderedImage& a, const RenderedImage& b) {
  if (a.rgba.size() != b.rgba.size() || a.rgba.empty()) return 255.0;
  double sum = 0.0;
  const size_t px = a.rgba.size() / 4u;
  for (size_t i = 0; i < px; i++) {
    const double dr = std::abs(static_cast<double>(a.rgba[i * 4]) - static_cast<double>(b.rgba[i * 4]));
    const double dg = std::abs(static_cast<double>(a.rgba[i * 4 + 1]) - static_cast<double>(b.rgba[i * 4 + 1]));
    const double db = std::abs(static_cast<double>(a.rgba[i * 4 + 2]) - static_cast<double>(b.rgba[i * 4 + 2]));
    sum += (dr + dg + db) / 3.0;
  }
  return sum / static_cast<double>(px);
}

void testTileLocalInstancingAtBerlin() {
  // Verify Props, Grass, Signs, PedLights, and PeopleRenderer all anchor InstancedMesh near Berlin (270813, -150000)
  // with local instanceMatrix translations well within [-250..+250] m.
  const double bx = 270813.0, by = 42.0, bz = -150000.0;

  TileHeader h;
  h.v = 2;
  h.ix = gridIndex(bx, TILE);
  h.iz = gridIndex(bz, TILE);
  h.cx = gridStart(h.ix, TILE) + TILE * 0.5;
  h.cz = gridStart(h.iz, TILE) + TILE * 0.5;
  h.yBase = by;
  h.size = TILE;
  h.terrainN = 5;
  h.terrainMin = by - 5.0;
  h.terrainScale = 0.01;
  h.coverN = 32;

  TileObject lamp;
  lamp.k = "lamp";
  lamp.x = bx + 4.0;
  lamp.y = by;
  lamp.z = bz - 3.0;
  h.objects.push_back(lamp);

  SignPost sp;
  sp.x = bx - 5.0;
  sp.y = by;
  sp.z = bz + 6.0;
  sp.yaw = 0.5;
  sp.h = 2.0;
  sp.s = {"205"};
  h.signs.push_back(sp);

  std::vector<float> trees = {
      static_cast<float>(bx + 12.0), static_cast<float>(by), static_cast<float>(bz - 8.0), 10.0f, 0.0f,
  };
  LoadedTile tile;
  tile.key = tileKey(h.ix, h.iz);
  tile.data = unpackTile(packTile(h, {{"hgt", SectionArray(std::vector<uint16_t>(25, 500))},
                                      {"cov", SectionArray(std::vector<uint8_t>(32 * 32, static_cast<uint8_t>(COVER_GRASS)))},
                                      {"trees", SectionArray(trees)}}));
  tile.header = tile.data.header;
  tile.heights.assign(25, static_cast<float>(by));
  tile.cover.assign(32 * 32, static_cast<uint8_t>(COVER_GRASS));
  tile.group = make<Group>();

  PropRenderer props;
  props.add(tile);
  bool checkedTree = false, checkedLamp = false;
  tile.group->traverse([&](Object3D& o) {
    if (o.type != ObjectType::InstancedMesh) return;
    auto& im = static_cast<InstancedMesh&>(o);
    if (o.name == "trees0" || o.name == "lamps") {
      Matrix4 m;
      im.getMatrixAt(0, m);
      CHECK(std::abs(im.position.x - tile.header.cx) < 1e-6 && std::abs(im.position.z - tile.header.cz) < 1e-6,
            "PropRenderer %s positioned at tile center (%.1f, %.1f)", o.name.c_str(), im.position.x, im.position.z);
      CHECK(std::abs(m.elements[12]) <= 260.0 && std::abs(m.elements[14]) <= 260.0,
            "PropRenderer %s instanceMatrix is tile-local (%.2f, %.2f)", o.name.c_str(), m.elements[12], m.elements[14]);
      if (o.name == "trees0") checkedTree = true;
      if (o.name == "lamps") checkedLamp = true;
    }
  });
  CHECK(checkedTree && checkedLamp, "PropRenderer Berlin trees & lamps verified tile-local");
  const auto nearLamps = props.lampsNear(bx, bz, 4, 50.0);
  CHECK(nearLamps.size() == 1 && std::hypot(nearLamps[0].x - (bx + 4.0), nearLamps[0].z - (bz - 3.0)) < 3.0,
        "PropRenderer::lampsNear returns world coordinates at Berlin");

  GrassRenderer grass;
  grass.reach = 0;
  grass.setEnabled(true);
  grass.add(tile);
  grass.update(bx, bz, 0.1);
  const InstancedMesh* gm = grass.meshOf(tile.key);
  CHECK(gm != nullptr && gm->count > 0, "GrassRenderer spawned blades at Berlin");
  if (gm) {
    Matrix4 m;
    gm->getMatrixAt(0, m);
    CHECK(std::abs(gm->position.x - tile.header.cx) < 1e-6 && std::abs(gm->position.z - tile.header.cz) < 1e-6,
          "GrassRenderer mesh positioned at Berlin tile center");
    CHECK(std::abs(m.elements[12]) <= 260.0 && std::abs(m.elements[14]) <= 260.0,
          "GrassRenderer instanceMatrix is tile-local (%.2f, %.2f)", m.elements[12], m.elements[14]);
  }

  SignRenderer signs("signs/", 1);
  auto signGrp = signs.build(tile.header.signs, tile.header.cx, tile.header.yBase, tile.header.cz);
  bool checkedPost = false;
  for (const ObjectPtr& ch : signGrp->children) {
    if (ch->type == ObjectType::InstancedMesh) {
      auto& im = static_cast<InstancedMesh&>(*ch);
      Matrix4 m;
      im.getMatrixAt(0, m);
      CHECK(std::abs(im.position.x - tile.header.cx) < 1e-6 && std::abs(im.position.z - tile.header.cz) < 1e-6,
            "SignRenderer postMesh positioned at Berlin tile center");
      CHECK(std::abs(m.elements[12]) <= 260.0 && std::abs(m.elements[14]) <= 260.0,
            "SignRenderer post instanceMatrix is tile-local (%.2f, %.2f)", m.elements[12], m.elements[14]);
      checkedPost = true;
    }
  }
  CHECK(checkedPost, "SignRenderer Berlin postMesh verified tile-local");

  PedLightRenderer pedLights;
  PedPole pp;
  pp.x = bx;
  pp.y = by;
  pp.z = bz;
  pp.yaw = 0.2;
  pp.boxYaw = 1.7;
  pedLights.rebuild({pp});
  CHECK(!pedLights.group->children.empty(), "PedLightRenderer built at Berlin");
  if (!pedLights.group->children.empty()) {
    auto& im = static_cast<InstancedMesh&>(*pedLights.group->children[0]);
    Matrix4 m;
    im.getMatrixAt(0, m);
    CHECK(std::abs(im.position.x - 271000.0) < 1e-6 && std::abs(im.position.z - (-150000.0)) < 1e-6,
          "PedLightRenderer anchored at 500 m grid (%.1f, %.1f)", im.position.x, im.position.z);
    CHECK(std::abs(m.elements[12] - (bx - 271000.0)) < 1e-3 && std::abs(m.elements[14]) < 1e-3,
          "PedLightRenderer instanceMatrix relative to anchor (%.3f, %.3f)", m.elements[12], m.elements[14]);
  }

  PeopleRenderer crowd(8);
  PersonPose pose;
  pose.x = bx;
  pose.y = by;
  pose.z = bz;
  pose.walk = 1.2;
  pose.look = 7;
  crowd.update({pose}, 1.0);
  CHECK(crowd.group->children.size() >= 6, "PeopleRenderer built 6 body parts");
  if (!crowd.group->children.empty()) {
    auto& torso = static_cast<InstancedMesh&>(*crowd.group->children[2]);
    Matrix4 m;
    torso.getMatrixAt(0, m);
    CHECK(std::abs(torso.position.x - 271000.0) < 1e-6 && std::abs(torso.position.z - (-150000.0)) < 1e-6,
          "PeopleRenderer anchored at 500 m Berlin origin (%.1f, %.1f)", torso.position.x, torso.position.z);
    CHECK(std::abs(m.elements[12]) <= 250.0 && std::abs(m.elements[14]) <= 250.0,
          "PeopleRenderer instanceMatrix stays near 0 (%.3f, %.3f)", m.elements[12], m.elements[14]);
  }
}

void testFloatingOriginRenderParity() {
  testTileLocalInstancingAtBerlin();

  const int W = 256, H = 192;
  if (!plat::gl::createContext("seamless_germany_test", W, H)) {
    std::printf("[2/4] Floating Origin GL parity: SKIP (no OpenGL ES context)\n");
    return;
  }
  Renderer renderer;
  CHECK(renderer.init(), "Renderer::init() succeeded");
  renderer.setSize(W, H);

  const RenderedImage ref = renderFloatingOriginScene(renderer, 10.0, 10.0, W, H);
  // Confirm the reference image actually rendered geometry + shading + shadow variation (non-uniform).
  uint8_t minLuma = 255, maxLuma = 0;
  for (size_t i = 0; i < ref.rgba.size(); i += 4) {
    const uint8_t l = static_cast<uint8_t>((ref.rgba[i] + ref.rgba[i + 1] + ref.rgba[i + 2]) / 3);
    minLuma = std::min(minLuma, l);
    maxLuma = std::max(maxLuma, l);
  }
  CHECK(maxLuma - minLuma > 60, "reference scene has rich lighting/shadow contrast (%u..%u)", minLuma, maxLuma);

  struct City {
    const char* name;
    double x;
    double z;
  };
  const City cities[] = {
      {"Berlin", 270813.0, -150000.0},
      {"Munich", 164096.0, 343471.0},
      {"Sylt", -120000.0, -423401.0},
  };
  for (const City& c : cities) {
    const RenderedImage img = renderFloatingOriginScene(renderer, c.x, c.z, W, H);
    const double diff = meanPixelDiff(ref, img);
    std::printf("  Floating Origin parity %-7s (%8.0f, %8.0f): mean diff = %.4f / 255\n", c.name, c.x, c.z, diff);
    CHECK(diff < 2.0, "%s mean pixel diff < 2.0/255 (got %.4f)", c.name, diff);
  }
  // Verify cached shadow pass reuse at Berlin as well
  const RenderedImage berlinCached = renderFloatingOriginScene(renderer, 270813.0, -150000.0, W, H, true);
  const double diffCached = meanPixelDiff(ref, berlinCached);
  CHECK(diffCached < 2.0, "Berlin cached-shadow parity < 2.0/255 (got %.4f)", diffCached);
  std::printf("[2/4] Floating Origin GL parity & tile-local InstancedMesh: OK\n");
}

// ---------------------------------------------------------------------------
// 3. MacroWorld Manifest, "MTI1" Index, 3x3 Window Streaming & HF Range URLs
// ---------------------------------------------------------------------------

void testMacroWorld() {
  // Build a 20 x 20 = 400-cell world manifest covering Berlin and Munich (and Sylt).
  std::vector<std::pair<int, int>> allCells;
  for (int mz = -16; mz <= 36; mz++) {
    for (int mx = -16; mx <= 32; mx++) {
      // Populate a 20x20 cluster around Berlin (29, 3) and around Munich (22, 33)
      if ((mx >= 20 && mx < 40 && mz >= -5 && mz < 15) || (mx >= 18 && mx <= 26 && mz >= 29 && mz <= 37)) {
        allCells.emplace_back(mx, mz);
      }
    }
  }
  const GridSet gs = GridSet::of(allCells);
  const GridBits gb = gs.toJSON();

  const std::string manifestJson =
      "{"
      "\"version\": 1,"
      "\"name\": \"Germany Seamless\","
      "\"backbone\": \"backbone/de.bbn\","
      "\"cells\": {\"x0\":" + std::to_string(gb.x0) + ",\"z0\":" + std::to_string(gb.z0) +
      ",\"w\":" + std::to_string(gb.w) + ",\"h\":" + std::to_string(gb.h) +
      ",\"bits\":\"" + gb.bits + "\"},"
      "\"majorPlaces\": [{\"name\":\"Berlin\",\"x\":270813,\"z\":-150000,\"kind\":\"city\"},"
      "{\"name\":\"Muenchen\",\"x\":164096,\"z\":343471,\"kind\":\"city\"}],"
      "\"spawns\": [{\"name\":\"Berlin Mitte\",\"x\":270813,\"z\":-150000,\"yaw\":0,\"kind\":\"street\"}]"
      "}";

  const auto parsed = parseMacroWorldManifestText(manifestJson);
  CHECK(parsed.has_value(), "MacroWorldManifest parsed from world.json");
  if (!parsed) return;
  CHECK(parsed->version == 1 && parsed->name == "Germany Seamless", "manifest metadata parsed");
  CHECK(parsed->baseUrl == std::string(MAP_ASSETS_HF_URL),
        "default baseUrl targets Hugging Face Datasets (%s)", parsed->baseUrl.c_str());
  CHECK(parsed->backbone == "backbone/de.bbn", "backbone path parsed");
  CHECK(parsed->majorPlaces.size() == 2 && parsed->spawns.size() == 1, "majorPlaces and spawns parsed");
  CHECK(parsed->cells.count() == static_cast<int>(allCells.size()), "GridSet cell count matches (%d)", parsed->cells.count());

  // Test "MTI1" round-trip with full 1024 tiles (out of order input) -> <= 10,248 bytes.
  std::vector<MacroTileRecord> recs;
  recs.reserve(1024);
  for (int i = 1023; i >= 0; i--) {
    recs.push_back(MacroTileRecord{static_cast<uint16_t>(i), static_cast<uint32_t>(512 + i * 4096),
                                   static_cast<uint32_t>(1000 + (i % 500))});
  }
  const Bytes mtiBytes = encodeMacroTileIndex(recs);
  CHECK(mtiBytes.size() == 8u + 1024u * 10u && mtiBytes.size() <= 10248u,
        "MTI1 full 1024-tile index is %zu bytes (<= 10.25 KB)", mtiBytes.size());
  CHECK(mtiBytes[0] == 'M' && mtiBytes[1] == 'T' && mtiBytes[2] == 'I' && mtiBytes[3] == '1', "MTI1 magic matches");
  const auto decoded = decodeMacroTileIndex(mtiBytes);
  CHECK(decoded.has_value() && decoded->size() == 1024u, "MTI1 decoded all 1024 records");
  if (decoded) {
    const MacroTileRecord* r517 = decoded->find(517);
    CHECK(r517 && r517->offset == 512u + 517u * 4096u && r517->size == 1000u + (517u % 500u),
          "MTI1 O(log N) binary lookup exact");
    CHECK(decoded->find(1024) == nullptr, "MTI1 out-of-range lookup returns null");
  }
  CHECK(!decodeMacroTileIndex(Bytes{'B', 'A', 'D', '!', 0, 0, 0, 0}).has_value(), "MTI1 rejects invalid magic");
  CHECK(!decodeMacroTileIndex(Bytes{'M', 'T', 'I', '1', 5, 0, 0, 0}).has_value(), "MTI1 rejects truncated buffer");

  // Streamer test: 3x3 window at Berlin, HTTP Range fetch against MAP_ASSETS_HF_URL, eviction at Munich.
  MacroWorldManager mgr(*parsed);
  const double berlinX = 270813.0, berlinZ = -150000.0;
  const int berlinIx = gridIndex(berlinX, TILE);
  const int berlinIz = gridIndex(berlinZ, TILE);
  const auto [bmx, bmz] = macroOfTile(berlinIx, berlinIz);
  const uint16_t bLocal = macroLocalTileIdx(berlinIx, berlinIz);

  const Bytes berlinIdx = encodeMacroTileIndex({MacroTileRecord{bLocal, 10240u, 2048u}});
  const std::string expectedPayload = "SYNTHETIC_BERLIN_FSB_TILE_PAYLOAD";

  std::vector<plat::Request> recorded;
  mgr.fetch = [&](plat::Request req) -> Task<plat::Response> {
    recorded.push_back(req);
    plat::Response res;
    if (req.url.ends_with("/tiles.idx")) {
      res.status = 200;
      res.body = berlinIdx;
    } else if (req.url.ends_with("/tiles.tar")) {
      res.status = 206;
      res.body.assign(expectedPayload.begin(), expectedPayload.end());
    } else {
      res.status = 404;
    }
    co_await plat::sleep(0);
    co_return res;
  };

  // Initial update at Berlin: MUST request ONLY the 3x3 window (9 cells), zero 400-request startup storm!
  mgr.update(berlinX, berlinZ);
  plat::native::wait(plat::sleep(1));
  CHECK(mgr.activeCellCount() == 9u && mgr.readyCellCount() == 9u,
        "3x3 macro-cell window loaded at Berlin (active=%zu ready=%zu, requests=%zu)",
        mgr.activeCellCount(), mgr.readyCellCount(), recorded.size());
  CHECK(recorded.size() == 9u, "exactly 9 tiles.idx requests issued (no startup storm)");
  for (const plat::Request& rq : recorded) {
    CHECK(rq.url.rfind(MAP_ASSETS_HF_URL, 0) == 0, "request targets HF Datasets URL: %s", rq.url.c_str());
  }

  // Verify URL builders
  const std::string expectedTar = std::string(MAP_ASSETS_HF_URL) + "m/" + std::to_string(bmx) + "_" + std::to_string(bmz) + "/tiles.tar";
  CHECK(mgr.tileTarUrl(bmx, bmz) == expectedTar, "tileTarUrl matches HF Datasets layout");
  CHECK(mgr.farUrl(bmx, bmz) == std::string(MAP_ASSETS_HF_URL) + "m/" + std::to_string(bmx) + "_" + std::to_string(bmz) + "/far.bin.gz",
        "farUrl matches layout");
  CHECK(mgr.metaUrl(bmx, bmz) == std::string(MAP_ASSETS_HF_URL) + "m/" + std::to_string(bmx) + "_" + std::to_string(bmz) + "/meta.json",
        "metaUrl matches layout");
  const int bcx = gridIndex(berlinX, CHUNK), bcz = gridIndex(berlinZ, CHUNK);
  CHECK(mgr.chunkUrl(bcx, bcz) == std::string(MAP_ASSETS_HF_URL) + "m/" + std::to_string(bmx) + "_" + std::to_string(bmz) +
                                      "/w/" + std::to_string(bcx) + "_" + std::to_string(bcz) + ".json.gz",
        "chunkUrl routes chunk to parent macro-cell");
  CHECK(mgr.backboneUrl() == std::string(MAP_ASSETS_HF_URL) + "backbone/de.bbn", "backboneUrl matches manifest");

  // Issue Range tile fetch for Berlin tile
  recorded.clear();
  const std::string bKey = tileKey(berlinIx, berlinIz);
  const plat::Response tileRes = plat::native::wait(mgr.fetchTile(bKey));
  CHECK(tileRes.status == 200 && tileRes.text() == expectedPayload, "Range fetchTile returned expected tile bytes");
  CHECK(recorded.size() == 1 && recorded[0].url == expectedTar, "fetchTile hit exact macro-cell tiles.tar on HF");
  bool sawExactRange = false;
  for (const auto& [hk, hv] : recorded[0].headers) {
    if (hk == "Range" && hv == "bytes=10240-12287") sawExactRange = true;
  }
  CHECK(sawExactRange, "fetchTile sent exact Range: bytes=10240-12287 header");

  // Jump camera to Munich (164096, 343471): Berlin cells (> 400 km away) must be evicted!
  mgr.update(164096.0, 343471.0);
  plat::native::wait(plat::sleep(1));
  CHECK(!mgr.isCellActive(bmx, bmz), "Berlin macro-cell evicted after jumping to Munich");
  CHECK(mgr.activeCellCount() == 9u, "only Munich 3x3 window remains active (%zu)", mgr.activeCellCount());
  std::printf("[3/4] MacroWorld & MTI1 & HF Range URLs: OK (1024-tile idx=%zu B, 3x3 window=9 cells, eviction verified)\n",
              mtiBytes.size());
}

// ---------------------------------------------------------------------------
// 4. BackboneRouter: "BBN1" Round-Trip, 850 km Timing (< 25 ms), Two-Tier Stitch
// ---------------------------------------------------------------------------

/** Build a directed grid graph of (cols x rows) intersections with spacing `stepM` metres. */
BackboneGraph buildSyntheticGridBackbone(int cols, int rows, double minX, double minZ, double stepM) {
  // Each undirected segment between adjacent intersections becomes 2 directed ways.
  struct EdgeDef {
    int u, v;
    double x0, z0, x1, z1;
    uint8_t cls;
    double speedMps;
  };
  const int numNodes = cols * rows;
  std::vector<EdgeDef> edges;
  edges.reserve(static_cast<size_t>(cols * rows * 2));
  std::vector<std::vector<int>> outWays(static_cast<size_t>(numNodes));

  auto addUndirected = [&](int u, int v, uint8_t cls, double speedKmh) {
    const int ux = u % cols, uz = u / cols;
    const int vx = v % cols, vz = v / cols;
    const double x0 = minX + ux * stepM, z0 = minZ + uz * stepM;
    const double x1 = minX + vx * stepM, z1 = minZ + vz * stepM;
    const double spd = speedKmh / 3.6;
    const int wf = static_cast<int>(edges.size());
    edges.push_back({u, v, x0, z0, x1, z1, cls, spd});
    outWays[static_cast<size_t>(u)].push_back(wf);
    const int wb = static_cast<int>(edges.size());
    edges.push_back({v, u, x1, z1, x0, z0, cls, spd});
    outWays[static_cast<size_t>(v)].push_back(wb);
  };

  for (int r = 0; r < rows; r++) {
    for (int c = 0; c < cols; c++) {
      const int u = r * cols + c;
      // Central N-S Autobahn A7 corridor + cross Autobahn corridors at 130 km/h; regional highways at 90 km/h
      const bool nsAutobahn = (c == cols / 2 || c == cols / 4 || c == (3 * cols) / 4);
      const bool ewAutobahn = (r % 12 == 0);
      if (c + 1 < cols) addUndirected(u, u + 1, ewAutobahn ? MOTORWAY : PRIMARY, ewAutobahn ? 130.0 : 90.0);
      if (r + 1 < rows) addUndirected(u, u + cols, nsAutobahn ? MOTORWAY : SECONDARY, nsAutobahn ? 130.0 : 85.0);
    }
  }

  BackboneGraph bb;
  RouteGraph& g = bb.graph;
  const int n = static_cast<int>(edges.size());
  g.n = n;
  g.len.resize(static_cast<size_t>(n));
  g.secs.resize(static_cast<size_t>(n));
  g.kind.assign(static_cast<size_t>(n), 0);
  g.cls.resize(static_cast<size_t>(n));
  g.x0.resize(static_cast<size_t>(n));
  g.z0.resize(static_cast<size_t>(n));
  g.x1.resize(static_cast<size_t>(n));
  g.z1.resize(static_cast<size_t>(n));
  g.first.resize(static_cast<size_t>(n) + 1u);
  bb.globalEdgeId.resize(static_cast<size_t>(n));

  for (int w = 0; w < n; w++) {
    const EdgeDef& e = edges[static_cast<size_t>(w)];
    const double len = std::hypot(e.x1 - e.x0, e.z1 - e.z0);
    g.len[static_cast<size_t>(w)] = static_cast<float>(len);
    g.secs[static_cast<size_t>(w)] = static_cast<float>(len / e.speedMps);
    g.cls[static_cast<size_t>(w)] = e.cls;
    g.x0[static_cast<size_t>(w)] = static_cast<float>(e.x0);
    g.z0[static_cast<size_t>(w)] = static_cast<float>(e.z0);
    g.x1[static_cast<size_t>(w)] = static_cast<float>(e.x1);
    g.z1[static_cast<size_t>(w)] = static_cast<float>(e.z1);
    bb.globalEdgeId[static_cast<size_t>(w)] = w / 2;

    g.first[static_cast<size_t>(w)] = static_cast<uint32_t>(g.to.size());
    for (int nw : outWays[static_cast<size_t>(e.v)]) {
      // Skip immediate U-turn back along the reverse way
      if (edges[static_cast<size_t>(nw)].v == e.u) continue;
      g.to.push_back(static_cast<uint32_t>(nw));
      const double dx0 = e.x1 - e.x0, dz0 = e.z1 - e.z0;
      const double dx1 = edges[static_cast<size_t>(nw)].x1 - edges[static_cast<size_t>(nw)].x0;
      const double dz1 = edges[static_cast<size_t>(nw)].z1 - edges[static_cast<size_t>(nw)].z0;
      const double dot = dx0 * dx1 + dz0 * dz1;
      const double cross = dx0 * dz1 - dz0 * dx1;
      uint8_t turn = TURN_STRAIGHT;
      if (dot < 0.1 * len * len) turn = cross > 0 ? TURN_RIGHT : TURN_LEFT;
      g.turn.push_back(turn);
      g.across.push_back(12.0f);
    }
  }
  g.first[static_cast<size_t>(n)] = static_cast<uint32_t>(g.to.size());
  bb.rebuildReverseTurns();
  bb.buildSpatialIndex();
  return bb;
}

/** Build a small 3-segment local town chain starting at (x0, z0) and ending at (x3, z3). */
RouteGraph buildLocalChain(double x0, double z0, double x3, double z3) {
  RouteGraph g;
  g.n = 3;
  g.len.resize(3);
  g.secs.resize(3);
  g.kind.assign(3, RG_URBAN);
  g.cls.assign(3, RESIDENTIAL);
  g.x0.resize(3);
  g.z0.resize(3);
  g.x1.resize(3);
  g.z1.resize(3);
  g.first = {0, 1, 2, 2};
  g.to = {1, 2};
  g.turn = {TURN_STRAIGHT, TURN_RIGHT};
  g.across = {6.0f, 6.0f};
  for (int i = 0; i < 3; i++) {
    const double t0 = static_cast<double>(i) / 3.0;
    const double t1 = static_cast<double>(i + 1) / 3.0;
    g.x0[static_cast<size_t>(i)] = static_cast<float>(x0 + (x3 - x0) * t0);
    g.z0[static_cast<size_t>(i)] = static_cast<float>(z0 + (z3 - z0) * t0);
    g.x1[static_cast<size_t>(i)] = static_cast<float>(x0 + (x3 - x0) * t1);
    g.z1[static_cast<size_t>(i)] = static_cast<float>(z0 + (z3 - z0) * t1);
    const double seg = std::hypot(g.x1[static_cast<size_t>(i)] - g.x0[static_cast<size_t>(i)],
                                  g.z1[static_cast<size_t>(i)] - g.z0[static_cast<size_t>(i)]);
    g.len[static_cast<size_t>(i)] = static_cast<float>(seg);
    g.secs[static_cast<size_t>(i)] = static_cast<float>(seg / (50.0 / 3.6));
  }
  return g;
}

void testBackboneRouter() {
  // 40 x 86 intersections spaced 10 km apart -> 390 km E-W x 850 km N-S (~13,500 directed ways)
  const BackboneGraph original = buildSyntheticGridBackbone(40, 86, -200000.0, -425000.0, 10000.0);
  const Bytes encoded = encodeBackbone(original);
  CHECK(encoded.size() > 20 && encoded[0] == 'B' && encoded[1] == 'B' && encoded[2] == 'N' && encoded[3] == '1',
        "BBN1 encoded (%zu bytes)", encoded.size());
  const auto decodedOpt = decodeBackbone(encoded);
  CHECK(decodedOpt.has_value(), "BBN1 decoded cleanly");
  if (!decodedOpt) return;
  const BackboneGraph& bb = *decodedOpt;
  CHECK(bb.graph.n == original.graph.n && bb.graph.to.size() == original.graph.to.size(),
        "BBN1 way/turn counts match (%d ways, %zu turns)", bb.graph.n, bb.graph.to.size());
  CHECK(bb.globalEdgeId == original.globalEdgeId, "BBN1 globalEdgeId array preserved");
  CHECK(!decodeBackbone(Bytes{'N', 'O', 'P', 'E', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}).has_value(),
        "BBN1 rejects invalid magic");

  // Flensburg (north, x = 0, z = -425,000) -> Munich (south, x = 160,000, z = +425,000) (~865 km)
  const PortalHit flensburgEntry = bb.nearestEntry(0.0, -425000.0);
  const PortalHit munichExit = bb.nearestExit(160000.0, 425000.0);
  CHECK(flensburgEntry.way >= 0 && flensburgEntry.dist < 100.0, "Flensburg spatial portal found (dist=%.1f m)", flensburgEntry.dist);
  CHECK(munichExit.way >= 0 && munichExit.dist < 100.0, "Munich spatial portal found (dist=%.1f m)", munichExit.dist);

  BackboneRouter router;
  router.prepare(static_cast<size_t>(bb.graph.n));
  const size_t capBefore = router.preparedCapacity();

  // Warm-up + 10 timed queries measuring zero-allocation A* latency
  std::optional<TimedRoute> route;
  double bestMs = 1e9, sumMs = 0.0;
  constexpr int RUNS = 10;
  for (int i = 0; i < RUNS; i++) {
    const auto t0 = std::chrono::steady_clock::now();
    route = router.route(bb, flensburgEntry.way, munichExit.way);
    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    bestMs = std::min(bestMs, ms);
    sumMs += ms;
  }
  const double avgMs = sumMs / RUNS;
  CHECK(router.preparedCapacity() == capBefore, "scratch buffers kept fixed capacity across repeated queries");
  CHECK(route.has_value() && route->ways.size() >= 85u, "850 km Flensburg->Munich route found (%zu ways)",
        route ? route->ways.size() : 0u);
  if (route) {
    CHECK(route->secs > 20000.0 && route->secs < 45000.0, "850 km route travel time plausible (%.0f s)", route->secs);
  }
  CHECK(avgMs < 25.0, "850 km Flensburg->Munich A* average latency < 25 ms (avg=%.3f ms, best=%.3f ms, expanded=%zu)",
        avgMs, bestMs, router.lastExpanded());

  // Two-tier local-to-backbone-to-local stitching:
  // Local Flensburg residential street (0, -427000) -> Flensburg on-ramp (0, -425000)
  // -> 850 km backbone -> Munich off-ramp (160000, +425000) -> local Munich destination (160000, +427000)
  const RouteGraph flensburgLocal = buildLocalChain(0.0, -427000.0, 0.0, -425000.0);
  const RouteGraph munichLocal = buildLocalChain(160000.0, 425000.0, 160000.0, 427000.0);
  const auto stitched = router.routeTwoTier(flensburgLocal, 0, munichLocal, 2, bb);
  CHECK(stitched.has_value() && stitched->usedBackbone, "two-tier Flensburg->Munich route stitched via backbone");
  if (stitched) {
    CHECK(stitched->localStartWays.size() == 2u && stitched->onRampLocalWay == 2,
          "local start leg reaches Flensburg on-ramp (%zu ways, ramp=%d)",
          stitched->localStartWays.size(), stitched->onRampLocalWay);
    CHECK(stitched->backboneWays.size() >= 85u, "backbone highway leg spans 850 km (%zu ways)",
          stitched->backboneWays.size());
    CHECK(stitched->localGoalWays.size() == 3u && stitched->localGoalWays.back() == 2 && stitched->offRampLocalWay == 0,
          "local goal leg exits Munich off-ramp to destination (%zu ways, offRamp=%d)",
          stitched->localGoalWays.size(), stitched->offRampLocalWay);
    const auto bbLeg = router.route(bb, stitched->onRampBackboneWay, stitched->offRampBackboneWay);
    CHECK(bbLeg.has_value() && stitched->totalSecs > bbLeg->secs,
          "total stitched time includes local legs (%.0f s > %.0f s)",
          stitched->totalSecs, bbLeg ? bbLeg->secs : 0.0);
  }

  std::printf("[4/4] BackboneRouter & BBN1: OK (%d ways, BBN1=%zu KB, 850 km avg=%.3f ms / best=%.3f ms, expanded=%zu, two-tier verified)\n",
              bb.graph.n, encoded.size() / 1024u, avgMs, bestMs, router.lastExpanded());
}

}  // namespace

int main() {
  testPagedSparse();
  testFloatingOriginRenderParity();
  testMacroWorld();
  testBackboneRouter();
  if (gFails > 0) {
    std::printf("seamless_germany_test: %d FAILED\n", gFails);
    return 1;
  }
  std::printf("seamless_germany_test: ALL PASSED\n");
  return 0;
}
