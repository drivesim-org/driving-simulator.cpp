// SPDX-License-Identifier: AGPL-3.0-only
// LINK: render engine world sim game core platform geo
/**
 * Landmark sign masks (`signMask` / `signMasks` in landmarks.json / LandmarkRenderer):
 *  - Parsing of single `signMask` and array `signMasks` with optional `codes`.
 *  - Whole-post suppression when `codes` is omitted or empty.
 *  - Selective base-code stripping (before ':') from both front (`s`) and back (`b`)
 *    plate lists, dropping the post when no plates remain.
 *  - Posts outside the box are untouched.
 *  - Chaining with a pre-existing `SignRenderer::editPost` (LevelCrossings::editPost)
 *    preserves both filters without clobbering either, and rebuilds loaded tile sign
 *    groups when landmark masks become active or are cleared.
 */
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/geom.h"
#include "engine/engine.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/landmarks.h"
#include "render/signs.h"
#include "render/tiles.h"
#include "sim/levelcrossing.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "tests/sim_roads.h"
#include "spatial/grid.h"
#include "world/lanes.h"
#include "world/levelxing.h"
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

SignPost makePost(double x, double z, std::vector<std::string> s,
                  std::optional<std::vector<std::string>> b = std::nullopt) {
  SignPost p;
  p.x = x;
  p.y = 100.0;
  p.z = z;
  p.yaw = 0.5;
  p.s = std::move(s);
  p.h = 2.0;
  p.big = 0;
  p.b = std::move(b);
  return p;
}

Bytes readFixtureGlb() {
  Bytes out;
  std::FILE* f = std::fopen("tests/fixtures/assets/crate.glb", "rb");
  if (!f) return out;
  int c;
  while ((c = std::fgetc(f)) != EOF) out.push_back(static_cast<uint8_t>(c));
  std::fclose(f);
  return out;
}

/** Insert a minimal loaded tile covering [0..500] x [0..500] at flat height 100 m directly into TileManager. */
LoadedTile* insertTile(TileManager& tiles, int ix, int iz, const std::vector<SignPost>& signs) {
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
  h.signs = signs;
  auto tile = std::make_unique<LoadedTile>();
  tile->key = tileKey(ix, iz);
  tile->header = h;
  tile->group = make<Group>();
  tile->heights.assign(4, 100.0f);
  LoadedTile* ptr = tile.get();
  tiles.tiles[tile->key] = std::move(tile);
  return ptr;
}

const InstancedMesh* postsOf(const std::shared_ptr<Group>& group) {
  for (const ObjectPtr& o : group->children)
    if (o && o->type == ObjectType::InstancedMesh) return static_cast<const InstancedMesh*>(o.get());
  return nullptr;
}

int postCount(const std::shared_ptr<Group>& group) {
  const InstancedMesh* m = postsOf(group);
  return m ? m->count : 0;
}

int plateVertexCount(const std::shared_ptr<Group>& group) {
  for (const ObjectPtr& o : group->children) {
    if (!o || o->type != ObjectType::Mesh) continue;
    const Mesh* m = static_cast<const Mesh*>(o.get());
    if (m->geometry && m->geometry->position()) return static_cast<int>(m->geometry->position()->count());
  }
  return 0;
}

std::vector<std::pair<double, double>> postPositions(const std::shared_ptr<Group>& group, const LoadedTile& tile) {
  std::vector<std::pair<double, double>> out;
  const InstancedMesh* m = postsOf(group);
  if (!m) return out;
  Matrix4 mat;
  for (int i = 0; i < m->count; i++) {
    m->getMatrixAt(i, mat);
    out.emplace_back(mat.elements[12] + tile.header.cx, mat.elements[14] + tile.header.cz);
  }
  std::sort(out.begin(), out.end());
  return out;
}

