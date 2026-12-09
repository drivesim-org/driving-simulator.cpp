// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Dimension lines (2.6.0, lane x – editor/tools/dimension.h, ui/editor/dimensions.h, the tape's lines that stay in
 * ui/editor/notes.h; docs/EDITOR.md 4.8 "Measuring", as built 2.6.0), on the small map of editor_things.h:
 *
 *  - a bench 10 m before the street's kerb, a lamp 5 m beside it: its lines – to the kerb (7 m), to the lamp (5 m) –
 *    and none to a wall (none within 15 m); typed 3 m to the kerb, the bench stands there in the tile's own list (what
 *    is drawn and collided with), one step; −/+ step 10 cm; "2,5" typed in the sheet's field is 2.5 m;
 *  - by the houses: the distance to the nearest wall, typed down to a metre;
 *  - the sheet's rows and the lines over the picture with their lengths; the switch that hides them;
 *  - the tape kept as a dimension line: drawn dimmed with its length, still there for a new panel of the same map
 *    (kept on the device), gone when cleared.
 */
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/dimension.h"
#include "editor_things.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/plat.h"
#include "ui/editor/dimensions.h"
#include "ui/editor/notes.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

const TileObject* objectAt(Place& p, double x, double z) {
  for (const TileObject& o : p.west().header.objects)
    if (std::hypot(o.x - x, o.z - z) < 0.02) return &o;
  return nullptr;
}

const Dimension* ofKind(const std::vector<Dimension>& list, const std::string& kind) {
  for (const Dimension& d : list)
    if (d.kind == kind) return &d;
  return nullptr;
}

void type(const El& field, const std::string& words) {
  field.value(words);
  dom::Event e;
  e.type = "change";
  dom::native::dispatch(field, e);
}

std::string en(const std::string& key, const TrParams& params) { return text(key, "en", params); }

void distances() {
  std::printf("  the distances of a selected thing\n");
  forgetDevice();
  plat::localStorage().removeItem(DIMENSIONS_KEY);
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  Json bench = Json::makeObject();
  bench.set("k", Json("bench"));
  CHECK(ed.add("object", 205, 290) && ed.add("object", 200, 290, bench), "a lamp, and a bench 5 m beside it, 7 m before the kerb");
  CHECK(ed.tap(above(200, 290), DOWN) && ed.selected && ed.selected->kind == "object" && std::abs(ed.selected->x - 200) < 0.01, "the bench selected");
  std::vector<Dimension> dims = thingDimensions(ed, *ed.selected);
  const Dimension* kerb = ofKind(dims, "kerb");
  const Dimension* lamp = ofKind(dims, "thing");
  CHECK(kerb && std::abs(kerb->metres - 7) < 0.01 && std::abs(kerb->z2 - 297) < 0.01 && std::abs(kerb->x2 - 200) < 0.01 && kerb->what == "Schulstraße", "to the kerb: 7 m (%g)", kerb ? kerb->metres : -1.0);
  CHECK(lamp && std::abs(lamp->metres - 5) < 0.01 && lamp->what == "lamp", "to the lamp: 5 m (%g)", lamp ? lamp->metres : -1.0);
  CHECK(!ofKind(dims, "wall"), "no wall within 15 m");
  if (!kerb) return;
  const size_t steps = ed.session.cursor;
  CHECK(setDimension(ed, *kerb, 3) && ed.session.cursor == steps + 1, "3 m to the kerb: one step");
  CHECK(objectAt(p, 200, 294) && objectAt(p, 200, 294)->k == "bench" && !objectAt(p, 200, 290), "the bench stands 3 m before the kerb in the tile's list");
  dims = thingDimensions(ed, *ed.selected);
  CHECK(ofKind(dims, "kerb") && std::abs(ofKind(dims, "kerb")->metres - 3) < 0.01 && !setDimension(ed, *ofKind(dims, "kerb"), 3), "it is 3 m now; 3 m again is no step");
  lamp = ofKind(dims, "thing");
  CHECK(lamp && std::abs(lamp->metres - std::hypot(5.0, 4.0)) < 0.01, "to the lamp now: %g m", lamp ? lamp->metres : -1.0);
  if (lamp) {
    CHECK(setDimension(ed, *lamp, 2), "2 m from the lamp");
    const double x = ed.selected->x, z = ed.selected->z;
    CHECK(std::abs(std::hypot(x - 205, z - 290) - 2) < 0.02 && objectAt(p, x, z), "it stands 2 m from the lamp, along the line it was on (%g, %g)", x, z);
  }
  CHECK(ed.undo() && ed.undo() && objectAt(p, 200, 290), "both undone");

  // the sheet: a row per line, the number typed, −/+
  CHECK(ed.tap(above(200, 290), DOWN) && ed.selected, "the bench again");
  DimensionsHost h;
  h.editor = &ed;
  h.t = en;
  DimensionsUi ui(h);
  El into = dom::el("div");
  ui.extra(into, *ed.selected);
  El kerbRow, wallRow;
  for (const El& r : into.querySelectorAll(".ed-dim")) {
    if (r.dataset("dim") == "kerb") kerbRow = r;
    if (r.dataset("dim") == "wall") wallRow = r;
  }
  CHECK(into.querySelectorAll(".ed-dim").size() == 2 && kerbRow && !wallRow && kerbRow.textContent().find("To the kerb of Schulstraße") != std::string::npos, "two rows, the kerb's named: %s",
        kerbRow ? kerbRow.textContent().c_str() : "-");
  El field = kerbRow ? kerbRow.querySelector("input.ed-num") : El();
  CHECK(field && field.value() == "7" && field.getAttribute("inputmode") == "decimal", "its field says 7 (%s)", field ? field.value().c_str() : "-");
  if (field) type(field, "2,5");
  CHECK(objectAt(p, 200, 294.5), "typed \"2,5\": 2.5 m before the kerb");
  into = dom::el("div");
  ui.extra(into, *ed.selected);
  for (const El& r : into.querySelectorAll(".ed-dim"))
    if (r.dataset("dim") == "kerb") r.querySelector(".ed-dim-more").click();
  CHECK(objectAt(p, 200, 294.4), "+: 10 cm further from it");
  into = dom::el("div");
  ui.extra(into, *ed.selected);
  for (const El& r : into.querySelectorAll(".ed-dim"))
    if (r.dataset("dim") == "kerb") type(r.querySelector("input.ed-num"), "far");
  CHECK(objectAt(p, 200, 294.4), "what is no number moves nothing");
  // the lines over the picture, each with its length; hidden by the switch
  std::vector<ShellOutline> lines = ui.outlines();
  CHECK(lines.size() == 2 && !lines[0].closed && lines[0].cls == "dim" && lines[0].xz.size() == 4 && lines[0].label == "2.6 m", "two lines with their lengths (%s)", lines.empty() ? "-" : lines[0].label.c_str());
  into = dom::el("div");
  ui.extra(into, *ed.selected);
  into.querySelector(".ed-dims-show").click();
  CHECK(!ui.show && ui.outlines().empty(), "switched off: no lines");
  DimensionsUi again(h);
  CHECK(!again.show, "kept on the device");
  plat::localStorage().removeItem(DIMENSIONS_KEY);
  forgetDevice();
}

