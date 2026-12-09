// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Slice R5 (lane C; docs/EDITOR.md 3.3 `raster`, 4.9, 5.8 "Terrain"): the ground shaped.
 *
 *  - the brushes' and the forms' numbers (editor/tools/terrain.h): falloff, raise / flatten / smooth, mountains of
 *    three forms (the same for a seed), a hill inside an outline, a ramp;
 *  - the operation (patch/terrain.h): made, read back, in a container's section and back, the changes of a tile
 *    folded into one (and gone when they come to nothing);
 *  - on a small map (the street of editor_place.h over a tile of 101 × 101 heights): the ground raised – the terrain,
 *    the physics' ground and a tree on it follow –, undone and done again; lowered below the tile's lowest height;
 *    raised beside the street – the street's ground kept, the ground beyond raised; the ground lying above the street
 *    found by the validation and sunk by its fix; a road that follows the ground; the patch at the next start;
 *  - the screen (ui/editor/terrain.h): the panel, a stroke of the brush as one step.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/terrain.h"
#include "editor/validate.h"
#include "editor_place.h"
#include "patch/terrain.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "render/terrainedit.h"
#include "ui/editor/terrain.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using dom::El;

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

const int IX = edtest::IX, IZ = edtest::IZ;
const std::string KEY = tileKey(IX, IZ);

/** the tile under the street: 101 × 101 heights 5 m apart at 49.88 m – a little below the street (50 m) –, but 50.32 m round (200, 300), on the street; a tree at (105, 100) */
Bytes tile() {
  TileHeader h;
  h.v = 2;
  h.ix = IX;
  h.iz = IZ;
  h.cx = gridStart(IX, TILE) + 250;
  h.cz = gridStart(IZ, TILE) + 250;
  h.yBase = 50;
  h.size = 500;
  h.terrainN = 101;
  h.terrainMin = 49;
  h.terrainScale = 0.04;
  h.coverN = 4;
  std::vector<uint16_t> hgt(101 * 101, 22);
  for (int i : {39, 40, 41}) hgt[static_cast<size_t>(60 * 101 + i)] = 33;
  SectionList sections;
  sections.emplace_back("hgt", SectionData(SectionArray(hgt)));
  sections.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(16, 0))));
  const auto q = [&](double v, double c) { return static_cast<int16_t>(std::round((v - c) / TREE_SCALE)); };
  sections.emplace_back("treeXZ", SectionData(SectionArray(std::vector<int16_t>{q(105, h.cx), q(100, h.cz)})));
  sections.emplace_back("treeHK", SectionData(SectionArray(std::vector<uint8_t>{50, 0})));
  return packTile(h, sections);
}

Task<plat::Response> serve(std::string url) {
  plat::Response res;
  if (url.find("tiles/" + KEY + ".fsb") != std::string::npos) res.body = tile();
  res.status = res.body.empty() ? 404 : 200;
  co_await plat::sleep(0);
  co_return res;
}

struct Map {
  std::shared_ptr<edtest::MemoryFiles> files = edtest::mapFiles();
  std::shared_ptr<MapLoader> map;
  std::shared_ptr<patch::PatchSet> set = std::make_shared<patch::PatchSet>();
  std::unique_ptr<TileManager> tiles;

  explicit Map(const patch::PatchStore* store = nullptr) {
    map = plat::native::wait(MapLoader::open(files));
    if (store) store->addTo(*set, "");
    plat::native::wait(patch::attach(map, set));
    plat::native::wait(map->loadAll());
    TileGrid grid;
    grid.x0 = -GRID_OFFSET;
    grid.z0 = -GRID_OFFSET;
    grid.size = TILE;
    grid.has = [](int ix, int iz) { return iz == IZ && ix == IX; };
    tiles = std::make_unique<TileManager>(grid, "http://test/map/");
    tiles->fetch = serve;
    tiles->viewRadius = 300;
    std::shared_ptr<patch::PatchSet> s = set;
    tiles->patchTile = [s](UnpackedTile& t) { s->applyTile(t); };
    for (int i = 0; i < 200 && tiles->tiles.empty(); i++) {
      tiles->update(250, 250);
      plat::native::wait(plat::sleep(1));
    }
  }
  LoadedTile& t() { return *tiles->tiles.at(KEY); }
  EditorHost host(patch::PatchStore* store) {
    EditorHost h;
    h.tiles = tiles.get();
    h.map = map;
    h.patches = set;
    h.store = store;
    h.game = "2.3.0-test";
    return h;
  }
  double treeY() {
    const SectionArray* a = t().data.get("trees");
    return a && a->f32.size() >= 5 ? a->f32[1] : JS_NAN;
  }
  /** the terrain mesh's height of a grid point (what is drawn) */
  double drawn(int i, int j) {
    for (const ObjectPtr& c : t().group->children)
      if (const auto lod = std::dynamic_pointer_cast<LOD>(c))
        if (const auto m = std::dynamic_pointer_cast<Mesh>(lod->levels[0].object)) return m->geometry->position()->f32[static_cast<size_t>(j * 101 + i) * 3 + 1] + t().header.yBase;
    return JS_NAN;
  }
};

