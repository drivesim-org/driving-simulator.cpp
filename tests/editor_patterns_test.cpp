// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Patterns in the world editor (slice B5 – docs/EDITOR.md 4.8 "Patterns"; lane F), on the small map of
 * editor_things.h:
 *
 *  - the places of a fill: rows of a spacing, turned, moved off their points by a share; scattered; the same for
 *    the same seed, all inside the outline;
 *  - an area filled with bollards (none on the street), with a group that was copied; one step, undone as one;
 *  - a selection mirrored across the north–south line through it and across the street – in place and as copies,
 *    the facing mirrored too;
 *  - a road's cross-section onto another road selected; a building's facade onto another;
 *  - stamps: kept on the device with things and a collision shape, put down again turned, deleted;
 *  - the screens: the area tool filling with other things, mirror and stamp in the inspector of several, the stamps'
 *    panel; the texts in every language.
 */
#include <algorithm>
#include <filesystem>
#include <fstream>

#include "editor/pick.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/collision.h"
#include "editor/tools/object.h"
#include "editor/tools/pattern.h"
#include "editor_things.h"
#include "engine/engine.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "ui/editor/library.h"
#include "ui/editor/pattern.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

std::string wordsOf(const El& e) { return e.textContent(); }

size_t count(LoadedTile& t, const std::string& kind) {
  size_t n = 0;
  for (const TileObject& o : t.header.objects) n += o.k == kind ? 1 : 0;
  return n;
}

const TileObject* objectNear(LoadedTile& t, const std::string& kind, double x, double z) {
  for (const TileObject& o : t.header.objects)
    if (o.k == kind && std::abs(o.x - x) < 0.05 && std::abs(o.z - z) < 0.05) return &o;
  return nullptr;
}

void places() {
  const std::vector<double> square = {0, 0, 20, 0, 20, 20, 0, 20};
  const std::vector<double> rows = fillPlaces(square, 5, true, 0, 0, 1);
  bool inside = true;
  for (size_t i = 0; i + 1 < rows.size(); i += 2) inside = inside && pointInRing(rows[i], rows[i + 1], square);
  CHECK(rows.size() / 2 >= 9 && rows.size() / 2 <= 25 && inside, "rows of 5 m in 20 m × 20 m: %zu, inside", rows.size() / 2);
  bool grid = true;
  for (size_t i = 0; i + 1 < rows.size(); i += 2) grid = grid && std::abs(std::fmod(rows[i], 5)) < 0.01 && std::abs(std::fmod(rows[i + 1], 5)) < 0.01;
  CHECK(grid, "exactly on the grid without jitter");
  const std::vector<double> off = fillPlaces(square, 5, true, 0.3, 0, 7);
  CHECK(off == fillPlaces(square, 5, true, 0.3, 0, 7) && off != rows, "with jitter: other places, the same for the same seed");
  const std::vector<double> turned = fillPlaces(square, 5, true, 0, 3.14159265 / 4, 1);
  inside = !turned.empty();
  for (size_t i = 0; i + 1 < turned.size(); i += 2) inside = inside && pointInRing(turned[i], turned[i + 1], square);
  bool diagonal = false;
  for (size_t i = 2; i + 1 < turned.size() && !diagonal; i += 2) {
    const double dx = turned[i] - turned[0], dz = turned[i + 1] - turned[1];
    diagonal = std::abs(std::hypot(dx, dz) - 5) < 0.05 && std::abs(std::abs(dx) - std::abs(dz)) < 0.05;
  }
  CHECK(inside && diagonal, "rows turned by 45°: neighbours 5 m apart on the diagonal");
  CHECK(fillPlaces(square, 5, false, 0, 0, 3) == treePlaces(square, 5, 3), "scattered: as a wood");
  CHECK(fillPlaces({0, 0, 1, 0}, 5, true, 0, 0, 1).empty() && fillPlaces(square, 0.1, true, 0, 0, 1).empty(), "no outline, no spacing: nothing");
}

