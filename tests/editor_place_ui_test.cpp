// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The screens of placing in 3D (2.6, lane p – ui/editor/position.h, ui/editor/assist.h; docs/EDITOR.md 5.8.1), through
 * the in-memory DOM, on the small made-up map of editor_things.h with its two houses:
 *
 *  - the library's "Put down" with a tap on a wall: the model is fixed to the wall at once – one step;
 *  - the "Position" box of that window: relative to the wall; a centimetre typed into "Along the wall"; + and − in the
 *    step chosen; the frames (ground, map, previous thing); pitch typed; size typed; a place copied and pasted;
 *  - "Attach to": the wall tool armed, its bar, a tap on the other house's wall; "Back to the ground";
 *  - "Select several" under a placed thing: the editor adds taps to the selection;
 *  - several things: the offset typed and applied, turned, lined up, kept as a group and dissolved;
 *  - the placing aid's sheet: the clearances typed and stepped, the switches; what stands too near said under the
 *    inspector and drawn red; "Next free place";
 *  - a typed number as people write it.
 */
#include <algorithm>
#include <cmath>
#include <string>

#include "editor/tools/assist.h"
#include "editor/tools/attach.h"
#include "editor/tools/group.h"
#include "editor/tools/object.h"
#include "editor_place3d.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/plat.h"
#include "ui/editor/assist.h"
#include "ui/editor/position.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using namespace p3d;
using dom::El;

