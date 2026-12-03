// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Areas with rules (lane C, S7 – src/patch/arearules, the applier, src/editor/tools/area*,
 * src/ui/editor/areas*; docs/EDITOR.md 5.7):
 *
 *  - the registry: the areas of a set of patches, without those a later operation deleted; a factor by place;
 *  - the applier: a zone's limit on the roads inside, the lights' rate, "no trees" on a tile's list, an area
 *    deleted again; an area made and deleted in one patch folds away;
 *  - the editor on the test town: an area drawn round the middle junction, its rules changed (the roads and the
 *    lights of the world follow, undo), the zone's signs where roads cross its edge, deleted; Done and the map
 *    loaded again; an area of a finished patch changed from a new session;
 *  - the screen: "Areas and rules" of the panel More, "New area" and its bar, corners by taps, the outline over
 *    the picture, the inspector's rows.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/area.h"
#include "editor_townmap.h"
#include "engine/engine.h"
#include "patch/arearules.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "ui/editor/areas.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using dom::El;
using edtest::BUILT;
using edtest::TownMap;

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

/** a square round the town's middle junction (100, 100): the three streets that meet there have their middles in it */
const std::vector<double> SQUARE = {40, 40, 160, 40, 160, 160, 40, 160};

patch::Op areaOp(const std::string& id, const std::vector<double>& ring, const char* rule) {
  patch::Op o;
  o.op = "area";
  o.id = id;
  o.p = ring;
  Json::parse(rule, o.rule);
  return o;
}

std::shared_ptr<patch::PatchDoc> docOf(const std::string& id, std::vector<patch::Op> ops) {
  auto d = std::make_shared<patch::PatchDoc>();
  d->id = id;
  d->base.push_back(patch::Base{"", BUILT, ""});
  d->ops = std::move(ops);
  patch::describe(*d);
  return d;
}

int zoned(World& w, double zone) {
  int n = 0;
  for (const Edge* e : w.edges)
    if (e && e->zone == zone) n++;
  return n;
}

void registry() {
  CHECK(outlineOk(SQUARE) && !outlineOk({0, 0, 10, 0}) && !outlineOk({0, 0, 10, 0, 10, 0}) && !outlineOk({0, 0, 1, 0, 1, 1}), "what an outline is");
  double x = 0, z = 0;
  patch::ringMiddle(SQUARE, x, z);
  CHECK(x == 100 && z == 100 && patch::ringArea(SQUARE) == 14400, "its middle and its size");
  patch::PatchSet set;
  set.add(docOf("p-areas0000000001", {areaOp("a1", SQUARE, "{\"traffic\":0.5,\"zone\":30}"), areaOp("a2", {0, 0, 20, 0, 20, 20, 0, 20}, "{\"traffic\":0}")}));
  patch::Op del;
  del.op = "del";
  del.t.k = "area";
  del.t.p = "p-areas0000000001:a2";
  set.add(docOf("p-areas0000000002", {del, areaOp("b1", {90, 90, 110, 90, 110, 110, 90, 110}, "{\"traffic\":2}")}), true);
  const std::vector<patch::AreaRule> list = patch::areaRulesOf(set);
  CHECK(list.size() == 2 && list[0].p == "p-areas0000000001:a1" && list[1].p == "p-areas0000000002:b1" && list[1].mine && !list[0].mine, "the areas, without the deleted one: %zu", list.size());
  patch::AreaRules rules;
  CHECK(rules.sync(set) && !rules.sync(set), "made anew only when the set changed");
  CHECK(rules.factor("traffic", 50, 50) == 0.5 && rules.factor("traffic", 100, 100) == 2 && rules.factor("traffic", 10, 10) == 1 && rules.factor("people", 100, 100) == 1, "a factor by place: the later area wins, none: 1");
  CHECK(areaNumbers(list[0].rule) == "30 · ×0.5" && areaNumbers(list[1].rule) == "×2", "an area's numbers: %s", areaNumbers(list[0].rule).c_str());
  // made and deleted in one patch: nothing
  std::vector<patch::Op> ops = {areaOp("a1", SQUARE, "{}")};
  patch::Op gone;
  gone.op = "del";
  gone.t.k = "area";
  gone.t.p = "p-session00000001:a1";
  ops.push_back(gone);
  ops.push_back(areaOp("a2", SQUARE, "{\"zone\":30}"));
  patch::compact(ops);
  CHECK(ops.size() == 1 && ops[0].op == "area" && ops[0].id == "a2", "an area written anew folds into one: %zu", ops.size());
}