void testParseAndFilter() {
  std::printf("1. signMask/signMasks parsing & LandmarkRenderer::filterSignPost\n");
  const Bytes glb = readFixtureGlb();
  CHECK(!glb.empty(), "crate.glb fixture loaded");

  TileGrid grid;
  grid.x0 = -GRID_OFFSET;
  grid.z0 = -GRID_OFFSET;
  grid.size = TILE;
  grid.has = [](int, int) { return false; };
  TileManager tiles(grid, "http://test/map/");
  const int ix = gridIndex(250.0, TILE), iz = gridIndex(250.0, TILE);
  insertTile(tiles, ix, iz, {});

  const std::string manifest = R"JSON({
    "version": 1,
    "buildings": [
      {
        "id": "mask_test",
        "glb": "crate.glb",
        "x": 250.0,
        "z": 250.0,
        "radius": 240.0,
        "signMasks": [
          { "minX": 200.0, "maxX": 230.0, "minZ": 200.0, "maxZ": 230.0, "codes": ["267"] },
          { "minX": 270.0, "maxX": 300.0, "minZ": 270.0, "maxZ": 300.0 }
        ]
      },
      {
        "id": "single_mask",
        "glb": "crate.glb",
        "x": 700.0,
        "z": 250.0,
        "radius": 100.0,
        "signMask": { "minX": 680.0, "maxX": 720.0, "minZ": 220.0, "maxZ": 280.0, "codes": ["151"] }
      }
    ]
  })JSON";

  LandmarkRenderer lr;
  CHECK(lr.setManifestJson(manifest, ""), "manifest parsed");
  CHECK(lr.buildings().size() == 2, "two buildings parsed (got %zu)", lr.buildings().size());
  if (lr.buildings().size() == 2) {
    const LandmarkBuildingDef& a = lr.buildings()[0];
    CHECK(a.signMasks.size() == 2, "first building has two signMasks");
    CHECK(a.signMasks[0].codes == std::vector<std::string>{"267"}, "first mask codes=[267]");
    CHECK(a.signMasks[1].codes.empty(), "second mask has empty codes (whole-post suppression)");
    const LandmarkBuildingDef& b = lr.buildings()[1];
    CHECK(b.signMask.has_value() && b.signMasks.size() == 1, "single signMask parsed");
    CHECK(b.signMask && b.signMask->codes == std::vector<std::string>{"151"}, "single signMask codes=[151]");
  }

  // Before the landmark is placed, no sign boxes are active: posts pass through untouched.
  const SignPost pre = makePost(215.0, 215.0, {"267"});
  const auto preOut = lr.filterSignPost(pre);
  CHECK(preOut.has_value() && preOut->s == std::vector<std::string>{"267"}, "no active masks: post untouched");

  CHECK(lr.registerBuildingGlb("mask_test", glb, &tiles), "registered mask_test glb");
  lr.update(250.0, 250.0, tiles, true, 1.0);
  CHECK(lr.isBuildingReady("mask_test"), "mask_test placed and active");

  // Whole-post suppression inside selective box when only 267 remains.
  {
    const auto r = lr.filterSignPost(makePost(215.0, 215.0, {"267"}));
    CHECK(!r.has_value(), "267-only post in selective box is fully suppressed");
  }
  // Selective strip from front s; back b also stripped and reset if empty.
  {
    const auto r = lr.filterSignPost(makePost(215.0, 215.0, {"267", "222"}, std::vector<std::string>{"267"}));
    CHECK(r.has_value() && r->s == std::vector<std::string>{"222"} && !r->b.has_value(),
          "mixed post keeps 222 and drops empty back list");
  }
  // Base code before ':' is compared.
  {
    const auto r = lr.filterSignPost(makePost(215.0, 215.0, {"267:Zusatz", "205"}));
    CHECK(r.has_value() && r->s == std::vector<std::string>{"205"}, "colon-qualified 267:... stripped by base code");
  }
  // Unrelated codes in selective box untouched.
  {
    const auto r = lr.filterSignPost(makePost(215.0, 215.0, {"222", "205"}));
    CHECK(r.has_value() && r->s == (std::vector<std::string>{"222", "205"}), "unrelated codes untouched in selective box");
  }
  // Base code with hyphen suffix is distinct from 267.
  {
    const auto r = lr.filterSignPost(makePost(215.0, 215.0, {"267-50"}));
    CHECK(r.has_value() && r->s == std::vector<std::string>{"267-50"}, "267-50 does not match code 267");
  }
  // Back-only plate list.
  {
    const auto r = lr.filterSignPost(makePost(215.0, 215.0, {"222"}, std::vector<std::string>{"267"}));
    CHECK(r.has_value() && r->s == std::vector<std::string>{"222"} && !r->b.has_value(), "back-only 267 stripped");
    const auto r2 = lr.filterSignPost(makePost(215.0, 215.0, {"222"}, std::vector<std::string>{"267", "205"}));
    CHECK(r2.has_value() && r2->b && *r2->b == std::vector<std::string>{"205"}, "back list keeps other codes");
  }
  // Empty/omitted codes: suppress every post inside the box.
  {
    const auto r = lr.filterSignPost(makePost(285.0, 285.0, {"222", "267"}, std::vector<std::string>{"222"}));
    CHECK(!r.has_value(), "whole-post mask suppresses any post inside box");
  }
  // Outside boxes: untouched even if it carries 267.
  {
    const auto r = lr.filterSignPost(makePost(450.0, 450.0, {"267", "222"}));
    CHECK(r.has_value() && r->s == (std::vector<std::string>{"267", "222"}), "post outside all boxes untouched");
  }
  // Second building's single signMask does not apply unless that building is active.
  {
    const auto r = lr.filterSignPost(makePost(700.0, 250.0, {"151"}));
    CHECK(r.has_value() && r->s == std::vector<std::string>{"151"}, "inactive distant landmark mask does not apply");
  }
}

