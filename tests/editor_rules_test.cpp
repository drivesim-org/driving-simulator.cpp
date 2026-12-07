// SPDX-License-Identifier: AGPL-3.0-only
/**
 * World rules in the editor (lane H, N7 – src/editor/tools/rules_edit.cpp, src/ui/editor/rules*; docs/EDITOR.md 5.8):
 *
 *  - the editor on the test town: what a rule would change (the preview), a rule made – the roads of the world follow
 *    at once –, its value changed, undo and redo, taken away; a rule only inside an area; rules it refuses; Done, and
 *    the map read again with the finished patch: the rule holds at load;
 *  - the screen: "World rules" of the panel More, a card per rule, "New rule", its value one step less, where it
 *    holds, how many roads it changes and their marks on the picture, "Apply", the rule in force with − + and delete.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor_townmap.h"
#include "engine/engine.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "ui/editor/icons.h"
#include "ui/editor/rules.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using dom::El;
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

const std::vector<double> SQUARE = {40, 40, 160, 40, 160, 160, 40, 160};

/** how many roads of the world have that limit */
int limited(World& w, double limit) {
  int n = 0;
  for (const Edge* e : w.allEdges)
    if (e && e->maxF == limit && e->maxB == limit) n++;
  return n;
}

int roads(World& w) {
  int n = 0;
  for (const Edge* e : w.allEdges) n += e != nullptr;
  return n;
}

patch::RuleScope residential() {
  patch::RuleScope s;
  s.cls = {RESIDENTIAL};
  s.urban = 1;
  return s;
}

std::string wordsOf(const El& e) { return e ? e.textContent() : std::string("(none)"); }

void editing() {
  edtest::forgetDevice();
  patch::PatchStore store;
  std::string stored;
  {
    TownMap m;
    Editor ed(m.host(&store));
    World& w = m.map->world;
    const int all = roads(w);
    CHECK(all > 5 && limited(w, 50) == all, "the town: %d streets of 50", all);
    // what it would change: every street; nothing as long as it is not applied
    const std::vector<patch::RulePlace> would = ed.rulePreview("limit", 30, residential());
    CHECK(static_cast<int>(would.size()) == all && would[0].was == 50 && would[0].now == 30 && limited(w, 50) == all, "the preview: %zu roads", would.size());
    CHECK(ed.rulePreview("limit", 50, residential()).empty(), "the usual value changes nothing");
    patch::RuleScope rural;
    rural.urban = 0;
    CHECK(ed.rulePreview("limit", 70, rural).empty(), "out of town there is nothing");
    // rules it refuses
    patch::RuleScope nowhere;
    nowhere.area = "p-nothing0000000:1";
    CHECK(!ed.addRule("gen.nothing", 1, {}) && !ed.addRule("limit", 500, {}) && !ed.addRule("limit", 30, nowhere) && ed.session.empty(), "no such rule, no such value, no such area");
    // made: the world follows
    CHECK(ed.addRule("limit", 30, residential()) && ed.session.cursor == 1, "a rule: one step");
    plat::native::wait(ed.settled());
    CHECK(limited(w, 30) == all && ed.worldRules().list.size() == 1, "every street is 30 now: %d", limited(w, 30));
    const std::string first = ed.worldRules().list[0].p;
    CHECK(first.rfind(ed.session.id + ":", 0) == 0 && ed.worldRules().list[0].mine, "a rule of the work in progress: %s", first.c_str());
    // its value changed
    CHECK(ed.setRule(first, 20) && !ed.setRule("p-x:1", 20), "changed (a rule that is not there: not)");
    plat::native::wait(ed.settled());
    CHECK(limited(w, 20) == all && ed.worldRules().list.size() == 1 && ed.worldRules().list[0].v == 20 && ed.worldRules().list[0].p != first, "20 now – written anew in its place");
    CHECK(!ed.setRule(ed.worldRules().list[0].p, 20), "the same value is no change");
    // undo, redo
    ed.undo();
    plat::native::wait(ed.settled());
    CHECK(limited(w, 30) == all, "undone: 30 again (%d)", limited(w, 30));
    ed.undo();
    plat::native::wait(ed.settled());
    CHECK(limited(w, 50) == all && ed.worldRules().list.empty(), "undone: as the map has it (%d)", limited(w, 50));
    ed.redo();
    ed.redo();
    plat::native::wait(ed.settled());
    CHECK(limited(w, 20) == all, "done again: 20");
    // taken away
    CHECK(ed.removeRule(ed.worldRules().list[0].p), "taken away");
    plat::native::wait(ed.settled());
    CHECK(limited(w, 50) == all && ed.worldRules().list.empty(), "as the map has it again");
    // only inside an area: the three streets whose middles lie in the square
    CHECK(ed.addArea(SQUARE, Json::makeObject()), "an area");
    patch::RuleScope inside;
    inside.area = ed.areas()[0].p;
    CHECK(ed.rulePreview("limit", 40, inside).size() == 3, "three roads in the area: %zu", ed.rulePreview("limit", 40, inside).size());
    CHECK(ed.addRule("limit", 40, inside), "a rule in the area");
    plat::native::wait(ed.settled());
    CHECK(limited(w, 40) == 3 && limited(w, 50) == all - 3, "the area's streets 40, the others 50");
    const std::optional<Finished> f = ed.finish("Forty", false);
    CHECK(f && f->doc->ops.size() == 2 && f->doc->ops[1].op == "rule" && f->doc->ops[1].k == "limit" && patch::scopeFrom(f->doc->ops[1].more.at("in")).area == inside.area,
          "the patch: the area and the rule (%zu operations)", f ? f->doc->ops.size() : 0);
    if (f) stored = f->doc->id;
  }
  // the map read again with the patch: the rule holds as it loads
  {
    TownMap m(&store);
    CHECK(limited(m.map->world, 40) == 3, "at load: %d roads of 40", limited(m.map->world, 40));
    CHECK(m.set->rules().list.size() == 1 && m.set->rules().list[0].p.rfind(stored + ":", 0) == 0, "the rule of the stored patch");
  }
}

