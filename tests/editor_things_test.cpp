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
 *    several things, the list of the things here, a wood drawn, copies along a line;
 *  - the list of what is hidden for now: bring back (out of the work in progress, out of a
 *    finished patch), delete for good;
 *  - baked things: a building of the map and the paint of a road hidden, deleted, brought back –
 *    the tile's triangles masked, the building's outline out of the collisions;
 *  - a copy turned; copies along the road, on this side, the other, both in turn.
 */
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>

#include "editor/pick.h"
#include "editor/schema.h"
#include "editor/tools/baked.h"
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
  // (lane F: "Fill an area", an invisible barrier and post are added where the game makes its screens – here the area's fill alone)
  CHECK(kinds.size() == 11 && wordsOf(shell.panel).find("Traffic mirror") != std::string::npos && wordsOf(shell.panel).find("Wood in an area") != std::string::npos && wordsOf(shell.panel).find("Fill an area") != std::string::npos && wordsOf(shell.panel).find("Parked car") != std::string::npos, "eleven things to add (a new house and an area filled too): %zu", kinds.size());
  CHECK(pressIn(shell.panel, "kind", "object:bollard") && ed.selected && ed.selected->label == "bollard" && std::abs(ed.selected->x - 160) < 0.01 && shell.panel.hidden(), "a bollard where the view looks");
  CHECK(wordsOf(shell.inspector).find("Bollard") != std::string::npos && shell.inspector.querySelectorAll(".ed-more-actions .ed-btn").size() == 3, "its inspector: copy, repeat, hide");
  ed.undo();
  // --- a box drawn round the lamp and the first tree ---
  shell.selectBtn.click();
  CHECK(!shell.panel.hidden() && shell.panel.querySelectorAll(".ed-check").size() == 4, "select: adding, a box, a lasso, and (2.6) houses and collision shapes too (nothing is selected yet)");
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
  // (2.5.0, lane z: the list folds away while the sheet of what was picked from it is open, and is back when it closes)
  CHECK(shell.panel.hidden() && !shell.inspector.hidden() && !shell.listBtn.matches(".on"), "the list folded away under the sheet");
  choose(ed, {});
  shell.refresh();
  CHECK(!shell.panel.hidden() && shell.listBtn.matches(".on") && shell.panel.querySelectorAll(".ed-list-row").size() == 2, "the sheet closed: the list is back, still of the trees");
  // (while things are added to the selection the list stays: it is what they are picked from)
  ed.adding = true;
  shell.panel.querySelectorAll(".ed-list-row")[0].click();
  CHECK(ed.selected && !shell.panel.hidden(), "adding: the list stays");
  ed.adding = false;
  choose(ed, {});
  shell.refresh();
  for (const El& b : shell.panel.querySelectorAll(".ed-btn"))
    if (wordsOf(b) == "Select all of these") b.click();
  CHECK(ed.all().size() == 2 && shell.panel.hidden(), "all of the kind (the list folded under their sheet)");
  choose(ed, {});
  shell.refresh();
  CHECK(!shell.panel.hidden(), "back");
  shell.listBtn.click();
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
    // (the browser look, round 2: "This side" put a copy down at once while the hint asked for the line's end)
    const size_t steps = ed.session.cursor;
    CHECK(pressIn(shell.panel, "side", "0") && things.tool == "line" && things.roadSide == 0 && ed.session.cursor == steps && count(p.west(), "lamp") == 1, "a side chosen: nothing put down yet, the tool waits for the end");
    CHECK(pressIn(shell.panel, "side", "0") && things.roadSide == -1, "chosen again: a straight line again");
  }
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
  CHECK(shell.panel.querySelectorAll(".ed-kind").size() == 12, "what was copied can be added from the panel too");
  shell.addBtn.click();
  // hide for now
  ed.tap(above(180, 100), DOWN);
  shell.refresh();
  CHECK(pressIn(shell.inspector, "act", "hide") && p.trees(p.west()) == 1, "a tree hidden for now");
  shell.changesBtn.click();
  CHECK(wordsOf(shell.panel).find("Hidden for now") != std::string::npos && wordsOf(shell.panel).find("Copies put down: 1") != std::string::npos, "the changes say so: %s", wordsOf(shell.panel).c_str());
  // --- what is hidden for now has a list of its own: go there, bring back ---
  shell.listBtn.click();
  CHECK(pressIn(shell.panel, "tool", "hidden") && things.listHidden && wordsOf(shell.panel).find("Hidden · 1") != std::string::npos && shell.panel.querySelectorAll(".ed-hidden-row").size() == 1 &&
            wordsOf(shell.panel).find("Tree") != std::string::npos && wordsOf(shell.panel).find("Players still see them") != std::string::npos,
        "the list of the hidden: %s", wordsOf(shell.panel).c_str());
  {
    const std::vector<El> row = shell.panel.querySelectorAll(".ed-hidden-row .ed-btn");
    CHECK(row.size() == 3 && row[1].getAttribute("aria-label") == "Bring back" && row[2].getAttribute("aria-label") == "Delete for good", "a row: go there, bring back, delete for good");
  }
  CHECK(pressIn(shell.panel, "act", "go") && std::abs(shell.view.x - 180) < 0.5 && std::abs(shell.view.z - 100) < 0.5, "the view goes to where it stood");
  CHECK(pressIn(shell.panel, "act", "show") && p.trees(p.west()) == 2 && wordsOf(shell.panel).find("Nothing is hidden") != std::string::npos, "brought back: %s", wordsOf(shell.panel).c_str());
  ed.tap(above(180, 100), DOWN);
  shell.refresh();
  pressIn(shell.inspector, "act", "hide");
  CHECK(pressIn(shell.panel, "act", "showAll") && p.trees(p.west()) == 2, "hidden again, and all brought back");
  CHECK(pressIn(shell.panel, "tool", "here") && !things.listHidden && wordsOf(shell.panel).find("Things here") != std::string::npos, "back to the things here");
  shell.listBtn.click();
  // --- the copy to be put down is turned ---
  ed.tap(above(140, 100.2), DOWN);
  shell.refresh();
  pressIn(shell.inspector, "act", "copy");
  {
    El turn;
    for (const El& line : shell.panel.querySelectorAll(".ed-line"))
      if (line.dataset("set") == "turn") turn = line;
    CHECK(turn && wordsOf(turn).find("Turn the copy") != std::string::npos && wordsOf(turn).find("0°") != std::string::npos, "the tool's settings: the turn");
    if (turn) {
      turn.querySelectorAll(".ed-step")[1].click();
      for (const El& line : shell.panel.querySelectorAll(".ed-line"))
        if (line.dataset("set") == "turn") line.querySelectorAll(".ed-step")[1].click();
    }
    CHECK(things.pasteTurn == 30, "30° (%g)", things.pasteTurn);
  }
  // --- copies along the road, from the line's tool: no road near the lamp ---
  ed.tap(above(140, 100.2), DOWN);
  shell.refresh();
  pressIn(shell.inspector, "act", "repeat");
  {
    const size_t before = ed.session.cursor;
    El sides;
    for (const El& row : shell.panel.querySelectorAll(".ed-row"))
      if (row.dataset("set") == "road") sides = row;
    CHECK(sides && sides.querySelectorAll(".ed-btn").size() == 3 && wordsOf(sides).find("Both sides in turn") != std::string::npos, "along the road: this side, the other, both");
    if (sides) sides.querySelectorAll(".ed-btn")[0].click();
    // (a side chosen waits for the tap that says where the copies end)
    CHECK(ed.session.cursor == before && things.tool == "line" && things.roadSide == 0 && wordsOf(shell.hint) == "Tap where the copies along the road end", "this side: the end is asked for (%s)", wordsOf(shell.hint).c_str());
    {
      const auto end = at(140, 60);
      pointer("pointerdown", end[0], end[1]);
      pointer("pointerup", end[0], end[1]);
    }
    CHECK(ed.session.cursor == before && things.tool.empty() && wordsOf(shell.hint) == "No road is near enough.", "no road near the lamp: %s", wordsOf(shell.hint).c_str());
  }
  shell.close();
}

