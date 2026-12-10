// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/shell.h"
#include "patch/store_upload.h"  // (2.6 lane x: notDerivable)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>  // (2.6 lane x: atof)
#include <memory>

#include "core/js.h"
#include "game/spawnplace.h"
#include "platform/plat.h"
#include "ui/editor/icons.h"
#include "ui/editor/building.h"
#include "ui/editor/commands.h"
#include "ui/editor/library.h"
#include "ui/editor/signs.h"
#include "ui/editor/texts.h"

namespace fs::ed {

namespace {

using dom::el;

/** a tap: let go within this time (ms) and this distance (px) of where it came down (as ui/worldtap.cpp) */
const double TAP_MS = 450;
const double TAP_PX = 10;
const double PI = 3.14159265358979323846;

/** an angle in degrees, 0 … 360 */
double wrap360(double deg) {
  const double m = std::fmod(deg, 360);
  return m < 0 ? m + 360 : m;
}

/** a number as the inspector writes it: no more decimals than its step has */
std::string numberText(double v, double step) {
  if (step >= 1) return jsNumberText(std::round(v));
  // (a quarter of a metre has two decimals)
  if (step < 0.1 || std::abs(step * 10 - std::round(step * 10)) > 1e-9) return jsNumberText(std::round(v * 100) / 100);
  return jsNumberText(std::round(v * 10) / 10);
}

/** a sign's plates as one line of words, and back */
std::string platesText(const Json& s) {
  std::string out;
  if (s.isArray())
    for (const Json& p : s.array) out += (out.empty() ? "" : " ") + p.asStr();
  return out;
}

Json platesOf(const std::string& text) {
  Json a = Json::makeArray();
  std::string word;
  for (size_t i = 0; i <= text.size(); i++) {
    const char c = i < text.size() ? text[i] : ' ';
    if (c == ' ' || c == ',' || c == ';' || c == '\t' || c == '\n') {
      if (!word.empty()) a.push(Json(word));
      word.clear();
    } else {
      word += c;
    }
  }
  return a;
}

}  // namespace

std::string Shell::t(const std::string& key, const TrParams& params) const { return text(key, host.lang ? host.lang() : std::string("en"), params); }

dom::El Shell::button(const std::string& cls, const std::string& icon, const std::string& key, std::function<void()> run) {
  const std::string words = key.empty() ? std::string() : t(key);
  const dom::El b = el("button", "ed-btn " + cls, icon);
  b.type("button");
  if (!words.empty()) {
    b.title(words);
    b.setAttribute("aria-label", words);
  }
  b.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  b.onclick([run = std::move(run)](dom::Event& e) {
    e.stopPropagation();
    if (run) run();
  });
  return b;
}

dom::El Shell::barButton(const std::string& cls, const std::string& iconName, const std::string& key, std::function<void()> run) {
  return iconButton(cls, iconName, "", t(key), std::move(run));
}

void Shell::lookAt(double x, double z) {
  view.x = x;
  view.z = z;
  const double g = host.heightAt ? host.heightAt(x, z) : JS_NAN;
  if (g == g) view.y = g;
  view.settle(host.heightAt);
}

void Shell::openPanel(const std::string& name) {
  open_ = name;
  folded_.clear();
  openedWith_ = selectionKey();
  refresh();
}

std::string Shell::selectionKey() const {
  const Editor& ed = *host.editor;
  if (!ed.selected) return "";
  const Thing& th = *ed.selected;
  return th.kind + "\n" + th.tile + "\n" + std::to_string(th.ed) + "\n" + jsNumberText(std::round(th.x)) + " " + jsNumberText(std::round(th.z));
}

void Shell::foldForSheet() {
  // (v24-fix3: a line, a track or a stop chosen from "Rails, stops and lines" – its sheet came up under the panel and
  //  the two covered the screen.  The panel folds away while that sheet is open and comes back when it is closed.)
  // (2.5.0, lane z: "Things here" too – a row pressed selects the thing and its sheet comes up; not while things are
  //  being added to the selection, where the list is what is worked from)
  static const char* const FOLDING[] = {"transit", "list"};
  const std::string sel = selectionKey();
  if (!open_.empty() && !sel.empty() && sel != openedWith_ && !(open_ == "list" && host.editor->adding) && std::find(std::begin(FOLDING), std::end(FOLDING), open_) != std::end(FOLDING)) {
    folded_ = open_;
    open_.clear();
  } else if (sel.empty() && open_.empty() && !folded_.empty()) {
    open_ = folded_;
    folded_.clear();
    openedWith_.clear();
  }
}

void Shell::say(const std::string& words) {
  hint.textContent(words);
  hint.hidden(words.empty());
}

Shell::Shell(ShellHost host_) : host(std::move(host_)) {
  root = el("div", "ed-root");
  root.hidden(true);
  bar = el("div", "ed-bar");
  inspector = el("div", "ed-inspector");
  panel = el("div", "ed-panel");
  panel.hidden(true);
  hint = el("div", "ed-hint");
  mark = el("div", "ed-mark");
  mark.hidden(true);
  dialog = el("div", "ed-dialog");
  dialog.hidden(true);
  for (const dom::El& part : {bar, inspector, panel, dialog}) part.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  touch = el("div", "ed-touch");
  tool = el("div", "ed-tool");
  tool.hidden(true);
  tool.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  outlineLayer = el("div", "ed-outlines");
  // (2.6 lane s: the first-use card – under the bar, out of the picture's middle)
  cards = el("div", "ed-cards");
  cards.hidden(true);
  cards.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  root.append(touch, outlineLayer, mark, bar, tool, hint, cards, panel, inspector, dialog);
  host.ui.append(root);

  const std::shared_ptr<bool> live = alive;
  // (the fingers land on the editor's own layer over the picture: the drive's controls and the tap bar under it get none)
  const dom::El c = touch;
  c.on("pointerdown", [this, live](dom::Event& e) {
    if (*live && on) pointerDown(e);
  });
  dom::window().on("pointermove", [this, live](dom::Event& e) {
    if (*live && on) pointerMove(e);
  });
  dom::window().on("pointerup", [this, live](dom::Event& e) {
    if (*live && on) pointerUp(e, false);
  });
  dom::window().on("pointercancel", [this, live](dom::Event& e) {
    if (*live && on) pointerUp(e, true);
  });
  c.on("wheel", [this, live](dom::Event& e) {
    if (!*live || !on) return;
    e.preventDefault();
    if (lockView) return;  // (2.6, lane t)
    view.zoom(std::exp(e.deltaY * 0.0012));
  });
  signs = std::make_unique<SignUi>(*this);
  things = std::make_unique<ThingsUi>(*this);
  if (host.editor)
    host.editor->onChange = [this, live] {
      if (*live && on) refresh();
    };
}

Shell::~Shell() {
  *alive = false;
  if (host.editor) host.editor->onChange = nullptr;
  root.remove();
}

void Shell::open(double x, double y, double z) {
  const Vector3& eye = host.camera->position;
  view.lookAt(x, y, z, eye.x, eye.y, eye.z);
  view.settle(host.heightAt);
  on = true;
  moving = false;
  open_.clear();
  folded_.clear();
  downs.clear();
  root.hidden(false);
  // (the words of the player's language, once they have arrived – English until then)
  const std::string lang = host.lang ? host.lang() : std::string("en");
  if (!haveTexts(lang)) words(lang).detach();
  refresh();
}

Task<void> Shell::words(std::string lang) {
  const std::shared_ptr<bool> live = alive;
  co_await loadTexts(lang);
  if (*live && on) refresh();
}

void Shell::close() {
  on = false;
  moving = false;
  moveAt = std::nullopt;
  downs.clear();
  closeDialog();
  root.hidden(true);
  // (first look: left from the view from above, the drive's camera kept that view's "up" and showed the road on its side)
  if (host.camera) host.camera->up.set(0, 1, 0);
}

void Shell::refresh() {
  if (refreshing_) {
    refreshAgain_ = true;
    return;
  }
  refreshing_ = true;
  // (a few rounds at most: something that asks again every time it is drawn must not hold the page)
  for (int round = 0; round < 4; round++) {
    refreshAgain_ = false;
    refreshOnce();
    if (!refreshAgain_) break;
  }
  refreshing_ = false;
}

void Shell::refreshOnce() {
  // (lane B: the other selected things as they are now)
  refreshChosen(*host.editor);
  foldForSheet();  // (v24-fix3)
  drawBar();
  drawInspector();
  drawPanel();
  const Editor& ed = *host.editor;
  // (lane C, S7: the bar of a tool that is armed – it says what the taps do, so the hint is quiet)
  tool.replaceChildren();
  if (host.toolBar) host.toolBar(tool);
  const bool armed = !tool.children().empty();
  tool.hidden(!armed);
  hint.textContent(!things->tool.empty() ? things->hint() : armed ? std::string() : moving ? t("ed.hint.move") : ed.adding ? t("ed.hint.more") : ed.selected ? std::string() : t("ed.hint.select"));
  hint.hidden(hint.textContent().empty());
  drawCards();  // (2.6 lane s)
}

// --- 2.6 lane s: first-use cards (ui/editor/cards.h) and the search of "More" (ui/editor/commands.h) -------------------

void Shell::drawCards() {
  const Editor& ed = *host.editor;
  // (not over a tool that is armed, a question or a panel: the card waits)
  const bool busy = !tool.hidden() || !dialog.hidden() || !open_.empty() || !things->tool.empty() || moving;
  const std::string due = busy ? std::string() : tips.due(ed.selected ? ed.selected->kind : std::string());
  if (due == card && (due.empty() || !cards.children().empty())) return;
  card = due;
  cards.replaceChildren();
  cards.hidden(due.empty());
  if (due.empty()) return;
  const dom::El box = el("div", "ed-card");
  box.dataset("card", due);
  box.setAttribute("role", "note");
  box.append(el("p", "", t("ed.s26.card." + due)));
  const dom::El ok = iconButton("ed-card-ok", "check", t("ed.s26.card.ok"), "", [this, due] {
    tips.seen(due);
    drawCards();
  });
  box.append(ok);
  cards.append(box);
}

std::vector<ShellCommand> Shell::allCommands() const {
  std::vector<ShellCommand> all;
  for (const ShellMore& m : host.more) all.push_back(ShellCommand{m.key, "", "", m.icon, m.run});
  for (const ShellCommand& c : host.commands) all.push_back(c);
  return all;
}

void Shell::search(const std::string& query) {
  cmdQuery = query;
  drawCommands();
}

void Shell::drawCommands() {
  if (!cmdList) return;
  cmdList.replaceChildren();
  const bool searching = !searchFold(cmdQuery).empty();
  if (!searching && host.patches) {
    const dom::El b = iconButton("ed-wide ed-check ed-more-patches", "patches", t("ed.pm.title"), "", [this] {
      open_.clear();
      refresh();
      host.patches();
    });
    cmdList.append(b);
  }
  size_t found = 0;
  const auto words = [this](const std::string& key) { return t(key); };
  for (const ShellCommand& c : searching ? allCommands() : std::vector<ShellCommand>()) {
    if (!commandMatches(c, cmdQuery, words)) continue;
    found++;
    const std::function<void()> run = c.run;
    const std::string hintKey = c.hint;
    const dom::El b = iconButton("ed-wide ed-check ed-cmd", c.icon, t(c.key), "", [this, run, hintKey] {
      // (the panel is drawn anew under this button: what it needs is taken out first)
      const std::function<void()> doIt = run;
      const std::string says = hintKey;
      open_.clear();
      cmdQuery.clear();
      refresh();
      if (doIt) doIt();
      if (!says.empty()) say(t(says));
    });
    b.dataset("cmd", c.key);
    cmdList.append(b);
    if (!c.hint.empty()) cmdList.append(el("p", "ed-muted ed-cmd-hint", t(c.hint)));
  }
  if (searching && !found) cmdList.append(el("p", "ed-muted ed-cmd-none", t("ed.s26.cmd.none")));
  if (searching) return;
  // --- 2.6 lane x: the world runs or stands still while one edits (stays open: the switch shows what it is now) ---
  if (host.worldRuns && host.setWorldRuns) {
    const bool runs = host.worldRuns();
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-world-runs") + (runs ? " on" : ""), runs ? "tickOn" : "tickOff", t("ed.x26.world.runs"), "", [this, runs] {
      host.setWorldRuns(!runs);
      refresh();
      say(t(runs ? "ed.x26.world.off" : "ed.x26.world.on"));
    });
    b.setAttribute("aria-pressed", runs ? "true" : "false");
    cmdList.append(b);
  }
  // --- 2.6 lane x: end ---
  for (const ShellMore& m : host.more) {
    const std::function<void()> run = m.run;
    const dom::El b = iconButton("ed-wide ed-check ed-more-entry", m.icon, t(m.key), "", [this, run] {
      open_.clear();
      refresh();
      if (run) run();
    });
    b.dataset("more", m.key);
    cmdList.append(b);
  }
}