void applier() {
  // the roads and the lights of an area, as the map loads
  edtest::forgetDevice();
  {
    patch::PatchStore store;
    store.put(*docOf("p-areas0000000003", {areaOp("a1", SQUARE, "{\"zone\":20,\"out\":0,\"urban\":true,\"roadworks\":0}")}), "");
    TownMap m(&store);
    CHECK(zoned(m.map->world, 20) == 3, "three roads in the zone: %d", zoned(m.map->world, 20));
    for (const Edge* e : m.map->world.edges)
      if (e && e->zone == 20) CHECK(e->maxF == 20 && e->maxB == 20 && (e->flags & EF_URBAN) != 0, "a zone's road has its limit and is built-up");
    CHECK(m.record().out && *m.record().out == 0, "the lights in it never fail");
    for (const Edge* e : m.map->world.edges) CHECK(!e || e->works == (e->zone == 20 ? 0 : 1), "no road works on the roads of the area, as everywhere outside");
    CHECK(m.set->count(patch::OpState::Applied) == 1, "applied: %s", m.set->reportText().c_str());
  }
  // … and deleted by the player's own patch: the map as it is
  {
    patch::PatchStore store;
    store.put(*docOf("p-areas0000000003", {areaOp("a1", SQUARE, "{\"zone\":20}")}), "");
    patch::Op del;
    del.op = "del";
    del.t.k = "area";
    del.t.p = "p-areas0000000003:a1";
    patch::Op none = del;
    none.t.p = "p-areas0000000003:a9";
    store.put(*docOf("p-areas0000000004", {del, none}), "");
    TownMap m(&store);
    CHECK(zoned(m.map->world, 20) == 0, "the area is gone: no zone");
    CHECK(m.set->count(patch::OpState::Applied) == 1 && m.set->count(patch::OpState::Orphaned) == 1 && m.set->count(patch::OpState::Obsolete) == 1, "the del applied, the one that names no area orphaned: %s", m.set->reportText().c_str());
  }
  edtest::forgetDevice();
  // no trees: the west tile's two trees stand at (180, 100) and (220, 100)
  {
    patch::PatchStore store;
    store.put(*docOf("p-areas0000000005", {areaOp("a1", {170, 90, 200, 90, 200, 110, 170, 110}, "{\"trees\":0}")}), "");
    // (the small map of editor_place.h has another build: the area needs no number of it)
    edtest::Place p(&store);
    CHECK(p.trees(p.west()) == 1, "one of the two trees stood in the area: %zu left", p.trees(p.west()));
    CHECK(p.set->count(patch::OpState::Applied) == 1, "applied");
  }
  edtest::forgetDevice();
}

