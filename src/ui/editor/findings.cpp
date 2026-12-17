// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/findings.h"

#include "editor/schema.h"  // (2.6 lane x: kindLabel)

#include <algorithm>
#include <cmath>

#include "ui/editor/icons.h"
#include "ui/editor/texts.h"

namespace fs::ed {

namespace {

using dom::el;

/** the kinds whose finding is about a junction (the rest: a road, a sign, a thing) */
bool atJunction(const Finding& f) { return f.thing.empty() && f.node >= 0 && (f.kind == "noWayOut" || f.kind == "noTurn" || f.kind == "priorityMissing" || f.kind == "priorityWrong" || f.kind == "cornersCross" /* 2.6 lane x */); }

/** the most rows the panel lists */
constexpr size_t ROWS = 40;

/** Lists up to this size run synchronously (tests and small panels stay immediate); larger ones are frame-sliced. */
constexpr size_t BATCH_SYNC_LIMIT = 8;

/** A small feedback line sharing the notice text of the last fix action. */
void styleToast(const dom::El& box) {
  box.style("position", "fixed");
  box.style("right", "12px");
  box.style("bottom", "12px");
  box.style("maxWidth", "min(360px, calc(100vw - 24px))");
  box.style("padding", "8px 12px");
  box.style("borderRadius", "10px");
  box.style("background", "rgba(16, 24, 34, 0.92)");
  box.style("border", "1px solid rgba(255, 255, 255, 0.35)");
  box.style("color", "#fff");
  box.style("fontSize", "14px");
  box.style("zIndex", "12");
  box.style("pointerEvents", "none");
  box.style("boxShadow", "0 2px 12px rgba(0, 0, 0, 0.45)");
}

void styleProgress(const dom::El& box) {
  box.style("position", "fixed");
  box.style("right", "12px");
  box.style("bottom", "12px");
  box.style("width", "min(300px, calc(100vw - 24px))");
  box.style("padding", "10px 12px");
  box.style("borderRadius", "10px");
  box.style("background", "rgba(16, 24, 34, 0.94)");
  box.style("border", "1px solid rgba(255, 255, 255, 0.35)");
  box.style("color", "#fff");
  box.style("fontSize", "13px");
  box.style("zIndex", "13");
  box.style("pointerEvents", "none");
  box.style("boxShadow", "0 2px 12px rgba(0, 0, 0, 0.45)");
  box.style("display", "flex");
  box.style("flexDirection", "column");
  box.style("gap", "4px");
}

}  // namespace

FindingsUi::FindingsUi(FindingsHost h) : validator(*h.editor), host(std::move(h)) {}
FindingsUi::~FindingsUi() {
  if (progress) progress.remove();
  if (toast) toast.remove();
}

std::string FindingsUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void FindingsUi::attachWidget(dom::El& widget) {
  // Keep the widget in the editor root when there is one, otherwise in the document body.
  dom::El parent = dom::document().querySelector(".ed-root");
  if (!parent) parent = dom::body();
  parent.append(widget);
}

void FindingsUi::ensureProgress() {
  if (!progress) {
    progress = el("div", "ed-fix-progress");
    progress.dataset("role", "progress");
    progress.setAttribute("role", "progressbar");
    progress.setAttribute("aria-live", "polite");
    styleProgress(progress);
    progressCount = el("span", "ed-fix-progress-count");
    progressTitle = el("span", "ed-fix-progress-title");
    const dom::El track = el("div", "ed-fix-progress-track");
    track.style("height", "6px");
    track.style("borderRadius", "3px");
    track.style("background", "rgba(255, 255, 255, 0.18)");
    track.style("overflow", "hidden");
    progressFill = el("i", "ed-fix-progress-fill");
    progressFill.style("display", "block");
    progressFill.style("height", "100%");
    progressFill.style("width", "0%");
    progressFill.style("background", "#f6c817");
    track.append(progressFill);
    progress.append(progressCount, progressTitle, track);
    progress.hidden(true);
  }
  if (!progress.isConnected()) attachWidget(progress);
}

void FindingsUi::renderProgress() {
  if (!pending.active) {
    if (progress) progress.hidden(true);
    return;
  }
  ensureProgress();
  progress.hidden(false);
  const size_t total = std::max<size_t>(pending.total, 1);
  const size_t done = std::min(pending.done, pending.total);
  progressCount.textContent(std::to_string(done) + "/" + std::to_string(pending.total));
  progress.setAttribute("aria-valuemin", "0");
  progress.setAttribute("aria-valuemax", std::to_string(pending.total));
  progress.setAttribute("aria-valuenow", std::to_string(done));
  const std::string title = pending.index < pending.items.size() ? fixName(pending.items[pending.index].first, pending.items[pending.index].second) : std::string();
  progressTitle.textContent(title);
  progress.dataset("title", title);
  const int pct = static_cast<int>(std::round(100.0 * static_cast<double>(done) / static_cast<double>(total)));
  progressFill.style("width", std::to_string(pct) + "%");
}

void FindingsUi::showNotice() {
  if (!toast) {
    toast = el("div", "ed-fix-toast");
    toast.setAttribute("role", "status");
    toast.setAttribute("aria-live", "polite");
    styleToast(toast);
    toast.hidden(true);
  }
  if (!toast.isConnected()) attachWidget(toast);
  toast.textContent(notice);
  toast.hidden(notice.empty());
}

void FindingsUi::startBatch(std::vector<std::pair<Finding, std::string>> items, const std::string& label) {
  notice.clear();
  pending = PendingBatch();
  pending.items = std::move(items);
  pending.label = label;
  pending.total = pending.items.size();
  pending.done = 0;
  pending.index = 0;
  pending.active = !pending.items.empty();
  pending.batch = std::make_unique<FixBatch>(*host.editor);
  renderProgress();
  showNotice();
  if (host.redraw) host.redraw();
}

void FindingsUi::stepBatch() {
  if (!pending.active || !pending.batch) return;
  // One item per tick so each picture can show progress and stay responsive.
  if (pending.index < pending.items.size()) {
    const Finding& f = pending.items[pending.index].first;
    const std::string& which = pending.items[pending.index].second;
    const bool ok = pending.batch->add(f, which);
    if (ok) {
      pending.done++;
      pending.applied.push_back(f);
    }
    pending.index++;
    renderProgress();
    if (host.redraw) host.redraw();
  }
  if (pending.index >= pending.items.size()) finishBatch();
}

void FindingsUi::finishBatch() {
  if (!pending.active) return;
  const std::string label = pending.label;
  const int n = pending.batch ? pending.batch->apply(label) : 0;
  const std::vector<Finding> touched = pending.applied;
  pending.active = false;
  pending.batch.reset();
  pending.items.clear();
  pending.applied.clear();
  renderProgress();
  if (n > 0) notice = t(label, {{"what", std::to_string(n)}});
  else notice = t("ed.notEditable");
  showNotice();
  for (const Finding& f : touched) validator.invalidateFinding(f);
  validator.update(1e9, false);
  drawnVersion = validator.version();
  drawnCount = validator.all().size();
  if (host.redraw) host.redraw();
}

int FindingsUi::runBatchNow(std::vector<std::pair<Finding, std::string>> items, const std::string& label) {
  if (items.empty()) {
    notice = t("ed.notEditable");
    showNotice();
    if (host.redraw) host.redraw();
    return 0;
  }
  FixBatch batch(*host.editor);
  std::vector<Finding> applied;
  for (const auto& [f, which] : items)
    if (batch.add(f, which)) applied.push_back(f);
  const int n = batch.apply(label);
  if (n > 0) notice = t(label, {{"what", std::to_string(n)}});
  else notice = t("ed.notEditable");
  showNotice();
  for (const Finding& f : applied) validator.invalidateFinding(f);
  validator.update(1e9, false);
  drawnVersion = validator.version();
  drawnCount = validator.all().size();
  if (host.redraw) host.redraw();
  return n;
}

void FindingsUi::tick(double nowMs) {
  const Editor& ed = *host.editor;
  // what changed is looked for now and then – at once after a step, an undo, a patch switched on or off
  const uint64_t patches = ed.host().patches ? ed.host().patches->version : 0;
  const bool moved = patches != seenPatches || ed.session.cursor != seenCursor || ed.session.steps.size() != seenSteps;
  const bool rescan = moved || nowMs - lastScan > 700;
  if (rescan) {
    lastScan = nowMs;
    seenPatches = patches;
    seenCursor = ed.session.cursor;
    seenSteps = ed.session.steps.size();
  }
  if (pending.active) {
    stepBatch();
    // still finish the validator update so the rest of the screen stays current
  }
  validator.update(6, rescan);
  // (drawn anew when the number is final – or once a second while the first look goes on)
  if (validator.version() == drawnVersion || (validator.busy() && nowMs - lastDrawn < 1000)) {
    renderProgress();
    return;
  }
  drawnVersion = validator.version();
  lastDrawn = nowMs;
  if (validator.all().size() == drawnCount && !moved) {
    renderProgress();
    return;
  }
  drawnCount = validator.all().size();
  if (host.redraw) host.redraw();
  renderProgress();
}

dom::El FindingsUi::barButton() {
  const size_t n = validator.all().size();
  const dom::El b = iconButton(std::string("ed-findings") + (n ? " ed-has-findings" : ""), "findings", "", t("ed.find.title"), [this] {
    if (host.openPanel) host.openPanel();
  });
  if (n) b.append(el("span", "ed-badge", n > 999 ? std::string("999+") : std::to_string(n)));
  b.setAttribute("aria-label", t("ed.find.count", {{"n", static_cast<double>(n)}}));
  return b;
}

std::string FindingsUi::describe(const Finding& f) const {
  const std::string aRoad = t("ed.find.aRoad");
  std::string key = "ed.find." + f.kind;
  std::string what = f.code;
  if (f.kind == "limitSign" && f.m <= 0) key = "ed.find.limitSignFree";
  if (f.kind == "stopOff" && f.n <= 0) key = "ed.find.stopOnRoad";
  if (f.kind == "inLane") {
    if (f.thing == "sign") {
      what = t("ed.kind.sign");
    } else {
      const std::vector<std::string>& keys = textKeys();
      const std::string k = "ed.object." + f.code;
      what = std::find(keys.begin(), keys.end(), k) != keys.end() ? t(k) : t("ed.find.thing");
    }
  }
  if (f.kind == "stopOff" && what.empty()) what = t("ed.find.aStop");
  // --- 2.6 lane x: the checks of 2.6.0's things name the thing by its kind; an orphaned operation says what it was about ---
  if (f.kind == "anchorGone" || f.kind == "stacked" || f.kind == "thingsOverlap" || f.kind == "floatingProp" || f.kind == "modelMissing" || f.kind == "pictureMissing" || f.kind == "doorBlocked" /* second pass */) {
    const std::vector<std::string>& keys = textKeys();
    const std::string k = "ed.object." + f.code;
    what = std::find(keys.begin(), keys.end(), k) != keys.end() ? t(k) : t("ed.find.thing");
  }
  if (f.kind == "orphanOp") {
    const std::string k = kindLabel(f.code);
    const std::string named = t(k);
    what = named != k ? named : t("ed.find.thing");
  }
  // --- 2.6 lane x: end ---
  return t(key, {{"road", f.road.empty() ? aRoad : f.road}, {"other", f.otherRoad.empty() ? aRoad : f.otherRoad}, {"n", f.n}, {"m", f.m}, {"what", what}});
}

std::string FindingsUi::fixName(const Finding& f, const std::string& fix) const {
  double n = 0, m = 0;
  if (fix == "narrowWalk" || fix == "signToRoad" || fix == "matchWidth") n = f.m;
  else n = f.n;
  if (fix == "shareWalks" || fix == "signalSeparate") m = f.m;
  if (fix == "routeToRoad") n = f.m;  // (2.6 lane x: how far the nearest road is)
  const std::string rName = (fix == "extendToRoad" && !f.otherRoad.empty()) ? f.otherRoad : (f.road.empty() ? t("ed.find.aRoad") : f.road);
  return t("ed.fix." + fix, {{"n", n}, {"m", m}, {"road", rName}});
}

void FindingsUi::go(const Finding& f) {
  Editor& ed = *host.editor;
  if (host.goTo && !f.anywhere) host.goTo(f.x, f.z);  // (2.6 lane x: a lesson's route has no place)
  ed.others.clear();
  if (atJunction(f) && ed.selectJunction(f.node)) return;
  const std::optional<Thing> thing = findingThing(ed, f);
  ed.select(thing);
}

bool FindingsUi::fix(const Finding& f, const std::string& which) {
  // (copied: the list is made anew by the step)
  const Finding copy = f;
  const std::string full = fixName(copy, !which.empty() ? which : (!copy.fixes.empty() ? copy.fixes[0] : copy.suggested));
  const bool ok = fixFinding(*host.editor, copy, which);
  if (ok) {
    notice = t("ed.step.fix", {{"what", full}});
  } else if (copy.fixes.empty() && copy.suggested.empty()) {
    notice = t("ed.find.byHand");
  } else {
    notice = t("ed.notEditable");
  }
  showNotice();
  // Re-validate the area affected by this fix immediately and refresh.
  validator.invalidateFinding(copy);
  validator.update(1e9, false);
  drawnVersion = validator.version();
  drawnCount = validator.all().size();
  renderProgress();
  if (host.redraw) host.redraw();
  return ok;
}

int FindingsUi::fixAll(const std::vector<const Finding*>& list) {
  std::vector<std::pair<Finding, std::string>> items;
  for (const Finding* f : list) {
    if (!f) continue;
    if (f->kind == "orphanOp") {
      if (!f->fixes.empty()) items.emplace_back(*f, f->fixes[0]);
      continue;
    }
    if (!f->sure || f->fixes.empty()) continue;
    items.emplace_back(*f, f->fixes[0]);
  }
  if (items.empty()) {
    notice = t("ed.find.none");
    showNotice();
    if (host.redraw) host.redraw();
    return 0;
  }
  if (items.size() <= BATCH_SYNC_LIMIT) return runBatchNow(std::move(items), "ed.step.fixAll");
  startBatch(std::move(items), "ed.step.fixAll");
  return 0;
}

int FindingsUi::trySuggestedAll(const std::vector<const Finding*>& list) {
  std::vector<std::pair<Finding, std::string>> items;
  for (const Finding* f : list) {
    if (!f || f->suggested.empty()) continue;
    items.emplace_back(*f, f->suggested);
  }
  if (items.empty()) {
    notice = t("ed.find.none");
    showNotice();
    if (host.redraw) host.redraw();
    return 0;
  }
  if (items.size() <= BATCH_SYNC_LIMIT) return runBatchNow(std::move(items), "ed.step.fixSuggested");
  startBatch(std::move(items), "ed.step.fixSuggested");
  return 0;
}

dom::El FindingsUi::card(const Finding& f, bool distance) {
  const dom::El c = el("div", "ed-card ed-finding");
  c.dataset("finding", f.id);
  c.dataset("kind", f.kind);
  c.append(el("span", "ed-finding-words", describe(f)));
  if (distance && host.center) {
    const std::array<double, 2> at = host.center();
    const double d = std::hypot(f.x - at[0], f.z - at[1]);
    c.append(el("span", "ed-muted", t("ed.find.away", {{"n", static_cast<double>(std::lround(d))}})));
  }
  const dom::El acts = el("div", "ed-actions ed-wrap");
  const std::string id = f.id;
  const Finding captured = f;
  acts.append(iconButton("ed-finding-goto", "goto", t("ed.pm.goto"), "", [this, id, captured] {
    if (const Finding* now = validator.find(id)) go(*now);
    else go(captured);
  }));
  for (size_t i = 0; i < f.fixes.size(); i++) {
    const std::string which = f.fixes[i];
    const dom::El b = iconButton(std::string("ed-finding-fix") + (i == 0 ? " ed-first" : ""), i == 0 ? "fix" : "", fixName(f, which), "", [this, id, which, captured] {
      if (const Finding* now = validator.find(id)) fix(*now, which);
      else fix(captured, which);
    });
    b.dataset("fix", which);
    acts.append(b);
  }
  if (!f.suggested.empty()) {
    const std::string which = f.suggested;
    const std::string label = t("ed.find.trySuggested", {{"fix", fixName(f, which)}});
    const dom::El b = iconButton(std::string("ed-finding-fix ed-finding-suggest") + (f.fixes.empty() ? " ed-first" : ""), "fix", label, "", [this, id, which, captured] {
      if (const Finding* now = validator.find(id)) fix(*now, which);
      else fix(captured, which);
    });
    b.dataset("fix", which);
    b.dataset("suggested", "1");
    acts.append(b);
  }
  if (f.fixes.empty() && f.suggested.empty()) c.append(el("span", "ed-muted", t("ed.find.byHand")));
  c.append(acts);
  return c;
}

void FindingsUi::panel(const dom::El& into) {
  into.append(el("h3", "", t("ed.find.count", {{"n", static_cast<double>(validator.all().size())}})));
  // here / everywhere loaded
  {
    const dom::El row = el("div", "ed-choices");
    for (const bool all : {false, true}) {
      const dom::El b = iconButton(std::string("ed-choice ed-find-scope") + (everywhere == all ? " on" : ""), "", t(all ? "ed.find.all" : "ed.find.here"), "", [this, all] {
        everywhere = all;
        if (host.redraw) host.redraw();
      });
      b.dataset("scope", all ? "all" : "here");
      row.append(b);
    }
    into.append(row);
  }
  if (!notice.empty()) into.append(el("p", "ed-message ed-fix-notice", notice));
  const std::array<double, 2> at = host.center ? host.center() : std::array<double, 2>{0, 0};
  std::vector<const Finding*> list = validator.near(at[0], at[1], everywhere ? 1e12 : FINDINGS_NEAR);
  size_t sure = 0, suggested = 0;
  for (const Finding* f : list) {
    if (f->sure) sure++;
    if (!f->suggested.empty()) suggested++;
  }
  if (sure) {
    into.append(iconButton("ed-wide ed-check ed-find-fixall", "fix", t(everywhere ? "ed.find.fixAll" : "ed.find.fixAllHere", {{"n", static_cast<double>(sure)}}), "", [this, everywhere = everywhere] {
      const std::array<double, 2> c = host.center ? host.center() : std::array<double, 2>{0, 0};
      fixAll(validator.near(c[0], c[1], everywhere ? 1e12 : FINDINGS_NEAR));
    }));
  }
  if (suggested) {
    into.append(iconButton("ed-wide ed-find-trysuggested", "fix", t(everywhere ? "ed.find.tryAll" : "ed.find.tryAllHere", {{"n", static_cast<double>(suggested)}}), "", [this, everywhere = everywhere] {
      const std::array<double, 2> c = host.center ? host.center() : std::array<double, 2>{0, 0};
      trySuggestedAll(validator.near(c[0], c[1], everywhere ? 1e12 : FINDINGS_NEAR));
    }));
  }
  if (pending.active) {
    into.append(el("p", "ed-message ed-find-progress-text", std::to_string(pending.done) + "/" + std::to_string(pending.total)));
  }
  if (validator.busy()) into.append(el("p", "ed-muted ed-find-busy", t("ed.find.checking")));
  if (list.empty()) into.append(el("p", "ed-muted ed-find-none", t(everywhere ? "ed.find.noneAll" : "ed.find.none")));
  const dom::El cards = el("div", "ed-cards");
  for (size_t i = 0; i < list.size() && i < ROWS; i++) cards.append(card(*list[i], true));
  into.append(cards);
  if (list.size() > ROWS) into.append(el("p", "ed-muted", t("ed.find.more", {{"n", static_cast<double>(list.size() - ROWS)}})));
}

void FindingsUi::inspector(const dom::El& into, const Thing& thing) {
  const std::vector<const Finding*> list = validator.ofThing(thing);
  if (list.empty()) return;
  const dom::El box = el("div", "ed-findings-here");
  box.append(el("h4", "", t("ed.find.ofThis", {{"n", static_cast<double>(list.size())}})));
  if (!notice.empty()) box.append(el("p", "ed-message ed-fix-notice", notice));
  size_t sure = 0;
  for (const Finding* f : list)
    if (f->sure) sure++;
  if (thing.kind == "edge" && sure > 1) {
    const int road = thing.ref.n;
    box.append(iconButton("ed-wide ed-check ed-find-fixroad", "fix", t("ed.find.fixAllRoad", {{"n", static_cast<double>(sure)}}), "", [this, road] { fixAll(validator.ofRoad(road)); }));
  }
  for (const Finding* f : list) box.append(card(*f, false));
  into.append(box);
}

std::vector<ShellOutline> FindingsUi::outlines() const {
  std::vector<ShellOutline> out;
  const std::array<double, 2> at = host.center ? host.center() : std::array<double, 2>{0, 0};
  const std::vector<const Finding*> list = validator.near(at[0], at[1], FINDINGS_NEAR * 2);
  for (size_t i = 0; i < list.size() && i < 200; i++) {
    if (list[i]->anywhere) continue;  // (2.6 lane x: a lesson's route has no place to be marked at)
    ShellOutline o;
    o.xz = {list[i]->x, list[i]->z};
    o.pin = true;
    o.cls = "warn";
    out.push_back(std::move(o));
  }
  return out;
}

}  // namespace fs::ed
