// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Garages and things that open in the editor (2.6, lane g – editor/tools/garage.h, openable.h, ui/editor/garage.h;
 * docs/EDITOR.md 5.8.2), on the small made-up map of editor_things.h with its two houses:
 *
 *  - a garage put down "open": one step; in the tile's list as an object of kind 'garage' with its record and how its
 *    doors open; open at the start – a car drives in between its walls (the collisions made of it as the game makes
 *    them); undone and done again;
 *  - changed: a double garage with roller doors, shut – one step; now two doors bar the way; it is met by a tap where
 *    its box is (its roof, not only its middle), and a crate put down inside it stays inside (the placing aid knows a
 *    garage is hollow);
 *  - a garage's door alone on a house's wall: against the wall, looking out of it;
 *  - a model made to open: hinged left, the angle and time changed, open at the start, not opening any more;
 *  - the screens through the in-memory page: "Add" → Garage, its bar's "open at the start", a tap; the sheet's
 *    choices; a model's "It opens";
 *  - "Done" and the game started again with the patch: the garage is there as it was left.
 */
#include <algorithm>
#include <cmath>
#include <string>

#include "editor/tools/asset.h"
#include "editor/tools/assist.h"
#include "editor/tools/garage.h"
#include "editor/tools/object.h"
#include "editor/tools/openable.h"
#include "editor_place3d.h"
#include "game/openables.h"
#include "patch/garage.h"
#include "platform/dom.h"
#include "platform/plat.h"
#include "physics/collision.h"
#include "ui/editor/garage.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using namespace p3d;
using dom::El;

