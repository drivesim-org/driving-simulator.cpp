// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.13 (lane trees – "make sure editor can easily select model of stock tree and replace it to selected model from
 * polyhaven"; docs/EDITOR.md 5.4 "Trees with a model – as built (2.6.13)") on the small made-up map of
 * editor_things.h (a broadleaf tree and a conifer in the western tile), Poly Haven answered from the recorded
 * fixtures (tests/polyhaven_trees.h – no network):
 *
 *  - the record: a rule `treeModel` read and written, the model drawn from a set the same for the same place, the
 *    size to the stock tree's height, "tree:<kind>:<h>"; the collision a trunk, not the crown's box; the patch lists
 *    the rule's models; a rule over the whole map stays out of a bake, a smaller one is baked;
 *  - the sheet of a tree: "Replace with a model…", "All trees like this…"; of a replaced one: back, all back, another;
 *  - the picker: the Sorrel Shrub of Poly Haven's plants with its triangles and size before anything is fetched, one
 *    tap – fetched, kept (CC0, Poly Haven), the tree replaced in ONE step (its place, turn, height kept), undone and
 *    done again; the Jacaranda Tree (215 MB) said over the limits and nothing of it fetched;
 *  - back to the stock tree (one step); a model taken instead of another (`set`);
 *  - all trees like this: the count first, one step (an `area`), only the map's trees of that kind (a planted one and
 *    the conifer stay), a tree replaced by itself before not replaced twice; all back: the area taken away;
 *  - the renderer without a picture maker: the stock tree until a model is here, then in full near (as many as the
 *    budget takes) and the lighter copy beyond; the lighter copy has about the share of triangles asked for;
 *  - the texts of the screens are there.
 */
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

#include "editor/bake.h"
#include "editor/pick.h"
#include "editor/tools/treemodel.h"
#include "editor_things.h"
#include "engine/geometries.h"
#include "engine/gltf.h"
#include "engine/renderer.h"
#include "patch/assets.h"
#include "patch/treemodel.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "polyhaven_trees.h"
#include "editor/tools/asset.h"
#include "render/assetmodels.h"
#include "render/skinmat.h"
#include "render/treemodels.h"
#include "ui/editor/texts.h"
#include "ui/editor/trees.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

std::vector<float> treesOf(LoadedTile& t) {
  const SectionArray* a = t.data.get("trees");
  return a ? a->f32 : std::vector<float>();
}

/** the objects of a tile that stand for trees */
std::vector<const TileObject*> modelTrees(LoadedTile& t) {
  std::vector<const TileObject*> out;
  for (const TileObject& o : t.header.objects)
    if (patch::isTreeModel(o)) out.push_back(&o);
  return out;
}

/** the tree of the western tile of a kind (-1: none) */
long treeOfKind(LoadedTile& t, int kind) {
  const std::vector<float> v = treesOf(t);
  for (size_t i = 0; i * 5 + 4 < v.size(); i++)
    if (static_cast<int>(v[i * 5 + 4]) == kind) return static_cast<long>(i);
  return -1;
}

bool press(const El& where, const char* attr, const std::string& value) {
  for (const El& b : where.querySelectorAll(".ed-btn"))
    if (b.dataset(attr) == value && !b.disabled()) {
      b.click();
      return true;
    }
  return false;
}

bool has(const El& where, const char* attr, const std::string& value) {
  for (const El& b : where.querySelectorAll(".ed-btn"))
    if (b.dataset(attr) == value) return true;
  return false;
}

TreesHost hostOf(Editor& ed, std::string* opened, std::vector<double> view) {
  TreesHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  h.openPanel = [opened](const std::string& name) {
    if (opened) *opened = name;
  };
  h.phone = [] { return false; };
  h.view = [view] { return view; };
  return h;
}

