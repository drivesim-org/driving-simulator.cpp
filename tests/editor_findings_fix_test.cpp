// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Regression tests for the editor's finding fixes (src/ui/editor/findings.*, src/editor/validate.*):
 *
 *  - a single fix gives explicit feedback, re-validates the affected tile immediately and marks the redraw;
 *  - a finding with no quick fix reports the manual-fix notice instead of silently doing nothing;
 *  - clicking a stale card still reports feedback through its captured finding;
 *  - large "Fix all" / "Try suggested fixes" batches run frame-sliced with a corner progress bar showing
 *    done/total and the active fix name, apply as one undoable step, hide the bar and re-validate at the end;
 *  - FixBatch itself applies gathered fixes as one undoable step.
 */
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/validate.h"
#include "editor_things.h"
#include "i18n/index.h"
#include "patch/content.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/plat.h"
#include "ui/editor/findings.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;

namespace {

#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      tmap::failures++;                \
    }                                  \
  } while (0)

std::vector<const Finding*> ofKind(const Validator& v, const std::string& kind) {
  std::vector<const Finding*> out;
  for (const Finding& f : v.all())
    if (f.kind == kind) out.push_back(&f);
  return out;
}

std::string noteAt(const dom::El& box) {
  const dom::El n = box.querySelector(".ed-fix-progress-count");
  return n ? n.textContent() : std::string();
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  plat::native::setLanguages({"en"});

  // --- single fix feedback, tile re-validation, stale card, manual-only notice ---
  {
    forgetDevice();
    patch::PatchStore store;
    Place p;
    Editor ed(p.host(&store));
    CHECK(ed.add("object", 80, 60) && ed.add("object", 80.05, 60) && ed.add("object", 82, 60), "two stacked lamps and a neighbour");
    int redrawn = 0;
    FindingsHost h;
    h.editor = &ed;
    h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
    h.redraw = [&] { redrawn++; };
    h.center = [] { return std::array<double, 2>{80, 60}; };
    FindingsUi ui(h);
    ui.validator.update();
    std::vector<const Finding*> stacked = ofKind(ui.validator, "stacked");
    CHECK(stacked.size() == 1, "one stacked finding");
    if (stacked.empty()) return 1;
    const std::string id = stacked[0]->id;
    const Finding copy = *stacked[0];
    const dom::El into = dom::el("div");
    ui.panel(into);
    const dom::El card = into.querySelector(".ed-finding[data-finding='" + id + "']");
    CHECK(card, "the stacked finding card");
    const dom::El fixBtn = card ? card.querySelector(".ed-finding-fix") : dom::El();
    CHECK(fixBtn, "the fix button");
    const size_t steps = ed.session.cursor;
    if (fixBtn) fixBtn.click();
    CHECK(ed.session.cursor == steps + 1, "one undoable step");
    CHECK(ui.noticeText().find("Fixed:") != std::string::npos, "success feedback: %s", ui.noticeText().c_str());
    const dom::El toast = dom::body().querySelector(".ed-fix-toast");
    CHECK(toast && !toast.hidden() && toast.textContent() == ui.noticeText(), "the toast shows the feedback: %s", toast ? toast.textContent().c_str() : "-");
    CHECK(ui.validator.find(id) == nullptr, "the affected tile was re-validated at once");
    CHECK(redrawn > 0, "the screen was asked to redraw");
    // A stale card click (the finding is already gone) still reports the failure instead of silently doing nothing.
    const std::string before = ui.noticeText();
    const int redraws = redrawn;
    if (fixBtn) fixBtn.click();
    CHECK(ed.session.cursor == steps + 1, "the stale click made no extra step");
    CHECK(ui.noticeText() != before && !ui.noticeText().empty(), "the stale click gave feedback: %s", ui.noticeText().c_str());
    CHECK(redrawn > redraws, "the stale click asked for a redraw");
    CHECK(ui.fix(copy, "delThing") == false, "fixing the already fixed copy fails honestly");
    // Undo restores the finding.
    ed.undo();
    ui.validator.update();
    CHECK(ui.validator.find(id) != nullptr, "undone: the stacked finding is back");

    // A manual-only finding (a two-point route whose place has no road nearby, so no fixes and no suggestion).
    patch::RouteRule route;
    route.name = "Manual only";
    route.points = {{100, 300, "street"}, {450, 450, "street"}};
    CHECK(ed.putRoute(route), "a two-point route far from the street");
    ui.validator.update();
    std::vector<const Finding*> manual;
    for (const Finding* f : ofKind(ui.validator, "routePlaceGone"))
      if (f->fixes.empty() && f->suggested.empty()) manual.push_back(f);
    CHECK(!manual.empty(), "a finding without any quick fix was produced");
    if (!manual.empty()) {
      const Finding mf = *manual[0];
      ui.everywhere = true;
      const dom::El panel2 = dom::el("div");
      ui.panel(panel2);
      bool byHand = false;
      for (const dom::El& el : panel2.querySelectorAll(".ed-finding"))
        byHand = byHand || el.textContent().find("No quick fix: change it by hand") != std::string::npos;
      CHECK(byHand, "the manual card says it needs a manual fix");
      ui.fix(mf, "");
      CHECK(ui.noticeText() == "No quick fix: change it by hand", "manual fix notice: %s", ui.noticeText().c_str());
    }
  }

  // --- frame-sliced "Fix all" with corner progress bar (done/total + active fix title), one step, undo ---
  {
    forgetDevice();
    patch::PatchStore store;
    Place p;
    Editor ed(p.host(&store));
    for (int i = 0; i < 10; i++) {
      const double x = 120 + i * 7.0;
      CHECK(ed.add("object", x, 80) && ed.add("object", x + 0.05, 80), "stacked pair %d", i);
    }
    int redrawn = 0;
    FindingsHost h;
    h.editor = &ed;
    h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
    h.redraw = [&] { redrawn++; };
    h.center = [] { return std::array<double, 2>{150, 80}; };
    FindingsUi ui(h);
    ui.validator.update();
    std::vector<const Finding*> list = ofKind(ui.validator, "stacked");
    CHECK(list.size() == 10, "ten stacked findings (%zu)", list.size());
    if (list.size() != 10) return 1;
    const size_t steps = ed.session.cursor;
    const int started = ui.fixAll(list);
    CHECK(started == 0, "a large batch starts asynchronously");
    CHECK(ui.batchActive(), "the batch is active");
    CHECK(ed.session.cursor == steps, "no step is applied before the batch finishes");
    CHECK(ui.batchTotalCount() == 10 && ui.batchDoneCount() == 0, "batch total is 10");
    const dom::El bar = ui.progressWidget();
    CHECK(bar && !bar.hidden(), "the corner progress bar is visible");
    CHECK(bar && bar.style("position") == "fixed" && !bar.style("right").empty() && !bar.style("bottom").empty(), "the progress bar sits in the corner");
    CHECK(bar && noteAt(bar) == "0/10", "progress count starts at 0/10 (%s)", bar ? noteAt(bar).c_str() : "-");
    const dom::El title = bar ? bar.querySelector(".ed-fix-progress-title") : dom::El();
    CHECK(title && title.textContent() == ui.fixName(*list[0], "delThing"), "the active fix title is shown: %s", title ? title.textContent().c_str() : "-");
    // First tick processes one item and updates done/total.
    ui.tick(0);
    CHECK(ui.batchActive(), "still active after one slice");
    CHECK(ui.batchDoneCount() == 1 && ui.batchTotalCount() == 10, "one slice processes one item");
    CHECK(noteAt(ui.progressWidget()) == "1/10", "progress count is 1/10 (%s)", noteAt(ui.progressWidget()).c_str());
    CHECK(ed.session.cursor == steps, "still no step applied mid-batch");
    CHECK(redrawn > 0, "each slice asks for a redraw");
    // Finish the batch frame by frame.
    int guard = 0;
    while (ui.batchActive() && guard++ < 50) ui.tick(guard * 16.0);
    CHECK(!ui.batchActive(), "the batch finished");
    CHECK(guard >= 9, "the batch really was frame-sliced (%d ticks)", guard);
    CHECK(ed.session.cursor == steps + 1, "the whole batch is one undoable step");
    CHECK(ui.validator.all().empty(), "all affected tiles were re-validated");
    CHECK(ui.progressWidget().hidden(), "the corner progress bar hides when done");
    CHECK(ui.noticeText().find("Findings fixed: 10") != std::string::npos, "batch feedback: %s", ui.noticeText().c_str());
    ed.undo();
    ui.validator.update();
    CHECK(ofKind(ui.validator, "stacked").size() == 10, "undone: all ten stacked findings are back");
  }

  // --- frame-sliced suggested fixes batch + FixBatch API ---
  {
    forgetDevice();
    patch::PatchStore store;
    Place p;
    Editor ed(p.host(&store));
    for (int i = 0; i < 9; i++) {
      Json rec = Json::makeObject();
      rec.set("k", Json("lamp"));
      rec.set("dy", Json(2.5));
      CHECK(ed.add("object", 130 + i * 7.0, 85, rec), "floating lamp %d", i);
    }
    int redrawn = 0;
    FindingsHost h;
    h.editor = &ed;
    h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
    h.redraw = [&] { redrawn++; };
    h.center = [] { return std::array<double, 2>{150, 85}; };
    FindingsUi ui(h);
    ui.validator.update();
    std::vector<const Finding*> list = ofKind(ui.validator, "floatingProp");
    CHECK(list.size() == 9, "nine floating prop findings (%zu)", list.size());
    if (list.size() != 9) return 1;
    for (const Finding* f : list) CHECK(f->suggested == "snapToGround", "suggested snapToGround");
    const size_t steps = ed.session.cursor;
    ui.trySuggestedAll(list);
    CHECK(ui.batchActive() && ui.batchDoneCount() == 0, "suggested batch is active and frame-sliced");
    // Test the FixBatch API directly on the remaining objects.
    int guard = 0;
    while (ui.batchActive() && guard++ < 50) ui.tick(guard * 16.0);
    CHECK(!ui.batchActive() && ed.session.cursor == steps + 1, "suggested batch finished as one step");
    CHECK(ofKind(ui.validator, "floatingProp").empty(), "all suggested fixes applied and re-validated");
    CHECK(ui.noticeText().find("Suggested fixes tried: 9") != std::string::npos, "suggested batch feedback: %s", ui.noticeText().c_str());
    ed.undo();
    ui.validator.update();
    CHECK(ofKind(ui.validator, "floatingProp").size() == 9, "undo restored all nine");

    // Direct FixBatch gathering.
    Validator local(ed);
    local.update();
    const std::vector<const Finding*> batchList = ofKind(local, "floatingProp");
    CHECK(batchList.size() == 9, "local validator sees nine");
    FixBatch batch(ed);
    int added = 0;
    for (const Finding* f : batchList)
      if (f->suggested == "snapToGround" && batch.add(*f, f->suggested)) added++;
    CHECK(added == 9 && batch.added() == 9, "FixBatch gathered all nine (%d)", added);
    const size_t before = ed.session.cursor;
    CHECK(batch.apply("ed.step.fixSuggested") == 9, "FixBatch applied all nine");
    CHECK(ed.session.cursor == before + 1, "FixBatch applied one undoable step");
    CHECK(ed.undo(), "undoing the last step succeeds");
  }

  if (tmap::failures) {
    std::printf("editor_findings_fix_test: %d failure(s)\n", tmap::failures);
    return 1;
  }
  std::printf("editor_findings_fix_test: all passed\n");
  return 0;
}