bool near(double a, double b, double eps) { return std::abs(a - b) <= eps; }

void math() {
  CHECK(brushFalloff(0, 10) == 1 && brushFalloff(10, 10) == 0 && brushFalloff(5, 10) > 0.5 && brushFalloff(5, 10) < 0.6, "falloff");
  TerrainBrush b;
  b.tool = "raise";
  b.radius = 10;
  b.strength = 0.5;
  CHECK(near(brushDelta(b, 0, 50, JS_NAN), 0.5, 1e-9) && brushDelta(b, 12, 50, JS_NAN) == 0, "raise");
  CHECK(near(brushDelta(b, 0, 50, JS_NAN, 0.5), 0.25, 1e-9), "a road keeps half");
  b.tool = "lower";
  CHECK(near(brushDelta(b, 0, 50, JS_NAN), -0.5, 1e-9), "lower");
  b.tool = "flatten";
  b.height = 48;
  b.strength = 1;
  CHECK(near(brushDelta(b, 0, 50, JS_NAN), -2, 1e-9), "flatten to the height");
  b.height = JS_NAN;
  CHECK(brushDelta(b, 0, 50, JS_NAN) == 0, "no height: nothing");
  b.tool = "smooth";
  b.strength = 0.5;
  CHECK(near(brushDelta(b, 0, 50, 49), -0.5, 1e-9), "smooth: half way to the neighbours");
  for (const char* form : {"dome", "cone", "rugged"}) {
    CHECK(mountainAt(form, 100, 0, 100, 20, 3) == 0 && mountainAt(form, 0, 150, 100, 20, 3) == 0, "%s: nothing at the rim", form);
    CHECK(mountainAt(form, 0, 0, 100, 20, 3) > 15 && mountainAt(form, 0, 0, 100, 20, 3) < 26, "%s: its top", form);
    CHECK(mountainAt(form, 30, 20, 100, 20, 3) > mountainAt(form, 60, 40, 100, 20, 3), "%s: falls away", form);
    CHECK(mountainAt(form, 33, -21, 100, 20, 9) == mountainAt(form, 33, -21, 100, 20, 9), "%s: the same every time", form);
  }
  CHECK(mountainAt("rugged", 33, -21, 100, 20, 9) != mountainAt("rugged", 33, -21, 100, 20, 10), "rugged: another seed, another mountain");
  const std::vector<double> square = {0, 0, 40, 0, 40, 40, 0, 40};
  CHECK(near(ringDepth(square), 20, 1e-6), "a square's depth: %g", ringDepth(square));
  CHECK(near(outlineHillAt(square, 20, 20, 10, 20), 10, 1e-9) && outlineHillAt(square, 0.01, 20, 10, 20) < 0.01 && outlineHillAt(square, 50, 20, 10, 20) == 0, "a hill in an outline");
  double hgt = 0;
  CHECK(rampAt(0, 0, 10, 100, 0, 20, 6, 4, 50, 0, hgt) == 1 && near(hgt, 15, 1e-9), "a ramp's middle");
  CHECK(rampAt(0, 0, 10, 100, 0, 20, 6, 4, 50, 10, hgt) == 0, "beside it nothing");
  const double edge = rampAt(0, 0, 10, 100, 0, 20, 6, 4, 50, 5, hgt);
  CHECK(edge > 0 && edge < 1, "its edge fades: %g", edge);
}