void walls() {
  std::printf("  the distance to a wall\n");
  forgetDevice();
  patch::PatchStore store;
  built = true;
  Place p;
  built = false;
  Editor ed(p.host(&store));
  Json bench = Json::makeObject();
  bench.set("k", Json("bench"));
  CHECK(ed.add("object", 245, 165, bench) && ed.tap(above(245, 165), DOWN) && ed.selected, "a bench 5 m before the house");
  const std::vector<Dimension> dims = thingDimensions(ed, *ed.selected);
  const Dimension* wall = ofKind(dims, "wall");
  CHECK(wall && std::abs(wall->metres - 5) < 0.01 && std::abs(wall->z2 - 160) < 0.01, "to the wall: 5 m (%g)", wall ? wall->metres : -1.0);
  if (wall) CHECK(setDimension(ed, *wall, 1) && objectAt(p, 245, 161), "typed 1 m: it stands a metre before the wall");
  forgetDevice();
}

void kept() {
  std::printf("  dimension lines that stay\n");
  forgetDevice();
  plat::localStorage().removeItem(DIMLINES_KEY);
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  NotesHost h;
  h.editor = &ed;
  h.t = en;
  {
    NotesPanel notes(h);
    notes.beginMeasure();
    notes.tapped(100, 50, 100);
    notes.tapped(112, 50, 105);
    std::vector<ShellOutline> lines = notes.outlines();
    bool live = false;
    for (const ShellOutline& o : lines) live = live || (o.active && o.label == "13 m");
    CHECK(live, "the tape while it is out: its length at its middle");
    const El bar = dom::el("div");
    notes.toolBar(bar);
    El keep = bar.querySelector(".ed-tool-keepline");
    CHECK(keep && !keep.disabled(), "\"Keep as a dimension line\" in the tool's bar");
    if (keep) keep.click();
    CHECK(!notes.measuring && notes.keptLines.size() == 1, "kept; the tape is put away");
  }
  NotesPanel notes(h);
  CHECK(notes.keptLines.size() == 1 && notes.keptLines[0].words == "13 m" && notes.keptLines[0].xz.size() == 4, "a new panel of the same map has it (kept on the device)");
  bool dimmed = false;
  for (const ShellOutline& o : notes.outlines()) dimmed = dimmed || (o.cls == "dim kept" && o.label == "13 m" && !o.closed);
  CHECK(dimmed, "drawn dimmed with its length");
  const El panel = dom::el("div");
  notes.panel(panel);
  El clear = panel.querySelector(".ed-dimlines-clear");
  CHECK(clear && clear.textContent().find("(1)") != std::string::npos, "\"Clear the dimension lines (1)\" in the panel");
  if (clear) clear.click();
  CHECK(notes.keptLines.empty() && !plat::localStorage().getItem(DIMLINES_KEY), "cleared, on the device too");
  forgetDevice();
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  distances();
  walls();
  kept();
  if (failures) {
    std::printf("editor_dims26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_dims26_test: ok\n");
  return 0;
}