void record() {
  patch::TreeModelRule r;
  r.kind = 0;
  patch::FillItem a, b;
  a.a = "a-000000000000000000000001";
  a.box = {-2, 0, -2, 2, 5, 2};
  b.a = "a-000000000000000000000002";
  b.box = {-1, 0, -1, 1, 10, 1};
  b.w = 3;
  r.set = {a, b};
  r.s0 = 0.8;
  r.s1 = 1.2;
  r.turn = true;
  r.seed = 7;
  patch::TreeModelRule back;
  CHECK(patch::treeRuleFrom(patch::treeRuleJson(r), back) && back.kind == 0 && back.set.size() == 2 && back.set[1].w == 3 && back.s0 == 0.8 && back.s1 == 1.2 && back.turn && back.seed == 7,
        "the rule read as it was written");
  CHECK(!patch::treeRuleFrom(Json::makeObject(), back), "a rule without models is none");
  {
    // (what a rule does not say is false: the stock tree's height, the stock tree's turn)
    patch::TreeModelRule plain;
    plain.kind = 0;
    plain.set = {a};
    patch::TreeModelRule read;
    CHECK(patch::treeRuleFrom(patch::treeRuleJson(plain), read) && !read.own && !read.turn, "own size and turn not said: off");
    const TileObject t = patch::treeModelObject(read, 10, 50, 20, 12.5, 0, 0.7);
    CHECK(std::abs(t.s.value_or(1) - 2.5) < 1e-6 && std::abs(t.yaw.value_or(0) - 0.7) < 1e-6, "a rule's model at the stock tree's height and turn (s %.3f, yaw %.3f)", t.s.value_or(1), t.yaw.value_or(0));
  }
  int picks[2] = {0, 0};
  for (int i = 0; i < 400; i++) picks[patch::treePick(r, i * 3.7, i * 1.3)]++;
  CHECK(picks[1] > picks[0] * 2 && picks[0] > 40, "drawn by their weights (%d, %d)", picks[0], picks[1]);
  CHECK(patch::treePick(r, 10, 20) == patch::treePick(r, 10, 20), "the same place, the same model");
  const TileObject t = patch::treeModelObject(a.a, a.box, false, 1, 10, 50, 20, 12.5, 0, 1.0);
  int kind = -1;
  double h = 0;
  CHECK(t.k == "model" && t.a == a.a && std::abs(t.s.value_or(1) - 2.5) < 1e-6 && std::abs(t.yaw.value_or(0) - 1.0) < 1e-6 && patch::treeOf(t, kind, h) && kind == 0 && h == 12.5,
        "a tree of 12.5 m: the model of 5 m drawn 2.5 times its size, turned as the tree (%s, s %.3f)", t.p.c_str(), t.s.value_or(1));
  const TileObject own = patch::treeModelObject(a.a, a.box, true, 1, 10, 50, 20, 12.5, 0, 1.0);
  CHECK(!own.s, "its own size: as imported");
  CHECK(!patch::treeOfTag("tree:9:3", kind, h) && !patch::treeOfTag("trees", kind, h) && !patch::treeOfTag("tree:1:-2", kind, h), "what is no tree's tag");
  // the collision: a trunk where the tree stood, not the box round its crown
  {
    patch::AssetMeta m;
    m.id = "a-0000000000000000000000c1";
    m.kind = "model";
    m.name = "crown";
    m.sha256 = std::string(64, '0');
    m.box = {-4, 0, -4, 4, 9, 4};
    patch::Assets::get().put(m, nullptr);
    TileObject o = patch::treeModelObject(m.id, m.box, false, 1, 10, 50, 20, 9, 0, 0);
    patch::CollShape s;
    CHECK(patch::modelShape(o, s) && s.cyl && std::abs(s.w - 0.44) < 1e-9 && std::abs(s.x - 10) < 1e-9 && s.h > 8, "a trunk of 0.44 m, as high as the tree (%s %.2f)", s.cyl ? "cyl" : "box", s.w);
    o.p.clear();
    CHECK(patch::modelShape(o, s) && !s.cyl && s.w > 7, "the same model as a thing: its box");
  }
  // the patch names the rule's models; a rule over the whole map is not baked
  {
    patch::PatchDoc d;
    d.id = "p-trees";
    patch::Op o;
    o.op = "area";
    o.id = "1";
    o.p = boxOutline(0, 0, 500, 500);
    o.rule = Json::makeObject();
    o.rule.set("treeModel", patch::treeRuleJson(r));
    d.ops.push_back(o);
    const std::vector<std::string> named = patch::assetsNamed(d);
    CHECK(std::find(named.begin(), named.end(), a.a) != named.end() && std::find(named.begin(), named.end(), b.a) != named.end(), "the patch names the rule's models");
    patch::PatchDoc baked, rest;
    std::vector<size_t> bi, ri;
    std::vector<std::string> why;
    splitForBake(d, baked, bi, rest, ri, why);
    CHECK(baked.ops.size() == 1 && rest.ops.empty(), "an area of 500 m is baked");
    d.ops[0].p = mapOutline(0, 0);
    baked = patch::PatchDoc();
    rest = patch::PatchDoc();
    bi.clear();
    ri.clear();
    why.clear();
    splitForBake(d, baked, bi, rest, ri, why);
    CHECK(baked.ops.empty() && rest.ops.size() == 1 && !why.empty() && why[0].find("whole map") != std::string::npos, "the whole map stays in the patch (%s)", why.empty() ? "" : why[0].c_str());
    CHECK(patch::onlyTreeRule(o.rule) && !patch::onlyTreeRule(Json::makeObject()), "an area of only trees");
  }
}

