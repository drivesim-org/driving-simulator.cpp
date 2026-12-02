// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The things that stand in the world, many at a time (slice S3 – docs/EDITOR.md 4.4, 4.7, 4.8),
 * on the small map of editor_things.h:
 *
 *  - found: near a place, inside an outline, like another one; several selected (a tap adds or
 *    takes away), and still the same things after a step made the tiles anew;
 *  - changed together (each from what it has), moved together (also into the next tile),
 *    deleted together – each one step, undone as one; a plate replaced on every sign that has it;
 *  - hidden for now: gone in the editor, there in the game, kept in the patch;
 *  - copied and put down; repeated along a line and as rows;
 *  - a wood into an outline: scattered evenly, the same for the same seed, none in the road;
 *  - the screen: every kind to add, a box and a lasso drawn on the picture, the inspector of
 *    several things, the list of the things here, a wood drawn, copies along a line.
 */
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>

#include "editor/pick.h"
#include "editor/schema.h"
#include "editor/tools/object.h"
#include "editor_things.h"
#include "engine/engine.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "ui/editor/library.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

size_t count(LoadedTile& t, const std::string& kind) {
  size_t n = 0;
  for (const TileObject& o : t.header.objects) n += o.k == kind ? 1 : 0;
  return n;
}

bool objectAt(LoadedTile& t, const std::string& kind, double x, double z) {
  for (const TileObject& o : t.header.objects)
    if (o.k == kind && std::abs(o.x - x) < 0.02 && std::abs(o.z - z) < 0.02) return true;
  return false;
}

std::vector<float> treesOf(LoadedTile& t) {
  const SectionArray* a = t.data.get("trees");
  return a ? a->f32 : std::vector<float>();
}