struct CrossingNet {
  WorldJson json;
  std::unique_ptr<World> world;
  std::unique_ptr<LaneGraph> lanes;
};

CrossingNet makeCrossingNet() {
  // Four roads round a 600 x 150 m block, road 0 along z = 250 from x = 0 to 600;
  // railway crossing road 0 at s = 300 -> world point (300, 250).
  const std::vector<std::pair<double, double>> pts = {{0, 250}, {600, 250}, {600, 400}, {0, 400}};
  std::vector<NodeJson> nodes;
  for (const auto& [x, z] : pts) {
    NodeJson n;
    n.x = x;
    n.y = 100;
    n.z = z;
    n.t = CTRL_NONE;
    nodes.push_back(n);
  }
  std::vector<EdgeJson> edges;
  for (int i = 0; i < 4; i++) {
    EdgeJson e;
    e.a = i;
    e.b = (i + 1) % 4;
    e.c = i == 0 ? TERTIARY : RESIDENTIAL;
    e.n = "Road " + std::to_string(i);
    e.p = roads::straightPoints(nodes[static_cast<size_t>(e.a)], nodes[static_cast<size_t>(e.b)]);
    e.lf = 1;
    e.lb = 1;
    e.lw = 2.75;
    e.w = 5.5;
    e.mf = 50;
    e.mb = 50;
    e.f = EF_URBAN;
    e.ca = 0;
    e.cb = 0;
    edges.push_back(e);
  }
  roads::linkArms(nodes, edges, [](size_t) { return ROLE_NONE; }, false);
  CrossingNet net;
  net.json.version = 1;
  net.json.meta.name = "Crossing mask test";
  net.json.meta.minX = -3000;
  net.json.meta.maxX = 3000;
  net.json.meta.minZ = -3000;
  net.json.meta.maxZ = 3000;
  net.json.meta.tileSize = 500;
  net.json.nodes = nodes;
  net.json.edges = edges;
  CrossingJson x;
  x.e = 0;
  x.s = 300;
  x.k = XING_RAIL;
  x.w = 6;
  net.json.crossings = {x};
  computeAllCuts(net.json);
  net.world = std::make_unique<World>(net.json);
  net.lanes = std::make_unique<LaneGraph>(*net.world);
  return net;
}