void Shell::drawBar() {
  Editor& ed = *host.editor;
  bar.replaceChildren();
  // (lane C: the bar's icons are drawings of the editor's own – ui/editor/icons.h – each with its title)
  leaveBtn = barButton("ed-leave", "close", "ed.close", [this] { askLeave(); });
  undoBtn = barButton("", "undo", "ed.undo", [this] { host.editor->undo(); });
  undoBtn.disabled(!ed.session.canUndo());
  redoBtn = barButton("", "redo", "ed.redo", [this] { host.editor->redo(); });
  redoBtn.disabled(!ed.session.canRedo());
  count = el("span", "ed-count", ed.session.empty() ? t("ed.title") : t("ed.count", {{"n", static_cast<double>(ed.session.cursor)}}));
  // (the icon and the title say the view the button leads to)
  viewBtn = barButton(view.top ? "on" : "", view.top ? "viewSide" : "viewTop", view.top ? "ed.camOrbit" : "ed.camTop", [this] {
    view.setTop(!view.top);
    refresh();
  });
  const auto toggle = [this](const std::string& which) {
    open_ = open_ == which ? std::string() : which;
    folded_.clear();
    openedWith_ = selectionKey();
    refresh();
  };
  addBtn = barButton(open_ == "add" ? "on" : "", "add", "ed.add", [toggle] { toggle("add"); });
  layersBtn = barButton(open_ == "layers" ? "on" : "", "layers", "ed.layers", [toggle] { toggle("layers"); });
  changesBtn = barButton(open_ == "changes" ? "on" : "", "changes", "ed.changes", [toggle] { toggle("changes"); });
  moreBtn = barButton(open_ == "more" ? "on" : "", "more", "ed.more", [toggle] { toggle("more"); });
  doneBtn = button("ed-done", t("ed.done"), "", [this] { askDone(); });
  doneBtn.disabled(ed.session.empty());
  // (lane B: selecting several things, and the list of the things here)
  selectBtn = barButton(open_ == "select" || ed.adding || things->tool == "box" || things->tool == "lasso" ? "on" : "", "select", "ed.select", [toggle] { toggle("select"); });
  listBtn = barButton(open_ == "list" ? "on" : "", "list", "ed.list", [toggle] { toggle("list"); });
  bar.append(leaveBtn, undoBtn, redoBtn, count, viewBtn, selectBtn, addBtn, listBtn, layersBtn, changesBtn);
  // (lane D, R6: the findings of the validation)
  if (host.barExtra) bar.append(host.barExtra());
  bar.append(moreBtn, doneBtn);
}