void fill() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  FillSpec spec;
  spec.clips = {fillClip("object:bollard")};
  spec.spacing = 4;
  const int n = fillArea(ed, {20, 150, 60, 150, 60, 190, 20, 190}, spec);
  CHECK(n >= 81 && n <= 121 && count(p.west(), "bollard") == static_cast<size_t>(n) && ed.session.steps.size() == 1 && ed.session.steps[0].label == "ed.step.fill", "bollards 4 m apart in 40 m × 40 m: %d, one step", n);
  CHECK(ed.undo() && count(p.west(), "bollard") == 0, "undone as one");
  // across the street: none on it
  CHECK(fillArea(ed, {120, 280, 180, 280, 180, 320, 120, 320}, spec) > 0, "beside the street");
  bool onStreet = false;
  for (const TileObject& o : p.west().header.objects) onStreet = onStreet || (o.k == "bollard" && std::abs(o.z - 300) < 3);
  CHECK(!onStreet, "none on the street");
  ed.undo();
  // a group copied: a lamp with a bin beside it, at every place, turned with the rows
  std::vector<Clip> group = {fillClip("object:lamp"), fillClip("object:bin")};
  group[1].dx = 1;
  spec.clips = group;
  spec.spacing = 10;
  spec.turn = 3.14159265 / 2;
  const int g = fillArea(ed, {20, 150, 60, 150, 60, 190, 20, 190}, spec);
  CHECK(g > 4 && count(p.west(), "lamp") == static_cast<size_t>(g) + 1 && count(p.west(), "bin") == static_cast<size_t>(g), "a lamp and a bin at each of %d places", g);
  bool beside = false;
  for (const TileObject& o : p.west().header.objects)
    if (o.k == "lamp" && o.x < 100) beside = beside || objectNear(p.west(), "bin", o.x, o.z - 1) != nullptr;
  CHECK(beside, "the bin a metre beside each lamp, turned with the rows");
  ed.undo();
}

void mirror() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const PickWorld w = ed.world();
  std::vector<Thing> two;
  for (Thing& t : thingsNear(w, {}, 120, 100, 30))
    if (t.kind == "object" || (t.kind == "sign" && t.label == "274-50")) two.push_back(t);
  CHECK(two.size() == 2, "the lamp and the sign");
  bool road = true;
  const std::array<double, 4> axis = mirrorAxis(ed, two, road);
  CHECK(!road && std::abs(axis[0] - 120) < 0.01 && axis[2] == 0 && axis[3] == 1, "no road near: the north–south line through their middle");
  CHECK(mirrorThings(ed, two, axis[0], axis[1], axis[2], axis[3], false) && objectNear(p.west(), "lamp", 100, 100) && std::abs(p.west().header.signs[0].x - 140) < 0.01, "in place: they swapped sides");
  CHECK(ed.session.steps.size() == 1 && ed.session.steps[0].label == "ed.step.mirror", "one step");
  ed.undo();
  CHECK(mirrorThings(ed, two, axis[0], axis[1], axis[2], axis[3], true) && count(p.west(), "lamp") == 2 && p.west().header.signs.size() == 3, "as copies: both stay");
  ed.undo();
  // across the street: the give-way sign at 296 goes to 304; facing along the road it keeps facing along it
  std::vector<Thing> give;
  for (Thing& t : thingsNear(w, {}, 150, 296, 3))
    if (t.kind == "sign") give.push_back(t);
  const std::array<double, 4> street = mirrorAxis(ed, give, road);
  CHECK(road && std::abs(street[1] - 300) < 0.01 && std::abs(std::abs(street[2]) - 1) < 1e-6, "the street's middle");
  CHECK(mirrorThings(ed, give, street[0], street[1], street[2], street[3], true), "copied across");
  bool across = false;
  for (const SignPost& s : p.west().header.signs) across = across || (std::abs(s.z - 304) < 0.01 && std::abs(s.x - 150) < 0.01 && std::abs(s.yaw - HALF_PI) < 1e-3);
  CHECK(across, "at 304, facing as mirrored");
  // a thing facing across the road is turned round
  ed.undo();
  {
    Json v = Json::makeObject();
    v.set("k", Json("bench"));
    v.set("yaw", Json(0));
    ed.add("object", 170, 294, v);
    std::vector<Thing> bench = {*ed.selected};
    CHECK(mirrorThings(ed, bench, street[0], street[1], street[2], street[3], false), "a bench mirrored");
    const TileObject* b = objectNear(p.west(), "bench", 170, 306);
    CHECK(b && b->yaw && std::abs(std::abs(*b->yaw) - 3.14159265) < 1e-3, "it faces the other way now");
  }
}

