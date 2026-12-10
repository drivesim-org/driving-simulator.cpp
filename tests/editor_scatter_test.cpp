// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Bulk filling in the editor (2.6, lane g – editor/tools/scatter.h, ui/editor/scatter.h; docs/EDITOR.md 5.8.2), on
 * the small made-up map of editor_things.h:
 *
 *  - "fill this garage": forty models of three kinds into a double garage that stands askew – one step, one operation
 *    `fill` (not forty `add`s); in the tile's list each with its filling's name; none reaches through a wall, the
 *    wall between the bays, the floor or the ceiling, none into another (nothing overlaps, nothing outside the volume);
 *    undone and done again: the same things;
 *  - rolled again: other places, as many rules kept; made single things: the same things, each its own; removed;
 *  - an outline on the ground: on the ground at each place, nothing into the lamp that stands there; "tops": only
 *    onto the crate that stands there;
 *  - the screens: the set chosen (all, only Poly Haven's, one ticked, drawn more often), how many, where; "Fill this
 *    garage" on the garage's sheet; a filling's thing: "Roll again", "Make them single things", "Remove the filling";
 *    "Fill an area" with the set;
 *  - "Done": the patch holds the one operation; the game started again with it has the same things at the same places.
 */
#include <algorithm>
#include <cmath>
#include <set>
#include <string>

#include "core/geom.h"
#include "editor/tools/asset.h"
#include "editor/tools/garage.h"
#include "editor/tools/object.h"
#include "editor/tools/scatter.h"
#include "editor_place3d.h"
#include "patch/fillset.h"
#include "patch/garage.h"
#include "platform/dom.h"
#include "platform/plat.h"
#include "ui/editor/scatter.h"
#include "ui/editor/texts.h"
#include "platform/native/native.h"  // (2.6.x lane editor)

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using namespace p3d;
using dom::El;

namespace {

const char* const BARREL = "a-0000000000000000000000b2";
const char* const CHAIR = "a-0000000000000000000000c3";

/** three models of the player's library: the crate (1 m each way), a barrel from Poly Haven, a chair */
void library() {
  patch::Assets::get().clear();
  patch::AssetMeta c;
  c.id = CRATE;
  c.kind = "model";
  c.name = "Crate";
  c.box = {-0.5, 0, -0.5, 0.5, 1, 0.5};
  patch::Assets::get().put(c, nullptr, true);
  patch::AssetMeta b;
  b.id = BARREL;
  b.kind = "model";
  b.name = "Barrel 01";
  b.from = "polyhaven:barrel_01";
  b.box = {-0.3, 0, -0.3, 0.3, 0.9, 0.3};
  patch::Assets::get().put(b, nullptr, true);
  patch::AssetMeta ch;
  ch.id = CHAIR;
  ch.kind = "model";
  ch.name = "Chair";
  ch.box = {-0.25, 0, -0.25, 0.25, 0.8, 0.25};
  patch::Assets::get().put(ch, nullptr, true);
}

/** the things of a filling in the loaded tiles ('*': of any filling), in the order of their places */
std::vector<TileObject> filled(Place& p, const std::string& fill = "*") {
  std::vector<TileObject> out;
  for (auto& entry : p.tiles->tiles)
    for (const TileObject& o : entry.second->header.objects)
      if (o.f && (fill == "*" || *o.f == fill)) out.push_back(o);
  std::sort(out.begin(), out.end(), [](const TileObject& a, const TileObject& b) { return a.x != b.x ? a.x < b.x : a.z < b.z; });
  return out;
}

std::string places(const std::vector<TileObject>& things) {
  std::string s;
  for (const TileObject& o : things) s += jsonText(o) + "\n";
  return s;
}

std::array<patch::Vec3, 8> cornersOf(const patch::ObjectBox& b) {
  std::array<patch::Vec3, 8> out{};
  size_t n = 0;
  for (const double sx : {-1.0, 1.0})
    for (const double sy : {-1.0, 1.0})
      for (const double sz : {-1.0, 1.0}) {
        patch::Vec3 q = b.c;
        for (size_t k = 0; k < 3; k++) q[k] += b.axis[0][k] * b.h[0] * sx + b.axis[1][k] * b.h[1] * sy + b.axis[2][k] * b.h[2] * sz;
        out[n++] = q;
      }
  return out;
}

/**
 * How many things of a garage's filling reach out of its room – through a wall, the wall between two bays, the floor
 * or the ceiling – and how many pairs of them reach into each other.
 */
void judge(const TileObject& garage, const std::vector<TileObject>& things, int& through, int& overlapping) {
  through = overlapping = 0;
  const patch::GarageSpec g = patch::garageFrom(garage.p);
  const std::array<double, 6> in = patch::garageInside(g);
  const std::array<patch::Vec3, 3> ax = patch::objectAxes(garage.yaw.value_or(0));
  std::vector<patch::ObjectBox> boxes;
  for (const TileObject& o : things) boxes.push_back(patch::objectBox(o));
  for (size_t i = 0; i < boxes.size(); i++) {
    bool out = false;
    for (const patch::Vec3& c : cornersOf(boxes[i])) {
      // (the corner in the garage's own metres)
      const double dx = c[0] - garage.x, dz = c[2] - garage.z;
      const double x = dx * ax[0][0] + dz * ax[0][2], z = dx * ax[2][0] + dz * ax[2][2], y = c[1] - objectY(garage);
      out = out || x < in[0] - 0.006 || x > in[3] + 0.006 || z < in[2] - 0.006 || z > in[5] + 0.006 || y < in[1] - 0.011 || y > in[4] + 0.001;
      // the walls between the bays
      for (int b = 1; b < g.n; b++) {
        const double wall = patch::garageDoorX(g, b) - g.w / 2 - patch::GARAGE_WALL;
        out = out || (x > wall + 0.006 && x < wall + patch::GARAGE_WALL - 0.006);
      }
    }
    if (out) through++;
    for (size_t j = i + 1; j < boxes.size(); j++)
      if (patch::boxesTooNear(boxes[i], boxes[j])) overlapping++;
  }
}

bool press(const El& where, const char* attr, const std::string& value) {
  for (const El& b : where.querySelectorAll(".ed-btn"))
    if (b.dataset(attr) == value) {
      b.click();
      return true;
    }
  return false;
}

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

ScatterChoice small() {
  ScatterChoice c;
  c.models = {{CRATE, 1}, {BARREL, 2}, {CHAIR, 1}};
  c.count = 40;
  c.sizeFrom = 0.5;
  c.sizeTo = 0.8;
  c.on = "stack";
  return c;
}

void tools() {
  forgetDevice();
  library();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  CHECK(libraryModels().size() == 3 && libraryModels(true).size() == 1 && libraryModels(true)[0] == BARREL, "the library: three models, one of them from Poly Haven");
  {
    const ScatterChoice c = scatterChoice(ed);
    CHECK(c.models.empty() && c.count == 40 && c.on == "stack" && near(c.turn, 360), "as it comes: forty, stacked, turned any way");
    setScatterChoice(ed, small());
    const ScatterChoice back = scatterChoice(ed);
    CHECK(back.models.size() == 3 && back.models[1].second == 2 && near(back.sizeFrom, 0.5) && near(back.sizeTo, 0.8), "kept with the editor");
  }

  // --- a double garage, askew; filled ---
  patch::GarageSpec spec;
  spec.n = 2;
  CHECK(placeGarage(ed, spec, true, 150, 100, 0.5), "a double garage, turned");
  const Thing garage = *ed.selected;
  const TileObject garageObject = selectedObject(ed);
  CHECK(fillGarage(ed, garage, ScatterChoice()) == 0 && ed.session.cursor == 1, "no model chosen: nothing, no step");
  const int n = fillGarage(ed, garage, small());
  CHECK(n == 40 && ed.session.cursor == 2, "forty things, one step (%d)", n);
  CHECK(ed.session.steps[1].ops.size() == 1 && ed.session.steps[1].ops[0].op == "fill", "… of one operation (%zu)", ed.session.steps[1].ops.size());
  CHECK(ed.selected && garageThing(*ed.selected), "the garage stays selected");
  const std::string fill = ed.session.id + ":" + ed.session.steps[1].ops[0].id;
  const std::vector<TileObject> first = filled(p, fill);
  CHECK(first.size() == 40, "in the tile's list: forty things of that filling (%zu)", first.size());
  {
    int through = 0, overlapping = 0;
    judge(garageObject, first, through, overlapping);
    CHECK(through == 0, "none reaches through a wall, the floor or the ceiling (%d)", through);
    CHECK(overlapping == 0, "none reaches into another (%d pairs)", overlapping);
    std::set<std::string> kinds;
    bool onFloor = false, onOthers = false;
    for (const TileObject& o : first) {
      kinds.insert(o.a.value_or(""));
      onFloor = onFloor || o.dy.value_or(0) < 0.05;
      onOthers = onOthers || o.dy.value_or(0) > 0.3;
      CHECK(o.k == "model" && o.s.value_or(1) >= 0.499 && o.s.value_or(1) <= 0.801, "a model, sized as asked");
    }
    CHECK(kinds.size() == 3 && onFloor, "all three kinds, on the floor%s", onOthers ? " and on each other" : "");
  }
  CHECK(fillThings(ed, fill).size() == 40 && fillOpOf(ed, fill).has_value(), "the filling's things, and the operation that made them");
  CHECK(ed.undo() && filled(p).empty() && ed.redo() && places(filled(p, fill)) == places(first), "undone and done again: the same things");

  // --- one of them: named by its filling; turned by hand; the others stay ---
  {
    ed.select(fillThings(ed, fill)[3]);
    CHECK(ed.selected && ed.selected->editable() && fillOf(*ed.selected) == fill && ed.selected->ref.p.rfind(fill + "#", 0) == 0, "one of them selected: a thing of the filling (%s)", ed.selected ? ed.selected->ref.p.c_str() : "");
    const double x = ed.selected->x, z = ed.selected->z;
    CHECK(ed.set("yaw", Json(1.0)), "turned by hand");
    bool turned = false;
    for (const TileObject& o : filled(p, fill)) turned = turned || (near(o.x, x) && near(o.z, z) && near(o.yaw.value_or(0), 1.0, 1e-3));
    CHECK(turned && filled(p, fill).size() == 40, "it is turned, the others are as they were");
    CHECK(ed.undo(), "taken back");
  }

  // --- rolled again ---
  ed.select(std::nullopt);
  CHECK(ed.tap(above(150, 100), DOWN) && ed.selected && garageThing(*ed.selected), "a tap on the garage's roof selects the garage, not what is in it");
  {
    const int again = rerollFill(ed, fill);
    CHECK(again > 30 && ed.session.cursor == 3, "rolled again: one step (%d things)", again);
    const std::vector<TileObject> now = filled(p);
    CHECK(static_cast<int>(now.size()) == again && places(now) != places(first) && filled(p, fill).empty(), "other things at other places; the old filling is gone");
    int through = 0, overlapping = 0;
    judge(garageObject, now, through, overlapping);
    CHECK(through == 0 && overlapping == 0, "still none through a wall or in another (%d, %d)", through, overlapping);
    CHECK(ed.selected && garageThing(*ed.selected), "the garage stays selected");
    // made single things: the same things, none of a filling any more – each its own
    const std::string second = *now[0].f;
    const int single = splitFill(ed, second);
    std::vector<TileObject> models;
    for (auto& entry : p.tiles->tiles)
      for (const TileObject& o : entry.second->header.objects)
        if (o.k == "model") models.push_back(o);
    CHECK(single == again && filled(p).empty() && static_cast<int>(models.size()) == again, "single things: %d, none of a filling (%zu models)", single, models.size());
    CHECK(ed.session.steps[ed.session.cursor - 1].ops.size() == static_cast<size_t>(again) + 1, "one step: the filling gone, an add each");
    CHECK(ed.undo() && static_cast<int>(filled(p, second).size()) == again, "undone: the filling again");
    CHECK(removeFill(ed, second) && filled(p).empty(), "removed: nothing of it left");
    CHECK(ed.undo() && ed.undo() && places(filled(p, fill)) == places(first), "back to the first filling");
  }

  // --- an outline on the ground, round the lamp at (140, 100) ---
  {
    ScatterChoice c = small();
    c.count = 12;
    c.on = "floor";
    const std::vector<double> outline = {136, 96, 144, 96, 144, 104, 136, 104};
    const int made = scatter(ed, c, outline);
    CHECK(made == 12, "twelve things round the lamp (%d)", made);
    const std::string area = ed.session.id + ":" + ed.session.steps[ed.session.cursor - 1].ops[0].id;
    int atLamp = 0, outside = 0;
    patch::ObjectBox lamp;
    lamp.c = {140, 51, 100};
    lamp.h = {0.2, 1, 0.2};
    for (const TileObject& o : filled(p, area)) {
      CHECK(near(o.y, 50) && o.dy.value_or(0) < 0.02, "on the ground");
      const patch::ObjectBox b = patch::objectBox(o);
      if (patch::boxesTooNear(b, lamp)) atLamp++;
      for (const patch::Vec3& q : cornersOf(b)) outside += pointInRing(q[0], q[2], outline) ? 0 : 1;
    }
    CHECK(atLamp == 0 && outside == 0, "none into the lamp (%d), none out of the outline (%d corners)", atLamp, outside);
    CHECK(ed.undo(), "taken back");
    // "tops": only onto the crate that stands there (2 m each way)
    CHECK(placeModel(ed, CRATE, 300, 100, 0, 2), "a big crate");
    c.on = "tops";
    c.count = 3;
    c.sizeFrom = c.sizeTo = 0.5;
    const std::vector<double> round = {296, 96, 304, 96, 304, 104, 296, 104};
    const int top = scatter(ed, c, round);
    CHECK(top == 3, "three things for its top (%d)", top);
    for (const TileObject& o : filled(p)) {
      if (o.x < 290) continue;
      CHECK(near(patch::objectBox(o).lo(), 52, 0.02) && std::abs(o.x - 300) <= 1.001 && std::abs(o.z - 100) <= 1.001, "on the crate's top (%.2f)", patch::objectBox(o).lo());
    }
    CHECK(ed.undo() && ed.undo(), "taken back");
    CHECK(scatter(ed, c, {296, 96, 304, 96, 304, 104, 296, 104}) == 0, "no tops there any more: nothing, no step");
  }

  // --- "Done": one operation; the game started again has the same things ---
  const size_t cursor = ed.session.cursor;
  const std::optional<Finished> done = ed.finish("scatter", false);
  CHECK(done && done->doc, "Done (%zu steps)", cursor);
  if (done && done->doc) {
    size_t fills = 0, adds = 0;
    for (const patch::Op& o : done->doc->ops) {
      fills += o.op == "fill" ? 1 : 0;
      adds += o.op == "add" ? 1 : 0;
    }
    CHECK(fills == 1 && adds == 1 && done->doc->ops.size() == 2, "the patch: the garage and one fill (%zu operations)", done->doc->ops.size());
    CHECK(std::find(done->doc->needs.begin(), done->doc->needs.end(), "fill") != done->doc->needs.end(), "it says it needs 'fill'");
    const std::vector<std::string> named = patch::assetsNamed(*done->doc);
    CHECK(named.size() == 3, "it names its three models (%zu)", named.size());
    auto set = std::make_shared<patch::PatchSet>();
    set->generated = BUILD;
    set->add(done->doc, true);
    Place again(set);
    const std::string id = done->doc->id + ":" + done->doc->ops[1].id;
    CHECK(places(filled(again, id)) == places(first) && !first.empty(), "started again: the same forty things at the same places (%zu)", filled(again, id).size());
    CHECK(set->count(patch::OpState::Orphaned) == 0 && set->count(patch::OpState::Unsupported) == 0, "%s", set->reportText().c_str());
  }
}

void screens() {
  forgetDevice();
  library();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const El ui = dom::el("div");
  dom::body().append(ui);
  ScatterHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  std::string said, opened;
  h.say = [&](const std::string& words) { said = words; };
  h.openPanel = [&](const std::string& name) { opened = name; };
  ScatterUi s(h);
  const auto panel = [&] {
    El into = dom::el("div");
    s.panel(into);
    return into;
  };
  El into = panel();
  CHECK(into.textContent().find("Random from a set") != std::string::npos && into.querySelectorAll(".ed-scatter-row").size() == 3, "the panel: the library's three models (%zu)", into.querySelectorAll(".ed-scatter-row").size());
  CHECK(into.textContent().find("Models in the set: 0") != std::string::npos && into.textContent().find("Only from Poly Haven (1)") != std::string::npos, "nothing chosen yet; one is Poly Haven's");
  CHECK(pressIn(into, "set", "polyhaven") && scatterChoice(ed).models.size() == 1 && scatterChoice(ed).models[0].first == BARREL, "only Poly Haven's");
  CHECK(pressIn(panel(), "set", "all") && scatterChoice(ed).models.size() == 3, "all of the library");
  CHECK(pressIn(panel(), "set", "none") && scatterChoice(ed).models.empty(), "none");
  // one ticked, drawn more often
  {
    into = panel();
    bool ticked = false;
    for (const El& row : into.querySelectorAll(".ed-scatter-row"))
      if (row.dataset("model") == CRATE) ticked = press(row, "act", "model");
    CHECK(ticked && scatterChoice(ed).models.size() == 1 && scatterChoice(ed).models[0].first == CRATE, "the crate ticked");
    into = panel();
    bool more = false;
    for (const El& row : into.querySelectorAll(".ed-scatter-row"))
      if (row.dataset("model") == CRATE) more = press(row, "step", "+");
    CHECK(more && scatterChoice(ed).models[0].second == 2 && panel().textContent().find("×2") != std::string::npos, "drawn twice as often");
  }
  CHECK(pressIn(panel(), "count", "+") && scatterChoice(ed).count == 50 && pressIn(panel(), "count", "-") && pressIn(panel(), "count", "-") && scatterChoice(ed).count == 30, "how many: 50, then 30");
  CHECK(pressIn(panel(), "on", "floor") && scatterChoice(ed).on == "floor" && pressIn(panel(), "on", "stack") && scatterChoice(ed).on == "stack", "on the floor, stacked");
  CHECK(pressIn(panel(), "turn", "-") && near(scatterChoice(ed).turn, 315) && pressIn(panel(), "tilt", "+") && near(scatterChoice(ed).tilt, 5), "turn within 315°, tipped up to 5°");
  CHECK(pressIn(panel(), "sizeFrom", "-") && near(scatterChoice(ed).sizeFrom, 0.9) && pressIn(panel(), "sizeTo", "-") && pressIn(panel(), "sizeTo", "-") && near(scatterChoice(ed).sizeTo, 0.8) && near(scatterChoice(ed).sizeFrom, 0.8),
        "sizes: from never above to");
  CHECK(pressIn(panel(), "gap", "+") && near(scatterChoice(ed).gap, 0.1), "a gap of 10 cm");
  {
    const uint32_t seed = scatterChoice(ed).seed;
    CHECK(press(panel(), "act", "scatterSeed") && scatterChoice(ed).seed != seed, "another roll");
  }
  CHECK(press(panel(), "act", "scatterAssets") && opened == "assets", "the way to more models");
  CHECK(panel().textContent().find("Select a garage") != std::string::npos, "nothing selected: it says where a filling goes");

  // a garage: "Fill this garage" on its sheet and in the panel
  CHECK(placeGarage(ed, patch::GarageSpec(), false, 150, 100, 0) && ed.selected, "a garage");
  CHECK(panel().querySelectorAll(".ed-btn").size() > 10 && press(panel(), "act", "fillGarage") && ed.session.cursor == 2 && !filled(p).empty(), "the panel fills the selected garage");
  CHECK(ed.undo() && filled(p).empty() && ed.selected && garageThing(*ed.selected), "taken back");
  into = dom::el("div");
  s.extra(into, *ed.selected);
  CHECK(into.textContent().find("Fill this garage (30)") != std::string::npos, "its sheet offers it (%s)", into.textContent().c_str());
  said.clear();
  CHECK(press(into, "act", "fillGarage") && ed.session.cursor == 2 && said.find("Things put down: ") == 0, "pressed: filled, said how many (%s)", said.c_str());
  const size_t have = filled(p).size();
  CHECK(have >= 6 && said == "Things put down: " + std::to_string(have), "as many as it says (%zu)", have);
  CHECK(press(into, "act", "scatterPanel") && opened == "scatter", "the way to the set");
  // (no model chosen: it says so and opens the set)
  {
    ScatterChoice none = scatterChoice(ed);
    const ScatterChoice keep = none;
    none.models.clear();
    setScatterChoice(ed, none);
    into = dom::el("div");
    s.extra(into, *ed.selected);
    opened.clear();
    CHECK(press(into, "act", "fillGarage") && said == "Choose the models first." && opened == "scatter" && ed.session.cursor == 2, "no model chosen: said, the set opened");
    setScatterChoice(ed, keep);
  }

  // a thing of the filling: what can be done with it
  const std::string fill = *filled(p)[0].f;
  ed.select(fillThings(ed, fill)[0]);
  into = dom::el("div");
  s.extra(into, *ed.selected);
  CHECK(into.textContent().find("Part of a filling. Things in it: " + std::to_string(have)) != std::string::npos, "its sheet says what it is one of (%s)", into.textContent().c_str());
  const std::string before = places(filled(p));
  CHECK(press(into, "act", "fillReroll") && places(filled(p)) != before && !filled(p).empty() && filled(p, fill).empty(), "Roll again");
  ed.select(fillThings(ed, *filled(p)[0].f)[0]);
  into = dom::el("div");
  s.extra(into, *ed.selected);
  const size_t now = filled(p).size();
  CHECK(press(into, "act", "fillSingle") && filled(p).empty(), "Make them single things");
  size_t models = 0;
  for (auto& entry : p.tiles->tiles)
    for (const TileObject& o : entry.second->header.objects) models += o.k == "model" ? 1 : 0;
  CHECK(models == now, "… they are all there, each its own (%zu of %zu)", models, now);
  CHECK(ed.undo() && filled(p).size() == now, "undone");
  ed.select(fillThings(ed, *filled(p)[0].f)[0]);
  into = dom::el("div");
  s.extra(into, *ed.selected);
  CHECK(press(into, "act", "fillRemove") && filled(p).empty(), "Remove the filling");

  // "Fill an area" with the set
  into = dom::el("div");
  s.areaTool(into);
  CHECK(into.textContent().find("Things: 30, models to choose from: 1") != std::string::npos && press(into, "act", "scatterPanel"), "the area tool says what the set is (%s)", into.textContent().c_str());
  said.clear();
  CHECK(s.fillOutline({300, 96, 308, 96, 308, 104, 300, 104}) && !filled(p).empty() && said.find("Things put down: ") == 0, "an outline filled (%s)", said.c_str());
  CHECK(!s.fillOutline({300, 96, 300.5, 96, 300.5, 96.5}) && said == "Nothing fits there.", "an outline too small: said");
  ui.remove();
}

}  // namespace

// --- 2.6.x lane editor: a Poly Haven category used as the set at once ---
void category() {
  forgetDevice();
  library();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  ScatterHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  std::string asked;
  // (Poly Haven stands in: the category's models are the barrel – in the library already – and the chair, "fetched")
  h.category = [&asked](std::string cat, std::function<void(size_t, size_t, const std::string&)> progress) -> Task<std::vector<std::string>> {
    asked = cat;
    if (progress) progress(1, 2, "Barrel");
    co_return std::vector<std::string>{BARREL, CHAIR};
  };
  ScatterUi s(h);
  s.categories = {{"furniture", 120}, {"props", 80}};
  El into = dom::el("div");
  s.panel(into);
  bool pressed = false;
  for (const El& b : into.querySelectorAll(".ed-scatter-cats button"))
    if (b.dataset("category") == "furniture") {
      b.click();
      pressed = true;
    }
  plat::native::pump();
  CHECK(pressed && asked == "furniture", "a category tapped: its models are asked for (%s)", asked.c_str());
  const ScatterChoice c = scatterChoice(ed);
  CHECK(c.models.size() == 2 && c.models[0].first == BARREL && c.models[1].first == CHAIR, "they are the set at once (%zu)", c.models.size());
  into = dom::el("div");
  s.panel(into);
  CHECK(into.textContent().find("furniture") != std::string::npos && into.textContent().find("Models in the set: 2") != std::string::npos, "the panel says so");
  // nothing fetched: said, the set stays
  h.category = [](std::string, std::function<void(size_t, size_t, const std::string&)>) -> Task<std::vector<std::string>> { co_return std::vector<std::string>{}; };
  ScatterUi empty(h);
  CHECK(!plat::native::wait(empty.useCategory("nothing")) && scatterChoice(ed).models.size() == 2, "a category with nothing fetched: the set stays");
}
// --- 2.6.x lane editor: end ---

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  tools();
  screens();
  category();  // (2.6.x lane editor)
  if (tmap::failures) {
    std::printf("editor_scatter_test: %d failed\n", tmap::failures);
    return 1;
  }
  std::puts("editor_scatter_test: ok");
  return 0;
}