const SignPost* postAt(LoadedTile& t, double x, double z) {
  for (const SignPost& s : t.header.signs)
    if (std::abs(s.x - x) < 0.05 && std::abs(s.z - z) < 0.05) return &s;
  return nullptr;
}

double turnOf(double yaw) { return std::fmod(std::fmod(yaw, 2 * 3.14159265358979323846) + 2 * 3.14159265358979323846, 2 * 3.14159265358979323846); }

void hiddenList() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  CHECK(hiddenThings(ed).empty(), "nothing is hidden");
  CHECK(ed.tap(above(140, 100.2), DOWN) && hideThings(ed, chosen(ed)) && p.west().header.objects.empty(), "the lamp hidden");
  CHECK(ed.tap(above(180, 100), DOWN) && hideThings(ed, chosen(ed)) && p.trees(p.west()) == 1, "a tree hidden");
  std::vector<HiddenThing> hidden = hiddenThings(ed);
  CHECK(hidden.size() == 2 && hidden[0].ref.k == "tree" && hidden[1].ref.k == "object" && hidden[1].ref.code == "lamp" && hidden[0].patch == ed.session.id && std::abs(hidden[1].x - 140) < 0.1,
        "the list: the last hidden first (%zu)", hidden.size());
  // bring back the lamp: its `hide` is out of the work in progress – the step that held nothing else is none
  CHECK(hidden.size() == 2 && showHidden(ed, {hidden[1]}) == 1 && p.west().header.objects.size() == 1 && ed.session.cursor == 1 && ed.session.steps.size() == 1 && hiddenThings(ed).size() == 1, "the lamp is back");
  CHECK(p.set->count(patch::OpState::Orphaned) == 0, "nothing lost: %s", p.set->reportText().c_str());
  CHECK(ed.undo() && p.trees(p.west()) == 2 && hiddenThings(ed).empty() && ed.session.empty(), "the step that is left undone: the tree is back too");
  CHECK(ed.redo() && p.trees(p.west()) == 1 && hiddenThings(ed).size() == 1, "and done again");
  // delete for good: there again, then deleted as a step
  hidden = hiddenThings(ed);
  CHECK(deleteHidden(ed, hidden) && p.trees(p.west()) == 1 && hiddenThings(ed).empty() && ed.session.cursor == 1, "the tree deleted for good");
  {
    const std::shared_ptr<patch::PatchDoc> doc = ed.session.doc(true);
    CHECK(doc->ops.size() == 1 && doc->ops[0].op == "del" && doc->ops[0].t.k == "tree", "the patch says `del`");
  }
  CHECK(ed.undo() && p.trees(p.west()) == 2 && hiddenThings(ed).empty(), "undone: it is there, not hidden");
  // what a finished patch hides: listed, and brought back out of the patch kept on the device
  CHECK(ed.tap(above(140, 100.2), DOWN) && hideThings(ed, chosen(ed)) && p.west().header.objects.empty(), "the lamp hidden again");
  CHECK(ed.finish("hidden").has_value() && store.list.size() == 1 && ed.session.empty() && p.west().header.objects.empty(), "Done: still hidden in the editor");
  hidden = hiddenThings(ed);
  CHECK(hidden.size() == 1 && hidden[0].patch == store.list[0].id && hidden[0].ref.k == "object", "listed from the finished patch");
  CHECK(showHidden(ed, hidden) == 1 && p.west().header.objects.size() == 1 && hiddenThings(ed).empty(), "brought back");
  CHECK(store.get(store.list[0].id) && store.get(store.list[0].id)->ops.empty() && ed.session.empty(), "the patch on the device hides it no more");
}