void roadsAndFacades() {
  forgetDevice();
  patch::PatchStore store;
  // --- a cross-section onto another road ---
  {
    Place p;
    Editor ed(p.host(&store));
    CHECK(ed.tap(above(150, 300), DOWN) && ed.selected->kind == "edge" && ed.splitRoad(200, 300), "the street cut in two");
    plat::native::wait(ed.settled());
    CHECK(ed.tap(above(150, 300), DOWN) && ed.set("sr", Json(2.5)), "the first part gets a pavement");
    plat::native::wait(ed.settled());
    CHECK(ed.tap(above(150, 300), DOWN), "selected again");
    ed.adding = true;
    CHECK(ed.tap(above(250, 300), DOWN) && ed.all().size() == 2, "and the other part");
    ed.adding = false;
    // (the first selected is `selected`: the one tapped last – the other part; select so that the first is the paved one)
    if (ed.selected->record.at("sr").asNum() != 2.5) std::swap(*ed.selected, ed.others[0]);
    CHECK(copySection(ed), "its section onto the other");
    plat::native::wait(ed.settled());
    const std::optional<Thing> other = ed.tap(above(250, 300), DOWN) ? ed.selected : std::nullopt;
    CHECK(other && other->record.at("sr").asNum() == 2.5, "the other part has the pavement: %s", other ? other->record.stringify().c_str() : "");
    ed.adding = true;
    ed.tap(above(150, 300), DOWN);
    ed.adding = false;
    CHECK(!copySection(ed), "both have it: nothing to do");
  }
  // --- a facade onto another building ---
  {
    built = true;
    Place p;
    Editor ed(p.host(&store));
    CHECK(ed.tap(above(245, 155), DOWN) && ed.selected->kind == "building" && placeDoor(ed, 245, 150), "a door on the western house");
    const Thing from = *ed.selected;
    ed.adding = true;
    CHECK(ed.tap(above(255, 155), DOWN) && ed.all().size() == 2, "both houses");
    ed.adding = false;
    const std::vector<Thing> both = chosen(ed);
    CHECK(copyFacade(ed, from, both) == 1 && ed.session.steps.back().label == "ed.step.facadeCopy", "its facade onto the other, one step");
    bool door = false, windows = false, kept = false;
    for (const Remade& m : remadeBuildings(*p.set, p.west()))
      if (m.ring == 1) {
        door = m.spec.door.has_value();
        windows = m.spec.win.has_value();
        kept = m.spec.keep;
      }
    // (2.6.0: a house of the map stays the map's own – the door goes among the windows the map draws)
    CHECK(door && (windows || kept), "the eastern house has a door, and windows: by rule, or the map's own");
    CHECK(copyFacade(ed, from, both) == 0, "again: nothing to do");
    built = false;
  }
}

void stampsOnDevice() {
  forgetDevice();
  plat::localStorage().removeItem(STAMPS_KEY);
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  CHECK(stamps().empty(), "none yet");
  patch::CollShape s;
  s.x = 140;
  s.z = 103;
  s.l = 2;
  s.w = 0.3;
  addShape(ed, s);
  std::vector<Thing> group;
  for (Thing& t : thingsNear(ed.world(), {}, 140, 100, 2)) group.push_back(t);
  group.push_back(*ed.selected);
  const std::vector<Clip> clips = stampClips(group);
  CHECK(clips.size() == 2 && clips[1].kind == "collider" && std::abs(clips[1].dz - 1.5) < 0.01 && !clips[1].v.has("of"), "a lamp and a barrier, round their middle");
  CHECK(saveStamp("Lamp with barrier", clips) && stamps().size() == 1 && stamps()[0].clips.size() == 2 && stamps()[0].clips[1].kind == "collider", "kept and read again");
  CHECK(saveStamp("Lamp with barrier", clips) && stamps().size() == 1, "the same name replaces it");
  CHECK(!saveStamp("", clips) && !saveStamp("x", {}), "no name, nothing in it: not kept");
  CHECK(pasteThings(ed, stamps()[0].clips, 300, 150, 3.14159265 / 2) && count(p.west(), "lamp") == 2, "put down elsewhere, turned");
  const patch::TileCollision* c = p.set->collision(tileKey(IX, IZ));
  CHECK(c && c->shapes.size() == 2 && std::abs(c->shapes[1].x - 301.5) < 0.05 && std::abs(c->shapes[1].z - 150) < 0.05, "the barrier turned with it: %.2f %.2f", c && c->shapes.size() > 1 ? c->shapes[1].x : 0.0, c && c->shapes.size() > 1 ? c->shapes[1].z : 0.0);
  CHECK(deleteStamp("Lamp with barrier") && stamps().empty() && !deleteStamp("Lamp with barrier"), "deleted");
}