void Shell::drawPanel() {
  Editor& ed = *host.editor;
  panel.replaceChildren();
  // (lane B: a tool that is armed shows its settings where the panels are)
  const bool tool = open_.empty() && (things->tool == "forest" || things->tool == "line" || things->tool == "paste" || things->tool == "house" /* lane B, B1 */);
  panel.hidden(open_.empty() && !tool);
  if (open_ != drawn_) panel.scrollTop(0);
  drawn_ = open_;
  if (tool) things->drawTool(panel);
  if (open_.empty()) return;
  if (open_ == "add") {
    things->drawAdd(panel);
  } else if (open_ == "select") {
    things->drawSelect(panel);
  } else if (open_ == "list") {
    things->drawList(panel);
  } else if (open_ == "layers") {
    panel.append(el("h3", "", t("ed.layers")));
    for (const LayerInfo& l : layerList()) {
      const bool shown = ed.layerShown(l.id);
      const std::string id = l.id;
      // (first look: a drawn box, ticked or not – the font's ☑ was a speck)
      const dom::El b = iconButton(std::string("ed-wide ed-check") + (shown ? " on" : ""), shown ? "tickOn" : "tickOff", t(l.label), "", [this, id, shown] { host.editor->showLayer(id, !shown); });
      b.setAttribute("aria-pressed", shown ? "true" : "false");
      b.dataset("layer", id);
      panel.append(b);
    }
  } else if (open_ == "more") {
    // (lane C: what is not a tool of the bar – the patch manager; the notes, the measuring and the picture from the air join it)
    panel.append(el("h3", "", t("ed.more")));
    // (2.6 lane s: a search over everything the editor can do – ui/editor/commands.h; under it the entries as ever)
    {
      const dom::El field = el("input", "ed-text ed-cmd-search");
      field.type("search");
      field.value(cmdQuery);
      field.placeholder(t("ed.s26.cmd.search"));
      field.setAttribute("aria-label", t("ed.s26.cmd.search"));
      field.setAttribute("autocapitalize", "off");
      field.setAttribute("spellcheck", "false");
      field.setAttribute("enterkeyhint", "search");
      field.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
      field.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
      field.oninput([this, field] { search(field.value()); });
      panel.append(field);
      cmdList = el("div", "ed-cmd-list");
      panel.append(cmdList);
      drawCommands();
    }
  } else if (host.panels.count(open_)) {
    // (lane C, S7: a panel of somebody else's)
    host.panels.at(open_)(panel);
  } else {
    panel.append(el("h3", "", t("ed.changes")));
    if (ed.session.empty()) panel.append(el("p", "ed-muted", t("ed.noChanges")));
    const dom::El list = el("ol", "ed-steps");
    for (size_t i = 0; i < ed.session.cursor; i++) {
      const Step& s = ed.session.steps[i];
      // (what it was about: a kind has a name in the player's language, anything else is said as it is)
      // (lane C, S7: what is no thing with a name of its own – a station's prices, a set route, a road-works site – is said by its kind)
      const bool byKind = s.label == "ed.step.add" || s.what == "price" || s.what == "route" || s.what == "works";
      std::string what = byKind ? t(kindLabel(s.what)) : s.what;
      // (first look: "Moved: lamp" – a small thing's kind has a name in the player's language)
      if (!byKind && !s.what.empty()) {
        const std::string key = kindLabel("object:" + s.what);
        const std::string named = t(key);
        if (named != key) what = named;
      }
      // --- 2.6 lane x: every change can be taken back by itself (with what builds on it – said before it is done) ---
      const dom::El li = el("li", "ed-step");
      li.dataset("step", std::to_string(i));
      li.append(el("span", "ed-step-what", t(s.label, {{"what", what}})));
      const int at = static_cast<int>(i);
      const size_t more = ed.stepFollowers(i).size();
      const bool asked = revertAsk == at && more > 0;
      li.append(button(std::string("ed-step-revert") + (asked ? " on" : ""), asked ? t("ed.x26.revert.withMore", {{"n", std::to_string(more)}}) : t("ed.x26.revert"), "", [this, at, more] {
        Editor& e = *host.editor;
        if (more > 0 && revertAsk != at) {
          // (later changes are about the same thing: they would go too – asked for once more)
          revertAsk = at;
          refresh();
          say(t("ed.x26.revert.ask", {{"n", std::to_string(more)}}));
          return;
        }
        revertAsk = -1;
        if (e.revertStep(static_cast<size_t>(at))) say(t("ed.x26.revert.done"));
      }));
      list.append(li);
      // --- 2.6 lane x: end ---
    }
    panel.append(list);
  }
}

// --- 2.4, lane e: the sheet's grip ---------------------------------------------------------------------------------