std::shared_ptr<Mesh> layerOf(LoadedTile& tile, const char* name) {
  for (const ObjectPtr& c : tile.group->children)
    if (c->name == name) return std::dynamic_pointer_cast<Mesh>(c);
  return nullptr;
}

size_t corners(LoadedTile& tile, const char* layer) {
  const std::shared_ptr<Mesh> m = layerOf(tile, layer);
  return m && m->geometry && m->geometry->index ? m->geometry->index->length() : 0;
}

void baked() {
  forgetDevice();
  tmap::built = true;
  patch::PatchStore store;
  {
    Place p;
    Editor ed(p.host(&store));
    LoadedTile& t = p.west();
    // two houses of five rectangles each, three bars of paint
    CHECK(buildingCount(t) == 2 && corners(t, "bldg") == 60 && corners(t, "mark") == 18, "the houses and the paint are there (%zu outlines, %zu, %zu)", buildingCount(t), corners(t, "bldg"), corners(t, "mark"));
    // a tap on the first house's roof: a building that can be taken away
    CHECK(ed.tap(above(245, 155), DOWN) && ed.selected->kind == "building" && ed.selected->editable() && ed.selected->ref.n == 0 && ed.selected->ref.tile == t.key && std::abs(ed.selected->ref.at[0] - 245) < 0.01 &&
              std::abs(ed.selected->ref.len - 40) < 0.11,
          "the house is known by its outline");
    const Thing house = *ed.selected;
    CHECK(ed.tap(above(255, 155), DOWN) && ed.selected->kind == "building" && ed.selected->ref.n == 1, "its neighbour is another");
    // hidden for now: its roof and three walls are out of the picture – the wall on the neighbour's outline stays
    CHECK(hideThings(ed, {house}) && corners(t, "bldg") == 60 - 5 * 6 && ed.session.cursor == 1, "the house is hidden: %zu corners left", corners(t, "bldg"));
    CHECK(ed.tap(above(245, 155), DOWN) && ed.selected->kind == "ground", "a tap there meets the ground");
    CHECK(ed.tap(above(255, 155), DOWN) && ed.selected->kind == "building" && ed.selected->ref.n == 1, "the neighbour stands");
    {
      std::vector<float> pts;
      std::vector<uint16_t> cnt;
      std::vector<uint8_t> skip;
      CHECK(!bakedRings(*p.set, t, pts, cnt, skip), "hidden only: its outline stays in the collisions");
    }
    std::vector<HiddenThing> hidden = hiddenThings(ed);
    CHECK(hidden.size() == 1 && hidden[0].ref.k == "building" && showHidden(ed, hidden) == 1 && corners(t, "bldg") == 60 && ed.session.empty(), "brought back from the list");
    // deleted: out of the picture and out of the collisions; undo
    CHECK(removeThings(ed, {house}) && corners(t, "bldg") == 30, "deleted");
    {
      std::vector<float> pts;
      std::vector<uint16_t> cnt;
      std::vector<uint8_t> skip;
      CHECK(bakedRings(*p.set, t, pts, cnt, skip) && cnt.size() == 1 && pts.size() == 8 && std::abs(pts[0] - 250) < 0.05, "the collisions have the neighbour's outline alone");
    }
    CHECK(p.set->count(patch::OpState::Applied) == 1 && p.set->count(patch::OpState::Orphaned) == 0 && p.set->count(patch::OpState::Unsupported) == 0, "the patch says: applied – %s", p.set->reportText().c_str());
    CHECK(ed.undo() && corners(t, "bldg") == 60, "and back");
    CHECK(ed.redo() && corners(t, "bldg") == 30, "deleted again");
    // the paint of the street round a place: the bar at 140 m
    CHECK(ed.tap(above(140, 300), DOWN) && ed.selected->kind == "edge", "the street");
    const Thing paint = paintThing(ed.selected->x, ed.selected->y, ed.selected->z, 3);
    CHECK(hideThings(ed, {paint}) && corners(t, "mark") == 12 && corners(t, "bldg") == 30, "the bar of paint is hidden (%zu)", corners(t, "mark"));
    CHECK(hiddenThings(ed).size() == 1 && hiddenThings(ed)[0].ref.k == "paint", "and listed");
    // a tile's lists made anew leave the masks alone
    CHECK(ed.tap(above(180, 100), DOWN) && ed.set("h", Json(12)) && corners(t, "mark") == 12 && corners(t, "bldg") == 30, "after another change the masks hold");
    CHECK(ed.finish("baked").has_value() && store.list.size() == 1, "Done");
    const std::shared_ptr<patch::PatchDoc> doc = store.get(store.list[0].id);
    CHECK(doc && doc->ops.size() == 3 && doc->ops[0].op == "del" && doc->ops[0].t.k == "building" && doc->ops[1].op == "hide" && doc->ops[1].t.k == "paint" && doc->ops[1].t.len == 3, "the patch: %zu operations", doc ? doc->ops.size() : 0);
  }
  // a game (no editor: nothing hides): the deleted house is gone, the hidden paint is there
  {
    auto set = std::make_shared<patch::PatchSet>();
    store.addTo(*set, "");
    Place p(set);
    LoadedTile& t = p.west();
    CHECK(corners(t, "bldg") == 60, "as the file has it before the game asks");
    maskBaked(*p.tiles, *set, t);
    CHECK(corners(t, "bldg") == 30 && corners(t, "mark") == 18, "the game: the house out, the paint there (%zu, %zu)", corners(t, "bldg"), corners(t, "mark"));
    CHECK(set->count(patch::OpState::Orphaned) == 0 && set->count(patch::OpState::Unsupported) == 0 && set->count(patch::OpState::Applied) == 3, "nothing of the patch is lost: %s", set->reportText().c_str());
  }
  // a map built anew, the house listed at another place of its tile's list: found by where it stands
  {
    auto set = std::make_shared<patch::PatchSet>();
    std::shared_ptr<patch::PatchDoc> doc = store.get(store.list[0].id);
    doc->ops[0].t.n = 1;
    doc->base.clear();
    set->add(doc, true);
    Place p(set);
    maskBaked(*p.tiles, *set, p.west());
    CHECK(corners(p.west(), "bldg") == 30 && findBuilding(p.west(), doc->ops[0].t, false) == 0, "found by its middle and its girth");
    doc->ops[0].t.at = {400, 400};
    set->add(doc, true);
    maskBaked(*p.tiles, *set, p.west(), nullptr, true);
    CHECK(corners(p.west(), "bldg") == 60 && set->count(patch::OpState::Orphaned) == 1, "a house that is not there: nothing is taken, and it is said");
  }
  tmap::built = false;
}