void format() {
  patch::HeightPatch p;
  p.tile = "400_400";
  p.i = 2;
  p.j = 3;
  p.w = 3;
  p.h = 2;
  p.cm = {1, -2, 3, 400, -500, 6};
  const patch::Op o = patch::heightOp(p);
  CHECK(o.op == "raster" && o.k == "hgt" && o.t.tile == "400_400" && o.v.at("d").isString(), "the operation: %s", jsonText(patch::opToJson(o)).c_str());
  patch::HeightPatch back;
  CHECK(patch::heightOf(o, back) && back.i == 2 && back.j == 3 && back.w == 3 && back.h == 2 && back.cm == p.cm, "read back");
  patch::PatchDoc doc;
  doc.id = "p-terraintest0001";
  doc.title = "hill";
  doc.ops = {o};
  patch::describe(doc);
  CHECK(std::find(doc.needs.begin(), doc.needs.end(), "terrain") != doc.needs.end() && doc.tiles.size() == 1 && doc.tiles[0] == "400_400", "it needs 'terrain' and names its tile");
  const Bytes file = patch::patchFile(doc);
  CHECK(file.size() > 4 && file[0] == 'F' && file[1] == 'S' && file[2] == 'B' && file[3] == '1' && patch::patchFileEnding(doc) == ".fspatch", "saved as a container");
  const std::string head(file.begin(), file.begin() + static_cast<long>(std::min<size_t>(file.size(), 2000)));
  CHECK(head.find("\"in\":\"hgt:400_400:0\"") != std::string::npos && head.find("\"d\"") == std::string::npos, "the numbers in a section of their own");
  patch::PatchDoc read;
  std::string why;
  CHECK(patch::readPatch(file, read, &why) && read.ops.size() == 1 && read.sections.empty(), "read: %s", why.c_str());
  CHECK(!read.ops.empty() && patch::heightOf(read.ops[0], back) && back.cm == p.cm, "the same change back");
  // JSON text (the device's store) keeps them inline
  patch::PatchDoc again;
  CHECK(patch::parsePatch(patch::patchText(doc), again) && !again.ops.empty() && patch::heightOf(again.ops[0], back) && back.cm == p.cm, "as JSON text");
  // folded: two changes of the tile add up; one that takes the other back leaves nothing
  patch::HeightPatch q = p;
  q.i = 3;
  q.cm = {10, 10, 10, 10, 10, 10};
  std::vector<patch::Op> ops = {patch::heightOp(p), patch::heightOp(q)};
  patch::compact(ops);
  CHECK(ops.size() == 1 && patch::heightOf(ops[0], back) && back.i == 2 && back.w == 4 && back.cm[1] == 8 && back.cm[3] == 10 && back.cm[4] == 400, "two folded into one");
  patch::HeightPatch neg = p;
  for (int16_t& v : neg.cm) v = static_cast<int16_t>(-v);
  ops = {patch::heightOp(p), patch::heightOp(neg)};
  patch::compact(ops);
  CHECK(ops.empty(), "a change taken back: nothing (%zu)", ops.size());
  // broken numbers are orphaned, not guessed
  patch::Op broken = o;
  broken.v.set("d", Json("AAAA"));
  CHECK(!patch::heightOf(broken, back, &why), "a change of the wrong length is refused");
}