void testChainWithLevelCrossingAndRebuild() {
  std::printf("2. Chaining with LevelCrossings::editPost, rebuildTile, unmask restore\n");
  const Bytes glb = readFixtureGlb();
  CHECK(!glb.empty(), "crate.glb fixture loaded");

  CrossingNet net = makeCrossingNet();
  World& world = *net.world;
  SignalSystem signals(world.signals);
  Traffic traffic(world, *net.lanes, signals);
  traffic.targetCount = 0;
  traffic.spawnRadius = 5000;
  LevelCrossings lx(world, traffic);
  traffic.levelCrossings = &lx;
  lx.refresh();
  CHECK(lx.list.size() == 1, "one crossing installation created (got %zu)", lx.list.size());
  if (!lx.list.empty()) {
    CHECK(!passive(*lx.list[0]), "crossing is active (barriers/lights), not passive");
  }

  TileGrid grid;
  grid.x0 = -GRID_OFFSET;
  grid.z0 = -GRID_OFFSET;
  grid.size = TILE;
  grid.has = [](int, int) { return false; };
  TileManager tiles(grid, "http://test/map/");
  const int ix = gridIndex(250.0, TILE), iz = gridIndex(250.0, TILE);

  // Posts (all > 1.6 m apart so consolidateSignPosts does not merge them):
  //  pA (303.5, 251.0) s={201-50, 1000-10}: crossing strips 201-50; mask box2 strips 1000-10 -> removed
  //  pB (297.5, 250.5) s={201-50, 205}:     crossing strips 201-50; mask does not touch 205 -> stays {205}
  //  pC (301.0, 248.0) s={201-50}:          crossing removes whole post
  //  pD (100, 250.0) s={267, 222}:          box1 strips 267 -> stays {222}
  //  pE (100, 320.0) s={267}:               outside box1 -> stays {267}
  //  pF (100, 255.0) s={267}:               box1 strips 267 -> removed
  //  pG (450, 450.0) s={222}:               untouched
  std::vector<SignPost> posts = {
      makePost(303.5, 251.0, {"201-50", "1000-10"}),
      makePost(297.5, 250.5, {"201-50", "205"}),
      makePost(301.0, 248.0, {"201-50"}),
      makePost(100.0, 250.0, {"267", "222"}),
      makePost(100.0, 320.0, {"267"}),
      makePost(100.0, 255.0, {"267"}),
      makePost(450.0, 450.0, {"222"}),
  };
  LoadedTile* tile = insertTile(tiles, ix, iz, posts);

  const std::string manifest = R"JSON({
    "version": 1,
    "buildings": [
      {
        "id": "tha_cross",
        "glb": "crate.glb",
        "x": 100.0,
        "z": 250.0,
        "radius": 300.0,
        "signMasks": [
          { "minX": 50.0, "maxX": 200.0, "minZ": 200.0, "maxZ": 300.0, "codes": ["267"] },
          { "minX": 250.0, "maxX": 350.0, "minZ": 220.0, "maxZ": 280.0, "codes": ["1000-10"] }
        ]
      }
    ]
  })JSON";

  SignRenderer signs("signs/", 1);
  signs.editPost = [&lx](const SignPost& p) { return lx.editPost(p); };

  // Before landmark masks attach: only LevelCrossings edits the tile.
  signs.add(*tile);
  CHECK(tile->group->children.size() == 1, "initial sign group added");
  const std::shared_ptr<Group> before = std::static_pointer_cast<Group>(tile->group->children[0]);
  CHECK(postCount(before) == 6, "before landmark masks: 6 posts survive LevelCrossings (got %d)", postCount(before));

  LandmarkRenderer lr;
  CHECK(lr.setManifestJson(manifest, ""), "chain manifest parsed");
  lr.attachSignRenderer(signs);
  CHECK(lr.registerBuildingGlb("tha_cross", glb, &tiles), "registered tha_cross glb");
  lr.update(100.0, 250.0, tiles, true, 1.0);
  CHECK(lr.isBuildingReady("tha_cross"), "tha_cross placed and active");

  // Tile must be rebuilt automatically once the landmark sign masks become active.
  CHECK(tile->group->children.size() == 1, "rebuilt sign group still present");
  const std::shared_ptr<Group> after = std::static_pointer_cast<Group>(tile->group->children[0]);
  CHECK(after != before, "tile sign group was rebuilt in place");
  CHECK(postCount(after) == 4, "after landmark masks + LevelCrossings: 4 posts survive (got %d)", postCount(after));
  {
    const auto pos = postPositions(after, *tile);
    const std::vector<std::pair<double, double>> want = {{100.0, 250.0}, {100.0, 320.0}, {297.5, 250.5}, {450.0, 450.0}};
    CHECK(pos.size() == want.size(), "surviving post positions count matches");
    for (size_t i = 0; i < std::min(pos.size(), want.size()); i++) {
      CHECK(std::abs(pos[i].first - want[i].first) < 0.05 && std::abs(pos[i].second - want[i].second) < 0.05,
            "surviving post %zu at (%.2f, %.2f), expected (%.2f, %.2f)", i, pos[i].first, pos[i].second, want[i].first, want[i].second);
    }
  }
  // Verify plate/posts match expected surviving posts built directly (pB={205}, pD={222}, pE={267}, pG={222}).
  {
    std::vector<SignPost> expected = {
        makePost(297.5, 250.5, {"205"}),
        makePost(100.0, 250.0, {"222"}),
        makePost(100.0, 320.0, {"267"}),
        makePost(450.0, 450.0, {"222"}),
    };
    const std::shared_ptr<Group> ref = signs.build(expected, tile->header.cx, tile->header.yBase, tile->header.cz);
    CHECK(postCount(after) == postCount(ref), "post count matches direct build (%d vs %d)", postCount(after), postCount(ref));
    CHECK(plateVertexCount(after) == plateVertexCount(ref), "plate vertex count matches direct build (%d vs %d)",
          plateVertexCount(after), plateVertexCount(ref));
    CHECK(postCount(after) == 4, "four posts survive both filters (got %d)", postCount(after));
    signs.release(*ref);
  }

  // Chain again: calling attachSignRenderer twice must not double-wrap and break the previous editPost.
  lr.attachSignRenderer(signs);
  lr.update(100.0, 250.0, tiles, true, 1.0);
  {
    const SignPost probe = makePost(297.5, 250.5, {"201-50", "205"});
    const auto r = signs.editPost ? signs.editPost(probe) : std::optional<SignPost>(probe);
    CHECK(r.has_value() && r->s == std::vector<std::string>{"205"}, "chain survives repeated attachSignRenderer");
  }

  // Deactivate landmarks (low preset): sign boxes clear, tile rebuilds with only LevelCrossings active (6 posts).
  lr.update(100.0, 250.0, tiles, false, 1.0);
  CHECK(tile->group->children.size() == 1, "tile sign group present after deactivation rebuild");
  const std::shared_ptr<Group> restored = std::static_pointer_cast<Group>(tile->group->children[0]);
  CHECK(postCount(restored) == 6, "after landmark deactivation: 6 posts restored (got %d)", postCount(restored));
  {
    const auto r = signs.editPost ? signs.editPost(makePost(100.0, 250.0, {"267", "222"})) : std::optional<SignPost>();
    CHECK(r.has_value() && r->s == (std::vector<std::string>{"267", "222"}), "mask cleared after deactivation, crossing still active");
  }
}

}  // namespace

int main() {
  testParseAndFilter();
  testChainWithLevelCrossingAndRebuild();
  if (gFails) {
    std::printf("sign_masks_test: %d failure(s)\n", gFails);
    return 1;
  }
  std::puts("sign_masks_test: ok");
  return 0;
}