void many() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const PickWorld w = ed.world();
  // --- found ---
  std::vector<Thing> near = thingsNear(w, {}, 140, 100, 60);
  CHECK(near.size() == 3 && near[0].kind == "object" && near[1].kind != "object" && near[2].kind != near[1].kind, "near the lamp: itself first, then the sign and a tree (%zu)", near.size());
  PickFilter noTrees;
  noTrees.trees = false;
  CHECK(thingsNear(w, noTrees, 140, 100, 60).size() == 2 && thingsNear(w, {}, 140, 100, 1000).size() == 7, "by layer; everything: two signs, a lamp, two trees, two cars");
  const std::vector<double> row = {90, 90, 230, 90, 230, 110, 90, 110};
  std::vector<Thing> in = thingsInArea(w, {}, row);
  CHECK(in.size() == 4 && thingsInArea(w, {}, {0, 0, 10, 0, 10, 10}).empty(), "inside an outline: %zu", in.size());
  CHECK(ed.tap(above(180, 100), DOWN) && ed.selected->kind == "tree", "a tree");
  CHECK(thingsLike(w, *ed.selected).size() == 1 && likeness(*ed.selected) == "kind 0", "the only broadleaf tree");
  CHECK(ed.tap(above(150, 296.1), DOWN) && thingsLike(w, *ed.selected).size() == 1 && thingsLike(w, *ed.selected)[0].label == "205" && thingsLike(w, *ed.selected, 5).size() == 1, "the only give-way sign");
  // --- several selected ---
  ed.adding = true;
  CHECK(ed.tap(above(180, 100), DOWN) && ed.others.size() == 1 && ed.selected->kind == "tree" && ed.all().size() == 2, "a tap adds");
  CHECK(ed.tap(above(220, 100), DOWN) && ed.all().size() == 3, "and another");
  CHECK(ed.tap(above(150, 296.1), DOWN) && ed.all().size() == 2 && ed.selected->kind == "tree", "a tap on a selected thing takes it away");
  CHECK(ed.tap(above(400, 400), DOWN) && ed.all().size() == 2, "the ground adds nothing");
  ed.adding = false;
  // --- changed together: each from what it has ---
  const std::vector<float> before = treesOf(p.west());
  CHECK(setThings(ed, chosen(ed), "h", Json(2), true), "both two metres higher");
  CHECK(treesOf(p.west())[3] == before[3] + 2 && treesOf(p.west())[8] == before[8] + 2 && ed.session.cursor == 1 && ed.session.steps[0].ops.size() == 2 && ed.session.steps[0].what == "2", "each from its own height, one step");
  refreshChosen(ed);
  CHECK(chosen(ed).size() == 2 && chosen(ed)[0].record.at("h").number == before[8] + 2 && ed.others[0].record.at("h").number == before[3] + 2, "what is selected is what is there now");
  CHECK(setThings(ed, chosen(ed), "kind", Json(1)) && treesOf(p.west())[4] == 1 && ed.session.steps[1].ops.size() == 1, "both conifers (one was)");
  CHECK(!setThings(ed, chosen(ed), "kind", Json(1)) && !setThings(ed, chosen(ed), "big", Json(1)), "nothing to change is no step");
  CHECK(ed.undo() && ed.undo() && treesOf(p.west()) == before && ed.session.empty(), "undone as two steps");
  // --- moved together, also into the next tile ---
  CHECK(moveThings(ed, chosen(ed), 5, 2) && treesOf(p.west())[0] == 185 && treesOf(p.west())[2] == 102 && treesOf(p.west())[5] == 225, "moved by the same way");
  const double over = gridStart(IX + 1, TILE) + 20 - 225;
  CHECK(moveThings(ed, chosen(ed), over, 0) && p.trees(p.west()) == 1 && p.trees(p.east()) == 1 && std::abs(treesOf(p.east())[0] - (gridStart(IX + 1, TILE) + 20)) < 0.02, "one of them into the next tile");
  CHECK(ed.undo() && ed.undo() && treesOf(p.west()) == before, "and back");
  // --- deleted together ---
  choose(ed, thingsInArea(w, {}, row));
  CHECK(ed.all().size() == 4, "the row selected");
  {
    const std::vector<Thing> all = chosen(ed);
    choose(ed, {});
    CHECK(removeThings(ed, all) && p.west().header.signs.size() == 1 && p.west().header.objects.empty() && p.trees(p.west()) == 0 && !ed.selected, "the row is gone");
    CHECK(ed.session.cursor == 1 && ed.session.steps[0].label == "ed.step.deleteMany" && ed.session.steps[0].what == "4", "one step");
    CHECK(ed.undo() && p.west().header.signs.size() == 2 && p.west().header.objects.size() == 1 && treesOf(p.west()) == before, "back, all four");
  }
  // --- a plate replaced on every sign that has it ---
  CHECK(replacePlate(ed, thingsNear(w, {}, 140, 100, 1000), "274-50", "274-30") && p.west().header.signs[0].s[0] == "274-30" && p.west().header.signs[1].s[0] == "205", "every 274-50 is a 274-30");
  CHECK(!replacePlate(ed, thingsNear(w, {}, 140, 100, 1000), "274-50", "274-30") && ed.undo(), "none left; undone");
  // --- hidden for now ---
  CHECK(ed.tap(above(140, 100.2), DOWN) && hideThings(ed, chosen(ed)) && p.west().header.objects.empty(), "the lamp hidden: gone in the editor");
  {
    const std::shared_ptr<patch::PatchDoc> doc = ed.session.doc(true);
    CHECK(doc->ops.size() == 1 && doc->ops[0].op == "hide", "kept in the patch as `hide`");
    // (a game: nothing hides there)
    auto game = std::make_shared<patch::PatchSet>();
    game->generated = BUILD;
    game->add(doc, true);
    Place played(game);
    CHECK(played.west().header.objects.size() == 1 && game->count(patch::OpState::Applied) == 1, "the game has the lamp");
  }
  CHECK(ed.undo() && p.west().header.objects.size() == 1, "undone: there again");

  // --- copied, put down, repeated ---
  CHECK(ed.tap(above(140, 100.2), DOWN), "the lamp");
  ed.adding = true;
  ed.tap(above(180, 100), DOWN);
  ed.adding = false;
  const std::vector<Clip> clips = copyThings(chosen(ed));
  CHECK(clips.size() == 2 && std::abs(clips[0].dx + clips[1].dx) < 1e-9 && std::abs(std::abs(clips[0].dx) - 20) < 1e-9 && !clips[0].v.has("x"), "a lamp and a tree copied, round their middle");
  CHECK(pasteThings(ed, clips, 300, 150) && objectAt(p.west(), "lamp", 280, 150) && p.trees(p.west()) == 3 && std::abs(treesOf(p.west())[10] - 320) < 0.02 && treesOf(p.west())[13] == before[3], "put down as they stood to each other");
  CHECK(pasteThings(ed, clips, 300, 200, HALF_PI) && objectAt(p.west(), "lamp", 300, 220), "turned by a quarter: the lamp south of the middle");
  CHECK(ed.undo() && ed.undo() && count(p.west(), "lamp") == 1, "undone");
  CHECK(ed.tap(above(140, 100.2), DOWN) && repeatAlong(ed, chosen(ed), 240, 100, 25) == 4, "the lamp along a line of 100 m, every 25 m: four more");
  CHECK(count(p.west(), "lamp") == 5 && objectAt(p.west(), "lamp", 165, 100) && objectAt(p.west(), "lamp", 240, 100) && ed.session.steps[ed.session.cursor - 1].ops.size() == 4, "they stand there");
  CHECK(repeatAlong(ed, chosen(ed), 250, 100, 25) == 0 && ed.undo() && count(p.west(), "lamp") == 1, "too short a line is none; undone");
  CHECK(ed.tap(above(140, 100.2), DOWN) && repeatGrid(ed, chosen(ed), 3, 2, 10, 20) == 5 && count(p.west(), "lamp") == 6 && objectAt(p.west(), "lamp", 160, 120) && objectAt(p.west(), "lamp", 150, 100), "three by two");
  CHECK(ed.undo(), "undone");

  // --- a wood ---
  const std::vector<double> field = {300, 100, 360, 100, 360, 160, 300, 160};
  const std::vector<double> places = treePlaces(field, 7, 5);
  CHECK(places.size() / 2 > 50 && places.size() / 2 < 100 && places == treePlaces(field, 7, 5) && places != treePlaces(field, 7, 6), "%zu places; the same for the same seed", places.size() / 2);
  {
    double nearest = 1e9;
    for (size_t i = 0; i < places.size(); i += 2)
      for (size_t j = i + 2; j < places.size(); j += 2) nearest = std::min(nearest, std::hypot(places[i] - places[j], places[i + 1] - places[j + 1]));
    CHECK(nearest >= 3.4, "no two nearer than half the spacing: %.2f", nearest);
  }
  TreeFill fill;
  fill.kinds = {0, 0, 1};
  fill.seed = 5;
  const int planted = fillTrees(ed, field, fill);
  CHECK(planted == static_cast<int>(places.size() / 2) && p.trees(p.west()) == 2 + static_cast<size_t>(planted) && ed.session.steps[ed.session.cursor - 1].label == "ed.step.plant", "%d trees planted, one step", planted);
  {
    const std::vector<float> trees = treesOf(p.west());
    std::set<int> kinds;
    bool heights = true, ground = true;
    for (size_t i = 10; i + 4 < trees.size(); i += 5) {
      kinds.insert(static_cast<int>(trees[i + 4]));
      heights = heights && trees[i + 3] >= 8 && trees[i + 3] <= 16;
      ground = ground && trees[i + 1] == 50;
    }
    CHECK(kinds == (std::set<int>{0, 1}) && heights && ground, "broadleaf and conifers, 8 to 16 m, on the ground");
    CHECK(p.west().data.treeIds.size() == trees.size() / 5 && p.west().data.treeIds.back() <= -2, "each with its number");
  }
  CHECK(ed.undo() && p.trees(p.west()) == 2, "undone as one");
  // across the street: none in it
  const int beside = fillTrees(ed, {120, 280, 280, 280, 280, 320, 120, 320}, fill);
  {
    const std::vector<float> trees = treesOf(p.west());
    bool inRoad = false;
    for (size_t i = 10; i + 4 < trees.size(); i += 5) inRoad = inRoad || std::abs(trees[i + 2] - 300) < 2.9;
    CHECK(beside > 20 && !inRoad, "%d trees beside the street, none in it", beside);
  }
  // … and all of them taken away again by what is inside the outline
  PickFilter onlyTrees;
  onlyTrees.signs = onlyTrees.objects = onlyTrees.cars = false;
  CHECK(removeThings(ed, thingsInArea(w, onlyTrees, {120, 280, 280, 280, 280, 320, 120, 320})) && p.trees(p.west()) == 2, "cleared");
  CHECK(fillTrees(ed, {0, 0, 1, 0, 1, 1}, fill) == 0 && fillTrees(ed, {0, 0, 5, 0}, fill) == 0, "too small an outline: none");
}