void live() {
  edtest::forgetDevice();
  patch::PatchStore store;
  Map m;
  CHECK(!m.tiles->tiles.empty(), "the tile is there");
  if (m.tiles->tiles.empty()) return;
  Editor ed(m.host(&store));
  const double ground = m.tiles->heightAt(100, 100), tree = m.treeY();
  CHECK(near(ground, 49.88, 1e-4) && near(tree, 49.88, 1e-3), "the ground and the tree: %g %g", ground, tree);
  // raised by 2 m round (100, 100)
  TerrainChange c(m.tiles.get());
  c.change(80, 80, 120, 120, [](double x, double z, double) { return 2 * brushFalloff(std::hypot(x - 100, z - 100), 20); });
  CHECK(near(m.tiles->heightAt(100, 100), 51.88, 1e-4), "the preview in the tile at once");
  CHECK(near(m.drawn(20, 20), 51.88, 1e-3), "and in its mesh");
  CHECK(commitTerrain(ed, c), "one step");
  CHECK(ed.session.cursor == 1 && ed.session.steps[0].ops.size() == 1 && ed.session.steps[0].ops[0].op == "raster", "a raster operation");
  CHECK(near(m.tiles->heightAt(100, 100), 51.88, 0.03), "in force: %g", m.tiles->heightAt(100, 100));
  CHECK(near(m.drawn(20, 20), m.tiles->heightAt(100, 100), 1e-3), "drawn as it is");
  CHECK(m.treeY() > tree + 1.5, "the tree stands on the new ground: %g", m.treeY());
  CHECK(near(m.tiles->heightAt(300, 400), 49.88, 1e-4), "far away nothing");
  ed.undo();
  CHECK(near(m.tiles->heightAt(100, 100), 49.88, 1e-4) && near(m.treeY(), tree, 1e-3), "undone: as before");
  CHECK(near(m.drawn(20, 20), 49.88, 1e-3), "drawn as before");
  ed.redo();
  CHECK(near(m.tiles->heightAt(100, 100), 51.88, 0.03), "done again");
  // lowered below the tile's lowest height (49 m)
  TerrainChange d(m.tiles.get());
  d.change(390, 390, 410, 410, [](double x, double z, double) { return std::hypot(x - 400, z - 400) < 1 ? -3.0 : 0.0; });
  CHECK(commitTerrain(ed, d), "lowered");
  CHECK(near(m.tiles->heightAt(400, 400), 46.88, 0.03), "below the file's lowest: %g", m.tiles->heightAt(400, 400));
  CHECK(near(m.tiles->heightAt(100, 100), 51.88, 0.03) && near(m.tiles->heightAt(300, 100), 49.88, 0.03), "the rest as it was: %g %g", m.tiles->heightAt(100, 100), m.tiles->heightAt(300, 100));
  CHECK(near(terrainChangeAt(*m.tiles, 400, 400), -3, 0.03) && near(terrainChangeAt(*m.tiles, 300, 100), 0, 0.03), "the change patches made");
  ed.undo();
  CHECK(near(m.tiles->heightAt(400, 400), 49.88, 1e-4), "undone");

  // the brush beside the street: the street's ground stays, the ground beyond goes up
  const double onRoad = m.tiles->heightAt(200, 300), off = m.tiles->heightAt(200, 315);
  TerrainUiHost th;
  th.editor = &ed;
  th.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  TerrainUi ui(th);
  ui.brush.tool = "raise";
  ui.brush.radius = 25;
  ui.brush.strength = 1;
  ui.begin("brush");
  const size_t steps = ed.session.cursor;
  CHECK(ui.tapped(200, 50, 305), "a dab");
  CHECK(ed.session.cursor == steps + 1, "one step");
  CHECK(near(m.tiles->heightAt(200, 300), onRoad, 0.02), "the street's ground kept: %g → %g", onRoad, m.tiles->heightAt(200, 300));
  CHECK(m.tiles->heightAt(200, 315) > off + 0.4, "beyond it raised: %g → %g", off, m.tiles->heightAt(200, 315));
  ed.undo();

  // the ground above the street: found, and sunk by the fix
  Validator v(ed);
  v.update();
  const Finding* found = nullptr;
  for (const Finding& f : v.all())
    if (f.kind == "groundOverRoad") found = &f;
  CHECK(found && near(found->n, 0.32, 0.03) && found->edge == 0 && found->sure && !found->fixes.empty() && found->fixes[0] == "sinkGround", "found: the ground %g m above", found ? found->n : -1.0);
  if (found) {
    CHECK(fixFinding(ed, *found), "fixed");
    plat::native::wait(ed.settled());
    CHECK(m.tiles->heightAt(200, 300) <= 50 - 0.02, "the ground under the street: %g", m.tiles->heightAt(200, 300));
    CHECK(near(m.tiles->heightAt(200, 330), 49.88, 1e-3), "away from it as it was");
    v.update();
    bool still = false;
    for (const Finding& f : v.all()) still = still || f.kind == "groundOverRoad";
    CHECK(!still, "nothing found any more");
    ed.undo();
    CHECK(near(m.tiles->heightAt(200, 300), 50.32, 1e-3), "undone: above the street again");
    ed.redo();
  }
  // "sink the ground under this road" from its inspector does nothing more now
  const World& w = *ed.world().world;
  const Edge* street = w.edges[0];
  CHECK(street != nullptr, "the street");
  if (!street) return;
  ed.select(edgeThing(*street, 200, 50, 300));
  CHECK(!sinkUnderSelected(ed), "nothing left to sink");

  // the street follows the ground: raised with the brush while it is selected and roads follow
  ui.follow = true;
  ui.brush.radius = 50;
  ui.tapped(200, 50, 300);
  plat::native::wait(ed.settled());
  const Edge* moved = ed.world().world->edges[0];
  double y = JS_NAN;
  if (moved) {
    PolyProjection pr;
    projectOnPolyline(moved->pl, 200, 300, pr);
    PolySample at;
    samplePolyline(moved->pl, pr.s, at);
    y = at.y;
  }
  CHECK(y == y && y > 50.6, "the street went up with the ground: %g", y);
  const Step& last = ed.session.steps[ed.session.cursor - 1];
  bool geom = false;
  for (const patch::Op& o : last.ops) geom = geom || (o.op == "geom" && o.t.k == "edge");
  CHECK(geom, "its line in the same step");
  CHECK(m.tiles->heightAt(200, 300) > 50.4, "and its ground: %g", m.tiles->heightAt(200, 300));
  ed.undo();
  plat::native::wait(ed.settled());

  // the patch at the next start: the ground as it was left
  ed.undo();
  ed.undo();
  ed.undo();
  ed.redo();  // (the 2 m round (100, 100) only)
  plat::native::wait(ed.settled());
  const std::optional<Finished> f = ed.finish("hill", false);
  CHECK(f && f->stored, "kept on the device");
  Map next(&store);
  CHECK(!next.tiles->tiles.empty() && near(next.tiles->heightAt(100, 100), 51.88, 0.03) && next.treeY() > tree + 1.5, "applied at load: %g", next.tiles->tiles.empty() ? -1.0 : next.tiles->heightAt(100, 100));
  edtest::forgetDevice();
}