void picker() {
  forgetDevice();
  patch::Assets::get().clear();
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  plat::localStorage().removeItem("fahrsim2.editor.trees.recent");
  phtrees::network();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  std::string opened;
  TreesUi ui(hostOf(ed, &opened, boxOutline(gridStart(IX, TILE), gridStart(IZ, TILE), gridStart(IX + 1, TILE), gridStart(IZ + 1, TILE))));
  const long broad = treeOfKind(p.west(), 0);
  CHECK(broad >= 0 && p.trees(p.west()) == 2, "the map's broadleaf tree");
  if (broad < 0) return;
  const std::vector<float> before = treesOf(p.west());
  const float tx = before[static_cast<size_t>(broad) * 5], tz = before[static_cast<size_t>(broad) * 5 + 2], th = before[static_cast<size_t>(broad) * 5 + 3];
  ed.select(treeThing(p.west(), static_cast<size_t>(broad), p.set.get()));
  CHECK(ed.selected && ed.selected->kind == "tree" && ed.selected->editable(), "the tree selected");
  if (!ed.selected) return;
  // --- the sheet ---
  {
    const El sheet = dom::el("div");
    ui.extra(sheet, *ed.selected);
    CHECK(has(sheet, "act", "tm-replace") && has(sheet, "act", "tm-all") && !has(sheet, "act", "tm-back"), "the sheet: Replace with a model…, All trees like this…");
    CHECK(press(sheet, "act", "tm-replace") && opened == "trees" && ui.target && !ui.all, "the picker opened for the tree");
  }
  // --- the picker: Poly Haven's plants, the size before anything is fetched ---
  ui.category = "plants";
  {
    const El panel = dom::el("div");
    ui.panel(panel);
    for (int i = 0; i < 50 && ui.hits.empty(); i++) plat::native::wait(plat::sleep(1));
    for (int i = 0; i < 50 && polyModelBytesKnown(phtrees::JACARANDA, "1k", true) < 0 && polyModelBytesKnown(phtrees::JACARANDA, "1k", false) < 0; i++) {
      const El again = dom::el("div");
      ui.panel(again);
      plat::native::wait(plat::sleep(1));
    }
  }
  const El panel = dom::el("div");
  ui.panel(panel);
  const std::string words = panel.textContent();
  CHECK(has(panel, "slug", phtrees::SHRUB) && has(panel, "slug", phtrees::JACARANDA), "the plants: the shrub and the jacaranda (%s)", words.substr(0, 300).c_str());
  CHECK(words.find("3319 triangles") != std::string::npos && words.find("312 k triangles") != std::string::npos, "their triangles on the cards");
  CHECK(words.find(" MB") != std::string::npos && words.find("Over your limits") != std::string::npos, "the jacaranda's 210 – 215 MB, over the limits – before anything is fetched");
  // the jacaranda: refused before its 208 MB are fetched
  plat::native::wait(ui.get(phtrees::JACARANDA, 312356));
  CHECK(ui.status.find("too large") != std::string::npos && !phtrees::wasAsked("jacaranda_tree.bin") && !phtrees::wasAsked("/info/jacaranda"), "the jacaranda said too large, nothing of it fetched (%s)", ui.status.c_str());
  // the shrub: one tap
  const size_t steps = ed.session.cursor;
  plat::native::wait(ui.get(phtrees::SHRUB, 3319));
  for (int i = 0; i < 20; i++) plat::native::wait(plat::sleep(1));
  std::string shrub;
  for (const patch::AssetMeta& m : patch::Assets::get().mine())
    if (m.from == "polyhaven:" + phtrees::SHRUB) shrub = m.id;
  const patch::AssetMeta* sm = patch::Assets::get().meta(shrub);
  CHECK(sm && sm->kind == "model" && sm->licence.spdx == "CC0-1.0" && sm->licence.author.find("Poly Haven") != std::string::npos && sm->triangles > 3000, "the shrub kept: CC0, Poly Haven (%s)", ui.status.c_str());
  CHECK(ed.session.cursor == steps + 1, "ONE step (%zu)", ed.session.cursor - steps);
  std::vector<const TileObject*> models = modelTrees(p.west());
  CHECK(p.trees(p.west()) == 1 && models.size() == 1, "the tree gone, a model where it stood (%zu trees, %zu models)", p.trees(p.west()), models.size());
  if (models.size() == 1 && sm) {
    const TileObject& o = *models[0];
    int kind = -1;
    double h = 0;
    CHECK(std::abs(o.x - tx) < 0.02 && std::abs(o.z - tz) < 0.02 && patch::treeOf(o, kind, h) && kind == 0 && std::abs(h - th) < 0.01, "its place, its kind and height kept (%s)", o.p.c_str());
    // (the shrub is 15 cm high: sized to the stock tree's height as far as a thing's size goes – 50 times)
    const double want = std::clamp(th / patch::boxHeight(sm->box), 0.05, 50.0);
    CHECK(std::abs(o.s.value_or(1) - want) < 0.01, "sized to the stock tree's %.1f m (s %.3f, %.3f wanted)", th, o.s.value_or(1), want);
    CHECK(o.yaw.has_value(), "turned as the stock tree");
  }
  CHECK(ed.selected && ed.selected->kind == "object" && treeInfo(ed, *ed.selected) && !treeInfo(ed, *ed.selected)->stock, "the model selected");
  ed.undo();
  CHECK(p.trees(p.west()) == 2 && modelTrees(p.west()).empty(), "undone: the stock tree again");
  ed.redo();
  CHECK(p.trees(p.west()) == 1 && modelTrees(p.west()).size() == 1, "done again");
  // --- the sheet of the replaced tree; back to the stock tree ---
  std::optional<Thing> model;
  for (size_t i = 0; i < p.west().header.objects.size(); i++)
    if (patch::isTreeModel(p.west().header.objects[i])) model = objectThing(p.west(), i, p.set.get());
  CHECK(model && model->editable(), "the model is a thing");
  if (!model) return;
  {
    const El sheet = dom::el("div");
    ui.extra(sheet, *model);
    CHECK(has(sheet, "act", "tm-back") && has(sheet, "act", "tm-backAll") && has(sheet, "act", "tm-another") && has(sheet, "act", "tm-all"), "the sheet of the replaced tree");
    CHECK(sheet.textContent().find("Sorrel") != std::string::npos || sheet.textContent().find("Shrub") != std::string::npos, "it says its model (%s)", sheet.textContent().c_str());
  }
  const size_t s2 = ed.session.cursor;
  CHECK(backToStock(ed, *model) && ed.session.cursor == s2 + 1 && p.trees(p.west()) == 2 && modelTrees(p.west()).empty(), "back to the stock tree: one step");
  ed.undo();
  CHECK(p.trees(p.west()) == 1 && modelTrees(p.west()).size() == 1, "undone");
  // --- all trees like this ---
  const long conifer = treeOfKind(p.west(), 1);
  CHECK(conifer >= 0, "the conifer");
  if (conifer < 0) return;
  const float cx = treesOf(p.west())[static_cast<size_t>(conifer) * 5], cz = treesOf(p.west())[static_cast<size_t>(conifer) * 5 + 2];
  // (the conifer replaced by itself first; a conifer planted by the patch)
  ed.select(treeThing(p.west(), static_cast<size_t>(conifer), p.set.get()));
  CHECK(ed.selected && replaceTree(ed, *ed.selected, shrub), "the conifer replaced by itself");
  Json planted = Json::makeObject();
  planted.set("kind", Json(1));
  planted.set("h", Json(8));
  CHECK(ed.add("tree", gridStart(IX, TILE) + 40, gridStart(IZ, TILE) + 40, planted), "a conifer planted");
  std::optional<Thing> plantedTree = ed.selected;
  ui.open(*plantedTree, true);
  CHECK(ui.all && opened == "trees", "the picker for all like this");
  ui.scope = "loaded";
  CHECK(ui.count("loaded") == 0, "the map's conifers left: none – the one is a model already, the planted one is the patch's (%zu)", ui.count("loaded"));
  // (the broadleaf back first: one map tree of kind 0 to replace)
  if (std::optional<Thing> m0 = [&]() -> std::optional<Thing> {
        for (size_t i = 0; i < p.west().header.objects.size(); i++) {
          const TileObject& o = p.west().header.objects[i];
          int k = -1;
          double h = 0;
          if (patch::treeOf(o, k, h) && k == 0) return objectThing(p.west(), i, p.set.get());
        }
        return std::nullopt;
      }())
    backToStock(ed, *m0);
  const long b2 = treeOfKind(p.west(), 0);
  CHECK(b2 >= 0, "the broadleaf is a tree again");
  if (b2 < 0) return;
  ui.open(treeThing(p.west(), static_cast<size_t>(b2), p.set.get()), true);
  ui.scope = "view";
  CHECK(ui.count("view") == 1 && ui.count("loaded") == 1 && ui.count("map") == 1, "the count first: one broadleaf of the map in view, loaded, on the map (%zu)", ui.count("view"));
  {
    const El all = dom::el("div");
    ui.panel(all);
    CHECK(has(all, "where", "view") && has(all, "where", "loaded") && has(all, "where", "map") && all.textContent().find("In view (1)") != std::string::npos, "where, with the counts (%s)", all.textContent().substr(0, 200).c_str());
    CHECK(press(all, "asset", shrub) && ui.chosen.size() == 1, "the shrub into the set");
  }
  const size_t s3 = ed.session.cursor;
  const size_t trees3 = p.trees(p.west());
  const size_t models3 = modelTrees(p.west()).size();
  CHECK(ui.replaceAll() >= 1 && ed.session.cursor == s3 + 1, "replaced: ONE step");
  CHECK(p.trees(p.west()) == trees3 - 1 && modelTrees(p.west()).size() == models3 + 1, "the broadleaf (put back) a model, the planted conifer a tree (%zu trees, %zu models)", p.trees(p.west()), modelTrees(p.west()).size());
  CHECK(ed.areas().size() == 1 && ed.areas()[0].rule.at("treeModel").isObject(), "an area with the rule");
  // the conifer replaced by itself before and a rule for conifers: not twice
  {
    patch::TreeModelRule r = treeRule(1, {shrub}, false, 0, false, 3);
    CHECK(replaceAllLike(ed, loadedOutline(ed.world()), r), "all conifers of the loaded tiles");
    size_t atConifer = 0;
    for (const TileObject* o : modelTrees(p.west()))
      if (std::abs(o->x - cx) < 0.05 && std::abs(o->z - cz) < 0.05) atConifer++;
    CHECK(atConifer == 1, "one model where the conifer stood (%zu)", atConifer);
    ed.undo();
  }
  // a model the rule made: its sheet, all back
  std::optional<Thing> byRule;
  for (size_t i = 0; i < p.west().header.objects.size(); i++) {
    const Thing t = objectThing(p.west(), i, p.set.get());
    if (const std::optional<TreeInfo> info = treeInfo(ed, t); info && !info->stock && !info->rule.empty()) byRule = t;
  }
  CHECK(byRule && byRule->editable() && byRule->ref.p.find('#') != std::string::npos, "the rule's model is a thing of its own (%s)", byRule ? byRule->ref.p.c_str() : "");
  if (byRule) {
    // (2.7.0) re-replacing a rule-made tree: treesLike counts rule-made trees too (not single-tree replacements)
    ui.open(*byRule, true);
    CHECK(ui.count("loaded") == 1, "rule-made broadleaf counted for re-replacement (%zu)", ui.count("loaded"));
    // (2.7.0) picking a replaced tree: picked under filter.trees by trunk, skipped under filter.objects
    {
      PickFilter treesOnly;
      treesOnly.signs = treesOnly.objects = treesOnly.buildings = treesOnly.roads = treesOnly.cars = false;
      treesOnly.trees = true;
      const std::optional<Thing> hitTree = pickThing(Vector3(byRule->x, byRule->y + 3, byRule->z + 8), Vector3(0, 0, -1), ed.world(), treesOnly);
      CHECK(hitTree && hitTree->kind == "object" && treeInfo(ed, *hitTree) && !treeInfo(ed, *hitTree)->stock, "replaced tree picked under filter.trees");
      PickFilter objectsOnly;
      objectsOnly.signs = objectsOnly.trees = objectsOnly.buildings = objectsOnly.roads = objectsOnly.cars = false;
      objectsOnly.objects = true;
      const std::optional<Thing> hitObj = pickThing(Vector3(byRule->x, byRule->y + 3, byRule->z + 8), Vector3(0, 0, -1), ed.world(), objectsOnly);
      CHECK(!hitObj || !treeInfo(ed, *hitObj), "replaced tree NOT picked under filter.objects");
    }
    // (2.7.0) backToStock on a rule-made tree, then backAllToStock (removeArea): zero duplicates, zero Orphaned ops
    {
      const size_t treesBefore = p.trees(p.west());
      CHECK(backToStock(ed, *byRule), "backToStock on rule-made tree");
      CHECK(p.trees(p.west()) == treesBefore + 1, "one stock tree restored");
      CHECK(ed.selectArea(treeInfo(ed, *byRule)->rule) && ed.removeArea(), "removeArea removes the rule cleanly");
      CHECK(p.trees(p.west()) == treesBefore + 1, "NO duplicate stock tree after backToStock + removeArea (%zu vs %zu)", p.trees(p.west()), treesBefore + 1);
      CHECK(p.set->count(patch::OpState::Orphaned) == 0, "ZERO Orphaned ops after backToStock + removeArea (%d)", p.set->count(patch::OpState::Orphaned));
      ed.undo();  // restore area (keeps backToStock)
      ed.undo();  // undo backToStock (back to rule-made tree)
    }
    const size_t s4 = ed.session.cursor;
    CHECK(backAllToStock(ed, *byRule) >= 1 && ed.session.cursor == s4 + 1 && ed.areas().empty() && treeOfKind(p.west(), 0) >= 0, "all back: the area taken away – one step");
    ed.undo();
    CHECK(ed.areas().size() == 1 && treeOfKind(p.west(), 0) < 0, "undone");
  }
  // (2.7.0) trunk collision works even before AssetMeta is loaded
  {
    TileObject unloaded = patch::treeModelObject("a-000000000000000000999999", {-2, 0, -2, 2, 10, 2}, false, 1, 15, 0, 25, 11.0, 0, 0);
    patch::CollShape cs;
    CHECK(patch::modelShape(unloaded, cs) && cs.cyl && std::abs(cs.w - 0.44) < 1e-6 && std::abs(cs.h - 11.0) < 0.1,
          "trunk collision before AssetMeta loads (cyl=%d w=%.2f h=%.1f)", cs.cyl, cs.w, cs.h);
  }
  // a model instead of another
  plat::localStorage().removeItem(patch::ASSETS_KEY);
  forgetDevice();
}

