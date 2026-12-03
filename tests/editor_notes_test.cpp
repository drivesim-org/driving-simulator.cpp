// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's notes and the measuring tape (lane C, S6 – src/editor/tools/note_edit.cpp,
 * src/ui/editor/notes.*, docs/EDITOR.md 4.8), on the test town as a map in pieces:
 *
 *  - a note put at a place, changed (dealt with / open again), deleted, undone; in the saved patch a note that
 *    was changed is one operation; the notes of a finished patch are there when the map is loaded again, and a
 *    later patch takes one of them away;
 *  - the tape: its length along the ground it was tapped on, the area three points and more enclose;
 *  - the screen: "Notes" of the panel More – a note typed and put where the view looks, the list with "dealt
 *    with", "go there" and delete, the pins over the picture; "Measure" with its bar, and "keep as a note".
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
#include "ui/editor/notes.h"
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

void notes() {
  edtest::forgetDevice();
  patch::PatchStore store;
  std::string kept;
  {
    TownMap m;
    Editor ed(m.host(&store));
    CHECK(ed.notes().empty() && !ed.addNote(100, 100, "   ") && ed.addNote(100.004, 99.996, "  Check the kerb\there \n"), "a note put at a place; none without words");
    std::vector<patch::Note> list = ed.notes();
    CHECK(list.size() == 1 && list[0].text == "Check the kerb here" && list[0].x == 100 && list[0].z == 100 && !list[0].done && list[0].patch == ed.session.id, "the note: \"%s\"", list.empty() ? "" : list[0].text.c_str());
    const std::string first = list[0].patch + ":" + list[0].id;
    CHECK(!ed.setNote(first, "Check the kerb here", false) && !ed.setNote("p-nosuchpatch0000:a1", "x", true), "the same again is no change; no such note");
    CHECK(ed.setNote(first, "Check the kerb here", true), "dealt with");
    list = ed.notes();
    CHECK(list.size() == 1 && list[0].done && list[0].patch + ":" + list[0].id != first, "written anew: one note, done");
    ed.addNote(150, 100, "Second");
    CHECK(ed.notes().size() == 2 && ed.removeNote(ed.notes()[1].patch + ":" + ed.notes()[1].id) && ed.notes().size() == 1, "a second one, deleted again");
    CHECK(ed.undo() && ed.notes().size() == 2, "undone: it is back");
    const std::optional<Finished> f = ed.finish("Notes", false);
    CHECK(f && f->doc->ops.size() == 2 && f->doc->ops[0].op == "content" && f->doc->ops[0].k == "note" && f->doc->ops[0].v.at("done").boolean && !f->doc->ops[1].v.has("done"), "the patch: two notes, one of them done (%zu operations)", f ? f->doc->ops.size() : 0);
    if (!f) return;
    kept = f->doc->id;
    CHECK(f->doc->box.size() == 4 && f->doc->box[0] == 100 && f->doc->box[2] == 150, "the patch knows where its notes are");
    // a note of the finished patch, changed from a new session
    list = ed.notes();
    CHECK(list.size() == 2 && list[0].patch == kept, "the finished patch's notes are there");
    CHECK(ed.setNote(kept + ":" + list[1].id, "Second, looked at", true) && ed.notes().size() == 2, "another text for a stored note");
    const std::optional<Finished> g = ed.finish("Notes 2", false);
    CHECK(g && g->doc->ops.size() == 2 && g->doc->ops[0].op == "del" && g->doc->ops[0].t.k == "note" && g->doc->ops[1].v.at("text").asStr() == "Second, looked at", "the second patch: the old note deleted, the new one made");
  }
  {
    TownMap again(&store);
    const std::vector<patch::Note> list = again.set->notes();
    CHECK(list.size() == 2 && list[0].text == "Check the kerb here" && list[1].text == "Second, looked at" && list[1].done, "loaded again: %zu notes", list.size());
    // (asked for by nobody while the map loads: the index is made when something is applied – a chunk was)
    CHECK(again.set->count(patch::OpState::Applied) == 4 && again.set->count(patch::OpState::Orphaned) == 0, "every operation applied: %s", again.set->reportText().c_str());
  }
  edtest::forgetDevice();
}