dom::El Shell::sheetGrip() {
  struct Drag {
    bool on = false;
    double y0 = 0, h0 = 0, room = 0;
  };
  const auto d = std::make_shared<Drag>();
  const dom::El g = el("div", "ed-sheet-grip");
  g.setAttribute("role", "slider");
  g.setAttribute("aria-label", t("ed.sheet.drag"));
  g.title(t("ed.sheet.drag"));
  g.append(el("span", "ed-sheet-pill"));
  const std::shared_ptr<bool> live = alive;
  g.onpointerdown([this, d, g](dom::Event& e) {
    e.stopPropagation();
    e.preventDefault();
    d->on = true;
    d->y0 = e.clientY;
    d->h0 = inspector.getBoundingClientRect().height;
    d->room = root.getBoundingClientRect().height;
    g.setPointerCapture(e.pointerId);
  });
  g.onpointermove([this, d, live](dom::Event& e) {
    if (!d->on || !*live || !(d->room > 1)) return;
    e.stopPropagation();
    // (up: higher; between a fifth of the picture and most of it)
    sheetShare = std::clamp((d->h0 - (e.clientY - d->y0)) / d->room, 0.2, 0.85);
    inspector.style("max-height", jsNumberText(std::round(sheetShare * 1000) / 10) + "%");
    inspector.style("height", jsNumberText(std::round(sheetShare * 1000) / 10) + "%");
  });
  const auto end = [this, d, live](dom::Event& e) {
    if (!d->on || !*live) return;
    d->on = false;
    e.stopPropagation();
    inspector.style("height", "");
  };
  g.onpointerup(end);
  g.onpointercancel(end);
  g.onclick([](dom::Event& e) { e.stopPropagation(); });
  return g;
}

void Shell::drawInspector() {
  Editor& ed = *host.editor;
  inspector.replaceChildren();
  if (!ed.selected) {
    inspector.hidden(true);
    moving = false;
    signs->close();
    return;
  }
  inspector.hidden(false);
  const Thing& thing = *ed.selected;
  // (2.4, lane e: a junction's sheet begins low, so the junction stays in sight; its height as the grip at its top left it)
  inspector.toggleClass("ed-low", thing.kind == "node");
  inspector.style("max-height", sheetShare > 0 ? jsNumberText(std::round(sheetShare * 1000) / 10) + "%" : std::string());
  // (first look: another thing's sheet begins at its top – it stood where the one before had been pushed to)
  {
    const std::string now = thing.kind + "\n" + thing.tile + "\n" + std::to_string(thing.ed) + "\n" +
                            (thing.ed == patch::ED_UNKNOWN ? jsNumberText(std::round(thing.x)) + " " + jsNumberText(std::round(thing.z)) : std::string());
    if (now != inspected) inspector.scrollTop(0);
    inspected = now;
  }
  // (lane B: the catalogue of signs takes the whole sheet while a plate is being chosen)
  // (… or while a plate is replaced on several posts at once)
  if (signs->replacing.empty() ? (thing.kind != "sign" || !thing.editable()) : ed.others.empty()) signs->close();
  if (signs->choosing) {
    signs->drawCatalogue(inspector);
    return;
  }
  // (lane B: several things – what they have in common, and what is done to all of them)
  // (lane A: several roads are the road's own inspector, a value that differs said as such)
  bool roadsOnly = thing.kind == "edge";
  for (const Thing& other : ed.others) roadsOnly = roadsOnly && other.kind == "edge";
  if (!ed.others.empty() && !roadsOnly) {
    things->drawMany(inspector);
    return;
  }
  const dom::El head = el("div", "ed-head");
  head.append(el("strong", "", t(kindLabel(thing.kind == "object" ? "object:" + thing.label : thing.kind))));
  const bool many = !ed.others.empty();
  if (many) head.append(el("span", "ed-muted ed-many", t("ed.many", {{"n", static_cast<double>(ed.selectedCount())}})));
  // --- 2.6 fix (the look check: a collision shape's sheet said a raw "box" beside its kind): its shape's name ---
  else if (thing.kind == "collider") head.append(el("span", "ed-muted", t(thing.label == "cyl" ? "ed.coll.post" : "ed.coll.box")));
  // --- 2.6 fix: end ---
  else if (!thing.label.empty() && thing.kind != "object") head.append(el("span", "ed-muted", thing.label));
  head.append(barButton("ed-small", "close", "ed.cancel", [this] { host.editor->select(std::nullopt); }));
  // (2.4, lane e: the grip at the top of the sheet – dragged, the sheet is higher or lower)
  head.append(sheetGrip());
  inspector.append(head);
  if (!thing.editable()) {
    inspector.append(el("p", "ed-muted", t("ed.notEditable")));
    return;
  }
  // (lane C: a kind with an inspector of its own)
  {
    const auto own = host.inspectors.find(thing.kind);
    // (such a one has more to show: the sheet may take more of a phone's picture)
    inspector.toggleClass("ed-tall", own != host.inspectors.end() && own->second);
    if (own != host.inspectors.end() && own->second) {
      own->second(inspector, thing);
      return;
    }
  }
  // (2.6.13 lane trees: what comes first in the sheet – a tree's "Replace with a model…")
  if (host.inspectorLead) host.inspectorLead(inspector, thing);
  const bool placed = thing.kind == "sign" || thing.kind == "object" || thing.kind == "tree" || thing.kind == "parked";
  if (thing.kind == "edge") {
    // S2: the roads that belong to this one, into the selection
    const dom::El acts = el("div", "ed-actions ed-road-more");
    acts.append(button("ed-wide", t("ed.road.toJunctions"), "", [this] { host.editor->selectConnected(false); }), button("ed-wide", t("ed.road.street"), "", [this] { host.editor->selectConnected(true); }));
    inspector.append(acts);
    inspector.append(el("small", "ed-muted", t("ed.road.arrow")));
    // (lane B: the signs a changed rule asks for – "this road is 30 now, put up the signs")
    signs->drawRoad(inspector);
  }
  // (lane B: a building of the map can be hidden or deleted – ui/editor/library.h)
  if (thing.kind == "building" && !many) {
    // (B1: what can be changed of it – ui/editor/building.h)
    drawBuildingInspector(*this, inspector);
    things->drawBaked(inspector);
  }
  if (placed && !many) {
    const dom::El acts = el("div", "ed-actions");
    acts.append(iconButton(std::string("ed-wide") + (moving ? " on" : ""), "move", t("ed.move"), "", [this] {
                  moving = !moving;
                  refresh();
                }),
                iconButton("ed-wide", "duplicate", t("ed.duplicate"), "", [this] { host.editor->duplicate(); }), iconButton("ed-wide ed-danger", "delete", t("ed.delete"), "", [this] {
                  moving = false;
                  host.editor->remove();
                }));
    inspector.append(acts);
    things->drawOne(inspector);
  }
  // (lane B: a post's plates as pictures, with the catalogue behind them)
  if (thing.kind == "sign") signs->drawPost(inspector);
  // --- 2.6 lane p: a model has a schema of its own (editor/schema.h "model"), not a lamp's ---
  for (const Property& p : propertiesOf(thing.kind == "object" && (thing.label == "model" || thing.label == "garage" /* 2.6 lane g: a garage is no lamp to become a bench */) ? std::string("model") : thing.kind)) {
    // --- 2.6 lane p: end ---
    // (several selected: the value they share – where they differ the row says so, and the first one's is what a step starts from)
    const Json shared = many ? ed.common(p.key) : Json();
    const bool mixed = many && shared.isNull();
    const Json& now = patch::memberAt(thing.record, p.key);
    const dom::El row = el("div", "ed-row");
    if (mixed) row.toggleClass("ed-mixed", true);
    row.dataset("key", p.key);
    row.append(el("label", "", t(p.label)));
    const std::string key = p.key;
    switch (p.type) {
      case PropType::Number: {
        const double v = now.isNumber() ? now.number : 0;
        const double lo = p.min, hi = p.max, step = p.step;
        const auto put = [this, key, lo, hi](double to) { host.editor->set(key, Json(std::round(std::max(lo, std::min(hi, to)) * 100) / 100)); };
        // (the stepper keeps together: − value + in one piece, under its label where the sheet is narrow)
        const dom::El ctl = el("div", "ed-ctl");
        ctl.append(button("ed-step", "−", "", [put, v, step] { put(v - step); }), el("output", "", mixed ? t("ed.mixed") : (v == 0 && lo == 0 && p.unit == "km/h" ? t("ed.none") : numberText(v, step) + (p.unit.empty() ? "" : " " + p.unit))),
                   button("ed-step", "+", "", [put, v, step] { put(v + step); }));
        row.append(ctl);
        break;
      }
      case PropType::Angle: {
        // (the record has radians, counted the way a vehicle's yaw is; the player sees whole degrees)
        const double rad = now.isNumber() ? now.number : 0;
        const double deg = wrap360(std::round(rad * 180 / PI));
        const auto put = [this, key](double degrees) { host.editor->set(key, Json(std::round(wrap360(degrees) * PI / 180 * 10000) / 10000)); };
        const dom::El ctl = el("div", "ed-ctl");
        ctl.append(button("ed-step", "⟲", "", [put, deg] { put(deg + 15); }), el("output", "", jsNumberText(deg) + "°"), button("ed-step", "⟳", "", [put, deg] { put(deg - 15); }));
        row.append(ctl);
        break;
      }
      case PropType::Choice: {
        const dom::El set = el("div", "ed-choices");
        for (const PropOption& o : p.options) {
          // (lane B: a value that is words – an object's kind –, and one shown as a patch of colour)
          const bool is = mixed ? false : o.text.empty() ? now.isNumber() && now.number == o.value : now.isString() && now.str == o.text;
          const Json value = o.text.empty() ? Json(o.value) : Json(o.text);
          const dom::El b = button(std::string("ed-choice") + (is ? " on" : ""), o.colour >= 0 ? std::string(is ? "✓" : "") : o.plain ? o.label : t(o.label), "", [this, key, value] { host.editor->set(key, value); });
          if (o.colour >= 0) {
            char css[16];
            std::snprintf(css, sizeof css, "#%06x", static_cast<unsigned>(o.colour));
            b.style("background", css);
            b.toggleClass("ed-swatch", true);
          }
          set.append(b);
        }
        row.append(set);
        break;
      }
      case PropType::Toggle: {
        const bool is = !mixed && (now.isNumber() ? now.number != 0 : now.isBool() && now.boolean);
        row.append(button(std::string("ed-choice ed-tick") + (mixed ? " ed-tick-mixed" : is ? " on" : ""), mixed ? "◪" : is ? "☑" : "☐", "", [this, key, is] { host.editor->set(key, Json(is ? 0 : 1)); }));
        break;
      }
      case PropType::Text:
      case PropType::Plates: {
        const bool plates = p.type == PropType::Plates;
        const dom::El input = el("input", "ed-text");
        input.type("text");
        input.value(mixed ? std::string() : plates ? platesText(now) : now.asStr());
        if (plates) input.placeholder("274-30 1040-30");
        else if (mixed) input.placeholder(t("ed.mixed"));
        input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
        // (keys typed here are words, not the game's keys)
        input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
        input.onchange([this, key, plates, input] {
          const std::string v = input.value();
          if (plates) {
            const Json list = platesOf(v);
            // (a post without a plate is no sign: left as it was)
            if (!list.array.empty()) host.editor->set(key, list);
            else refresh();
          } else {
            host.editor->set(key, Json(v));
          }
        });
        row.append(input);
        if (plates) row.append(el("small", "ed-muted", t("ed.prop.platesHint")));
        break;
      }
    }
    inspector.append(row);
  }
  // (lane B: the road paint round the place the road was tapped at, hidden or deleted)
  if (thing.kind == "edge" && !many) things->drawBaked(inspector);
  if (host.inspectorExtra) host.inspectorExtra(inspector, thing);
}

