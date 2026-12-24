// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.x: the Poly Haven world's trees at the graphics presets (the bug "most trees are still the old graphics even
 * on 'No mercy'"):
 *
 *  - the presets: which Poly Haven tier and radius each graphics preset gives, and whether its map trees are drawn
 *    with the Poly Haven models (Ultra / No mercy: in full; High: lighter; Medium and below: the stock trees);
 *  - the bundle: every stock tree kind (broadleaf, conifer, shrub, fruit) has a Poly Haven model, baked for the
 *    game and shipped in web/game_assets/ (both levels, within the size limit, credited to Poly Haven, CC0) – no
 *    network needed;
 *  - no stock tree when the model is here: the trees of a made-up tile of all four kinds, the Poly Haven world's
 *    fetch run without any network – every tree drawn with a Poly Haven model, none with the stock tree.
 */
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "editor/tools/phworld.h"
#include "engine/engine.h"
#include "engine/gltf.h"
#include "game/settings.h"
#include "patch/assets.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/props.h"
#include "render/tiles.h"
#include "world/tilefmt.h"

using namespace fs;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

void presets() {
  struct Want {
    const char* quality;
    PolyHavenTier tier;
    bool trees;
    double radius;  // with the default slider (90 m)
  };
  const Want wants[] = {
      {"primitive", PolyHavenTier::None, false, 30}, {"verylow", PolyHavenTier::None, false, 30}, {"low", PolyHavenTier::None, false, 30},
      {"medium", PolyHavenTier::Selective, false, 55}, {"high", PolyHavenTier::Simplified, true, 65}, {"ultra", PolyHavenTier::Full, true, 90},
      {"nomercy", PolyHavenTier::Full, true, 90},
  };
  for (const Want& w : wants) {
    Settings s;
    s.quality = w.quality;
    const PolyHavenTier tier = effectivePolyHavenTier(s);
    CHECK(tier == w.tier, "%s: tier %d, not %d", w.quality, static_cast<int>(tier), static_cast<int>(w.tier));
    CHECK(ed::phWorldTreesFor(tier) == w.trees, "%s: Poly Haven trees %s", w.quality, w.trees ? "expected" : "not expected");
    CHECK(std::abs(effectivePolyHavenRadius(s) - w.radius) < 1e-9, "%s: radius %.0f, not %.0f", w.quality, effectivePolyHavenRadius(s), w.radius);
  }
  // the top presets take the whole slider; the lower ones stay lighter whatever it says
  Settings s;
  s.polyhavenRadius = 250;
  s.quality = "nomercy";
  CHECK(effectivePolyHavenRadius(s) == 250, "No mercy: the slider's 250 m (%.0f)", effectivePolyHavenRadius(s));
  s.quality = "high";
  CHECK(effectivePolyHavenRadius(s) == 65, "High: at most 65 m (%.0f)", effectivePolyHavenRadius(s));
  // switched off by hand on a top preset: none; low presets never, even when asked for
  s.quality = "nomercy";
  s.polyhavenWorld = false;
  s.polyhavenWorldSet = true;
  CHECK(effectivePolyHavenTier(s) == PolyHavenTier::None, "No mercy with the Poly Haven world switched off");
  s.quality = "low";
  s.polyhavenWorld = true;
  CHECK(effectivePolyHavenTier(s) == PolyHavenTier::None, "Low never loads Poly Haven");
  // custom: the switch, in full with the detailed vehicles
  s.quality = "custom";
  s.graphics.vehicleDetail = true;
  CHECK(effectivePolyHavenTier(s) == PolyHavenTier::Full && ed::phWorldTreesFor(effectivePolyHavenTier(s)), "custom with the Poly Haven world on");
}

std::string glbJson(const Bytes& b) {
  if (b.size() < 20) return "";
  const uint32_t len = static_cast<uint32_t>(b[12]) | (static_cast<uint32_t>(b[13]) << 8) | (static_cast<uint32_t>(b[14]) << 16) | (static_cast<uint32_t>(b[15]) << 24);
  return 20 + len <= b.size() ? std::string(reinterpret_cast<const char*>(b.data()) + 20, len) : "";
}