void tape() {
  CHECK(tapeLength({}) == 0 && tapeLength({1, 2, 3}) == 0 && tapeLength({0, 0, 0, 3, 0, 4}) == 5 && tapeLength({0, 0, 0, 3, 12, 4}) == 13, "the tape's length, along the ground");
  CHECK(tapeLength({0, 0, 0, 3, 0, 4, 3, 0, 14}) == 15, "over several points");
  CHECK(tapeArea({0, 0, 0, 10, 0, 0}) == 0 && tapeArea({0, 5, 0, 10, 7, 0, 10, 9, 10, 0, 3, 10}) == 100, "the area three points and more enclose (level)");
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
  std::unique_ptr<NotesPanel> panel;
  std::vector<std::array<double, 2>> went;
  NotesHost nh;
  nh.editor = &ed;
  nh.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  nh.redraw = [&] {
    if (panel->measuring) shell->openPanel("");
    else shell->refresh();
  };
  nh.goTo = [&](double x, double z) {
    went.push_back({x, z});
    shell->lookAt(x, z);
  };
  nh.center = [&] { return shell->focus(); };
  panel = std::make_unique<NotesPanel>(nh);
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [](double, double) { return 100.0; };
  host.more.push_back(ShellMore{"note", "ed.note.title", [&] { shell->openPanel("notes"); }});
  host.panels["notes"] = [&](const El& into) { panel->panel(into); };
  host.placeTap = [&](double x, double y, double z) { return panel->tapped(x, y, z); };
  host.toolBar = [&](const El& into) { panel->toolBar(into); };
  host.outlines = [&] { return panel->outlines(); };
  shell = std::make_unique<Shell>(host);
  shell->open(100, 100, 100);
  shell->view.setTop(true);
  shell->frame(*camera);

  // More → Notes: a note typed, put where the view looks
  shell->moreBtn.click();
  const El entry = shell->panel.querySelector(".ed-more-entry");
  CHECK(entry && wordsOf(entry) == "Notes", "the entry of the panel More");
  if (entry) entry.click();
  CHECK(wordsOf(shell->panel).find("No notes yet") != std::string::npos, "the panel, with no notes");
  shell->panel.querySelector(".ed-note-add").click();
  CHECK(ed.notes().empty(), "no words: no note");
  shell->panel.querySelector(".ed-note-text").value("Sign is missing");
  shell->panel.querySelector(".ed-note-add").click();
  CHECK(ed.notes().size() == 1 && ed.notes()[0].x == 100 && ed.notes()[0].z == 100 && ed.notes()[0].text == "Sign is missing", "a note where the view looks");
  El card = shell->panel.querySelector(".ed-note");
  CHECK(card && wordsOf(card.querySelector(".ed-note-words")) == "Sign is missing" && wordsOf(card.querySelector(".ed-note-state")) == "Open" && shell->panel.querySelector(".ed-note-text").value().empty(), "listed; the field is empty again");
  // its pin over the picture
  shell->frame(*camera);
  CHECK(shell->outlineLayer.get("innerHTML").find("<circle class='pin on'") != std::string::npos, "a pin: %s", shell->outlineLayer.get("innerHTML").c_str());
  // dealt with
  card.querySelector(".ed-note-state").click();
  card = shell->panel.querySelector(".ed-note");
  CHECK(ed.notes()[0].done && card.matches(".ed-note-done") && wordsOf(card.querySelector(".ed-note-state")) == "Dealt with" && card.querySelector(".ed-note-state").getAttribute("aria-checked") == "true", "dealt with");
  shell->frame(*camera);
  CHECK(shell->outlineLayer.get("innerHTML").find("<circle class='pin'") != std::string::npos, "its pin is plain now");
  // go there
  shell->lookAt(150, 150);
  card.querySelector(".ed-note-goto").click();
  CHECK(went.size() == 1 && went[0][0] == 100 && shell->focus()[0] == 100 && shell->focus()[1] == 100, "go there");

  // the tape
  shell->panel.querySelector(".ed-measure-begin").click();
  CHECK(panel->measuring && shell->panel.hidden() && !shell->tool.hidden() && wordsOf(shell->tool).find("Tap the points to measure between") == 0, "the tape is out: its bar says what the taps do");
  CHECK(shell->tool.querySelector(".ed-tool-keep").disabled(), "nothing to keep yet");
  panel->tapped(100, 100, 100);
  panel->tapped(103, 100, 104);
  CHECK(wordsOf(shell->tool.querySelector(".ed-tool-words")) == "Length: 5 m", "two points: %s", wordsOf(shell->tool.querySelector(".ed-tool-words")).c_str());
  panel->tapped(103, 100, 100);
  CHECK(wordsOf(shell->tool.querySelector(".ed-tool-words")) == "Length: 9 m · Straight: 3 m · Angle: 37° · Area: 6 m²", "three points: %s", wordsOf(shell->tool.querySelector(".ed-tool-words")).c_str());
  shell->frame(*camera);
  CHECK(shell->outlineLayer.get("innerHTML").find("<polyline class='on'") != std::string::npos, "the tape is drawn");
  shell->tool.querySelector(".ed-tool-back").click();
  CHECK(panel->tape.size() == 6, "the last point taken back");
  shell->tool.querySelector(".ed-tool-keep").click();
  CHECK(!panel->measuring && shell->tool.hidden() && ed.notes().size() == 2 && ed.notes()[1].text == "Length: 5 m" && ed.notes()[1].x == 101.5 && ed.notes()[1].z == 102, "kept as a note at the tape's middle: %s", ed.notes().size() > 1 ? ed.notes()[1].text.c_str() : "");
  // put away without keeping
  panel->beginMeasure();
  panel->tapped(0, 100, 0);
  shell->tool.querySelector(".ed-tool-cancel").click();
  CHECK(!panel->measuring && panel->tape.empty() && ed.notes().size() == 2, "put away");

  // delete
  shell->moreBtn.click();
  shell->panel.querySelector(".ed-more-entry").click();
  CHECK(shell->panel.querySelectorAll(".ed-note").size() == 2, "both listed, the newest first");
  shell->panel.querySelector(".ed-note .ed-note-delete").click();
  CHECK(ed.notes().size() == 1 && ed.notes()[0].text == "Sign is missing" && shell->panel.querySelectorAll(".ed-note").size() == 1, "deleted");
  panel.reset();
  shell.reset();
  ui.remove();
  canvas.remove();
}

}  // namespace

int main() {
  notes();
  tape();
  screen();
  edtest::forgetDevice();
  if (failures) {
    std::printf("editor_notes_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_notes_test: ok\n");
  return 0;
}