/**
 * (lane C, S7) The outlines on the ground, drawn over the picture as lines of the page: each corner put where the
 * camera sees it (at the ground's height).  An outline with a corner behind the camera is left out for the moment.
 */
void Shell::drawOutlines(Camera& cam) {
  std::string svg;
  if (host.outlines) {
    const dom::Rect r = host.canvas.getBoundingClientRect();
    const dom::Rect u = host.ui.getBoundingClientRect();
    for (const ShellOutline& o : host.outlines()) {
      std::string points, dots;
      bool seen = o.xz.size() >= 2;
      for (size_t i = 0; i + 1 < o.xz.size() && seen; i += 2) {
        const double g = host.heightAt ? host.heightAt(o.xz[i], o.xz[i + 1]) : JS_NAN;
        // (on the ground itself: drawn 0.3 m above it, a corner seen from the side lay beside the place a finger on it meets
        // the ground, and could not be taken in hand)
        Vector3 p(o.xz[i], g == g ? g : view.y, o.xz[i + 1]);
        p.project(cam);
        // (in front of the camera; far outside the picture is fine – the page cuts the line off)
        if (!(p.z < 1) || !(std::abs(p.x) < 400) || !(std::abs(p.y) < 400)) {
          seen = false;
          break;
        }
        const std::string x = jsNumberText(std::round((r.left - u.left + ((p.x + 1) / 2) * r.width) * 10) / 10);
        const std::string y = jsNumberText(std::round((r.top - u.top + ((1 - p.y) / 2) * r.height) * 10) / 10);
        points += (points.empty() ? "" : " ") + x + "," + y;
        if (o.corners) dots += std::string("<circle") + (static_cast<int>(i / 2) == o.mark ? " class='hand' r='10'" : " r='6'") + " cx='" + x + "' cy='" + y + "'/>";
      }
      if (!seen) continue;
      if (o.pin) {
        // (a note: a pin at its place)
        const size_t comma = points.find(',');
        svg += "<circle class='pin" + std::string(o.active ? " on" : "") + (o.cls.empty() ? std::string() : " " + o.cls) + "' cx='" + points.substr(0, comma) + "' cy='" + points.substr(comma + 1) + "' r='9'/>";
        continue;
      }
      svg += std::string(o.closed ? "<polygon" : "<polyline") + " class='" + (o.active ? "on" : "") + (o.dashed ? " dashed" : "") + (o.cls.empty() ? "" : " " + o.cls) + "' points='" + points + "'/>" + dots;
      // --- 2.6 lane x: a dimension line's length at the middle of its first and last corner ---
      if (!o.label.empty()) {
        const size_t lastSpace = points.rfind(' ');
        const std::string first = points.substr(0, points.find(' ')), last = lastSpace == std::string::npos ? points : points.substr(lastSpace + 1);
        const size_t c1 = first.find(','), c2 = last.find(',');
        if (c1 != std::string::npos && c2 != std::string::npos) {
          const double mx = (std::atof(first.substr(0, c1).c_str()) + std::atof(last.substr(0, c2).c_str())) / 2;
          const double my = (std::atof(first.substr(c1 + 1).c_str()) + std::atof(last.substr(c2 + 1).c_str())) / 2;
          std::string words;
          for (const char ch : o.label) words += ch == '<' ? std::string("&lt;") : ch == '>' ? std::string("&gt;") : ch == '&' ? std::string("&amp;") : ch == '\'' ? std::string("&#39;") : std::string(1, ch);
          svg += "<text class='dimtext" + (o.cls.empty() ? std::string() : " " + o.cls) + "' x='" + jsNumberText(std::round(mx * 10) / 10) + "' y='" + jsNumberText(std::round(my * 10) / 10 - 6) + "'>" + words + "</text>";
        }
      }
      // --- 2.6 lane x: end ---
    }
  }
  // --- 2.6 lane x: what is selected in three dimensions – the edges of the box it stands in (ui/editor/selbox.h; the
  //     box is found anew when another thing is selected or something changed, and goes along while the thing is moved) ---
  {
    const Editor& ed = *host.editor;
    const std::string key = !ed.selected ? std::string()
                                         : selectionKey() + "|" + std::to_string(ed.session.cursor) + "|" + std::to_string(ed.session.steps.size()) + "|" + jsNumberText(ed.selected->x) + "," +
                                               jsNumberText(ed.selected->y) + "," + jsNumberText(ed.selected->z) + "|" + jsNumberText(ed.selected->record.at("yaw").asNum());
    if (key != selBoxFor) {
      selBoxFor = key;
      selBox = ed.selected ? selectionBox(ed, *ed.selected) : std::nullopt;
    }
    if (selBox) {
      SelBox box = *selBox;
      if (moveAt && ed.selected) {
        const double dx = (*moveAt)[0] - ed.selected->x, dy = (*moveAt)[1] - ed.selected->y, dz = (*moveAt)[2] - ed.selected->z;
        for (size_t i = 0; i + 1 < box.xz.size(); i += 2) {
          box.xz[i] += dx;
          box.xz[i + 1] += dz;
        }
        box.y0 += dy;
        box.y1 += dy;
      }
      const std::string d = selectionPath(box, cam, host.canvas.getBoundingClientRect(), host.ui.getBoundingClientRect());
      if (!d.empty()) svg += "<path class='sel3d" + std::string(moveAt ? " moving" : "") + "' d='" + d + "'/>";
    }
  }
  // --- 2.6 lane x: end ---
  if (svg == outlinesDrawn) return;
  outlinesDrawn = svg;
  outlineLayer.innerHTML(svg.empty() ? std::string() : "<svg width='100%' height='100%'>" + svg + "</svg>");
}