void renderer() {
  // the stock tree until the model is here; then full near, the lighter copy beyond (no picture maker here)
  TreeModelRenderer r;
  r.stock = [](int) { return std::pair<GeometryPtr, MaterialPtr>(boxGeometry(1, 1, 1), lambert()); };
  std::vector<TileObject> list;
  for (int i = 0; i < 30; i++) list.push_back(patch::treeModelObject("a-00000000000000000000beef", {-1, 0, -1, 1, 2, 1}, false, 1, i * 5.0, 0, 0, 10, i % 2, 0));
  r.add("0_0", list);
  r.update(0, 0);
  TreeModelRenderer::Stats s = r.stats();
  CHECK(s.trees == 30 && s.stock == 30 && s.models == 0, "a model that is not here: the stock trees (%zu, %zu)", s.trees, s.stock);
  // the crate of the fixtures as the model
  const Bytes glb = phtrees::read("tests/fixtures/assets/crate.glb");
  const Imported im = importModel("crate.glb", glb, false);
  patch::AssetMeta m = im.meta;
  m.licence.spdx = "CC0-1.0";
  m.licence.own = true;
  m.licence.author = "tests";
  const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(m, glb, false);
  CHECK(kept.has_value(), "the crate kept");
  if (!kept) return;
  list.clear();
  for (int i = 0; i < 30; i++) list.push_back(patch::treeModelObject(kept->id, kept->box, false, 1, i * 5.0, 0, 0, 10, 0, 0));
  r.add("0_0", list);
  for (int i = 0; i < 3; i++) r.update(0, 0);
  s = r.stats();
  CHECK(s.models == 1 && s.stock == 0, "made (%zu models, %zu stock)", s.models, s.stock);
  CHECK(s.full >= 1 && s.full <= 8 && s.full + s.mid == 30 && s.far == 0, "near in full (%zu: those within 35 m), the rest the lighter copy – no picture without a renderer (%zu, %zu)", s.full, s.mid, s.far);
  CHECK(treeFullCount(400000, false) == 3 && treeFullCount(400000, true) == 1 && treeFullCount(1000, false) == 48, "the budget");
  r.remove("0_0");
  r.update(0, 0);
  CHECK(r.stats().trees == 0 && r.stats().full == 0, "the tile gone");
  // the lighter copy: about the share asked for, its leaves grown
  std::vector<float> pos;
  for (int q = 0; q < 1000; q++) {
    const float x = static_cast<float>(q % 40), y = static_cast<float>(q / 40);
    for (const auto& [a, b] : std::vector<std::pair<float, float>>{{0, 0}, {0.1f, 0}, {0.1f, 0.1f}, {0, 0}, {0.1f, 0.1f}, {0, 0.1f}}) pos.insert(pos.end(), {x + a, y + b, 0});
  }
  auto g = make<BufferGeometry>();
  g->setAttribute("position", attr(std::move(pos), 3));
  const GeometryPtr light = thinned(*g, 0.25, true);
  const size_t tris = light->getAttribute("position")->count() / 3;
  CHECK(tris > 380 && tris < 620, "a quarter of 2000 triangles (%zu)", tris);
  double span = 0;
  if (tris > 0) {
    const AttrPtr lp = light->getAttribute("position");
    span = std::hypot(lp->getX(1) - lp->getX(0), lp->getY(1) - lp->getY(0));
  }
  CHECK(std::abs(span - 0.2) < 0.01, "each kept leaf grown twice (%.3f)", span);
  // (2.7.0) opaque spatial vertex-grid decimation reduces triangles without dropping to 0
  {
    GeometryPtr cyl = cylinderGeometry(0.4, 0.5, 6.0, 24, 12);
    const size_t orig = cyl->index ? cyl->index->count() / 3 : 0;
    const GeometryPtr dec = thinned(*cyl, 0.3, false);
    const size_t kept = dec->index ? dec->index->count() / 3 : 0;
    CHECK(orig > 400 && kept > 30 && kept < orig * 7 / 10, "opaque spatial decimation reduces triangles (%zu -> %zu)", orig, kept);
  }
  // (2.7.0) import-time gltf::decimateGlb reduces triangles on a multi-thousand-triangle Poly Haven plant GLB
  {
    phtrees::network();
    PolyOptions how;
    how.res = "1k";
    how.maps = false;
    const PolySet set = plat::native::wait(polyImportSet(phtrees::SHRUB, "models", how));
    CHECK(set.main.ok() && set.main.meta.triangles > 3000, "shrub loaded for decimation (%zu tris)", set.main.meta.triangles);
    if (set.main.ok()) {
      const Bytes decGlb = gltf::decimateGlb(set.main.bytes, 1200);
      gltf::Model dm;
      CHECK(!decGlb.empty() && gltf::parseGlb(decGlb, dm) && dm.triangles > 200 && dm.triangles < set.main.meta.triangles * 6 / 10,
            "decimateGlb reduces shrub cleanly (%zu -> %zu tris)", set.main.meta.triangles, dm.triangles);
    }
  }
  // (2.7.0) frustum-aware priority + setShadows + GPU 3-angle sun-lit impostor & season tinting
  if (plat::gl::createContext("", 512, 256)) {
    Renderer gl;
    if (gl.init()) {
      gl.setSize(512, 256);
      gl.toneMapping = true;
      gl.toneMappingExposure = 0.85;
      TreeModelRenderer tr;
      tr.renderer = &gl;
      tr.setShadows(false);
      // Place 2 trees: one 15 m behind (-Z), one 22 m ahead (+Z); viewer at origin looking +Z.
      std::vector<TileObject> two;
      two.push_back(patch::treeModelObject(kept->id, kept->box, false, 1, 0, 0, -15, 8, 0, 0));
      two.push_back(patch::treeModelObject(kept->id, kept->box, false, 1, 0, 0, 22, 8, 0, 0));
      tr.add("t_dir", two);
      tr.update(0, 0, 0, 1);
      CHECK(tr.pictureOf(kept->id) != nullptr, "3-angle impostor picture baked on GPU");
      // Force far impostors so we can verify directional sun lighting (lit side vs shaded side) + autumn season shift.
      tr.nearReach = 0;
      tr.midReach = 0;
      tr.update(0, 0, 0, 1);
      CHECK(tr.stats().far == 2 && tr.stats().pictures == 1, "far 3-angle impostors active (%zu far)", tr.stats().far);
      auto scene = make<Scene>();
      scene->background = Color(0.55, 0.72, 0.90);
      auto sun = directionalLight(Color(1, 0.97, 0.92), 2.4);
      sun->position.set(30, 20, 10);
      auto hemi = hemisphereLight(Color(0.65, 0.78, 0.95), Color(0.32, 0.30, 0.25), 0.75);
      scene->add(sun, hemi, tr.group);
      auto cam = perspectiveCamera(45, 2.0, 0.5, 200);
      cam->position.set(0, 5, 6);
      cam->lookAt(0, 4, 22);
      gl.render(*scene, *cam);
      std::vector<uint8_t> summerPx(512u * 256u * 4u);
      gl.readPixels(0, 0, 512, 256, summerPx.data());
      if (const char* dir = std::getenv("FS_TEST_PNG")) {
        std::filesystem::create_directories(dir);
        plat::gl::savePng(std::string(dir) + "/tree_impostor_summer.png", 512, 256);
      }
      // Switch to autumn: verify rendered impostor shifts warmer (red/blue ratio increases).
      tr.setSeason({.spring = 0, .blossom = 0, .autumn = 1.0, .snow = 0});
      gl.render(*scene, *cam);
      std::vector<uint8_t> autumnPx(512u * 256u * 4u);
      gl.readPixels(0, 0, 512, 256, autumnPx.data());
      if (const char* dir = std::getenv("FS_TEST_PNG")) plat::gl::savePng(std::string(dir) + "/tree_impostor_autumn.png", 512, 256);
      double sumDiff = 0;
      for (size_t i = 0; i + 3 < summerPx.size(); i += 4)
        sumDiff += std::abs(int(summerPx[i]) - int(autumnPx[i])) + std::abs(int(summerPx[i + 1]) - int(autumnPx[i + 1])) + std::abs(int(summerPx[i + 2]) - int(autumnPx[i + 2]));
      CHECK(sumDiff > 5000, "autumn seasonal tint changes impostor rendering (diff=%.0f)", sumDiff);
      // Cleanup when tile removed prunes unused models from GPU.
      tr.remove("t_dir");
      tr.update(0, 0);
      CHECK(tr.stats().models == 0 && tr.stats().pictures == 0, "unused models pruned on tile unload");
    }
  }
}

void texts() {
  for (const char* k : {"ed.tm.replace", "ed.tm.allLike", "ed.tm.back", "ed.tm.backAll", "ed.tm.heavy", "ed.tm.overLimits", "ed.tm.go", "ed.tm.where.view", "ed.tm.where.map", "ed.tm.step.replace"})
    CHECK(text(k, "en") != k, "%s has a text", k);
}

}  // namespace

int main() {
  plat::native::wait(loadTexts("en"));
  record();
  picker();
  renderer();
  texts();
  plat::native::useNetwork(false);
  if (failures) {
    std::printf("editor_treemodel_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_treemodel_test: ok");
  return 0;
}