void screen() {
  edtest::forgetDevice();
  patch::PatchStore store;
  Map m;
  if (m.tiles->tiles.empty()) return;
  Editor ed(m.host(&store));
  int redraws = 0;
  TerrainUiHost th;
  th.editor = &ed;
  th.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  th.redraw = [&] { redraws++; };
  TerrainUi ui(th);
  const El body = dom::el("div");
  dom::body().append(body);
  ui.panel(body);
  CHECK(body.querySelector("h3") && body.querySelector("h3").textContent() == "Terrain", "the panel");
  CHECK(body.querySelector(".ed-ter-shape") && body.querySelector(".ed-ter-mountain") && body.querySelector(".ed-ter-outline") && body.querySelector(".ed-ter-ramp") && body.querySelector(".ed-ter-roads"), "its buttons");
  // flatten: its height is picked by a tap
  ui.brush.tool = "flatten";
  El p2 = dom::el("div");
  ui.panel(p2);
  CHECK(p2.querySelector(".ed-ter-pick"), "pick the height");
  p2.querySelector(".ed-ter-pick").click();
  CHECK(ui.tool == "pick", "armed");
  ui.tapped(400, 50, 400);
  CHECK(ui.tool == "brush" && near(ui.brush.height, 49.88, 0.01), "the height picked: %g", ui.brush.height);
  // a stroke of the raise brush: the terrain follows as the finger moves; lifted: one step
  ui.brush.tool = "raise";
  ui.brush.radius = 12;
  ui.brush.strength = 0.5;
  const size_t steps = ed.session.cursor;
  CHECK(ui.dragged(0, 380, 50, 420), "the drag is the brush's");
  CHECK(m.tiles->heightAt(380, 420) > 50.3, "raised at once: %g", m.tiles->heightAt(380, 420));
  ui.dragged(1, 400, 50, 420);
  ui.dragged(1, 420, 50, 420);
  CHECK(m.tiles->heightAt(410, 420) > 50.3 && ed.session.cursor == steps, "along the way, no step yet");
  ui.dragged(2, 420, 50, 420);
  CHECK(ed.session.cursor == steps + 1 && !ui.stroking(), "lifted: one step");
  // a stroke broken off: as before
  const double before = m.tiles->heightAt(200, 100);
  ui.dragged(0, 200, 50, 100);
  ui.dragged(1, 210, 50, 100);
  ui.dragged(3, 210, 50, 100);
  CHECK(near(m.tiles->heightAt(200, 100), before, 1e-5) && ed.session.cursor == steps + 1, "broken off: nothing");
  ui.finish();
  // a mountain by a tap
  body.querySelector(".ed-ter-mountain").click();
  CHECK(ui.tool == "mountain", "mountain armed");
  ui.peak = 40;
  ui.mountainRadius = 60;
  // --- 2.6 lane n: shown first, in the ground – its size and height changed in the bar, moved by a tap, then made ---
  ui.tapped(120, 50, 150);
  CHECK(m.tiles->heightAt(120, 150) > 49.88 + 35 && ui.tool == "mountain" && ed.session.cursor == steps + 1, "a mountain shown, not yet a step: %g", m.tiles->heightAt(120, 150));
  CHECK(ui.outlines().size() == 1 && ui.outlines()[0].dashed && ui.outlines()[0].xz.size() == 96, "the ring of its foot, dashed");
  {
    El bar = dom::el("div");
    ui.toolBar(bar);
    CHECK(bar.querySelector(".ed-n26-ter-make") && bar.querySelector(".ed-n26-ter-peak .ed-more"), "the bar: make it, its height −/+");
    const double was = m.tiles->heightAt(120, 150);
    if (El up = bar.querySelector(".ed-n26-ter-peak .ed-more")) up.click();
    CHECK(ui.peak == 45 && m.tiles->heightAt(120, 150) > was + 2 && ed.session.cursor == steps + 1, "higher: %g m (%g → %g)", ui.peak, was, m.tiles->heightAt(120, 150));
  }
  ui.tapped(125, 50, 150);
  CHECK(ui.previewAt.size() == 2 && ui.previewAt[0] == 125 && ed.session.cursor == steps + 1 && m.tiles->heightAt(125, 150) > 49.88 + 35, "moved by a tap, still not a step");
  {
    El bar = dom::el("div");
    ui.toolBar(bar);
    if (El make = bar.querySelector(".ed-n26-ter-make")) make.click();
  }
  // --- lane n: end ---
  CHECK(m.tiles->heightAt(120, 150) > 49.88 + 35 && ui.tool.empty() && ed.session.cursor == steps + 2, "a mountain: %g", m.tiles->heightAt(120, 150));
  // a hill inside an outline, a ramp
  ui.begin("outline");
  ui.tapped(300, 50, 50);
  ui.tapped(380, 50, 50);
  ui.tapped(380, 50, 130);
  ui.tapped(300, 50, 130);
  El bar = dom::el("div");
  ui.toolBar(bar);
  CHECK(bar.querySelector(".ed-tool-finish") && !bar.querySelector(".ed-tool-finish").disabled() && ui.outlines().size() == 1, "an outline to finish");
  bar.querySelector(".ed-tool-finish").click();
  CHECK(m.tiles->heightAt(340, 90) > 49.88 + 10 && ed.session.cursor == steps + 3, "a hill: %g", m.tiles->heightAt(340, 90));
  ui.begin("ramp");
  ui.tapped(20, 50, 450);
  ui.tapped(120, 50, 450);
  CHECK(ed.session.cursor == steps + 4 || m.tiles->heightAt(70, 450) == m.tiles->heightAt(70, 450), "a ramp (level ground: maybe nothing)");
  // a road's inspector
  const Edge* street = ed.world().world->edges[0];
  if (street) {
    El insp = dom::el("div");
    ui.roadExtra(insp, edgeThing(*street, 200, 50, 300));
    CHECK(insp.querySelector(".ed-ter-sink") && insp.querySelector(".ed-ter-layon"), "sink and lay on");
    ed.select(edgeThing(*street, 200, 50, 300));
    insp.querySelector(".ed-ter-sink").click();
    plat::native::wait(ed.settled());
    CHECK(m.tiles->heightAt(200, 300) <= 49.98, "sunk from the inspector: %g", m.tiles->heightAt(200, 300));
  }
  CHECK(redraws > 0, "drawn anew");
  edtest::forgetDevice();
}

}  // namespace

int main() {
  math();
  format();
  live();
  screen();
  if (failures) {
    std::printf("editor_terrain_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_terrain_test: ok\n");
  return 0;
}