void Shell::closeDialog() {
  dialog.replaceChildren();
  dialog.hidden(true);
}

void Shell::askDone() {
  Editor& ed = *host.editor;
  if (ed.session.empty()) return;
  // (drawn anew when a way is switched in "ask": the name typed so far stays)
  const dom::El typed = dialog.querySelector("input.ed-text");
  const std::string title = typed && !dialog.hidden() ? typed.value() : ed.session.title;
  dialog.replaceChildren();
  const dom::El box = el("div", "ed-box");
  // (lane C, S5) what becomes of the patch: as the settings say – or, with "ask", as the player says here
  const std::string mode = host.saveMode ? host.saveMode() : std::string("download");
  const bool server = host.canSend && host.canSend() && host.send;
  const bool ask = mode == "ask";
  const bool download = ask ? askDownload : mode == "download" || mode == "download+server";
  bool send = server && (ask ? askSend : mode == "server" || mode == "download+server");
  // --- 2.6 lane x: traced from a picture whose owner does not allow map data to be derived from it – such a patch is
  //     kept (and handed out as a file) but not sent; said here, before "Done" ---
  std::string noSend;
  if (send) {
    const std::vector<std::string> from = patch::notDerivable(*ed.session.doc(true, ed.host().game));
    if (!from.empty()) {
      noSend = from[0];
      send = false;
    }
  }
  // --- 2.6 lane x: end ---
  box.append(el("h3", "", t("ed.done.title")), el("p", "", t(download ? "ed.done.text" : "ed.done.textKeep", {{"n", static_cast<double>(ed.session.cursor)}})));
  const dom::El name = el("input", "ed-text");
  name.type("text");
  name.placeholder(t("ed.done.name"));
  name.value(title);
  name.setAttribute("maxlength", "80");
  name.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  const dom::El label = el("label", "ed-name", t("ed.done.name"));
  label.append(name);
  const dom::El ways = el("div", "ed-ways");
  if (ask) {
    const dom::El set = el("div", "ed-choices");
    const dom::El d = iconButton(std::string("ed-choice ed-way-download") + (askDownload ? " on" : ""), askDownload ? "check" : "", t("ed.pm.export"), "", [this] {
      askDownload = !askDownload;
      askDone();
    });
    d.setAttribute("aria-pressed", askDownload ? "true" : "false");
    set.append(d);
    if (server) {
      const dom::El s = iconButton(std::string("ed-choice ed-way-send") + (askSend ? " on" : ""), askSend ? "check" : "", t("ed.pm.send"), "", [this] {
        askSend = !askSend;
        askDone();
      });
      s.setAttribute("aria-pressed", askSend ? "true" : "false");
      set.append(s);
    }
    ways.append(set);
  }
  if (send) ways.append(el("p", "ed-muted", t(host.licenceOk && host.licenceOk() ? "ed.done.willSend" : "ed.save.licence")));
  if (!noSend.empty()) ways.append(el("p", "ed-muted ed-no-send", t("ed.x26.derive.noSend", {{"name", noSend}})));  // (2.6 lane x)
  const dom::El buttons = el("div", "ed-actions");
  buttons.append(button("ed-wide", t("ed.cancel"), "", [this] { closeDialog(); }),
                 button("ed-wide ed-done", t(download ? "ed.done.save" : send ? "ed.done.send" : "ed.done.keep"), "", [this, name, download, send] {
                   const std::optional<Finished> f = host.editor->finish(name.value(), download);
                   closeDialog();
                   if (!f) return;
                   if (!f->stored) {
                     // (the file was handed out all the same: said, and the editor stays open)
                     hint.textContent(t("ed.done.failed"));
                     hint.hidden(false);
                     return;
                   }
                   if (send) host.send(f->doc->id);
                   const std::string file = f->fileName;
                   if (host.leave) host.leave(download ? t("ed.done.saved", {{"file", file}}) : t("ed.done.kept"));
                 }));
  box.append(label, ways, buttons);
  dialog.append(box);
  dialog.hidden(false);
}