void screen() {
  forgetDevice();
  plat::localStorage().removeItem(STAMPS_KEY);
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const El ui = dom::el("div");
  const El canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const auto camera = perspectiveCamera(60, 2, 0.1, 3000);
  camera->position.set(40, 250, 170.5);
  camera->lookAt(40, 50, 170);
  camera->updateMatrixWorld();
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [&p](double x, double z) { return p.tiles->heightAt(x, z); };
  Shell shell(host);
  shell.open(40, 50, 170);
  shell.viewBtn.click();
  shell.frame(*camera);
  ThingsUi& things = *shell.things;
  PatternHost ph;
  ph.editor = &ed;
  ph.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  ph.paste = [&](const std::vector<Clip>& clips) {
    things.clipboard = clips;
    things.tool.clear();
    things.arm("paste");
  };
  PatternsUi pat(ph);
  things.manyMore = [&](const El& into, const std::vector<Thing>& t) { pat.many(into, t); };
  things.addMore = [&](const El& grid) { pat.addTiles(grid, [&] { shell.closePanel(); }); };
  const auto pressIn = [&](const El& where, const char* attr, const std::string& value) {
    for (const El& b : where.querySelectorAll(".ed-btn"))
      if (b.dataset(attr) == value) {
        b.click();
        return true;
      }
    return false;
  };
  const El layer = shell.touch;
  const auto pointer = [&layer](const char* type, double x, double y) {
    dom::Event e;
    e.type = type;
    e.clientX = x;
    e.clientY = y;
    e.pointerId = 3;
    e.pointerType = "touch";
    dom::native::dispatch(layer, e);
  };
  const auto at = [&](double x, double z) {
    double cx = 0, cy = 0;
    things.project(x, 50, z, cx, cy);
    return std::array<double, 2>{cx, cy};
  };
  // the area tool fills with bollards in rows
  shell.addBtn.click();
  CHECK(pressIn(shell.panel, "kind", "fill") && things.tool == "forest" && things.fillWhat == "object:bollard" && wordsOf(shell.hint) == "Draw the area with one finger", "Fill an area: bollards at first");
  CHECK(pressIn(shell.panel, "what", "object:bench") && things.fillWhat == "object:bench" && wordsOf(shell.panel).find("In rows") != std::string::npos, "benches; its settings");
  for (const El& r : shell.panel.querySelectorAll(".ed-line"))
    if (r.dataset("set") == "fillSpacing") r.querySelectorAll(".ed-btn")[1].click();
  CHECK(things.fillSpacing == 7, "7 m apart");
  {
    const auto a = at(20, 150), b = at(60, 150), c = at(60, 190), d = at(20, 190);
    pointer("pointerdown", a[0], a[1]);
    for (const auto& q : {b, c, d, a}) pointer("pointermove", q[0], q[1]);
    pointer("pointerup", a[0], a[1]);
  }
  CHECK(count(p.west(), "bench") >= 16 && things.tool.empty() && ed.session.steps.size() == 1, "benches in rows: %zu", count(p.west(), "bench"));
  // several selected: mirror, a stamp
  std::vector<Thing> benches;
  for (Thing& t : thingsNear(ed.world(), {}, 40, 170, 60))
    if (t.label == "bench") benches.push_back(t);
  choose(ed, benches);
  shell.refresh();
  CHECK(wordsOf(shell.inspector).find("Mirror north–south") != std::string::npos && pressIn(shell.inspector, "act", "mirrorCopy") && count(p.west(), "bench") == 2 * benches.size(), "mirrored copies");
  ed.undo();
  choose(ed, benches);
  shell.refresh();
  CHECK(pressIn(shell.inspector, "act", "stampKeep") && pat.naming, "keep as a stamp: a name is asked");
  shell.refresh();
  const El row = shell.inspector.querySelector(".ed-stamp-name");
  const El input = row ? row.querySelector("input") : El();
  CHECK(input && input.value() == "Stamp 1", "a name offered");
  CHECK(pressIn(shell.inspector, "act", "stampSave") && stamps().size() == 1 && stamps()[0].name == "Stamp 1" && stamps()[0].clips.size() == benches.size(), "kept under the name offered (%zu)", stamps().size());
  // "Add" offers it; pressed, it is the copy to put down
  shell.addBtn.click();
  CHECK(pressIn(shell.panel, "kind", "stamp") && things.tool == "paste" && things.clipboard.size() == benches.size(), "the stamp from Add: put it down");
  // the stamps' panel
  El panel = dom::el("div");
  pat.panel(panel);
  CHECK(wordsOf(panel).find("Stamp 1") != std::string::npos && pressIn(panel, "act", "stampDelete") && stamps().empty(), "listed; deleted");
}

void words() {
  const std::string dir = "web/lang/editor/";
  if (!std::filesystem::exists(dir + "en.json")) return;
  for (const LangInfo& l : LANGS) {
    std::ifstream in(dir + l.code + ".json");
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(putTexts(l.code, json), "%s", l.code.c_str());
    for (const char* key : {"ed.add.fill", "ed.hint.fill", "ed.fill.rows", "ed.mirror.road", "ed.mirror.copy", "ed.stamp.keep", "ed.stamp.title", "ed.section.copy", "ed.facade.copy", "ed.step.fill"}) {
      const std::string own = text(key, l.code);
      CHECK(own != key && (l.code == "en" || own != text(key, "en")), "%s: %s is not translated", l.code.c_str(), key);
    }
  }
}

}  // namespace

int main() {
  places();
  fill();
  mirror();
  roadsAndFacades();
  stampsOnDevice();
  screen();
  words();
  if (failures) {
    std::printf("editor_patterns_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_patterns_test: ok");
  return 0;
}