void editing() {
  edtest::forgetDevice();
  patch::PatchStore store;
  std::string stored;
  {
    TownMap m;
    Editor ed(m.host(&store));
    World& w = m.map->world;
    CHECK(roadsIn(w, SQUARE).size() == 3, "the roads the square reaches: %zu", roadsIn(w, SQUARE).size());
    CHECK(!ed.addArea({0, 0, 10, 0}, Json()) && ed.addArea(SQUARE, Json::makeObject()), "an area made");
    CHECK(ed.selected && ed.selected->kind == "area" && ed.selected->editable() && ed.selected->x == 100 && ed.selected->z == 100 && ed.areas().size() == 1, "selected, in the middle of its outline");
    const std::string first = ed.selected->ref.p;
    // its zone: the roads follow
    CHECK(ed.setAreaRule("zone", Json(30)) && ed.selected && ed.selected->ref.p != first && ed.areas().size() == 1, "its zone set: written anew, still one area");
    plat::native::wait(ed.settled());
    CHECK(zoned(w, 30) == 3, "the roads inside are a zone 30: %d", zoned(w, 30));
    CHECK(!ed.setAreaRule("zone", Json(30)), "the same again is no change");
    // the lights in it
    CHECK(ed.setAreaRule("out", Json(0)), "its lights never fail");
    plat::native::wait(ed.settled());
    CHECK(m.record().out && *m.record().out == 0 && zoned(w, 30) == 3, "the controller's record says so");
    CHECK(ed.setAreaRule("out", Json()), "… as everywhere again");
    plat::native::wait(ed.settled());
    CHECK(!m.record().out && !ed.selected->record.at("rule").has("out"), "the rule is gone");
    // undo, redo
    ed.undo();
    ed.undo();
    ed.undo();
    plat::native::wait(ed.settled());
    CHECK(zoned(w, 30) == 0 && ed.areas().size() == 1 && ed.areas()[0].p == first, "undone: the area without a rule, no zone");
    ed.redo();
    plat::native::wait(ed.settled());
    CHECK(zoned(w, 30) == 3 && ed.selectArea(ed.areas()[0].p), "done again");

    // the zone's signs: the east–west street crosses the edge twice, the street from the south once
    const std::vector<ZoneSign> signs = zoneSigns(w, SQUARE, ed.selected->record.at("rule"));
    int begin = 0, end = 0;
    for (const ZoneSign& s : signs) {
      begin += s.plates[0] == "274.1";
      end += s.plates[0] == "274.2";
    }
    CHECK(signs.size() == 6 && begin == 3 && end == 3, "six signs: %zu (%d in, %d out)", signs.size(), begin, end);
    // (those who drive east into the zone at x = 40 find its sign on their right – south of the street – before the edge)
    bool west = false;
    for (const ZoneSign& s : signs) west = west || (s.plates[0] == "274.1" && s.x == 37 && s.z > 100 && std::abs(s.yaw - 1.5708) < 1e-3);
    CHECK(west, "the sign for those coming from the west");
    Json none;
    Json::parse("{\"urban\":true}", none);
    CHECK(zoneSigns(w, SQUARE, none).empty(), "no zone: no signs");
    Json walk;
    Json::parse("{\"zone\":7}", walk);
    CHECK(zoneSigns(w, SQUARE, walk)[0].plates[0].rfind("325.", 0) == 0, "walking pace: its own signs");
    const size_t steps = ed.session.cursor;
    CHECK(ed.placeZoneSigns() == 6 && ed.session.cursor == steps + 1 && ed.session.steps.back().ops.size() == 6 && ed.selected && ed.selected->kind == "area", "put up in one step; the area stays selected");

    // Done: one area, six signs
    const std::optional<Finished> f = ed.finish("Zone 30", false);
    CHECK(f && f->doc->ops.size() == 7 && f->doc->ops[0].op == "area" && f->doc->ops[0].rule.at("zone").number == 30, "the patch: %zu operations", f ? f->doc->ops.size() : 0);
    if (!f) return;
    stored = f->doc->id;
    CHECK(zoned(w, 30) == 3, "the finished patch applies");

    // from a new session: the finished patch's area gets another zone – and goes
    CHECK(ed.areas().size() == 1 && ed.selectArea(ed.areas()[0].p) && ed.setAreaRule("zone", Json(20)), "another zone for the stored area");
    plat::native::wait(ed.settled());
    CHECK(zoned(w, 20) == 3 && zoned(w, 30) == 0 && ed.areas().size() == 1 && ed.areas()[0].p.rfind(ed.session.id, 0) == 0, "the roads follow; the area is the session's now");
    CHECK(ed.removeArea() && !ed.selected && ed.areas().empty(), "deleted");
    plat::native::wait(ed.settled());
    CHECK(zoned(w, 20) == 0 && zoned(w, 30) == 0, "no zone any more");
    const std::optional<Finished> g = ed.finish("Zone away", false);
    CHECK(g && g->doc->ops.size() == 1 && g->doc->ops[0].op == "del" && g->doc->ops[0].t.p.rfind(stored, 0) == 0, "the second patch: the first one's area deleted (%zu operations)", g ? g->doc->ops.size() : 0);
  }
  // loaded again: both patches – the zone made, and taken away
  {
    TownMap again(&store);
    CHECK(zoned(again.map->world, 30) == 0 && again.set->patches.size() == 2, "loaded again with both");
    store.setOn(store.list[1].id, false);
    TownMap first(&store);
    CHECK(zoned(first.map->world, 30) == 3, "with the first alone: the zone");
  }
  edtest::forgetDevice();
}

std::string wordsOf(const El& e) { return e ? e.textContent() : std::string("(none)"); }