namespace {

bool press(const El& where, const char* attr, const std::string& value) {
  for (const El& b : where.querySelectorAll(".ed-btn"))
    if (b.dataset(attr) == value && !b.disabled()) {
      b.click();
      return true;
    }
  return false;
}

/** the row of a key (an empty element: none) */
El rowOf(const El& where, const std::string& key) {
  for (const El& r : where.querySelectorAll(".ed-row"))
    if (r.dataset("key") == key) return r;
  return El();
}

/** a number typed into a row's field */
bool type(const El& where, const std::string& key, const std::string& text) {
  const El row = rowOf(where, key);
  if (!row) return false;
  const El input = row.querySelector("input");
  if (!input) return false;
  input.value(text);
  dom::native::dispatch(input, "change");
  return true;
}

std::string shown(const El& where, const std::string& key) {
  const El row = rowOf(where, key);
  const El input = row ? row.querySelector("input") : El();
  return input ? input.value() : std::string("?");
}

void screens() {
  forgetDevice();
  plat::localStorage().removeItem(ASSIST_KEY);
  tmap::built = true;
  models();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  installAttach(ed);
  installAssist(ed);
  const PickWorld world = ed.world();
  std::string said, placing = WINDOW;
  int redrawn = 0, several = 0;
  PlaceHost ph;
  ph.editor = &ed;
  ph.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  ph.redraw = [&] { redrawn++; };
  ph.say = [&](const std::string& words) { said = words; };
  ph.placing = [&] { return placing; };
  ph.placingSize = [] { return 1.0; };
  ph.placed = [&] { placing.clear(); };
  ph.selectSeveral = [&] { several++; };
  const std::shared_ptr<Group> scene = make<Group>();
  ph.scene = [&]() -> Object3D* { return scene.get(); };
  PlaceUi ui(ph);
  const auto box = [&] {
    El into = dom::el("div");
    if (ed.selected) ui.extra(into, *ed.selected);
    return into;
  };

  CHECK(std::isnan(typedNumber("")) && std::isnan(typedNumber("abc")) && typedNumber("1,25") == 1.25 && typedNumber(" -3.5 m") == -3.5 && typedNumber("12") == 12, "a number as people type it");

  // --- "Put down" and a tap on the wall: on the wall at once ---
  const size_t before = ed.session.cursor;
  CHECK(ui.rayTapped(Vector3(245, 54.5, 140), Vector3(0, 0, 1)) && placing.empty(), "the model being put down meets a wall: taken");
  CHECK(ed.session.cursor == before + 1, "one step (%zu)", ed.session.cursor - before);
  TileObject o = selectedObject(ed);
  CHECK(o.a.value_or("") == WINDOW && o.on && o.on->k == "wall" && near(o.z, 149.95) && near(o.x, 245) && near(o.dy.value_or(0), 3.8), "the window on the wall, at the upper storey's sill: %.2f %.2f %.2f", o.x, o.z,
        o.dy.value_or(0));
  const patch::Ref made = ed.selected ? ed.selected->ref : patch::Ref();
  CHECK(ed.undo() && modelsIn(p).empty() && ed.redo() && modelsIn(p).size() == 1, "undone and done again as one");
  ed.select(findThing(made, world));
  CHECK(ed.selected.has_value(), "the window selected");
  if (!ed.selected) return;
  // (nothing is being put down any more: a tap is the shell's)
  CHECK(!ui.rayTapped(Vector3(245, 54.5, 140), Vector3(0, 0, 1)), "no tool, nothing put down: not taken");
  // (with the placing aid's "fixed to the wall" off, the library's own tap puts it on the ground)
  {
    AssistSettings s = assistOf(ed);
    s.stick = false;
    setAssist(ed, s);
    placing = CRATE;
    CHECK(!ui.rayTapped(Vector3(245, 54.5, 140), Vector3(0, 0, 1)) && placing == CRATE, "switched off: the wall does not take it");
    placing.clear();
    s.stick = true;
    setAssist(ed, s);
  }

  // --- the Position box ---
  El into = box();
  CHECK(into.textContent().find("Position") != std::string::npos && into.textContent().find("Along the wall") != std::string::npos && into.textContent().find("Fixed to a wall") != std::string::npos,
        "the box of a window on a wall: %s", into.textContent().c_str());
  CHECK(shown(into, "pos:x") == "5" && shown(into, "pos:h") == "3.8" && shown(into, "pos:z") == "0", "relative to the wall: 5 m along, 3.8 m up, on it (%s %s %s)", shown(into, "pos:x").c_str(),
        shown(into, "pos:h").c_str(), shown(into, "pos:z").c_str());
  CHECK(type(into, "pos:x", "5,01"), "5,01 typed");
  o = selectedObject(ed);
  CHECK(o.on && near(o.on->u, 5.01, 1e-6) && near(std::abs(o.x - 245), 0.01, 1e-6), "a centimetre along the wall (%.3f)", o.x);
  // + in steps of 1 cm, then 10 cm
  into = box();
  CHECK(press(into, "len", "0.01") && ui.lenStep == 0.01, "the step: 1 cm");
  into = box();
  {
    const El row = rowOf(into, "pos:h");
    CHECK(row && press(row, "step", "+") && near(selectedObject(ed).on->v, 3.81, 1e-6), "+ : a centimetre up the wall");
  }
  into = box();
  CHECK(press(into, "len", "0.1"), "the step: 10 cm");
  into = box();
  {
    const El row = rowOf(into, "pos:z");
    CHECK(row && press(row, "step", "+") && near(selectedObject(ed).on->d, 0.1, 1e-6) && near(selectedObject(ed).z, 149.85), "+ : 10 cm off the wall");
    into = box();
    CHECK(press(rowOf(into, "pos:z"), "step", "-") && near(selectedObject(ed).on->d, 0, 1e-6), "− : flush again");
  }
  // what is no number changes nothing
  {
    into = box();
    const size_t cursor = ed.session.cursor;
    const int drawn = redrawn;
    CHECK(type(into, "pos:x", "wide") && ed.session.cursor == cursor && redrawn > drawn, "no number: nothing changes, the box is drawn anew");
  }
  // the other frames
  into = box();
  CHECK(press(into, "frame", "map") && ui.frame == PlaceFrame::Map, "relative to the map");
  into = box();
  CHECK(into.textContent().find("East (X)") != std::string::npos && shown(into, "pos:h") == "53.81", "the map's numbers: its height %s", shown(into, "pos:h").c_str());
  CHECK(press(into, "frame", "ground"), "relative to the ground");
  into = box();
  CHECK(shown(into, "pos:h") == "3.81" && shown(into, "pos:yaw") == "180", "above the ground 3.81 m, turned 180° (%s, %s)", shown(into, "pos:h").c_str(), shown(into, "pos:yaw").c_str());
  // tipped and sized by typing
  CHECK(type(into, "pos:pitch", "12.5") && near(selectedObject(ed).pitch.value_or(0) * 180 / 3.14159265358979, 12.5, 0.01), "tipped forwards 12.5°");
  into = box();
  CHECK(type(into, "pos:sy", "1.5") && near(selectedObject(ed).sy.value_or(1), 1.5, 1e-6) && type(box(), "pos:sy", "1") && !selectedObject(ed).sy, "one and a half times as high, and as imported again");
  CHECK(type(box(), "pos:pitch", "0") && !selectedObject(ed).pitch, "upright again");
  // typed on the ground's frame, x: it leaves the wall and stands free
  CHECK(type(box(), "pos:x", "244") && near(selectedObject(ed).x, 244) && !selectedObject(ed).on, "x typed: free of the wall");
  CHECK(ed.undo() && selectedObject(ed).on.has_value(), "undone: on the wall");
  const patch::Ref window = ed.selected->ref;

  // --- attach to: the wall tool, the other house ---
  into = box();
  CHECK(press(into, "act", "attWall") && ui.tool == "wall", "the wall tool armed");
  {
    El bar = dom::el("div");
    ui.toolBar(bar);
    CHECK(bar.textContent().find("Tap the wall of a house") != std::string::npos, "its bar");
  }
  CHECK(ui.rayTapped(Vector3(255, 51.5, 140), Vector3(0, 0, 1)) && ui.tool.empty(), "a tap on the eastern house's wall");
  o = selectedObject(ed);
  CHECK(o.on && o.on->k == "wall" && patch::refFromJson(o.on->b).n == 1 && near(o.x, 255) && near(o.z, 149.95) && near(o.on->v, 0.9), "on the eastern house, at the ground storey's sill: %.2f %.2f, %.2f up", o.x, o.z,
        o.on ? o.on->v : 0);
  // a tap that meets no wall says so
  into = box();
  CHECK(press(into, "act", "attWall") && ui.rayTapped(Vector3(100, 60, 50), Vector3(0, -1, 0)) && said.find("No wall there") != std::string::npos && ui.tool.empty(), "no wall there: %s", said.c_str());
  // back to the ground
  into = box();
  CHECK(press(into, "act", "attGround") && !selectedObject(ed).on && !selectedObject(ed).dy, "back to the ground");
  CHECK(box().textContent().find("Fixed to a wall") == std::string::npos, "the box says nothing of a wall any more");
  // a place copied and pasted onto a crate
  into = box();
  CHECK(press(into, "act", "posCopy") && said.find("Position copied") != std::string::npos, "its place copied");
  {
    AssistSettings s = assistOf(ed);
    s.on = false;
    setAssist(ed, s);
  }
  CHECK(placeModel(ed, CRATE, 150, 100), "a crate");
  const patch::Ref crate = ed.selected->ref;
  into = box();
  CHECK(into.textContent().find("Previous thing") != std::string::npos && press(into, "frame", "previous"), "relative to the thing selected before");
  into = box();
  CHECK(shown(into, "pos:x") == "-105" && shown(into, "pos:z") == "-49.95", "105 m west of the window, 49.95 m north of it (%s, %s)", shown(into, "pos:x").c_str(), shown(into, "pos:z").c_str());
  CHECK(type(into, "pos:x", "2") && near(selectedObject(ed).x, 257), "2 m east of it, typed");
  CHECK(press(box(), "act", "posPasteTurn") && near(std::cos(selectedObject(ed).yaw.value_or(0)), -1, 1e-3) && near(selectedObject(ed).x, 257), "its angles pasted");

  // --- select several ---
  CHECK(press(box(), "act", "several") && ed.adding && several == 1, "Select several: taps add to the selection");
  ed.adding = false;

  // --- dragged: the ghost of the model where it would land; dropped on a wall it is fixed to it ---
  {
    CHECK(placeModel(ed, WINDOW, 245, 130), "another window, on the ground");
    const std::array<double, 3> ground{245, 50, 135};
    ui.dragging(Vector3(245, 80, 135), DOWN, &ground);
    CHECK(ui.ghost() && scene->children.size() == 1 && near(ui.ghost()->position.x, 245) && near(ui.ghost()->position.z, 135) && near(ui.ghost()->position.y, 50), "the ghost under the finger, on the ground");
    CHECK(near(selectedObject(ed).z, 130), "the thing itself stays until it is dropped");
    // the finger over the house's wall: the ghost on the wall, at the upper storey's sill, turned to it
    ui.dragging(Vector3(245, 54.5, 140), Vector3(0, 0, 1), &ground);
    CHECK(ui.ghost() && scene->children.size() == 1 && near(ui.ghost()->position.z, 149.95) && near(ui.ghost()->position.y, 53.8) && ui.ghostObject() && ui.ghostObject()->on, "over a wall: the ghost on the wall (%.2f, %.2f)",
          ui.ghost() ? ui.ghost()->position.z : 0, ui.ghost() ? ui.ghost()->position.y : 0);
    {
      Vector3 front(0, 0, 1);
      if (ui.ghost()) front.applyQuaternion(ui.ghost()->quaternion);
      CHECK(near(front.z, -1, 1e-3), "looking out of it");
    }
    const size_t cursor = ed.session.cursor;
    CHECK(ui.dropped(false) && !ui.ghost() && scene->children.empty() && ed.session.cursor == cursor + 1, "dropped: the ghost gone, one step");
    o = selectedObject(ed);
    CHECK(o.on && o.on->k == "wall" && near(o.z, 149.95) && near(o.dy.value_or(0), 3.8) && ui.frame == PlaceFrame::Wall, "fixed to the wall where the ghost was");
    // a drag broken off changes nothing
    ui.dragging(Vector3(245, 80, 135), DOWN, &ground);
    CHECK(ui.ghost() && !ui.ghostObject()->on && !ui.dropped(true) && !ui.ghost() && selectedObject(ed).on.has_value(), "broken off: still on the wall");
    // dragged off the wall onto the ground: it stands free there
    ui.dragging(Vector3(245, 80, 135), DOWN, &ground);
    CHECK(ui.dropped(false) && !selectedObject(ed).on && !selectedObject(ed).dy && near(selectedObject(ed).x, 245) && near(selectedObject(ed).z, 135), "dropped on the ground: free of the wall");
    // with "fixed to the wall" off the wall does not take it
    AssistSettings s = assistOf(ed);
    s.stick = false;
    setAssist(ed, s);
    ui.dragging(Vector3(245, 54.5, 140), Vector3(0, 0, 1), &ground);
    CHECK(ui.ghostObject() && !ui.ghostObject()->on && !ui.dropped(false), "switched off: the drop is the shell's own");
    s.stick = true;
    setAssist(ed, s);
    CHECK(ed.remove(), "that window away again");
  }

  // --- several together ---
  {
    std::vector<Thing> both;
    both.push_back(*findThing(window, world));
    both.push_back(*findThing(crate, world));
    choose(ed, both);
    CHECK(ed.selectedCount() == 2, "two selected");
    const auto many = [&] {
      El m = dom::el("div");
      ui.many(m, chosen(ed));
      return m;
    };
    El m = many();
    CHECK(m.textContent().find("Move together") != std::string::npos && m.textContent().find("Keep as a group") != std::string::npos, "the box of several: %s", m.textContent().c_str());
    CHECK(!press(m, "act", "manyOffset"), "no offset yet: nothing to apply");
    CHECK(type(m, "many:dx", "1.5") && type(many(), "many:dy", "0,25") && type(many(), "many:dz", "-2"), "an offset typed");
    const double wx = findThing(window, world)->x, cz = findThing(crate, world)->z;
    const size_t cursor = ed.session.cursor;
    CHECK(press(many(), "act", "manyOffset") && ed.session.cursor == cursor + 1, "applied: one step");
    CHECK(near(findThing(window, world)->x, wx + 1.5) && near(findThing(crate, world)->z, cz - 2) && near(objectOf(*findThing(crate, world)).dy.value_or(0), 0.25), "both moved by it");
    CHECK(ed.selectedCount() == 2, "still selected");
    // turned round their middle, a quarter
    CHECK(type(many(), "many:turn", "90") && ui.turnBy == 90, "90° typed");
    const std::array<double, 3> mid = middleOf(chosen(ed));
    CHECK(press(many(), "act", "manyTurnLeft"), "turned left");
    const std::array<double, 3> after = middleOf(chosen(ed));
    // (they stood 50 m apart north to south, two metres east to west: now the other way round)
    CHECK(near(after[0], mid[0], 0.02) && near(after[2], mid[2], 0.02) && near(std::abs(findThing(window, world)->z - findThing(crate, world)->z), 2, 0.03) &&
              std::abs(findThing(window, world)->x - findThing(crate, world)->x) > 49,
          "round the middle: now one east of the other");
    // onto one x; a group
    CHECK(press(many(), "act", "align:height") && near(objectOf(*findThing(window, world)).dy.value_or(0), objectOf(*findThing(crate, world)).dy.value_or(0)), "at one height");
    CHECK(press(many(), "act", "group") && groupOf(*findThing(crate, world)) == "Group 1" && groupOf(*findThing(window, world)) == "Group 1", "kept as \"Group 1\"");
    m = many();
    CHECK(m.textContent().find("Group: Group 1") != std::string::npos && press(m, "act", "ungroup") && groupOf(*findThing(crate, world)).empty(), "and dissolved");
    // one of a group selected: the box offers the whole group
    CHECK(nameGroup(ed, chosen(ed), "stall"), "a group");
    ed.others.clear();
    ed.select(findThing(crate, world));
    into = box();
    CHECK(into.textContent().find("Select the whole group stall") != std::string::npos && press(into, "act", "groupSelect") && ed.selectedCount() == 2, "one tap: the whole group");
    ed.others.clear();
  }

  // --- the placing aid ---
  {
    AssistHost ah;
    ah.editor = &ed;
    ah.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
    ah.redraw = [&] { redrawn++; };
    ah.say = [&](const std::string& words) { said = words; };
    AssistUi aid(ah);
    const auto sheet = [&] {
      El s = dom::el("div");
      aid.panel(s);
      return s;
    };
    El s = sheet();
    CHECK(s.textContent().find("Placing aid") != std::string::npos && s.textContent().find("Distance upwards (Y)") != std::string::npos, "the sheet: %s", s.textContent().c_str());
    CHECK(!assistOf(ed).on && press(s, "assist", "on") && assistOf(ed).on, "switched on");
    CHECK(type(sheet(), "clear:x", "1,5") && near(assistOf(ed).x, 1.5, 1e-9), "1.5 m along x, typed");
    CHECK(press(rowOf(sheet(), "clear:z"), "step", "+") && near(assistOf(ed).z, 0.75, 1e-9) && press(rowOf(sheet(), "clear:z"), "step", "-") && near(assistOf(ed).z, 0.5, 1e-9), "z stepped up and down");
    CHECK(press(rowOf(sheet(), "clear:y"), "step", "-") && near(assistOf(ed).y, 0, 1e-9), "no distance below nothing");
    CHECK(type(sheet(), "clear:x", "0.5") && press(sheet(), "assist", "walls") && !assistOf(ed).walls && press(sheet(), "assist", "walls") && assistOf(ed).walls, "walls off and on");
    CHECK(press(sheet(), "assist", "stick") && !assistOf(ed).stick && press(sheet(), "assist", "stick"), "\"fixed to the wall tapped\" off and on");
    // a crate put exactly onto another (the aid asked nothing): said under its inspector, drawn red, moved clear
    CHECK(ed.addAt("object", 300, 100, [] {
      Json v = Json::makeObject();
      v.set("k", Json("model"));
      v.set("a", Json(CRATE));
      return v;
    }(), false), "a crate");
    CHECK(ed.addAt("object", 300.4, 100, [] {
      Json v = Json::makeObject();
      v.set("k", Json("model"));
      v.set("a", Json(CRATE));
      return v;
    }(), false) && near(selectedObject(ed).x, 300.4), "another, in it");
    El under = dom::el("div");
    aid.extra(under, *ed.selected);
    CHECK(under.textContent().find("Too near to other things: 1") != std::string::npos, "said: %s", under.textContent().c_str());
    const std::vector<ShellOutline> red = aid.outlines();
    CHECK(red.size() == 2 && red[0].cls == "warn" && red[0].active && red[0].xz.size() == 8 && !red[1].active, "its footprint and the other's, red (%zu)", red.size());
    // (the ghost of the drag: red on the other crate, not three metres beside it)
    CHECK(aid.blockedAt(300.2, 100) && !aid.blockedAt(303, 100) && aid.blockedAt(300.2, 100.04), "the ghost is red where it may not stand");
    CHECK(press(under, "act", "nextFree") && std::abs(selectedObject(ed).x - 300) >= 1.49, "next free place: beside it (%.2f)", selectedObject(ed).x);
    under = dom::el("div");
    aid.extra(under, *ed.selected);
    CHECK(under.textContent().empty() && aid.outlines().empty(), "nothing to say any more");
  }
  plat::localStorage().removeItem(ASSIST_KEY);
  tmap::built = false;
}

}  // namespace

int main() {
  screens();
  if (tmap::failures) {
    std::printf("editor_place_ui_test: %d failure(s)\n", tmap::failures);
    return 1;
  }
  std::puts("editor_place_ui_test: ok");
  return 0;
}