void Shell::askLeave() {
  // (nothing was changed: nothing to ask)
  if (host.editor->session.empty()) {
    if (host.leave) host.leave("");
    return;
  }
  dialog.replaceChildren();
  const dom::El box = el("div", "ed-box");
  box.append(el("h3", "", t("ed.leave.title")), el("p", "", t("ed.leave.text")));
  const dom::El buttons = el("div", "ed-actions");
  buttons.append(button("ed-wide", t("ed.leave.stay"), "", [this] { closeDialog(); }), button("ed-wide", t("ed.leave.go"), "", [this] {
                   closeDialog();
                   if (host.leave) host.leave("");
                 }));
  box.append(buttons);
  dialog.append(box);
  dialog.hidden(false);
}

// --- the hands on the picture -------------------------------------------------------------------------

bool Shell::rayAt(double cx, double cy) {
  const dom::Rect r = host.canvas.getBoundingClientRect();
  if (r.width == 0 || r.height == 0) return false;
  ray.setFromCamera(Vector2(((cx - r.left) / r.width) * 2 - 1, -((cy - r.top) / r.height) * 2 + 1), *host.camera);
  return true;
}

std::optional<std::array<double, 3>> Shell::groundUnder(double cx, double cy) {
  if (!rayAt(cx, cy)) return std::nullopt;
  const Vector3& o = ray.ray.origin;
  const Vector3& dir = ray.ray.direction;
  const std::optional<GroundPoint> g = rayGround(o.x, o.y, o.z, dir.x, dir.y, dir.z, host.heightAt, 2500);
  if (!g) return std::nullopt;
  return std::array<double, 3>{g->x, g->y, g->z};
}

/** (lane C, S6) A place on the ground as the snapping puts it: on the ground there. */
std::array<double, 3> Shell::snapped(const std::array<double, 3>& at) {
  if (!host.snap) return at;
  const std::array<double, 2> to = host.snap(at[0], at[2]);
  if (to[0] == at[0] && to[1] == at[2]) return at;
  const double y = host.heightAt ? host.heightAt(to[0], to[1]) : JS_NAN;
  return {to[0], y == y ? y : at[1], to[1]};
}

double Shell::metresPerPixel() const {
  const dom::Rect r = host.canvas.getBoundingClientRect();
  if (r.height <= 0) return 0;
  return 2 * view.dist * std::tan(view.fov() * PI / 360) / r.height;
}

void Shell::tap(double cx, double cy) {
  // (lane B: a tap says where the copies go, or where the line ends)
  if (things->places()) {
    things->tapAt(cx, cy);
    return;
  }
  if (!rayAt(cx, cy)) return;
  // --- 2.6 lane p: a tool that wants the ray itself (attach to the wall tapped) ---
  if (host.rayTap && host.rayTap(ray.ray.origin, ray.ray.direction)) return;
  // --- 2.6 lane p: end ---
  // (lane C, S7: a tool that is armed takes the place tapped)
  if (host.placeTap) {
    const Vector3& o = ray.ray.origin;
    const Vector3& dir = ray.ray.direction;
    const std::optional<GroundPoint> g = rayGround(o.x, o.y, o.z, dir.x, dir.y, dir.z, host.heightAt, 2500);
    if (g) {
      // (S6: the place as the snapping puts it)
      const std::array<double, 3> at = snapped({g->x, g->y, g->z});
      if (host.placeTap(at[0], at[1], at[2])) return;
    }
  }
  moving = false;
  host.editor->tap(ray.ray.origin, ray.ray.direction);
}

void Shell::pointerDown(dom::Event& e) {
  downs[e.pointerId] = Down{e.clientX, e.clientY, e.clientX, e.clientY, plat::nowMs(), e.pointerType == "mouse" && e.button != 0};
  if (downs.size() == 1) {
    dragged = false;
    toolAsked = false;
  } else {
    dragged = true;
    // (lane C, S7: a second finger – the two move the view; what a tool had in hand is put back)
    if (toolDrag && host.placeDrag) host.placeDrag(3, toolAt[0], toolAt[1], toolAt[2]);
    toolDrag = false;
    // --- 2.6.x maps lane: so is a deck in hand ---
    if (rayDragging && host.rayDrag && rayAt(e.clientX, e.clientY)) host.rayDrag(3, ray.ray.origin, ray.ray.direction);
    rayDragging = false;
    // --- maps lane: end ---
  }
}

void Shell::pointerMove(dom::Event& e) {
  const auto it = downs.find(e.pointerId);
  if (it == downs.end()) return;
  Down& d = it->second;
  const dom::Rect r = host.canvas.getBoundingClientRect();
  if (r.height == 0) return;
  const double dx = (e.clientX - d.x) / r.height, dy = (e.clientY - d.y) / r.height;
  if (std::hypot(e.clientX - d.x0, e.clientY - d.y0) > TAP_PX) dragged = true;
  // --- 2.6.x maps lane: a drag taken by its ray (a bridge's deck up or down) – asked first, once per drag ---
  if (downs.size() == 1 && dragged && !toolAsked && !d.mouseOther && host.rayDrag && !moving && !things->draws() && rayAt(d.x0, d.y0)) {
    toolAsked = rayDragging = host.rayDrag(0, ray.ray.origin, ray.ray.direction);
  }
  if (downs.size() == 1 && rayDragging) {
    if (rayAt(e.clientX, e.clientY)) host.rayDrag(1, ray.ray.origin, ray.ray.direction);
    d.x = e.clientX;
    d.y = e.clientY;
    return;
  }
  // --- maps lane: end ---
  // (lane C, S7: a tool that is armed is asked once per drag whether what lies under the finger is its own to pull)
  if (downs.size() == 1 && dragged && !toolAsked && !d.mouseOther && host.placeDrag && !(moving && host.editor->selected) && !things->draws()) {
    toolAsked = true;
    const std::optional<std::array<double, 3>> g = groundUnder(d.x0, d.y0);
    if (g && host.placeDrag(0, (*g)[0], (*g)[1], (*g)[2])) {
      toolDrag = true;
      toolAt = *g;
    }
  }
  if (downs.size() == 1 && toolDrag) {
    const std::optional<std::array<double, 3>> g = groundUnder(e.clientX, e.clientY);
    if (g) {
      toolAt = snapped(*g);
      host.placeDrag(1, toolAt[0], toolAt[1], toolAt[2]);
    }
  } else if (downs.size() == 1) {
    if (moving && host.editor->selected && !d.mouseOther) {
      // the thing goes with the finger: where the ray through it meets the ground
      if (dragged && rayAt(e.clientX, e.clientY)) {
        const Vector3& o = ray.ray.origin;
        const Vector3& dir = ray.ray.direction;
        const std::optional<GroundPoint> g = rayGround(o.x, o.y, o.z, dir.x, dir.y, dir.z, host.heightAt, 2500);
        if (g) moveAt = snapped({g->x, g->y, g->z});
        // --- 2.6 lane p: the ghost of the thing follows (ShellHost::moveDrag) ---
        if (host.moveDrag && host.editor->others.empty()) host.moveDrag(o, dir, moveAt ? &*moveAt : nullptr);
        // --- 2.6 lane p: end ---
      }
    } else if (dragged && things->draws() && !d.mouseOther) {
      // (lane B: the finger draws a box, a lasso, a wood's outline)
      things->dragTo(d.x0, d.y0, e.clientX, e.clientY);
    } else if (dragged && !lockView) {  // (2.6, lane t: the view is locked in Quick look)
      // (the other mouse button moves the place looked at, as two fingers do)
      if (d.mouseOther) view.pan(dx, dy);
      else view.drag(dx, dy, r.width / r.height);
    }
  } else if (downs.size() == 2 && !lockView) {
    // two fingers: the picture goes with their middle, and their distance zooms
    const Down* other = nullptr;
    for (const auto& entry : downs)
      if (entry.first != e.pointerId) other = &entry.second;
    if (other) {
      const double before = std::hypot(d.x - other->x, d.y - other->y);
      const double after = std::hypot(e.clientX - other->x, e.clientY - other->y);
      if (before > 1 && after > 1) view.zoom(before / after);
      view.pan(dx / 2, dy / 2);
      // (2.5, lane d – G5: and twisted, the picture turns with them – the place looked at stays)
      if (before > 20 && after > 20) {
        double turn = std::atan2(e.clientY - other->y, e.clientX - other->x) - std::atan2(d.y - other->y, d.x - other->x);
        while (turn > PI) turn -= 2 * PI;
        while (turn < -PI) turn += 2 * PI;
        if (std::abs(turn) < 0.5) view.turn(turn);
      }
    }
  }
  d.x = e.clientX;
  d.y = e.clientY;
}