void screen() {
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  const El ui = dom::el("div"), canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const std::shared_ptr<Camera> camera = perspectiveCamera(60, 2, 0.1, 3000);
  std::unique_ptr<Shell> shell;
  std::unique_ptr<AreasPanel> areas;
  AreasHost ah;
  ah.editor = &ed;
  ah.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  ah.redraw = [&] {
    if (areas->drawing) shell->openPanel("");
    else shell->refresh();
  };
  ah.goTo = [&](double x, double z) { shell->lookAt(x, z); };
  areas = std::make_unique<AreasPanel>(ah);
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [](double, double) { return 100.0; };
  host.more.push_back(ShellMore{"area", "ed.area.title", [&] { shell->openPanel("areas"); }});
  host.panels["areas"] = [&](const El& into) { areas->panel(into); };
  host.inspectors["area"] = [&](const El& into, const Thing& thing) { areas->inspector(into, thing); };
  host.placeTap = [&](double x, double y, double z) { return areas->tapped(x, y, z); };
  host.toolBar = [&](const El& into) { areas->toolBar(into); };
  host.outlines = [&] { return areas->outlines(); };
  shell = std::make_unique<Shell>(host);
  shell->open(100, 100, 100);
  shell->view.setTop(true);
  shell->frame(*camera);

  // More → Areas and rules → New area
  shell->moreBtn.click();
  const El entry = shell->panel.querySelector(".ed-more-entry");
  CHECK(entry && wordsOf(entry) == "Areas and rules" && entry.querySelector(".ed-icon").dataset("icon") == "area", "the entry of the panel More");
  if (entry) entry.click();
  CHECK(!shell->panel.hidden() && wordsOf(shell->panel).find("No areas yet") != std::string::npos, "the panel, with no areas");
  CHECK(shell->tool.hidden(), "no tool is armed");
  shell->panel.querySelector(".ed-area-new").click();
  CHECK(areas->drawing && shell->panel.hidden() && !shell->tool.hidden() && wordsOf(shell->tool).find("Tap the corners of the area") == 0 && shell->hint.hidden(), "drawing: the tool's bar says what the taps do");
  CHECK(shell->tool.querySelector(".ed-tool-finish").disabled() && shell->tool.querySelector(".ed-tool-back").disabled(), "nothing to finish or take back yet");
  // a tap on the picture is a corner (the middle of the picture: where the view looks)
  for (const char* type : {"pointerdown", "pointerup"}) {
    dom::Event e;
    e.type = type;
    e.clientX = 400;
    e.clientY = 200;
    e.pointerId = 1;
    e.pointerType = "touch";
    dom::native::dispatch(std::string(type) == "pointerdown" ? shell->touch : dom::window(), e);
  }
  CHECK(areas->points.size() == 2 && std::abs(areas->points[0] - 100) < 1 && std::abs(areas->points[1] - 100) < 1 && !ed.selected, "the tap is a corner, not a selection: %zu numbers (%.1f, %.1f)", areas->points.size(), areas->points.empty() ? 0 : areas->points[0], areas->points.size() > 1 ? areas->points[1] : 0);
  shell->tool.querySelector(".ed-tool-back").click();
  CHECK(areas->points.empty(), "taken back");
  // the corners of the square
  for (size_t i = 0; i + 1 < SQUARE.size(); i += 2) areas->tapped(SQUARE[i], 100, SQUARE[i + 1]);
  areas->tapped(SQUARE[6], 100, SQUARE[7]);
  CHECK(areas->points.size() == 8, "four corners (the same place twice is one)");
  shell->frame(*camera);
  CHECK(shell->outlineLayer.get("innerHTML").find("<polygon class='on'") != std::string::npos && shell->outlineLayer.get("innerHTML").find("<circle") != std::string::npos, "the outline is drawn over the picture, its corners marked");
  // too few corners is no area
  {
    AreasPanel few(ah);
    few.begin();
    few.tapped(0, 0, 0);
    few.tapped(10, 0, 0);
    CHECK(!few.finish() && few.drawing && few.message == "An area needs at least three corners", "two corners: %s", few.message.c_str());
    few.cancel();
    areas->drawing = true;
  }
  shell->refresh();
  shell->tool.querySelector(".ed-tool-finish").click();
  CHECK(!areas->drawing && shell->tool.hidden() && ed.selected && ed.selected->kind == "area", "finished: the area is made and selected");

  // its inspector: the rules as rows
  CHECK(!shell->inspector.hidden() && wordsOf(shell->inspector).find("Area") == 0 && wordsOf(shell->inspector.querySelector(".ed-area-facts")) == "14400 m² · Roads inside: 3", "the inspector: %s", wordsOf(shell->inspector.querySelector(".ed-area-facts")).c_str());
  const auto rule = [&](const char* name) { return shell->inspector.querySelector(std::string(".ed-area-rule[data-rule=\"") + name + "\"]"); };
  CHECK(rule("zone") && rule("zone").querySelectorAll(".ed-choice").size() == 6 && rule("zone").querySelectorAll(".ed-choice")[0].matches(".on") && wordsOf(rule("zone").querySelector("label")) == "Zone", "the zone's row");
  CHECK(shell->inspector.querySelector(".ed-area-signs").disabled(), "no zone: no signs to put up");
  rule("zone").querySelectorAll(".ed-choice")[1].click();
  plat::native::wait(ed.settled());
  CHECK(zoned(m.map->world, 30) == 3 && rule("zone").querySelectorAll(".ed-choice")[1].matches(".on") && wordsOf(shell->inspector.querySelector(".ed-head")).find("30") != std::string::npos, "zone 30: the roads, the button, the heading");
  rule("traffic").querySelectorAll(".ed-choice")[2].click();
  CHECK(ed.selected->record.at("rule").at("traffic").number == 0.5 && wordsOf(rule("traffic").querySelector(".ed-choice.on")) == "Less", "less traffic");
  rule("urban").querySelectorAll(".ed-choice")[1].click();
  plat::native::wait(ed.settled());
  CHECK(ed.selected->record.at("rule").at("urban").boolean && wordsOf(rule("urban").querySelector(".ed-choice.on")) == "Yes", "built-up");
  // who may not use its roads
  CHECK(shell->inspector.querySelectorAll(".ed-area-no .ed-choice").size() == 6 && wordsOf(shell->inspector.querySelector(".ed-area-no .ed-choice")) == "No pedestrians", "the switches of who may not use the roads");
  shell->inspector.querySelector(".ed-area-no .ed-choice").click();
  shell->inspector.querySelector(".ed-area-no .ed-choice[data-no=\"4\"]").click();
  plat::native::wait(ed.settled());
  {
    int closed = 0;
    for (const Edge* e : m.map->world.edges)
      if (e && e->no == (NO_PEDESTRIAN | NO_HGV)) closed++;
    CHECK(closed == 3 && ed.selected->record.at("rule").at("no").number == 36 && shell->inspector.querySelector(".ed-area-no .ed-choice").getAttribute("aria-checked") == "true", "no pedestrians, no lorries on the three roads: %d", closed);
  }
  shell->inspector.querySelector(".ed-area-no .ed-choice").click();
  shell->inspector.querySelector(".ed-area-no .ed-choice[data-no=\"4\"]").click();
  plat::native::wait(ed.settled());
  CHECK(!ed.selected->record.at("rule").has("no"), "both switched off: the rule is gone");
  shell->inspector.querySelector(".ed-area-trees").click();
  CHECK(ed.selected->record.at("rule").at("trees").number == 0 && shell->inspector.querySelector(".ed-area-trees").getAttribute("aria-checked") == "true", "no trees");
  // the signs
  shell->inspector.querySelector(".ed-area-signs").click();
  CHECK(wordsOf(shell->inspector.querySelector(".ed-message")) == "Signs put up: 6", "the zone's signs: %s", wordsOf(shell->inspector.querySelector(".ed-message")).c_str());
  // the list
  shell->moreBtn.click();
  shell->panel.querySelector(".ed-more-entry").click();
  const std::vector<El> items = shell->panel.querySelectorAll(".ed-area-item");
  CHECK(items.size() == 1 && items[0].matches(".on") && wordsOf(items[0]) == "Area · 30 · ×0.5 · 14400 m²", "the list: %s", items.empty() ? "" : wordsOf(items[0]).c_str());
  ed.select(std::nullopt);
  shell->frame(*camera);
  CHECK(shell->outlineLayer.get("innerHTML").find("<polygon class=''") != std::string::npos, "an area that is not selected is drawn plain");
  shell->panel.querySelector(".ed-area-item").click();
  CHECK(ed.selected && ed.selected->kind == "area" && shell->focus()[0] == 100, "picked from the list");
  // delete
  shell->inspector.querySelector(".ed-area-delete").click();
  plat::native::wait(ed.settled());
  CHECK(!ed.selected && ed.areas().empty() && zoned(m.map->world, 30) == 0, "deleted: no area, no zone");
  shell->frame(*camera);
  CHECK(shell->outlineLayer.get("innerHTML").empty(), "nothing is drawn any more");
  areas.reset();
  shell.reset();
  ui.remove();
  canvas.remove();
}

}  // namespace

int main() {
  registry();
  applier();
  editing();
  screen();
  edtest::forgetDevice();
  if (failures) {
    std::printf("editor_area_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_area_test: ok\n");
  return 0;
}