void copies() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const double PI = 3.14159265358979323846;
  // --- a copy turned: the two things swing round their middle, a sign's face turns with them ---
  CHECK(ed.tap(above(140, 100.2), DOWN), "the lamp");
  ed.adding = true;
  CHECK(ed.tap(above(180, 100), DOWN) && ed.all().size() == 2, "and a tree");
  ed.adding = false;
  CHECK(pasteThings(ed, copyThings(chosen(ed)), 300, 200, PI / 2) && objectAt(p.west(), "lamp", 300, 220) && std::abs(treesOf(p.west())[10] - 300) < 0.02 && std::abs(treesOf(p.west())[12] - 180) < 0.02,
        "a quarter turn: the lamp south of the middle, the tree north");
  CHECK(ed.tap(above(150, 296.1), DOWN) && ed.selected->kind == "sign", "the sign beside the street");
  CHECK(pasteThings(ed, copyThings(chosen(ed)), 300, 150, PI / 2) && postAt(p.west(), 300, 150) && std::abs(turnOf(postAt(p.west(), 300, 150)->yaw) - PI) < 0.001, "the sign's copy looks the other way round a quarter");
  CHECK(ed.undo() && ed.undo(), "undone");
  // --- along the road: the sign stands 4 m north of the street, 50 m from its beginning ---
  CHECK(ed.tap(above(150, 296.1), DOWN) && repeatAlongRoad(ed, chosen(ed), 50, 0) == 2 && p.west().header.signs.size() == 4 && postAt(p.west(), 200, 296) && postAt(p.west(), 250, 296) && ed.session.cursor == 1,
        "every 50 m on its side, as far as the street goes (%zu posts)", p.west().header.signs.size());
  CHECK(std::abs(turnOf(postAt(p.west(), 200, 296)->yaw) - PI / 2) < 0.001, "facing as the first");
  CHECK(ed.undo() && p.west().header.signs.size() == 2, "one step");
  CHECK(ed.tap(above(150, 296.1), DOWN) && repeatAlongRoad(ed, chosen(ed), 50, 1) == 2 && postAt(p.west(), 200, 304) && postAt(p.west(), 250, 304) && std::abs(turnOf(postAt(p.west(), 200, 304)->yaw) - 3 * PI / 2) < 0.001,
        "on the other side, turned round");
  ed.undo();
  CHECK(ed.tap(above(150, 296.1), DOWN) && repeatAlongRoad(ed, chosen(ed), 50, 2) == 2 && postAt(p.west(), 200, 304) && postAt(p.west(), 250, 296), "on both sides in turn");
  ed.undo();
  CHECK(ed.tap(above(150, 296.1), DOWN) && repeatAlongRoad(ed, chosen(ed), 30, 0) == 5, "every 30 m: both ways from where it stands (five more)");
  ed.undo();
  // (the browser look, round 2: a side chosen waits for the tap that says where the line ends – then only that way, that far)
  CHECK(ed.tap(above(150, 296.1), DOWN) && repeatAlongRoad(ed, chosen(ed), 30, 0, 215, 300) == 2 && postAt(p.west(), 180, 296) && postAt(p.west(), 210, 296) && !postAt(p.west(), 120, 296),
        "every 30 m towards the end tapped, as far as it: two");
  ed.undo();
  CHECK(ed.tap(above(140, 100.2), DOWN) && repeatAlongRoad(ed, chosen(ed), 50, 0) == 0 && ed.session.empty(), "the lamp is 200 m from any road: nothing");
}

void words() {
  const std::string dir = "web/lang/editor/";
  if (!std::filesystem::exists(dir + "en.json")) return;
  for (const LangInfo& l : LANGS) {
    std::ifstream in(dir + l.code + ".json");
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(putTexts(l.code, json), "%s", l.code.c_str());
    for (const char* key : {"ed.select", "ed.select.lasso", "ed.list", "ed.repeat", "ed.hide", "ed.add.forest", "ed.hint.forest", "ed.step.plant", "ed.hidden", "ed.hidden.show", "ed.hidden.showAll", "ed.hidden.delete",
                            "ed.hidden.hint", "ed.kind.paint", "ed.baked.hint", "ed.paint.title", "ed.paint.hint", "ed.paste.turn", "ed.repeat.road", "ed.repeat.same", "ed.repeat.other", "ed.repeat.both", "ed.repeat.noRoad"}) {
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
  hiddenList();
  baked();
  copies();
  words();
  if (failures) {
    std::printf("editor_things_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_things_test: ok");
  return 0;
}