std::string wordsOf(const El& e) { return e.textContent(); }

void screen() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const El ui = dom::el("div");
  const El canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const auto camera = perspectiveCamera(60, 2, 0.1, 3000);
  camera->position.set(160, 250, 100.5);
  camera->lookAt(160, 50, 100);
  camera->updateMatrixWorld();
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [&p](double x, double z) { return p.tiles->heightAt(x, z); };
  Shell shell(host);
  shell.open(160, 50, 100);
  shell.viewBtn.click();
  shell.frame(*camera);
  ThingsUi& things = *shell.things;
  const El layer = shell.touch;
  const auto pointer = [&layer](const char* type, double x, double y, int id = 3) {
    dom::Event e;
    e.type = type;
    e.clientX = x;
    e.clientY = y;
    e.pointerId = id;
    e.pointerType = "touch";
    dom::native::dispatch(layer, e);
  };
  const auto at = [&](double x, double z) {
    double cx = 0, cy = 0;
    const bool ok = things.project(x, 50, z, cx, cy);
    CHECK(ok && cx > 0 && cx < 800 && cy > 0 && cy < 400, "%.0f, %.0f is in the picture (%.0f, %.0f)", x, z, cx, cy);
    return std::array<double, 2>{cx, cy};
  };
  const auto drag = [&](std::initializer_list<std::array<double, 2>> way) {
    bool first = true;
    std::array<double, 2> last{};
    for (const auto& pt : way) {
      pointer(first ? "pointerdown" : "pointermove", pt[0], pt[1]);
      first = false;
      last = pt;
    }
    pointer("pointerup", last[0], last[1]);
  };
  const auto pressIn = [&](const El& where, const char* attr, const std::string& value) {
    for (const El& b : where.querySelectorAll(".ed-btn"))
      if (b.dataset(attr) == value) {
        b.click();
        return true;
      }
    return false;
  };
  {
    std::array<double, 3> g{};
    const auto lamp = at(140, 100);
    CHECK(things.ground(lamp[0], lamp[1], g) && std::abs(g[0] - 140) < 0.5 && std::abs(g[2] - 100) < 0.5, "a point of the page on the ground: %.1f, %.1f", g[0], g[2]);
  }
  // --- the bar: its buttons have names ---
  CHECK(shell.selectBtn.getAttribute("aria-label") == "Select several" && shell.listBtn.getAttribute("aria-label") == "Things here", "the new buttons say what they are");
  // --- add: every kind, by name ---
  shell.addBtn.click();
  std::vector<El> kinds = shell.panel.querySelectorAll(".ed-kind");
  CHECK(kinds.size() == 9 && wordsOf(shell.panel).find("Traffic mirror") != std::string::npos && wordsOf(shell.panel).find("Wood in an area") != std::string::npos && wordsOf(shell.panel).find("Parked car") != std::string::npos, "nine things to add: %zu", kinds.size());
  CHECK(pressIn(shell.panel, "kind", "object:bollard") && ed.selected && ed.selected->label == "bollard" && std::abs(ed.selected->x - 160) < 0.01 && shell.panel.hidden(), "a bollard where the view looks");
  CHECK(wordsOf(shell.inspector).find("Bollard") != std::string::npos && shell.inspector.querySelectorAll(".ed-more-actions .ed-btn").size() == 3, "its inspector: copy, repeat, hide");
  ed.undo();
  // --- a box drawn round the lamp and the first tree ---
  shell.selectBtn.click();
  CHECK(!shell.panel.hidden() && shell.panel.querySelectorAll(".ed-check").size() == 3, "select: adding, a box, a lasso (nothing is selected yet)");
  CHECK(pressIn(shell.panel, "tool", "box") && things.tool == "box" && shell.panel.hidden() && wordsOf(shell.hint) == "Drag a box round the things", "the box is armed");
  const double yawBefore = shell.view.x;
  {
    const auto a = at(130, 92), b = at(190, 108);
    drag({a, {(a[0] + b[0]) / 2, (a[1] + b[1]) / 2}, b});
  }
  CHECK(ed.all().size() == 2 && things.tool.empty() && shell.view.x == yawBefore, "the lamp and the tree are selected, the view did not move: %zu", ed.all().size());
  CHECK(wordsOf(shell.inspector).find("Selected: 2") != std::string::npos && wordsOf(shell.inspector).find("Street lamp 1") != std::string::npos && wordsOf(shell.inspector).find("Tree 1") != std::string::npos, "the inspector of several: %s", wordsOf(shell.inspector).c_str());
  shell.frame(*camera);
  CHECK(ui.querySelectorAll(".ed-mark-more").size() == 1 && !ui.querySelector(".ed-mark-more").hidden(), "the other one has its mark");
  // --- a lasso adds the second tree ---
  shell.selectBtn.click();
  pressIn(shell.panel, "tool", "adding");
  CHECK(ed.adding, "a tap adds");
  pressIn(shell.panel, "tool", "lasso");
  {
    const auto a = at(212, 94), b = at(228, 94), c = at(228, 106), d = at(212, 106);
    drag({a, b, c, d, a});
  }
  CHECK(ed.all().size() == 3, "three now: %zu", ed.all().size());
  shell.selectBtn.click();
  pressIn(shell.panel, "tool", "adding");
  shell.selectBtn.click();
  // --- moved together ---
  CHECK(pressIn(shell.inspector, "act", "move") && shell.moving, "Move");
  {
    const auto from = at(ed.selected->x, ed.selected->z), to = at(ed.selected->x + 6, ed.selected->z);
    drag({from, {(from[0] + to[0]) / 2, from[1]}, to});
  }
  CHECK(objectAt(p.west(), "lamp", 146, 100) || std::abs(p.west().header.objects[0].x - 146) < 0.6, "all three went six metres east: the lamp at %.1f", p.west().header.objects[0].x);
  CHECK(ed.all().size() == 3 && ed.session.cursor == 1, "still selected; one step");
  ed.undo();
  // --- deleted together, and back ---
  choose(ed, thingsNear(ed.world(), {}, 180, 100, 45));
  CHECK(ed.all().size() == 3 && pressIn(shell.inspector, "act", "delete") && p.west().header.objects.empty() && p.trees(p.west()) == 0 && shell.inspector.hidden(), "deleted");
  shell.undoBtn.click();
  CHECK(p.trees(p.west()) == 2 && p.west().header.objects.size() == 1, "undone");
  // --- two trees: what they have in common ---
  choose(ed, thingsLike(ed.world(), *findThing(thingsNear(ed.world(), {}, 180, 100, 3)[0].ref, ed.world())));
  ed.tap(above(180, 100), DOWN);
  ed.adding = true;
  ed.tap(above(220, 100), DOWN);
  ed.adding = false;
  shell.refresh();
  std::vector<El> rows = shell.inspector.querySelectorAll(".ed-row");
  CHECK(rows.size() == 2 && rows[0].dataset("key") == "h" && wordsOf(rows[0].querySelector("output")) == "different" && wordsOf(rows[1]).find("different") != std::string::npos, "height and kind, both different");
  rows[0].querySelectorAll(".ed-step")[1].click();
  CHECK(treesOf(p.west())[3] == 11 && treesOf(p.west())[8] == 9, "+: each a metre higher");
  shell.inspector.querySelectorAll(".ed-row")[1].querySelectorAll(".ed-choice")[3].click();
  CHECK(treesOf(p.west())[4] == 3 && treesOf(p.west())[9] == 3 && shell.inspector.querySelectorAll(".ed-row")[1].querySelectorAll(".ed-choice")[3].matches(".on"), "fruit trees, both");
  ed.undo();
  ed.undo();
  choose(ed, {});
  // --- the list of the things here ---
  shell.listBtn.click();
  CHECK(shell.panel.querySelectorAll(".ed-list-row").size() == 4 && shell.panel.querySelectorAll(".ed-list-kinds .ed-btn").size() == 4, "four things within 150 m, of three kinds: %zu", shell.panel.querySelectorAll(".ed-list-row").size());
  CHECK(pressIn(shell.panel, "kind", "tree") && shell.panel.querySelectorAll(".ed-list-row").size() == 2, "the trees");
  shell.panel.querySelectorAll(".ed-list-row")[1].click();
  CHECK(ed.selected && ed.selected->kind == "tree" && shell.view.x == ed.selected->x, "one pressed: selected, and the view goes there");
  for (const El& b : shell.panel.querySelectorAll(".ed-btn"))
    if (wordsOf(b) == "Select all of these") b.click();
  CHECK(ed.all().size() == 2, "all of the kind");
  shell.listBtn.click();
  choose(ed, {});
  shell.view.x = 160;
  shell.view.z = 100;
  shell.frame(*camera);
  // --- a wood drawn ---
  shell.addBtn.click();
  CHECK(pressIn(shell.panel, "kind", "forest") && things.tool == "forest" && !shell.panel.hidden() && wordsOf(shell.hint) == "Draw the outline of the wood", "the wood's tool, with its settings");
  for (const El& set : shell.panel.querySelectorAll(".ed-choices"))
    if (set.dataset("set") == "density") set.querySelectorAll(".ed-btn")[0].click();
  CHECK(things.density == 0, "dense");
  {
    const auto a = at(120, 115), b = at(200, 115), c = at(200, 135), d = at(120, 135);
    drag({a, {(a[0] + b[0]) / 2, a[1]}, b, {b[0], (b[1] + c[1]) / 2}, c, {(c[0] + d[0]) / 2, c[1]}, d, {d[0], (a[1] + d[1]) / 2}});
  }
  CHECK(p.trees(p.west()) > 2 + 60 && p.trees(p.west()) < 2 + 140 && things.tool.empty() && ed.session.cursor == 1, "a wood of %zu trees in 80 m by 20 m", p.trees(p.west()) - 2);
  {
    bool inside = true;
    const std::vector<float> trees = treesOf(p.west());
    for (size_t i = 10; i + 4 < trees.size(); i += 5) inside = inside && trees[i] > 117 && trees[i] < 203 && trees[i + 2] > 112 && trees[i + 2] < 138;
    CHECK(inside, "all inside what was drawn");
  }
  shell.undoBtn.click();
  // --- copies along a line, and put down ---
  ed.tap(above(140, 100.2), DOWN);
  shell.refresh();
  CHECK(pressIn(shell.inspector, "act", "repeat") && things.tool == "line" && wordsOf(shell.panel).find("20 m") != std::string::npos, "repeat: the line's tool, 20 m apart");
  shell.panel.querySelectorAll(".ed-step")[1].click();
  CHECK(things.spacing == 25, "25 m");
  {
    const auto end = at(140, 60);
    pointer("pointerdown", end[0], end[1]);
    pointer("pointerup", end[0], end[1]);
  }
  CHECK(count(p.west(), "lamp") == 2 && things.tool.empty(), "one more lamp, 25 m north (%zu)", count(p.west(), "lamp"));
  ed.tap(above(140, 100.2), DOWN);
  shell.refresh();
  CHECK(pressIn(shell.inspector, "act", "copy") && things.tool == "paste" && things.clipboard.size() == 1, "copied");
  {
    const auto there = at(200, 80);
    pointer("pointerdown", there[0], there[1]);
    pointer("pointerup", there[0], there[1]);
    CHECK(count(p.west(), "lamp") == 3 && things.tool == "paste", "put down; and again");
    pointer("pointerdown", there[0] + 30, there[1]);
    pointer("pointerup", there[0] + 30, there[1]);
    CHECK(count(p.west(), "lamp") == 4, "a second copy");
  }
  shell.addBtn.click();
  CHECK(shell.panel.querySelectorAll(".ed-kind").size() == 10, "what was copied can be added from the panel too");
  shell.addBtn.click();
  // hide for now
  ed.tap(above(180, 100), DOWN);
  shell.refresh();
  CHECK(pressIn(shell.inspector, "act", "hide") && p.trees(p.west()) == 1, "a tree hidden for now");
  shell.changesBtn.click();
  CHECK(wordsOf(shell.panel).find("Hidden for now") != std::string::npos && wordsOf(shell.panel).find("Copies put down: 1") != std::string::npos, "the changes say so: %s", wordsOf(shell.panel).c_str());
  shell.close();
}

void words() {
  const std::string dir = "web/lang/editor/";
  if (!std::filesystem::exists(dir + "en.json")) return;
  for (const LangInfo& l : LANGS) {
    std::ifstream in(dir + l.code + ".json");
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(putTexts(l.code, json), "%s", l.code.c_str());
    for (const char* key : {"ed.select", "ed.select.lasso", "ed.list", "ed.repeat", "ed.hide", "ed.add.forest", "ed.hint.forest", "ed.step.plant"}) {
      const std::string own = text(key, l.code);
      CHECK(own != key && (l.code == "en" || own != text(key, "en")), "%s: %s is not translated", l.code.c_str(), key);
    }
    CHECK(text("ed.many", l.code).find("{n}") != std::string::npos, "%s: the count's placeholder", l.code.c_str());
  }
}

}  // namespace

int main() {
  many();
  screen();
  words();
  if (failures) {
    std::printf("editor_things_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_things_test: ok");
  return 0;
}