void screen() {
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  World& w = m.map->world;
  const int all = roads(w);
  const El ui = dom::el("div"), canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const std::shared_ptr<Camera> camera = perspectiveCamera(60, 2, 0.1, 3000);
  std::unique_ptr<Shell> shell;
  std::unique_ptr<RulesUi> rules;
  RulesHost rh;
  rh.editor = &ed;
  rh.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  rh.redraw = [&] { shell->refresh(); };
  rh.goTo = [&](double x, double z) { shell->lookAt(x, z); };
  rules = std::make_unique<RulesUi>(rh);
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [](double, double) { return 100.0; };
  host.more.push_back(ShellMore{"rules", "ed.rules.title", [&] { shell->openPanel("rules"); }});
  host.panels["rules"] = [&](const El& into) { rules->panel(into); };
  host.outlines = [&] { return rules->outlines(); };
  shell = std::make_unique<Shell>(host);
  shell->open(100, 100, 100);
  shell->view.setTop(true);
  shell->frame(*camera);

  shell->moreBtn.click();
  const El entry = shell->panel.querySelector(".ed-more-entry");
  CHECK(entry && wordsOf(entry) == "World rules" && entry.querySelector(".ed-icon").dataset("icon") == "rules" && std::string(iconPath("rules")).size() > 10, "the entry of the panel More");
  if (entry) entry.click();
  CHECK(shell->panel.querySelectorAll(".ed-rule").size() == patch::ruleDefs().size(), "a card per rule");
  const El limit = shell->panel.querySelector(".ed-rule[data-rule=\"limit\"]");
  CHECK(limit && wordsOf(limit).find("Speed limit without a sign") != std::string::npos && wordsOf(limit).find("50 km/h in town") != std::string::npos, "the limit's card: %s", wordsOf(limit).c_str());
  if (!limit) return;
  limit.querySelector(".ed-rule-new").click();
  El draft = shell->panel.querySelector(".ed-rule[data-rule=\"limit\"] .ed-rule-draft");
  CHECK(draft && rules->draftKey == "limit" && rules->draftValue == 50 && wordsOf(draft.querySelector(".ed-rule-now")) == "50 km/h", "the draft begins with the usual value");
  CHECK(wordsOf(draft.querySelector(".ed-rule-changes")) == "Roads it changes now: 0" && rules->outlines().empty(), "the usual value changes nothing");
  draft.querySelector(".ed-rule-less").click();
  draft = shell->panel.querySelector(".ed-rule[data-rule=\"limit\"] .ed-rule-draft");
  CHECK(rules->draftValue == 40 && wordsOf(draft.querySelector(".ed-rule-changes")) == "Roads it changes now: " + std::to_string(all), "one step less: 40, every street: %s", wordsOf(draft.querySelector(".ed-rule-changes")).c_str());
  CHECK(static_cast<int>(rules->outlines().size()) == all && rules->outlines()[0].pin && rules->outlines()[0].cls == "rule", "marked on the picture");
  // out of town: nothing; in town only again
  draft.querySelector(".ed-rule-where [data-urban=\"0\"]").click();
  draft = shell->panel.querySelector(".ed-rule[data-rule=\"limit\"] .ed-rule-draft");
  CHECK(rules->draftScope.urban == 0 && rules->places.empty(), "out of town: no street");
  draft.querySelector(".ed-rule-where [data-urban=\"1\"]").click();
  draft = shell->panel.querySelector(".ed-rule[data-rule=\"limit\"] .ed-rule-draft");
  draft.querySelector(".ed-rule-classes [data-cls=\"residential\"]").click();
  draft = shell->panel.querySelector(".ed-rule[data-rule=\"limit\"] .ed-rule-draft");
  CHECK(rules->draftScope.cls == std::vector<int>{RESIDENTIAL} && static_cast<int>(rules->places.size()) == all, "residential streets in town");
  draft.querySelector(".ed-rule-apply").click();
  plat::native::wait(ed.settled());
  CHECK(rules->draftKey.empty() && limited(w, 40) == all && ed.session.cursor == 1, "applied: every street is 40");
  const El item = shell->panel.querySelector(".ed-rule[data-rule=\"limit\"] .ed-rule-item");
  CHECK(item && wordsOf(item).find("40 km/h · In town · Residential street") == 0, "the rule in force: %s", wordsOf(item).c_str());
  if (!item) return;
  item.querySelector(".ed-rule-more").click();
  plat::native::wait(ed.settled());
  CHECK(limited(w, 50) == all && ed.worldRules().list[0].v == 50, "one step more: 50");
  shell->panel.querySelector(".ed-rule[data-rule=\"limit\"] .ed-rule-delete").click();
  plat::native::wait(ed.settled());
  CHECK(ed.worldRules().list.empty() && !shell->panel.querySelector(".ed-rule-item"), "deleted");
  // the taper says its angle too
  shell->panel.querySelector(".ed-rule[data-rule=\"gen.taper\"] .ed-rule-new").click();
  CHECK(wordsOf(shell->panel.querySelector(".ed-rule-angle")) == "Angle for one lane: 22°", "4 m: %s", wordsOf(shell->panel.querySelector(".ed-rule-angle")).c_str());
  shell->panel.querySelector(".ed-rule-cancel").click();
  CHECK(rules->draftKey.empty(), "cancelled");
  // the changes list names the rule
  shell->changesBtn.click();
  CHECK(wordsOf(shell->panel).find("World rule") != std::string::npos, "the list of changes: %s", wordsOf(shell->panel).c_str());
}

}  // namespace

int main() {
  editing();
  screen();
  if (failures) {
    std::printf("%d failures\n", failures);
    return 1;
  }
  std::printf("editor_rules_test: all passed\n");
  return 0;
}