void Shell::pointerUp(dom::Event& e, bool cancelled) {
  const auto it = downs.find(e.pointerId);
  if (it == downs.end()) return;
  const Down d = it->second;
  downs.erase(it);
  // --- 2.6.x maps lane: the deck in hand is put down ---
  if (rayDragging) {
    rayDragging = false;
    toolAsked = false;
    if (host.rayDrag && rayAt(e.clientX, e.clientY)) host.rayDrag(cancelled ? 3 : 2, ray.ray.origin, ray.ray.direction);
    return;
  }
  // --- maps lane: end ---
  // (lane C, S7: what a tool had in hand is put down)
  if (toolDrag) {
    toolDrag = false;
    if (host.placeDrag) host.placeDrag(cancelled ? 3 : 2, toolAt[0], toolAt[1], toolAt[2]);
    return;
  }
  // --- 2.6 lane p: the ghost goes; a thing dropped on a wall is fixed to it by whoever drew the ghost (ShellHost::moveDrop) ---
  if (moving && dragged && downs.empty() && host.moveDrop && host.editor->selected && host.editor->others.empty() && host.moveDrop(cancelled)) {
    moveAt = std::nullopt;
    moving = false;
    refresh();
    return;
  }
  // --- 2.6 lane p: end ---
  if (moveAt) {
    const std::array<double, 3> at = *moveAt;
    moveAt = std::nullopt;
    if (!cancelled) {
      moving = false;
      // (lane B: several things go together, each by the way the one under the finger went)
      Editor& ed = *host.editor;
      if (!ed.others.empty() && ed.selected) moveThings(ed, chosen(ed), at[0] - ed.selected->x, at[2] - ed.selected->z);
      else ed.moveTo(at[0], at[2]);
      refresh();
    }
    return;
  }
  // (lane B: what the finger drew is done)
  if (things->draws() && dragged && downs.empty()) {
    things->dragEnd(cancelled);
    return;
  }
  if (cancelled || dragged || d.mouseOther || !downs.empty()) return;
  if (plat::nowMs() - d.t > TAP_MS) return;
  tap(e.clientX, e.clientY);
}

void Shell::frame(Camera& cam) {
  if (!on) return;
  view.settle(host.heightAt);
  double ex = 0, ey = 0, ez = 0;
  view.eye(ex, ey, ez);
  // (never under the ground between the eye and the place)
  const double g = host.heightAt ? host.heightAt(ex, ez) : JS_NAN;
  if (g == g && ey < g + 1.5) ey = g + 1.5;
  cam.near = 0.5;
  cam.fov = view.fov();
  cam.position.set(ex, ey, ez);
  // (straight down has no "up" of its own: north – or the way the view was turned – is up on the screen)
  if (view.top) cam.up.set(-std::sin(view.yaw), 0, -std::cos(view.yaw));
  else cam.up.set(0, 1, 0);
  cam.lookAt(view.x, view.y, view.z);
  cam.updateProjectionMatrix();
  cam.updateMatrixWorld(true);
  things->frame(cam);
  if (onFrame) onFrame(cam);
  drawOutlines(cam);
  // the mark of what is selected (or of where it is being moved to)
  const Editor& ed = *host.editor;
  if (!ed.selected) {
    mark.hidden(true);
    return;
  }
  Vector3 p(ed.selected->x, ed.selected->y, ed.selected->z);
  // --- 2.6 lane p: the mark of a thing that hangs above the ground is where the thing is ---
  if (ed.selected->kind == "object" && ed.selected->record.at("dy").isNumber()) p.y += ed.selected->record.at("dy").number;
  // --- 2.6 lane p: end ---
  if (moveAt) p.set((*moveAt)[0], (*moveAt)[1], (*moveAt)[2]);
  p.project(cam);
  const bool off = p.z > 1 || std::abs(p.x) > 1.05 || std::abs(p.y) > 1.05;
  mark.hidden(off);
  if (off) return;
  const dom::Rect r = host.canvas.getBoundingClientRect();
  const dom::Rect u = host.ui.getBoundingClientRect();
  mark.style("left", jsStr(r.left - u.left + ((p.x + 1) / 2) * r.width) + "px");
  mark.style("top", jsStr(r.top - u.top + ((1 - p.y) / 2) * r.height) + "px");
  mark.toggleClass("moving", moveAt.has_value());
  // --- 2.6 lane p: the ghost is red where the thing may not stand (ShellHost::moveBlocked) ---
  mark.toggleClass("ed-bad", moveAt.has_value() && host.moveBlocked && host.moveBlocked((*moveAt)[0], (*moveAt)[2]));
  // --- 2.6 lane p: end ---
  // S2: a road's mark is an arrow the way the road runs ("forwards")
  const Json& dx = ed.selected->record.at("_dx");
  const bool road = ed.selected->kind == "edge" && dx.isNumber();
  mark.toggleClass("ed-arrow", road);
  if (road) {
    Vector3 q(ed.selected->x + dx.number * 6, ed.selected->y, ed.selected->z + ed.selected->record.at("_dz").asNum() * 6);
    q.project(cam);
    const double ax = (q.x - p.x) * r.width, ay = -(q.y - p.y) * r.height;
    mark.style("transform", "rotate(" + jsStr(std::round(std::atan2(ay, ax) * 180 / PI)) + "deg)");
  } else {
    mark.style("transform", "");
  }
}

}  // namespace fs::ed
