// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.13 (lane trees) on the real map, in the game: a stock tree replaced with a Poly Haven model and all trees like
 * it – saved in the patch, after a restart, baked – and what many of them cost to draw.
 *
 * Poly Haven is answered from the recorded fixtures (tests/polyhaven_trees.h: the Sorrel Shrub, 3 319 triangles –
 * no network).  Run 0: the game at its first start place; the frame time with the stock trees; the editor opened at
 * the car; the nearest tree of the map's commonest kind tapped – its sheet's "Replace with a model…", the picker's
 * category "Plants", the shrub's card: fetched, kept, the tree replaced (one step: its place kept; drawn by the trees'
 * renderer; a car hits its trunk, not its crown's box); "All trees like this…" in the view (the count first, one
 * step); "Done" – the patch baked (editor/bake.h, what fs_bake does): the trees made models in the part's tiles, the
 * model in the part, and the proof that the map with the part is the map with the patch.  A second patch: every tree
 * of that kind in the loaded tiles (200 and more); the frame time in the drive again with them – printed as `BENCH`
 * lines with the levels (in full, lighter, pictures).  Run 1: the game started again with nothing in memory: both
 * patches from the device, the models where they were, drawn, the trunk in the way.
 *
 * Without the map (the original's public/map) or OpenGL ES the test is skipped.
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "editor/bake.h"
#include "editor/editor.h"
#include "editor/pick.h"
#include "editor/tools/treemodel.h"
#include "engine/renderer.h"
#include "game/game.h"
#include "patch/arearules.h"
#include "patch/assets.h"
#include "patch/format.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "polyhaven_trees.h"
#include "render/props.h"
#include "render/tiles.h"
#include "physics/collision.h"
#include "ui/editor/shell.h"
#include "spatial/grid.h"
#include "world/mapfiles.h"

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

constexpr int W = 800, H = 450;

double ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

bool press(const dom::El& where, const char* attr, const std::string& value) {
  for (const dom::El& b : where.querySelectorAll(".ed-btn"))
    if (b.dataset(attr) == value && !b.disabled()) {
      b.click();
      return true;
    }
  return false;
}

std::string buttonText(const dom::El& where, const char* attr, const std::string& value) {
  for (const dom::El& b : where.querySelectorAll(".ed-btn"))
    if (b.dataset(attr) == value) return b.textContent();
  return "";
}

/** the models standing for trees in the loaded tiles, and those of them at a place */
size_t modelTrees(Game& g, double x = 1e18, double z = 1e18, std::string* asset = nullptr) {
  size_t n = 0;
  for (const auto& [key, tile] : g.app.tiles->tiles)
    for (const TileObject& o : tile->header.objects) {
      if (!patch::isTreeModel(o)) continue;
      if (x < 1e17 && (std::abs(o.x - x) > 0.05 || std::abs(o.z - z) > 0.05)) continue;
      if (asset) *asset = o.a.value_or("");
      n++;
    }
  return n;
}

struct Found {
  std::string tile;
  size_t i = 0;
  double x = 0, z = 0;
  int kind = 0;
  bool ok = false;
};

/** the map's commonest kind of tree in the loaded tiles, and its tree nearest to a place (not one of `not`) */
Found nearestTree(Game& g, double x, double z, int kind, const std::vector<std::pair<double, double>>& notAt = {}) {
  Found f;
  double best = 150;
  for (const auto& [key, tile] : g.app.tiles->tiles) {
    const SectionArray* t = tile->data.get("trees");
    if (!t) continue;
    for (size_t i = 0; i * 5 + 4 < t->f32.size(); i++) {
      const float* v = &t->f32[i * 5];
      if (static_cast<int>(v[4]) != kind || i >= tile->data.treeIds.size() || tile->data.treeIds[i] < 0) continue;
      bool skip = false;
      for (const auto& [nx, nz] : notAt) skip = skip || std::hypot(v[0] - nx, v[2] - nz) < 1;
      const double d = std::hypot(v[0] - x, v[2] - z);
      if (skip || d >= best) continue;
      best = d;
      f = {key, i, v[0], v[2], kind, true};
    }
  }
  return f;
}

int commonestKind(Game& g) {
  size_t n[4] = {0, 0, 0, 0};
  for (const auto& [key, tile] : g.app.tiles->tiles)
    if (const SectionArray* t = tile->data.get("trees"))
      for (size_t i = 0; i * 5 + 4 < t->f32.size(); i++) {
        const int k = static_cast<int>(t->f32[i * 5 + 4]);
        if (k >= 0 && k < 4) n[k]++;
      }
  int best = 0;
  for (int k = 1; k < 4; k++)
    if (n[k] > n[best]) best = k;
  std::printf("trees of the loaded tiles by kind: %zu broadleaf, %zu conifer, %zu shrub, %zu fruit\n", n[0], n[1], n[2], n[3]);
  return best;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json")) {
    std::printf("SKIP: no map at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(W, H, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_trees_realmap_test", W, H)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }
  plat::localStorage().removeItem(ed::SESSION_KEY);
  plat::localStorage().removeItem(patch::STORE_LIST_KEY);
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::localStorage().removeItem("fahrsim2.editor.trees.recent");
  // 3.0.0: high enables auto Poly Haven trees by default; opt out so this test verifies
  // manual single-tree replacement (expecting exactly 1 model) and manual view replacement.
  plat::localStorage().setItem("fahrsim-baunatal.settings.v2", R"({"polyhavenWorld":false})");
  plat::native::savedFiles.clear();
  phtrees::network();

  double tx = 0, tz = 0;
  std::string shrub;
  size_t ruleModels = 0;
  double stockMs = 0;
  for (int run = 0; run < 2 && !failures; run++) {
    if (run == 1) patch::Assets::get().clear();
    const dom::El canvas = dom::el("canvas");
    const dom::El ui = dom::el("div");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, W, H});
    dom::native::setRect(ui, {0, 0, W, H});
    Game game(canvas, ui);
    plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&quality=high")));
    game.looping = false;
    double now = plat::nowMs();
    const auto picture = [&]() {
      plat::native::pump();
      now += 1000.0 / 60;
      game.frame(now);
    };
    for (int i = 0; i < 20000 && game.state != "drive"; i++) picture();
    CHECK(game.state == "drive", "state %s after placing", game.state.c_str());
    if (game.state != "drive") return 1;
    for (int i = 0; i < 900 && !game.app.tiles->settled(); i++) picture();
    for (int i = 0; i < 60; i++) picture();
    game.vehicle->getModelPosition(game.mpos.data());
    const double carX = game.mpos[0], carY = game.mpos[1], carZ = game.mpos[2];
    // the frame time in the drive, from behind the car (the picture finished each time)
    const auto bench = [&](const char* what) {
      game.cameraMode = "chase";
      for (int i = 0; i < 20; i++) picture();
      std::vector<double> t;
      for (int i = 0; i < 40; i++) {
        const double a = ms();
        picture();
        uint8_t px[4];
        game.app.renderer.readPixels(0, 0, 1, 1, px);
        t.push_back(ms() - a);
      }
      std::sort(t.begin(), t.end());
      const TreeModelRenderer::Stats s = game.props->treeModels.stats();
      const Renderer::Info& i = game.app.renderer.info;
      std::printf("BENCH trees=%s frame_ms=%.1f p90=%.1f calls=%d tris=%d models=%zu full=%zu lighter=%zu pictures=%zu stock_standins=%zu model_tris=%.0f\n", what, t[t.size() / 2], t[t.size() * 9 / 10], i.frameCalls(),
                  i.frameTriangles(), s.trees, s.full, s.mid, s.far, s.stock, s.triangles);
      return t[t.size() / 2];
    };

    if (run == 0) {
      stockMs = bench("stock");
      game.enterEditor(carX, carY, carZ);
      CHECK(game.state == "edit" && game.editor, "the editor is open");
      if (game.state != "edit") return 1;
      for (int i = 0; i < 3000 && !game.app.tiles->settled(); i++) picture();
      for (int i = 0; i < 60; i++) picture();
      ed::Editor& ed = *game.editor;
      const int kind = commonestKind(game);
      const Found f = nearestTree(game, carX, carZ, kind);
      CHECK(f.ok, "a tree of the map near the car");
      if (!f.ok) return 1;
      tx = f.x;
      tz = f.z;
      LoadedTile& tile = *game.app.tiles->tiles.at(f.tile);
      ed.select(ed::treeThing(tile, f.i, game.app.patches.get()));
      game.editorShell->refresh();
      // --- its sheet: "Replace with a model…" first ---
      CHECK(press(game.editorShell->inspector, "act", "tm-replace") && game.editorShell->openedPanel() == "trees", "the sheet's Replace with a model… opens the picker");
      game.editorShell->refresh();
      CHECK(press(game.editorShell->panel, "cat", "plants"), "the plants");
      for (int i = 0; i < 300 && buttonText(game.editorShell->panel, "slug", phtrees::SHRUB).empty(); i++) {
        picture();
        game.editorShell->refresh();
      }
      const std::string card = buttonText(game.editorShell->panel, "slug", phtrees::SHRUB);
      CHECK(card.find("3319 triangles") != std::string::npos, "the shrub's card with its triangles (%s)", card.c_str());
      const size_t steps = ed.session.cursor;
      CHECK(press(game.editorShell->panel, "slug", phtrees::SHRUB), "the shrub tapped");
      for (int i = 0; i < 600 && modelTrees(game, tx, tz) == 0; i++) picture();
      for (int i = 0; i < 30; i++) picture();
      CHECK(modelTrees(game, tx, tz, &shrub) == 1 && ed.session.cursor == steps + 1, "the tree replaced where it stood – one step (%zu steps)", ed.session.cursor - steps);
      const TreeModelRenderer::Stats s0 = game.props->treeModels.stats();
      CHECK(s0.models == 1 && s0.full + s0.mid + s0.far == 1, "drawn by the trees' renderer (%zu models; %zu full, %zu lighter, %zu as a picture)", s0.models, s0.full, s0.mid, s0.far);
      const double gy = game.app.tiles->heightAt(tx, tz);
      CHECK(game.collider->circleBlocked(tx, gy, tz, 0.3), "its trunk is in the way");
      std::printf("2.5 m from the trunk, under the crown: %s\n", game.collider->circleBlocked(tx + 2.5, gy, tz + 2.5, 0.3) ? "blocked (something else stands there)" : "free");
      // --- all trees like this, in the view ---
      game.editorShell->refresh();
      CHECK(press(game.editorShell->inspector, "act", "tm-all"), "All trees like this…");
      game.editorShell->refresh();
      CHECK(press(game.editorShell->panel, "where", "view"), "in the view");
      game.editorShell->refresh();
      const std::string go = buttonText(game.editorShell->panel, "act", "tm-go");
      std::printf("in view: %s\n", go.c_str());
      const size_t s1 = ed.session.cursor;
      const size_t before = modelTrees(game);
      CHECK(go.find("Replace") != std::string::npos && press(game.editorShell->panel, "act", "tm-go"), "the count first, then replaced (%s)", go.c_str());
      for (int i = 0; i < 120; i++) picture();
      const size_t inView = modelTrees(game) - before;
      CHECK(ed.session.cursor == s1 + 1 && inView >= 1, "%zu trees in the view – one step", inView);
      {
        // (sized to the stock trees' heights – the shrub is 6 cm high: as far as a thing's size goes, 50 times ± 15 %)
        size_t small = 0, all = 0;
        for (const auto& [key, t] : game.app.tiles->tiles)
          for (const TileObject& o : t->header.objects)
            if (patch::isTreeModel(o) && o.x != tx) {
              all++;
              small += o.s.value_or(1) < 30 ? 1 : 0;
            }
        CHECK(all > 0 && small == 0, "the rule's models sized to the stock trees' heights (%zu of %zu small)", small, all);
      }
      // --- Done: saved, and baked ---
      std::shared_ptr<patch::PatchDoc> docA;
      {
        const std::optional<ed::Finished> fin = ed.finish("trees in view", false);
        CHECK(fin && fin->stored && fin->doc, "Done: the patch kept on the device");
        // (the patch as its file has it: with the model's bytes, as fs_bake reads it)
        patch::PatchDoc read;
        if (fin && !fin->file.empty() && patch::readPatch(fin->file, read)) docA = std::make_shared<patch::PatchDoc>(std::move(read));
        else if (fin) docA = fin->doc;
        CHECK(docA && !docA->sections.empty(), "the patch's file carries the model's bytes");
      }
      if (docA) {
        std::shared_ptr<MapFiles> files = diskFiles(mapDir);
        std::vector<std::shared_ptr<const patch::PatchDoc>> patches{docA};
        ed::BakeOptions options;
        options.n = 1;
        const double t0 = ms();
        const ed::BakeResult r = plat::native::wait(ed::bake(files, patches, options));
        CHECK(r.ok, "baked (%s)", r.error.c_str());
        for (const ed::BakeOp& o : r.left) std::printf("  left op %zu %s: %s\n", o.op, o.what.c_str(), o.why.c_str());
        CHECK(r.left.empty() && r.rest.empty(), "every operation baked (%zu left)", r.left.size());
        bool asset = false;
        for (const TarFile& tf : r.files) asset = asset || tf.path == "assets/" + shrub;
        CHECK(asset, "the model in the part");
        size_t baked = 0;
        {
          std::shared_ptr<ed::BakeWorld> w = plat::native::wait(ed::BakeWorld::open(ed::filesWithPart(files, r), {}));
          if (LoadedTile* t = plat::native::wait(w->loadTile(f.tile)))
            for (const TileObject& o : t->header.objects) baked += patch::isTreeModel(o) && o.a == shrub ? 1 : 0;
        }
        CHECK(baked >= 1, "the tree's tile of the part has the models (%zu)", baked);
        size_t shots = 0;
        const std::string diff = plat::native::wait(ed::proveBake(files, patches, r, &shots));
        CHECK(diff.empty() && shots > 0, "the map with the part is the map with the patch (%zu tiles):\n%s", shots, diff.c_str());
        std::printf("baked: %zu tiles written, %zu bytes, %.0f s\n", r.tilesWritten.size(), r.tar().size(), (ms() - t0) / 1000);
      }
      // --- every tree of that kind in the loaded tiles (a patch of its own), and what they cost ---
      for (int i = 0; i < 60; i++) picture();
      const Found g2 = nearestTree(game, carX, carZ, kind);
      CHECK(g2.ok, "another tree of that kind");
      if (g2.ok) {
        ed.select(ed::treeThing(*game.app.tiles->tiles.at(g2.tile), g2.i, game.app.patches.get()));
        game.editorShell->refresh();
        CHECK(press(game.editorShell->inspector, "act", "tm-all"), "All trees like this… of a stock tree");
        game.editorShell->refresh();
        CHECK(press(game.editorShell->panel, "where", "loaded") && press(game.editorShell->panel, "asset", shrub), "the loaded tiles, the shrub");
        game.editorShell->refresh();
        const std::string go2 = buttonText(game.editorShell->panel, "act", "tm-go");
        std::printf("loaded tiles: %s\n", go2.c_str());
        const size_t b2 = modelTrees(game);
        CHECK(press(game.editorShell->panel, "act", "tm-go"), "replaced");
        for (int i = 0; i < 300; i++) picture();
        ruleModels = modelTrees(game) - b2;
        CHECK(ruleModels >= 200, "200 trees and more made models (%zu)", ruleModels);
        const std::optional<ed::Finished> fin = ed.finish("all trees like this", false);
        CHECK(fin && fin->stored, "Done");
      }
      game.editorShell->openPanel("");
      game.leaveEditor("");
      for (int i = 0; i < 120; i++) picture();
      CHECK(game.state == "drive", "driving again");
      const double modelMs = bench("models");
      // --- what the eye sees of them: the replaced tree from near and from afar, the trees' renderer shown and hidden ---
      {
        const auto look = [&](double dist, const char* name) {
          // (south of the tree, looking north at it: near a little above its foot, far from 80 m up over the roofs)
          if (dist > 100) game.devView(tx, 80, tz + dist, 0, -18);
          else game.devView(tx, 3, tz + dist, 0, 8);
          for (int i = 0; i < 8; i++) picture();
          std::vector<uint8_t> with(static_cast<size_t>(W) * H * 4), without(with.size());
          game.app.renderer.readPixels(0, 0, W, H, with.data());
          if (std::filesystem::is_directory("out")) plat::gl::savePng(std::string("out/game_trees_realmap_test-") + name + ".png", W, H);
          game.props->treeModels.group->visible = false;
          picture();
          game.app.renderer.readPixels(0, 0, W, H, without.data());
          if (std::filesystem::is_directory("out")) plat::gl::savePng(std::string("out/game_trees_realmap_test-") + name + "-hidden.png", W, H);
          game.props->treeModels.group->visible = true;
          long differ = 0;
          for (size_t i = 0; i + 3 < with.size(); i += 4)
            if (std::abs(with[i] - without[i]) + std::abs(with[i + 1] - without[i + 1]) + std::abs(with[i + 2] - without[i + 2]) > 24) differ++;
          const TreeModelRenderer::Stats st = game.props->treeModels.stats();
          std::printf("%s (%.0f m): %ld pixels of the trees drawn with the model (%zu full, %zu lighter, %zu pictures)\n", name, dist, differ, st.full, st.mid, st.far);
          return differ;
        };
        CHECK(look(18, "near") > 500, "near, the model is seen");
        CHECK(look(220, "far") > 50, "far off, the pictures are seen");
        // (every one as its picture – the far level up close: it is drawn where the model stands)
        game.props->treeModels.nearReach = 0;
        game.props->treeModels.midReach = 0;
        CHECK(look(19, "near-pictures") > 500, "the pictures, seen near");
        game.props->treeModels.nearReach = 35;
        game.props->treeModels.midReach = 90;
        if (const RenderTargetPtr rt = game.props->treeModels.pictureOf(shrub)) {
          std::vector<uint8_t> px(static_cast<size_t>(rt->width) * rt->height * 4);
          game.app.renderer.setRenderTarget(rt);
          game.app.renderer.readPixels(0, 0, rt->width, rt->height, px.data());
          game.app.renderer.setRenderTarget(nullptr);
          size_t solid = 0;
          double r = 0, gr = 0, b = 0;
          for (size_t i = 0; i + 3 < px.size(); i += 4)
            if (px[i + 3] > 127) solid++, r += px[i], gr += px[i + 1], b += px[i + 2];
          std::printf("the picture of the far level: %dx%d, %zu of its pixels solid, their mean colour %.0f %.0f %.0f\n", rt->width, rt->height, solid, solid ? r / static_cast<double>(solid) : 0.0,
                      solid ? gr / static_cast<double>(solid) : 0.0, solid ? b / static_cast<double>(solid) : 0.0);
          CHECK(solid > px.size() / 4 / 50, "the model is in its picture (%zu pixels)", solid);
        } else {
          CHECK(false, "the model has a picture for afar");
        }
        game.cameraMode = "chase";
        for (int i = 0; i < 10; i++) picture();
      }
      const TreeModelRenderer::Stats s = game.props->treeModels.stats();
      CHECK(s.pictures >= 1 && s.far >= 1 && s.full + s.mid >= 1 && s.full <= 48 && s.full + s.mid + s.far < s.trees, "near ones drawn with the model, pictures far off, the farthest thinned as the stock trees are (%zu full, %zu lighter, %zu pictures of %zu)", s.full, s.mid, s.far, s.trees);
      std::printf("frame time: %.1f ms with the stock trees, %.1f ms with %zu trees drawn with the model (%+.0f %%)\n", stockMs, modelMs, s.trees, stockMs > 0 ? 100 * (modelMs - stockMs) / stockMs : 0.0);
      if (std::filesystem::is_directory("out")) plat::gl::savePng("out/game_trees_realmap_test-models.png", W, H);
    } else {
      // --- started again: the patches and the model from the device ---
      for (int i = 0; i < 300; i++) picture();
      CHECK(patch::Assets::get().bytes(shrub) != nullptr, "the model read from the device");
      CHECK(modelTrees(game, tx, tz) == 1, "the replaced tree where it stood");
      const size_t all = modelTrees(game);
      CHECK(all >= ruleModels, "all trees like it again (%zu, were %zu and more)", all, ruleModels);
      size_t rules = 0;
      for (const patch::AreaRule& a : patch::areaRulesOf(*game.app.patches)) rules += a.rule.at("treeModel").isObject() ? 1 : 0;
      CHECK(rules == 2, "the two areas of the rules (%zu)", rules);
      const TreeModelRenderer::Stats s = game.props->treeModels.stats();
      CHECK(s.models == 1 && s.stock == 0 && s.full + s.mid >= 1, "drawn with the model (%zu models, %zu stock)", s.models, s.stock);
      const double gy = game.app.tiles->heightAt(tx, tz);
      CHECK(game.collider->circleBlocked(tx, gy, tz, 0.3), "its trunk is in the way");
      CHECK(game.app.patches->count(patch::OpState::Orphaned) == 0 && game.app.patches->count(patch::OpState::Unsupported) == 0, "%s", game.app.patches->reportText().c_str());
      bench("after a restart");
    }
    for (int i = 0; i < 5; i++) picture();
  }
  plat::native::useNetwork(false);
  if (failures) {
    std::printf("game_trees_realmap_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("game_trees_realmap_test: ok");
  return 0;
}