namespace {

const double PI = 3.14159265358979323846;

/** the garages of the loaded tiles */
std::vector<TileObject> garages(Place& p) {
  std::vector<TileObject> out;
  for (auto& entry : p.tiles->tiles)
    for (const TileObject& o : entry.second->header.objects)
      if (o.k == "garage") out.push_back(o);
  return out;
}

/** the collisions of the things that open, as the game makes them of the loaded tiles (game/game_openables.cpp) */
std::unique_ptr<SceneryCollider> collide(Place& p, Openables& all) {
  auto c = std::make_unique<SceneryCollider>();
  for (auto& entry : p.tiles->tiles) {
    all.tile(entry.first, entry.second->header.objects);
    std::vector<double> walls;
    all.walls(entry.first, walls);
    c->add({.key = "open:" + entry.first, .rings = nullptr, .ringCounts = nullptr, .ringSkip = nullptr, .segments = nullptr, .discs = {}, .tallWalls = walls, .tallPosts = {}});
  }
  return c;
}

bool press(const El& where, const char* attr, const std::string& value) {
  for (const El& b : where.querySelectorAll(".ed-btn"))
    if (b.dataset(attr) == value) {
      b.click();
      return true;
    }
  return false;
}

/** the button of a row (by the row's data-key): which = "-" | "+" (a stepper) or a data-value of a choice */
bool pressIn(const El& where, const std::string& key, const std::string& which) {
  for (const El& r : where.querySelectorAll(".ed-row"))
    if (r.dataset("key") == key)
      for (const El& b : r.querySelectorAll(".ed-btn"))
        if (b.dataset("step") == which || b.dataset("value") == which) {
          b.click();
          return true;
        }
  return false;
}

void tools() {
  forgetDevice();
  tmap::built = true;
  models();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  installAssist(ed);
  const PickWorld world = ed.world();

  // --- a garage put down, open ---
  const patch::GarageSpec usual;
  CHECK(placeGarage(ed, usual, true, 150, 100, 0) && ed.session.cursor == 1, "a garage put down: one step");
  CHECK(ed.selected && garageThing(*ed.selected) && garageOpen(*ed.selected) && ed.selected->editable(), "selected: a garage, open at the start");
  {
    const std::vector<TileObject> all = garages(p);
    CHECK(all.size() == 1 && near(all[0].x, 150) && near(all[0].z, 100) && near(all[0].y, 50) && all[0].op && all[0].op->open && all[0].op->k == "up" && all[0].p.empty(), "in the tile's list (%zu)", all.size());
  }
  const double front = 100 + patch::garageFrontZ(usual);
  {
    Openables all;
    const std::unique_ptr<SceneryCollider> c = collide(p, all);
    CHECK(all.list.size() == 1 && all.list[0].open && near(all.list[0].v, 1), "its door is open when the game starts");
    // (a car looking south into the garage: yaw π)
    bool free = true;
    for (double z = front - 8; z <= 100.2; z += 0.25) free = free && !c->blocked(150, 50, z, PI);
    CHECK(free, "placed open: driven into, from 8 m before it to its middle");
    CHECK(c->blocked(150, 50, 101.6, PI) && c->blocked(151.3, 50, 100, PI) && c->blocked(151.4, 50, front, PI), "its back wall, its side wall and the wall beside the door stop the car");
    all.toggle(0, 1);
    for (int i = 0; i < 60; i++) all.step(0.1);
    std::vector<double> walls;
    c->remove("open:" + all.list[0].tile);
    all.walls(all.list[0].tile, walls);
    c->add({.key = "open:" + all.list[0].tile, .rings = nullptr, .ringCounts = nullptr, .ringSkip = nullptr, .segments = nullptr, .discs = {}, .tallWalls = walls, .tallPosts = {}});
    CHECK(c->blocked(150, 50, front - 1, PI) && !c->blocked(150, 50, front - 4, PI), "tapped shut: the car is stopped by the door");
  }
  CHECK(ed.undo() && garages(p).empty() && ed.redo() && garages(p).size() == 1, "undone and done again");

  // --- changed: double, roller doors, shut ---
  ed.select(std::nullopt);
  CHECK(ed.tap(above(150, 100), DOWN) && ed.selected && garageThing(*ed.selected), "a tap on it selects it (%s)", ed.selected ? ed.selected->kind.c_str() : "nothing");
  {
    patch::GarageSpec g = garageOf(*ed.selected);
    g.n = 2;
    g.door = "roller";
    g.roof = "gable";
    g.wc = "#b9856a";
    CHECK(setGarage(ed, g, false) && ed.session.cursor == 2, "changed: one step");
    CHECK(!setGarage(ed, g, false) && ed.session.cursor == 2, "the same again: no step");
    const std::vector<TileObject> all = garages(p);
    const patch::GarageSpec now = all.size() == 1 ? patch::garageFrom(all[0].p) : patch::GarageSpec();
    CHECK(all.size() == 1 && now.n == 2 && now.door == "roller" && now.roof == "gable" && now.wc == "#b9856a" && all[0].op && !all[0].op->open && all[0].op->k == "roll", "a double garage with roller doors, shut (%s)",
          all.empty() ? "" : all[0].p.c_str());
    CHECK(ed.selected && garageThing(*ed.selected) && !garageOpen(*ed.selected), "still selected");
    Openables doors;
    const std::unique_ptr<SceneryCollider> c = collide(p, doors);
    CHECK(doors.list.size() == 2 && !doors.list[0].open, "two doors, shut");
    CHECK(c->blocked(150 + patch::garageDoorX(now, 0), 50, front - 1, PI) && c->blocked(150 + patch::garageDoorX(now, 1), 50, front - 1, PI), "both bar the way");
    // met where its box is: a ray down onto its roof, two and a half metres from its middle
    ed.select(std::nullopt);
    CHECK(ed.tap(above(152.5, 101.5), DOWN) && ed.selected && garageThing(*ed.selected), "a tap on its roof selects it (%s)", ed.selected ? ed.selected->kind.c_str() : "nothing");
    // a crate put down inside it stays inside: a garage is hollow
    const Thing garage = *ed.selected;
    CHECK(placeModel(ed, CRATE, 150 + patch::garageDoorX(now, 0), 100.5), "a crate put into the first bay");
    const TileObject crate = selectedObject(ed);
    CHECK(near(crate.x, 150 + patch::garageDoorX(now, 0)) && near(crate.z, 100.5), "… stays where it was put (%.2f, %.2f)", crate.x, crate.z);
    CHECK(ed.undo(), "the crate taken back");
    // the room inside, for a filling
    double floor = 0, height = 0;
    const std::vector<double> room = garageRoom(garage, floor, height);
    CHECK(room.size() == 8 && near(floor, 50 + patch::GARAGE_FLOOR) && near(height, now.h - patch::GARAGE_FLOOR) && near(std::abs(room[2] - room[0]), 2 * now.w + patch::GARAGE_WALL) && near(std::abs(room[5] - room[3]), now.d),
          "its room: %.2f × %.2f m, %.2f high", room.size() == 8 ? std::abs(room[2] - room[0]) : 0, room.size() == 8 ? std::abs(room[5] - room[3]) : 0, height);
  }

  // --- a garage's door alone on a house's wall (the western house's north wall: z = 150, looking north) ---
  {
    const std::optional<WallHit> wall = pickWall(Vector3(245, 51, 140), Vector3(0, 0, 1), world);
    CHECK(wall && near(wall->z, 150) && near(wall->nz, -1), "the north wall met");
    if (wall) {
      const size_t before = ed.session.cursor;
      CHECK(placeGarageDoor(ed, usual, false, *wall) && ed.session.cursor == before + 1, "a door on the wall: one step");
      const TileObject o = selectedObject(ed);
      const patch::GarageSpec g = patch::garageFrom(o.p);
      CHECK(o.k == "garage" && !g.body && g.n == 1 && o.op && !o.op->open, "a door alone (%s)", o.p.c_str());
      // against the wall, looking out of it: its front (−z of its own) is the wall's normal; its frame a hand's width before the wall
      const patch::Vec3 frontAt = patch::objectPoint(o, {0, 0, patch::garageFrontZ(g)});
      CHECK(near(o.x, 245, 0.02) && near(frontAt[2], 150 - 0.2, 0.02) && near(o.y, wall->foot), "against the wall (its front at z %.2f)", frontAt[2]);
      Openables doors;
      doors.tile("t", {o});
      CHECK(doors.list.size() == 1 && doors.pick({245, 51, 140}, {0, 0, 1}) == 0, "a ray at it means its door");
      CHECK(ed.undo(), "taken back");
    }
    // (a wall too short for a door: none)
    WallHit shortWall;
    shortWall.wall = 0;
    shortWall.len = 1.2;
    CHECK(!placeGarageDoor(ed, usual, false, shortWall), "no door on a wall of 1.2 m");
  }

  // --- a model made to open ---
  {
    const size_t before = ed.session.cursor;
    CHECK(placeModel(ed, WINDOW, 300, 100) && ed.selected && canOpen(*ed.selected) && !opensOf(*ed.selected), "a model: it can be made to open, it does not yet");
    const ObjectOpens left = openPreset(*ed.selected, "left");
    CHECK(left.k == "swing" && near(left.at[0], -0.6) && near(left.ax[1], 1) && near(left.by, PI / 2, 1e-3) && openWay(left) == "left", "hinged at its left edge");
    CHECK(setOpens(ed, left) && ed.session.cursor == before + 2, "it opens: one step");
    TileObject o = selectedObject(ed);
    CHECK(o.op && o.op->k == "swing" && near(o.op->at[0], -0.6) && !o.op->open && Openables::opens(o), "in its record");
    ObjectOpens more = *o.op;
    more.by = 2;
    more.t = 3;
    more.open = true;
    CHECK(setOpens(ed, more) && selectedObject(ed).op && near(selectedObject(ed).op->by, 2) && selectedObject(ed).op->open, "further, slower, open at the start");
    for (const std::string& way : openWays()) CHECK(openWay(openPreset(*ed.selected, way)) == way, "the way '%s' is known again", way.c_str());
    CHECK(near(openPreset(*ed.selected, "slide").by, 1.2) && near(openPreset(*ed.selected, "up").by, 1.4), "it slides by its width, goes up by its height");
    CHECK(setOpens(ed, std::nullopt) && !selectedObject(ed).op && !setOpens(ed, std::nullopt), "it opens no more");
    // (a lamp cannot be made to open; a garage opens by itself)
    CHECK(ed.add("object", 320, 100) && ed.selected && !canOpen(*ed.selected), "a lamp does not open");
    CHECK(ed.undo(), "the lamp taken back");
  }

  // --- "Done", and the game started again with the patch ---
  const std::optional<Finished> done = ed.finish("garage", false);
  CHECK(done && done->doc && !done->doc->ops.empty(), "Done");
  if (done && done->doc) {
    auto set = std::make_shared<patch::PatchSet>();
    set->generated = BUILD;
    set->add(done->doc, true);
    Place again(set);
    const std::vector<TileObject> all = garages(again);
    const patch::GarageSpec now = all.size() == 1 ? patch::garageFrom(all[0].p) : patch::GarageSpec();
    CHECK(all.size() == 1 && now.n == 2 && now.door == "roller" && all[0].op && !all[0].op->open, "started again: the garage as it was left (%zu)", all.size());
    CHECK(set->count(patch::OpState::Orphaned) == 0 && set->count(patch::OpState::Unsupported) == 0, "%s", set->reportText().c_str());
  }
  tmap::built = false;
}

void screens() {
  forgetDevice();
  tmap::built = true;
  models();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const El ui = dom::el("div");
  dom::body().append(ui);
  GarageHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  std::string said, opened;
  h.say = [&](const std::string& words) { said = words; };
  h.openPanel = [&](const std::string& name) { opened = name; };
  GarageUi g(h);

  // "Add": two tiles; the garage armed
  El grid = dom::el("div");
  bool closed = false;
  g.addTiles(grid, [&] { closed = true; });
  CHECK(grid.querySelectorAll(".ed-kind").size() == 2 && grid.textContent().find("Garage") != std::string::npos, "Add: a garage, a garage's door");
  CHECK(press(grid, "kind", "garage") && closed && g.tool == "place", "the garage armed");
  // its bar: what a tap does, open or shut at the start, turned, more, cancel
  El bar = dom::el("div");
  g.toolBar(bar);
  CHECK(bar.textContent().find("Tap where the garage is to stand") != std::string::npos && bar.textContent().find("Door open at the start") != std::string::npos, "the bar says what a tap does and asks about the door");
  CHECK(!garageChoice(ed).open && press(bar, "act", "garageOpen") && garageChoice(ed).open, "open at the start: chosen in the bar");
  CHECK(press(bar, "act", "garageTurn") && near(garageChoice(ed).turn, 45), "turned by 45°");
  CHECK(press(bar, "act", "garageMore") && opened == "garage", "more choices: its panel");
  // the panel: the next garage's choices
  El panel = dom::el("div");
  g.panel(panel);
  CHECK(pressIn(panel, "n", "+") && garageChoice(ed).spec.n == 2 && garageChoice(ed).open, "the panel: a double garage");
  panel = dom::el("div");
  g.panel(panel);
  CHECK(panel.textContent().find("Double") != std::string::npos && pressIn(panel, "door", "sectional") && garageChoice(ed).spec.door == "sectional", "… with sectional doors");
  // a tap: it stands, open
  CHECK(g.tapped(150, 50, 100) && g.tool.empty() && ed.session.cursor == 1 && said.find("open") != std::string::npos, "a tap puts it down (%s)", said.c_str());
  CHECK(ed.selected && garageThing(*ed.selected) && garageOpen(*ed.selected) && garageOf(*ed.selected).n == 2 && garageOf(*ed.selected).door == "sectional", "as chosen: double, sectional, open");
  CHECK(near(objectOf(*ed.selected).yaw.value_or(0), PI / 4, 1e-3), "turned as chosen");
  CHECK(!g.tapped(160, 50, 100), "the tool is done: the next tap is the shell's");

  // its sheet: the same choices, each a step
  const auto sheet = [&] {
    El into = dom::el("div");
    if (ed.selected) g.extra(into, *ed.selected);
    return into;
  };
  El into = sheet();
  CHECK(into.querySelectorAll(".ed-row").size() >= 10 && into.textContent().find("Door open at the start") != std::string::npos, "the sheet: its choices (%zu rows)", into.querySelectorAll(".ed-row").size());
  CHECK(press(into, "act", "open") && ed.session.cursor == 2 && ed.selected && !garageOpen(*ed.selected), "shut at the start: one step");
  CHECK(pressIn(sheet(), "door", "leaves") && garageOf(*ed.selected).door == "leaves" && objectOf(*ed.selected).op->k == "swing", "two leaves: its doors swing");
  CHECK(pressIn(sheet(), "roof", "mono") && garageOf(*ed.selected).roof == "mono", "one slope");
  CHECK(pressIn(sheet(), "w", "+") && near(garageOf(*ed.selected).w, 3.25), "a bay 3.25 m wide");
  CHECK(pressIn(sheet(), "dh", "-") && near(garageOf(*ed.selected).dh, 2.0), "the door 2 m high");
  CHECK(pressIn(sheet(), "dc", "#8a2a25") && garageOf(*ed.selected).dc == "#8a2a25", "a red door");
  CHECK(pressIn(sheet(), "n", "-") && garageOf(*ed.selected).n == 1 && sheet().textContent().find("Single") != std::string::npos, "single again");
  CHECK(press(sheet(), "act", "lamp") && !garageOf(*ed.selected).lamp, "no lamp");
  const size_t steps = ed.session.cursor;
  CHECK(ed.undo() && garageOf(*ed.selected).lamp && ed.session.cursor == steps - 1, "undone: one step each");

  // the door on a wall: armed, a tap by its ray
  grid = dom::el("div");
  g.addTiles(grid, nullptr);
  CHECK(press(grid, "kind", "garage:door") && g.tool == "door", "the door for a wall armed");
  CHECK(!g.tapped(245, 50, 140), "a tap on the ground is not its");
  CHECK(g.rayTapped(Vector3(245, 51, 140), Vector3(0, 0, 1)) && g.tool.empty() && ed.selected && !garageOf(*ed.selected).body, "a tap on the house's wall: the door is on it");
  g.tool = "door";
  said.clear();
  CHECK(g.rayTapped(Vector3(100, 80, 100), Vector3(0, -1, 0)) && !said.empty(), "a tap beside any house: said, nothing put (%s)", said.c_str());

  // a model's "It opens"
  CHECK(placeModel(ed, WINDOW, 300, 100), "a model");
  into = sheet();
  CHECK(into.querySelector(".ed-opens").textContent().find("It opens") != std::string::npos && into.querySelectorAll(".ed-row").empty(), "its sheet asks whether it opens");
  {
    bool pressed = false;
    for (const El& b : into.querySelectorAll(".ed-btn"))
      if (b.dataset("value") == "right" && !pressed) {
        b.click();
        pressed = true;
      }
    CHECK(pressed && opensOf(*ed.selected) && openWay(*opensOf(*ed.selected)) == "right", "a door hinged right");
  }
  into = sheet();
  CHECK(into.querySelectorAll(".ed-row").size() == 2 && into.textContent().find("90°") != std::string::npos, "now: how far, how long (%s)", into.textContent().c_str());
  CHECK(pressIn(into, "by", "+") && near(opensOf(*ed.selected)->by, 95 * PI / 180, 1e-3), "95°");
  CHECK(pressIn(sheet(), "t", "+") && near(opensOf(*ed.selected)->t, 2), "two seconds");
  CHECK(press(sheet(), "act", "opensOpen") && opensOf(*ed.selected)->open, "open at the start");
  {
    bool pressed = false;
    for (const El& b : sheet().querySelectorAll(".ed-btn"))
      if (b.dataset("value") == "none" && !pressed) {
        b.click();
        pressed = true;
      }
    CHECK(pressed && !opensOf(*ed.selected), "it opens no more");
  }
  // (cancel)
  g.tool = "place";
  bar = dom::el("div");
  g.toolBar(bar);
  CHECK(press(bar, "act", "garageCancel") && g.tool.empty(), "cancelled");
  ui.remove();
  tmap::built = false;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  tools();
  screens();
  if (tmap::failures) {
    std::printf("editor_garage_test: %d failed\n", tmap::failures);
    return 1;
  }
  std::puts("editor_garage_test: ok");
  return 0;
}