void bundled() {
  std::array<bool, 4> covered{};
  for (const ed::PhWorldTree& tr : ed::phWorldTrees()) {
    if (tr.kind >= 0 && tr.kind < 4) covered[static_cast<size_t>(tr.kind)] = true;
    if (tr.alsoKind >= 0 && tr.alsoKind < 4) covered[static_cast<size_t>(tr.alsoKind)] = true;
    CHECK(tr.gameAsset && *tr.gameAsset, "%s: a bundled bake", tr.slug);
    if (!tr.gameAsset) continue;
    for (const char* lod : {"_lod0.glb", "_lod1.glb"}) {
      const std::string path = std::string("web/game_assets/") + tr.gameAsset + lod;
      std::ifstream in(path, std::ios::binary);
      const Bytes b((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      CHECK(!b.empty() && gltf::isGlb(b), "%s is there and a GLB", path.c_str());
      CHECK(b.size() <= static_cast<size_t>(3.45 * 1024 * 1024), "%s within 3.45 MiB (%zu bytes)", path.c_str(), b.size());
      const std::string js = glbJson(b);
      CHECK(js.find("Poly Haven, CC0") != std::string::npos && js.find(std::string("polyhaven.com/a/") + tr.slug) != std::string::npos, "%s credits Poly Haven's %s (CC0)", path.c_str(), tr.slug);
      CHECK(js.find("KHR_draco") == std::string::npos && js.find("image/webp") == std::string::npos, "%s: plain glTF (no Draco, no WebP)", path.c_str());
    }
  }
  for (int k = 0; k < 4; k++) CHECK(covered[static_cast<size_t>(k)], "stock tree kind %d has a Poly Haven model", k);
}

/** a tile of 40 trees of all four kinds round (cx, cz) */
std::unique_ptr<LoadedTile> treeTile(double cx, double cz) {
  TileHeader header;
  header.v = 2;
  header.ix = 3;
  header.iz = -2;
  header.cx = cx;
  header.cz = cz;
  header.yBase = 200;
  header.size = 500;
  header.terrainN = 2;
  header.terrainMin = 200;
  header.terrainScale = 0.04;
  header.coverN = 1;
  std::vector<float> trees(40 * 5);
  for (int i = 0; i < 40; i++) {
    const size_t o = static_cast<size_t>(i) * 5;
    trees[o] = static_cast<float>(cx + (i % 8) * 12 - 42);
    trees[o + 1] = 201;
    trees[o + 2] = static_cast<float>(cz + (i / 8) * 14 - 28);
    trees[o + 3] = static_cast<float>(4 + (i % 9) * 2);
    trees[o + 4] = static_cast<float>(i % 4);
  }
  auto tile = std::make_unique<LoadedTile>();
  tile->key = tileKey(header.ix, header.iz);
  tile->data = unpackTile(packTile(header, {{"hgt", SectionArray(std::vector<uint16_t>(4))}, {"cov", SectionArray(std::vector<uint8_t>(1))}, {"trees", SectionArray(trees)}}));
  tile->header = tile->data.header;
  tile->group = make<Group>();
  return tile;
}

/** the stock tree instances the tile's own meshes draw ("trees0" … "trees3", shown) */
size_t stockShown(const Object3D& o) {
  if (!o.visible) return 0;
  size_t n = 0;
  if (o.type == ObjectType::InstancedMesh && o.name.size() == 6 && o.name.compare(0, 5, "trees") == 0) n += static_cast<size_t>(std::max(0, static_cast<const InstancedMesh&>(o).count));
  for (const ObjectPtr& c : o.children) n += stockShown(*c);
  return n;
}

void noStockTrees() {
  const double cx = 1000, cz = -500;
  PropRenderer props;
  std::unique_ptr<LoadedTile> tile = treeTile(cx, cz);
  props.add(*tile);
  props.update(cx, cz);
  CHECK(stockShown(*tile->group) == 40, "without a model: the 40 stock trees (%zu)", stockShown(*tile->group));
  // the Poly Haven world's fetch with no network at all: the trees come from the bundle
  plat::native::wait(ed::phWorldFetch(false, false, nullptr, true));
  const std::array<std::string, 4> assets = ed::phWorldTreeAssets();
  for (int k = 0; k < 4; k++) {
    CHECK(!assets[static_cast<size_t>(k)].empty(), "kind %d: a Poly Haven model without any network", k);
    if (const patch::AssetMeta* m = patch::Assets::get().meta(assets[static_cast<size_t>(k)]))
      CHECK(m->licence.spdx == "CC0-1.0" && m->licence.source.find("polyhaven.com") != std::string::npos, "kind %d: credited to Poly Haven, CC0 (%s)", k, m->licence.source.c_str());
  }
  props.setLookTrees(assets, 90);
  for (int i = 0; i < 40; i++) {
    plat::native::pump();
    props.update(cx, cz);
  }
  const TreeModelRenderer::Stats s = props.treeModels.stats();
  std::printf("trees %zu: full %zu, mid %zu, far %zu, stand-ins %zu, models %zu; tile stock shown %zu\n", s.trees, s.full, s.mid, s.far, s.stock, s.models, stockShown(*tile->group));
  CHECK(s.trees == 40 && props.lookTreesActive() == 40, "every tree routed to its Poly Haven model (%zu, %zu)", s.trees, props.lookTreesActive());
  CHECK(s.models >= 3, "the three Poly Haven models made (%zu)", s.models);
  CHECK(s.stock == 0, "no stand-in stock tree (%zu)", s.stock);
  CHECK(stockShown(*tile->group) == 0, "the tile's stock trees hidden (%zu)", stockShown(*tile->group));
  CHECK(s.full + s.mid + s.far == 40, "all 40 drawn with a model (%zu + %zu + %zu)", s.full, s.mid, s.far);
  // the models gone (the preset lowered): the stock trees again
  props.setLookTrees({}, 30);
  props.update(cx, cz);
  CHECK(stockShown(*tile->group) == 40 && props.treeModels.stats().trees == 0, "Poly Haven trees off: the stock trees again (%zu)", stockShown(*tile->group));

  // 3.1.3: Transparent trees toggle, drift-free global height scaling, and raycast tree picking!
  props.setTreeTransparency(true);
  CHECK(props.treeTransparency(), "3.1.3 tree transparency enabled");
  auto findTransparentStock = [](const auto& self, const Object3D& o) -> bool {
    if (o.type == ObjectType::InstancedMesh && o.name.size() == 6 && o.name.compare(0, 5, "trees") == 0) {
      const auto& im = static_cast<const InstancedMesh&>(o);
      if (im.material && im.material->transparent && im.material->opacity < 0.6 && !im.material->depthWrite) return true;
    }
    for (const ObjectPtr& c : o.children)
      if (c && self(self, *c)) return true;
    return false;
  };
  const bool sawTransparentStock = findTransparentStock(findTransparentStock, *tile->group);
  CHECK(sawTransparentStock, "3.1.3 stock tree material becomes semi-transparent when enabled");
  props.setTreeTransparency(false);
  CHECK(!props.treeTransparency(), "3.1.3 tree transparency disabled again");

  // Scale all trees up & down and back to 1.0 (verify zero cumulative drift and raycast hit tracks scaled height)
  props.setTreeHeightScale(1.8);
  CHECK(std::abs(props.treeHeightScale() - 1.8) < 1e-6, "3.1.3 treeHeightScale set to 1.8");
  // Closest tree along -Z from (cx-42, cz-12) in treeTile(cx, cz) is i=8 at (cx-42, y=201, cz-14) with base h=20 -> scaled h=36
  const auto hitScaled = props.pickTreeAlong(cx - 42.0, 204.5, cz - 12.0, 0.0, 0.0, -1.0, 80.0);
  CHECK(hitScaled.has_value() && std::abs(hitScaled->h - 36.0) < 0.2,
        "3.1.3 pickTreeAlong hits scaled tree at (cx-42, cz-14) with scaled height %.2f", hitScaled ? hitScaled->h : -1.0);
  const auto missSky = props.pickTreeAlong(cx, 220.0, cz, 0.0, 1.0, 0.0, 120.0);
  CHECK(!missSky.has_value(), "3.1.3 pickTreeAlong misses empty sky");
  props.setTreeHeightScale(1.0);
  const auto hitReset = props.pickTreeAlong(cx - 42.0, 203.0, cz - 12.0, 0.0, 0.0, -1.0, 80.0);
  CHECK(hitReset.has_value() && std::abs(hitReset->h - 20.0) < 0.2,
        "3.1.3 resetting treeHeightScale to 1.0 restores exact original tree height without drift (%.2f)",
        hitReset ? hitReset->h : -1.0);
}

}  // namespace

int main() {
  if (!std::filesystem::exists("web/game_assets")) {
    std::printf("run from the repository (web/game_assets)\n");
    return 1;
  }
  presets();
  bundled();
  noStockTrees();
  std::printf("phworld_trees_test: %s\n", failures ? "FAILED" : "ok");
  return failures ? 1 : 0;
}
