// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The patch manager (lane C, S5 – src/editor/patches.cpp, src/ui/editor/patches.cpp, docs/EDITOR.md 3.7)
 * on the small map of tests/editor_place.h, pressed through the in-memory page:
 *
 *  - the editor's side: a finished patch switched off and on (the tile's sign follows at once), opened again
 *    to go on editing (the same id when it is finished again), renamed, handed out as a file, deleted, taken
 *    from a file; "Done" without a download;
 *  - the screen: the list with what the applier said (applied, target not found … with "Go there"), the
 *    switch, rename, download, delete after a question, import, sending after the licence was agreed to,
 *    the settings of "Done";
 *  - the shell: drawn icons with titles on the bar, "Changes: 1", the panel "More", "Done" by the settings
 *    (download / send / ask / only keep).
 */
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor_place.h"
#include "engine/engine.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "ui/editor/icons.h"
#include "ui/editor/patches.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace fs::edtest;
using dom::El;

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

const Vector3 DOWN(0, -1, 0);
Vector3 above(double x, double z) { return Vector3(x, 90, z); }
std::string wordsOf(const El& e) { return e ? e.textContent() : std::string("(none)"); }

/** the sign's mounting height in the west tile (2.2 as the map has it) */
double signHeight(Place& p) { return p.west().header.signs.empty() ? -1 : p.west().header.signs[0].h; }

/** a patch that raises the sign to `h` and names a lamp that is not there */
patch::PatchDoc foreignPatch(const std::string& id, double h) {
  patch::PatchDoc d;
  d.id = id;
  d.title = "From a friend";
  d.created = "2026-12-01T10:00:00Z";
  d.base.push_back(patch::Base{"", "another build", ""});
  patch::Op o;
  o.op = "set";
  o.t.k = "sign";
  o.t.at = {100, 100};
  o.t.code = "274-50";
  o.v = Json::makeObject();
  o.v.set("h", Json(h));
  o.was = Json::makeObject();
  o.was.set("h", Json(2.2));
  d.ops.push_back(o);
  patch::Op gone;
  gone.op = "del";
  gone.t.k = "object";
  gone.t.at = {400, 120};
  gone.t.code = "lamp";
  d.ops.push_back(gone);
  patch::describe(d);
  return d;
}

void editorSide() {
  forgetDevice();
  plat::native::savedFiles.clear();
  patch::PatchStore store;
  Place p;
  EditorHost host = p.host(&store);
  host.author = [] { return std::string("Bea"); };
  Editor ed(host);
  // a change, finished without a download
  CHECK(ed.tap(above(100, 100), DOWN) && ed.selected->kind == "sign", "the sign");
  ed.set("h", Json(3.0));
  CHECK(signHeight(p) == 3.0, "raised");
  const std::optional<Finished> f = ed.finish("Higher sign", false);
  CHECK(f && f->stored && !f->saved && plat::native::savedFiles.empty() && store.list.size() == 1, "Done without a file");
  if (!f) return;
  const std::string id = f->doc->id;
  CHECK(f->doc->author == "Bea" && store.get(id)->author == "Bea", "the author's name is in the patch");
  CHECK(signHeight(p) == 3.0 && ed.session.empty(), "it applies as a finished patch");

  // off and on
  CHECK(ed.setPatchOn(id, false) && signHeight(p) == 2.2 && !store.byId(id)->on && !p.set->byId(id), "switched off: the sign is the map's again");
  CHECK(ed.setPatchOn(id, true) && signHeight(p) == 3.0 && p.set->byId(id), "switched on: raised again");

  // opened again: its operations are the session's; more is added; the same patch when it is finished
  CHECK(ed.openPatch(id) && ed.session.id == id && ed.session.cursor == 1 && ed.editing(id) && ed.session.title == "Higher sign", "opened to go on editing");
  CHECK(signHeight(p) == 3.0 && p.set->patches.size() == 1, "still applied, once");
  CHECK(!ed.deletePatch(id), "the one being edited cannot be deleted");
  ed.add("tree", 150, 150);
  CHECK(p.trees(p.west()) == 3 && !ed.openPatch(id), "a tree more; no second patch is opened over work in progress");
  // (everything undone: the patch as it is kept applies)
  ed.undo();
  ed.undo();
  CHECK(ed.session.empty() && signHeight(p) == 3.0 && p.trees(p.west()) == 2, "all undone: the kept patch still applies (%.1f)", signHeight(p));
  ed.redo();
  ed.redo();
  const std::optional<Finished> g = ed.finish("", false);
  CHECK(g && g->doc->id == id && g->doc->title == "Higher sign" && store.list.size() == 1 && store.list[0].ops == 2, "finished again: the same patch, its title kept, two operations");
  CHECK(p.trees(p.west()) == 3 && signHeight(p) == 3.0, "both changes apply");
  // a new thing after it gets an id the patch does not have
  CHECK(ed.openPatch(id), "opened once more");
  ed.add("tree", 160, 160);
  const std::optional<Finished> h = ed.finish("", false);
  CHECK(h && h->doc->ops.size() == 3 && h->doc->ops[1].id != h->doc->ops[2].id, "ids of added things stay unique: %s %s", h ? h->doc->ops[1].id.c_str() : "", h ? h->doc->ops[2].id.c_str() : "");

  // renamed, handed out, deleted
  CHECK(ed.renamePatch(id, "Sign and trees") && store.byId(id)->title == "Sign and trees" && p.set->byId(id)->doc->title == "Sign and trees" && !ed.renamePatch(id, ""), "renamed");
  const std::string name = ed.exportPatch(id);
  CHECK(name.find("fahrsim-map-") == 0 && name.find(".fspatch.json") != std::string::npos && plat::native::savedFiles.size() == 1, "handed out as %s", name.c_str());
  if (!plat::native::savedFiles.empty()) {
    patch::PatchDoc back;
    CHECK(patch::readPatch(plat::native::savedFiles[0].bytes, back) && back.id == id && back.ops.size() == 3 && back.title == "Sign and trees", "the file is the patch");
  }
  const Bytes file = plat::native::savedFiles.empty() ? Bytes() : plat::native::savedFiles[0].bytes;
  CHECK(ed.deletePatch(id) && store.list.empty() && signHeight(p) == 2.2 && p.trees(p.west()) == 2 && p.set->patches.empty(), "deleted: the map as it was");
  // … and taken from the file again
  std::string why;
  CHECK(ed.importPatch(file, &why) == id && store.list.size() == 1 && signHeight(p) == 3.0 && p.trees(p.west()) == 4, "imported: applied (%s)", why.c_str());
  const std::string junk = "no patch";
  CHECK(ed.importPatch(Bytes(junk.begin(), junk.end()), &why).empty() && store.list.size() == 1, "junk is not taken");
  // work in progress applies after an imported patch
  CHECK(ed.tap(above(100, 100), DOWN), "the sign again");
  ed.set("h", Json(4.0));
  ed.importPatch(patch::patchFile(foreignPatch("p-foreign000000001", 2.6)));
  CHECK(signHeight(p) == 4.0 && p.set->patches.back().doc->id == ed.session.id, "the session stays the last to apply (%.1f)", signHeight(p));
  ed.undo();
  CHECK(signHeight(p) == 2.6, "without it: the imported patch's height (%.1f)", signHeight(p));
}

struct Screen {
  patch::PatchStore store;
  Place p;
  std::unique_ptr<Editor> ed;
  El ui = dom::el("div"), canvas = dom::el("canvas");
  std::shared_ptr<Camera> camera = perspectiveCamera(60, 2, 0.1, 3000);
  std::unique_ptr<Shell> shell;
  std::unique_ptr<PatchesPanel> panel;
  SavePrefs prefs;
  bool server = false;
  std::vector<std::string> sent, left;
  std::vector<std::array<double, 2>> went;
  patch::PatchSent answer;
  /** (S5, second part) what asking the server about the sent patches does; how many states it says changed */
  std::function<int()> asked;

  Screen() {
    ed = std::make_unique<Editor>(p.host(&store));
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 400});
    dom::native::setRect(ui, {0, 0, 800, 400});
    camera->position.set(100, 80, 140);
    camera->lookAt(100, 50, 100);
    camera->updateMatrixWorld();
    answer.ok = true;
    answer.state = "new";
    ShellHost host;
    host.ui = ui;
    host.canvas = canvas;
    host.camera = camera;
    host.editor = ed.get();
    host.lang = [] { return std::string("en"); };
    host.heightAt = [this](double x, double z) { return p.tiles->heightAt(x, z); };
    host.leave = [this](const std::string& saved) { left.push_back(saved); };
    host.saveMode = [this] { return prefs.mode; };
    host.canSend = [this] { return server; };
    host.licenceOk = [this] { return prefs.licenceOk; };
    host.send = [this](const std::string& id) { sent.push_back(id); };
    host.patches = [this] { panel->open(); };
    shell = std::make_unique<Shell>(host);
    PatchesHost pm;
    pm.editor = ed.get();
    pm.into = shell->dialog;
    pm.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
    pm.goTo = [this](double x, double z) {
      went.push_back({x, z});
      shell->lookAt(x, z);
    };
    pm.prefs = [this] { return prefs; };
    pm.setPrefs = [this](const SavePrefs& s) { prefs = s; };
    pm.hasServer = [this] { return server; };
    pm.send = [this](std::string id) -> Task<patch::PatchSent> {
      sent.push_back(id);
      co_await plat::sleep(0);
      if (answer.ok) store.markSent(id, answer.state);
      co_return answer;
    };
    pm.refreshStates = [this]() -> Task<int> {
      co_await plat::sleep(0);
      co_return asked ? asked() : 0;
    };
    panel = std::make_unique<PatchesPanel>(std::move(pm));
    shell->open(100, 50, 100);
  }
  ~Screen() {
    panel.reset();
    shell.reset();
    ui.remove();
    canvas.remove();
  }
  El card(const std::string& id) { return panel->box.querySelector(".ed-card[data-patch=\"" + id + "\"]"); }
  void settle() {
    for (int i = 0; i < 20; i++) plat::native::wait(plat::sleep(1));
  }
};

void bar() {
  forgetDevice();
  Screen s;
  // drawn icons, each with what it does as title and name
  const std::pair<El, const char*> buttons[] = {{s.shell->leaveBtn, "Leave the editor"}, {s.shell->undoBtn, "Undo"}, {s.shell->redoBtn, "Redo"},  {s.shell->viewBtn, "View from above"},
                                                {s.shell->addBtn, "Add"},                {s.shell->layersBtn, "Layers"}, {s.shell->changesBtn, "Changes"}, {s.shell->moreBtn, "More"}};
  for (const auto& [b, title] : buttons) {
    const El icon = b.querySelector(".ed-icon");
    CHECK(icon && icon.get("innerHTML").find("<svg") == 0 && icon.get("innerHTML").find("<path") != std::string::npos, "%s: a drawn icon", title);
    CHECK(b.get("title") == title && b.getAttribute("aria-label") == title && b.textContent().empty(), "%s: title and name, no letters (%s)", title, b.get("title").c_str());
  }
  CHECK(s.shell->viewBtn.querySelector(".ed-icon").dataset("icon") == "viewTop", "the view's icon shows the view it leads to");
  s.shell->viewBtn.click();
  CHECK(s.shell->viewBtn.querySelector(".ed-icon").dataset("icon") == "viewSide" && s.shell->viewBtn.get("title") == "View from the side", "… and follows");
  for (const char* name : {"close", "undo", "redo", "viewTop", "viewSide", "add", "layers", "changes", "more", "patches", "move", "duplicate", "delete", "download", "upload", "import", "edit", "goto", "rename", "check"})
    CHECK(iconPath(name)[0] == '<', "the icon %s exists", name);
  CHECK(iconPath("nothing")[0] == 0, "a name that is none");
  // one change is "Changes: 1" – in every language without a plural that could be wrong
  CHECK(s.ed->tap(above(100, 100), DOWN), "the sign");
  s.ed->set("h", Json(2.5));
  CHECK(wordsOf(s.shell->count) == "Changes: 1", "one change: %s", wordsOf(s.shell->count).c_str());
  // the inspector's actions have icons and words
  const std::vector<El> acts = s.shell->inspector.querySelectorAll(".ed-actions .ed-btn");
  CHECK(acts.size() == 3 && acts[0].querySelector(".ed-icon") && wordsOf(acts[0]) == "Move" && wordsOf(acts[2]) == "Delete", "move / duplicate / delete");
  // "More" → "My patches"
  s.shell->moreBtn.click();
  const El entry = s.shell->panel.querySelector(".ed-more-patches");
  CHECK(!s.shell->panel.hidden() && entry && wordsOf(entry) == "My patches", "the panel More");
  if (entry) entry.click();
  CHECK(s.panel->shown() && !s.shell->dialog.hidden() && s.shell->panel.hidden() && wordsOf(s.panel->box).find("No patches on this device yet") != std::string::npos, "the manager, empty");
  s.panel->box.querySelector(".ed-head .ed-btn").click();
  CHECK(!s.panel->shown() && s.shell->dialog.hidden(), "closed");
}

void doneWays() {
  forgetDevice();
  plat::native::savedFiles.clear();
  Screen s;
  const auto change = [&](double h) {
    s.ed->tap(above(100, 100), DOWN);
    s.ed->set("h", Json(h));
  };
  // only keep
  s.prefs.mode = "device";
  change(2.5);
  s.shell->doneBtn.click();
  CHECK(wordsOf(s.shell->dialog).find("become a patch.") != std::string::npos && wordsOf(s.shell->dialog).find("downloaded") == std::string::npos, "nothing said of a download: %s", wordsOf(s.shell->dialog).c_str());
  CHECK(wordsOf(s.shell->dialog.querySelector(".ed-btn.ed-done")) == "Save", "the button says Save");
  s.shell->dialog.querySelector(".ed-btn.ed-done").click();
  CHECK(plat::native::savedFiles.empty() && s.store.list.size() == 1 && s.sent.empty() && s.left.size() == 1 && s.left[0] == "Saved on this device", "kept only: %s", s.left.empty() ? "" : s.left[0].c_str());
  // download and send, but there is no server: a download
  s.prefs.mode = "download+server";
  change(2.6);
  s.shell->doneBtn.click();
  s.shell->dialog.querySelector(".ed-btn.ed-done").click();
  CHECK(plat::native::savedFiles.size() == 1 && s.sent.empty() && s.store.list.size() == 2, "no server: downloaded, nothing sent");
  // with a server: the licence is said before the first sending
  s.server = true;
  change(2.7);
  s.shell->doneBtn.click();
  CHECK(wordsOf(s.shell->dialog).find("CC0 1.0") != std::string::npos, "the licence is said");
  s.shell->dialog.querySelector(".ed-btn.ed-done").click();
  CHECK(plat::native::savedFiles.size() == 2 && s.sent.size() == 1 && s.sent[0] == s.store.list.back().id, "downloaded and sent");
  // send only
  s.prefs.mode = "server";
  s.prefs.licenceOk = true;
  change(2.8);
  s.shell->doneBtn.click();
  CHECK(wordsOf(s.shell->dialog).find("CC0 1.0") == std::string::npos && wordsOf(s.shell->dialog).find("also sent to the server") != std::string::npos, "agreed before: only said that it is sent");
  CHECK(wordsOf(s.shell->dialog.querySelector(".ed-btn.ed-done")) == "Save and send", "Save and send");
  s.shell->dialog.querySelector(".ed-btn.ed-done").click();
  CHECK(plat::native::savedFiles.size() == 2 && s.sent.size() == 2, "sent, not downloaded");
  // ask: both ways as switches; the name typed stays when one is switched
  s.prefs.mode = "ask";
  change(2.9);
  s.shell->doneBtn.click();
  El down = s.shell->dialog.querySelector(".ed-way-download"), send = s.shell->dialog.querySelector(".ed-way-send");
  CHECK(down && send && down.matches(".on") && send.matches(".on"), "asked: both on");
  s.shell->dialog.querySelector("input").value("Asked");
  if (down) down.click();
  down = s.shell->dialog.querySelector(".ed-way-download");
  CHECK(down && !down.matches(".on") && s.shell->dialog.querySelector("input").value() == "Asked", "download off; the name stays");
  s.shell->dialog.querySelector(".ed-btn.ed-done").click();
  CHECK(plat::native::savedFiles.size() == 2 && s.sent.size() == 3 && s.store.list.back().title == "Asked", "as asked: sent only");
}

void manager() {
  forgetDevice();
  plat::native::savedFiles.clear();
  plat::native::filesToPick.clear();
  Screen s;
  // a patch of one's own, and one from a file whose second operation finds nothing
  s.ed->tap(above(140, 100), DOWN);
  CHECK(s.ed->selected && s.ed->selected->kind == "object", "the lamp");
  s.ed->remove();
  const std::string mine = s.ed->finish("Lamp away", false)->doc->id;
  const patch::PatchDoc foreign = foreignPatch("p-foreign000000002", 2.8);
  plat::native::filesToPick.emplace_back("friend.fspatch.json", patch::patchFile(foreign));
  s.panel->open();
  CHECK(s.panel->box.querySelectorAll(".ed-card").size() == 1, "one patch listed");
  s.panel->box.querySelector(".ed-import").click();
  s.settle();
  CHECK(s.panel->box.querySelectorAll(".ed-card").size() == 2 && s.panel->message == "Imported: From a friend" && signHeight(s.p) == 2.8, "imported and applied: %s", s.panel->message.c_str());
  // (nothing chosen: nothing happens; junk: said)
  s.panel->box.querySelector(".ed-import").click();
  s.settle();
  CHECK(s.panel->box.querySelectorAll(".ed-card").size() == 2, "nothing chosen");
  const std::string junk = "junk";
  plat::native::filesToPick.emplace_back("x.json", Bytes(junk.begin(), junk.end()));
  s.panel->box.querySelector(".ed-import").click();
  s.settle();
  CHECK(s.panel->message == "This file is not a patch that can be used here", "junk: %s", s.panel->message.c_str());

  // the newest first; what the applier said
  const std::vector<El> cards = s.panel->box.querySelectorAll(".ed-card");
  CHECK(cards.size() == 2 && cards[0].dataset("patch") == foreign.id && cards[1].dataset("patch") == mine, "newest first");
  El c = s.card(foreign.id);
  CHECK(wordsOf(c.querySelector(".ed-card-title")) == "From a friend" && wordsOf(c.querySelector(".ed-card-facts")).find("Changes: 2") == 0, "the card: %s", wordsOf(c.querySelector(".ed-card-facts")).c_str());
  CHECK(wordsOf(c.querySelector(".ed-chip[data-state=\"applied\"]")) == "Applied: 1" && wordsOf(c.querySelector(".ed-chip[data-state=\"orphaned\"]")) == "Target not found: 1", "the sums: %s", wordsOf(c.querySelector(".ed-sums")).c_str());
  CHECK(wordsOf(s.card(mine).querySelector(".ed-sums")) == "Applied: 1", "mine: all applied");
  // the report: the one that was not applied, and the way there
  c.querySelector(".ed-report").click();
  c = s.card(foreign.id);
  const std::vector<El> lines = c.querySelectorAll(".ed-report-line");
  CHECK(lines.size() == 1 && lines[0].dataset("state") == "orphaned" && wordsOf(lines[0]).find("Street lamp") == 0 && wordsOf(lines[0]).find("Its target was not found") != std::string::npos, "the report's line: %s", lines.empty() ? "" : wordsOf(lines[0]).c_str());
  if (!lines.empty()) lines[0].querySelector(".ed-goto").click();
  CHECK(!s.panel->shown() && s.went.size() == 1 && s.went[0][0] == 400 && s.went[0][1] == 120 && s.shell->focus()[0] == 400, "Go there: the manager closes, the view is there");
  s.panel->open();
  s.card(mine).querySelector(".ed-report").click();
  CHECK(wordsOf(s.card(mine).querySelector(".ed-report-lines")) == "Every change was applied", "mine: nothing to report");

  // the switch
  El sw = s.card(foreign.id).querySelector(".ed-switch");
  CHECK(sw.getAttribute("aria-checked") == "true" && wordsOf(sw) == "Switched on", "on");
  sw.click();
  sw = s.card(foreign.id).querySelector(".ed-switch");
  CHECK(sw.getAttribute("aria-checked") == "false" && wordsOf(sw) == "Switched off" && signHeight(s.p) == 2.2 && !s.card(foreign.id).querySelector(".ed-sums"), "off: the sign is the map's, no report");
  sw.click();
  CHECK(signHeight(s.p) == 2.8, "on again");

  // rename
  s.card(mine).querySelector(".ed-rename").click();
  El input = s.card(mine).querySelector("input");
  CHECK(input && input.value() == "Lamp away", "the field with its name");
  if (input) {
    input.value("No lamp here");
    s.card(mine).querySelector(".ed-ok").click();
  }
  CHECK(wordsOf(s.card(mine).querySelector(".ed-card-title")) == "No lamp here" && s.store.byId(mine)->title == "No lamp here", "renamed");

  // download again
  s.card(mine).querySelector(".ed-export").click();
  CHECK(plat::native::savedFiles.size() == 1 && s.panel->message.find("Saved: fahrsim-map-") == 0, "downloaded: %s", s.panel->message.c_str());

  // sending: not offered without a server; with one, the licence first
  CHECK(!s.card(mine).querySelector(".ed-send") && wordsOf(s.card(mine).querySelector(".ed-card-facts")).find("sent") == std::string::npos, "no server: no sending");
  s.server = true;
  s.panel->draw();
  CHECK(wordsOf(s.card(mine).querySelector(".ed-card-facts")).find("not sent yet") != std::string::npos, "not sent yet");
  s.card(mine).querySelector(".ed-send").click();
  CHECK(s.sent.empty() && wordsOf(s.card(mine)).find("CC0 1.0") != std::string::npos, "the licence is asked about first");
  s.card(mine).querySelector(".ed-yes").click();
  s.settle();
  CHECK(s.sent.size() == 1 && s.sent[0] == mine && s.prefs.licenceOk && s.panel->message == "Sent", "agreed and sent: %s", s.panel->message.c_str());
  CHECK(wordsOf(s.card(mine).querySelector(".ed-card-facts")).find("waiting for review") != std::string::npos && s.card(mine).querySelector(".ed-send").disabled(), "its state; sent as it is");
  // (the other one: no question any more; the server refuses)
  s.answer = patch::PatchSent();
  s.answer.status = 429;
  s.card(foreign.id).querySelector(".ed-send").click();
  s.settle();
  CHECK(s.sent.size() == 2 && s.panel->message == "The patch could not be sent", "refused: %s", s.panel->message.c_str());
  s.answer.unsupported = true;
  s.card(foreign.id).querySelector(".ed-send").click();
  s.settle();
  CHECK(s.panel->message == "The server does not take patches", "a server without patches");

  // go on editing: the manager closes, the session is the patch
  s.card(mine).querySelector(".ed-open").click();
  CHECK(!s.panel->shown() && s.ed->editing(mine) && wordsOf(s.shell->count) == "Changes: 1", "opened to go on editing");
  s.panel->open();
  CHECK(wordsOf(s.card(mine).querySelector(".ed-card-facts")).find("being edited") != std::string::npos && s.card(mine).querySelector(".ed-delete").disabled() && s.card(mine).querySelector(".ed-open").disabled(), "said so on its card");
  s.card(foreign.id).querySelector(".ed-open").click();
  CHECK(s.panel->shown() && s.panel->message == "Finish or undo your current changes first", "not while there is work in progress");

  // delete: asked first
  s.card(foreign.id).querySelector(".ed-delete").click();
  CHECK(wordsOf(s.card(foreign.id)).find("Delete this patch from this device?") != std::string::npos && s.store.list.size() == 2, "asked");
  s.card(foreign.id).querySelector(".ed-actions .ed-btn").click();
  CHECK(s.store.list.size() == 2 && s.card(foreign.id).querySelector(".ed-switch"), "cancelled");
  s.card(foreign.id).querySelector(".ed-delete").click();
  s.card(foreign.id).querySelector(".ed-yes").click();
  CHECK(s.store.list.size() == 1 && !s.card(foreign.id) && signHeight(s.p) == 2.2, "deleted: gone from the device and from the world");

  // the settings of "Done"
  const std::vector<El> modes = s.panel->box.querySelectorAll(".ed-save-settings .ed-choice");
  CHECK(modes.size() == 5 && modes[1].dataset("mode") == "download" && modes[1].matches(".on"), "the five ways, the one in use marked");
  if (modes.size() == 5) modes[3].click();
  CHECK(s.prefs.mode == "ask" && s.panel->box.querySelectorAll(".ed-save-settings .ed-choice")[3].matches(".on"), "ask each time");
  s.panel->box.querySelector(".ed-use-mine").click();
  CHECK(!s.prefs.useMine && s.panel->box.querySelector(".ed-use-mine").getAttribute("aria-checked") == "false", "my patches while playing: off");
  input = s.panel->box.querySelector(".ed-save-settings input");
  input.value("Bea");
  dom::Event change;
  change.type = "change";
  dom::native::dispatch(input, change);
  CHECK(s.prefs.author == "Bea", "the name");
  s.server = false;
  s.panel->box.querySelectorAll(".ed-save-settings .ed-choice")[0].click();
  CHECK(wordsOf(s.panel->box).find("No server is set") != std::string::npos, "sending chosen without a server: said");
}

/** (S5, second part) several patches made one in the manager; the server's word that a patch is part of the map */
void merging() {
  forgetDevice();
  Screen s;
  s.ed->tap(above(140, 100), DOWN);
  s.ed->remove();
  const std::string first = s.ed->finish("Lamp away", false)->doc->id;
  s.ed->addNote(120, 100, "look here");
  const std::string second = s.ed->finish("A note", false)->doc->id;
  CHECK(s.store.list.size() == 2 && s.p.west().header.objects.empty() && s.ed->notes().size() == 1, "two patches of one's own: the lamp away, a note");
  s.panel->open();
  CHECK(s.panel->box.querySelector(".ed-merge"), "two patches of this map: they can be merged");
  s.panel->box.querySelector(".ed-merge").click();
  CHECK(s.panel->merging && s.panel->box.querySelectorAll(".ed-merge-take").size() == 2 && s.panel->box.querySelector(".ed-merge-do").disabled() && !s.card(first).querySelector(".ed-delete") && !s.panel->box.querySelector(".ed-merge"),
        "choosing: every card has the one switch, nothing to merge yet");
  s.card(first).querySelector(".ed-merge-take").click();
  CHECK(s.panel->box.querySelector(".ed-merge-do").disabled() && s.card(first).querySelector(".ed-merge-take").getAttribute("aria-checked") == "true", "one chosen is not enough");
  s.card(second).querySelector(".ed-merge-take").click();
  CHECK(!s.panel->box.querySelector(".ed-merge-do").disabled() && wordsOf(s.panel->box.querySelector(".ed-merge-do")) == "Merge the chosen (2)", "two chosen: %s", wordsOf(s.panel->box.querySelector(".ed-merge-do")).c_str());
  s.panel->box.querySelector(".ed-merge-do").click();
  CHECK(!s.panel->merging && s.store.list.size() == 1 && s.store.list[0].title == "Lamp away + A note" && s.store.list[0].ops == 2 && s.store.list[0].on && s.panel->message == "2 patches are one now: Lamp away + A note", "merged: one patch (%s)",
        s.panel->message.c_str());
  const std::string merged = s.store.list.empty() ? "" : s.store.list[0].id;
  const std::shared_ptr<patch::PatchDoc> doc = s.store.get(merged);
  CHECK(doc && merged != first && merged != second && doc->more.at("merged").array.size() == 2 && doc->ops.size() == 2 && doc->ops[0].op == "del" && doc->ops[1].id == "m2-a1", "it names the two it was made of; what they made has names of its own");
  CHECK(s.p.west().header.objects.empty() && s.ed->notes().size() == 1 && s.ed->notes()[0].patch == merged && s.p.set->patches.size() == 1 && s.p.set->byId(merged), "the world as before: the lamp away, the note there – by the one patch");
  CHECK(!s.panel->box.querySelector(".ed-merge") && s.card(merged) && s.card(merged).querySelector(".ed-switch"), "one patch is left: nothing to merge");
  // switched off, it is all gone – and back
  s.card(merged).querySelector(".ed-switch").click();
  CHECK(s.p.west().header.objects.size() == 1 && s.ed->notes().empty(), "off: the lamp stands, no note");
  s.card(merged).querySelector(".ed-switch").click();
  CHECK(s.p.west().header.objects.empty() && s.ed->notes().size() == 1, "on again");
  // what cannot be merged
  std::string why;
  CHECK(s.ed->mergePatches({merged}, "", &why).empty() && !why.empty() && s.ed->mergePatches({merged, "p-nosuchpatch0000"}, "", &why).empty() && s.store.list.size() == 1, "one patch, or one that is not kept: nothing is changed (%s)", why.c_str());

  // the server says the patch is part of the map now: said on its card when the manager opens
  s.panel->close();
  s.server = true;
  s.store.markSent(merged, "new");
  int asks = 0;
  s.asked = [&] {
    asks++;
    s.store.markSent(merged, "applied");
    return 1;
  };
  s.panel->open();
  CHECK(!s.card(merged).querySelector(".ed-card-applied") && wordsOf(s.card(merged).querySelector(".ed-card-facts")).find("waiting for review") != std::string::npos, "sent: waiting for review");
  s.settle();
  CHECK(asks == 1 && s.card(merged).querySelector(".ed-card-applied") && wordsOf(s.card(merged).querySelector(".ed-card-applied")) == "This patch is part of the map now. You may delete your copy." &&
            wordsOf(s.card(merged).querySelector(".ed-card-facts")).find("part of the map now") != std::string::npos,
        "the server was asked when the manager opened: the patch is part of the map");
  s.server = false;
  s.panel->close();
  s.panel->open();
  s.settle();
  CHECK(asks == 1, "no server set: nobody is asked");
}

void places() {
  patch::Op o;
  double x = 0, z = 0;
  CHECK(!opPlace(o, x, z), "an operation without a place");
  o.t.at = {1, 2, 3, 4, 5, 6};
  CHECK(opPlace(o, x, z) && x == 3 && z == 4, "a road: its middle anchor");
  patch::Op a;
  a.op = "area";
  a.p = {0, 0, 10, 0, 10, 10, 0, 10};
  CHECK(opPlace(a, x, z) && x == 5 && z == 5, "an area: its middle");
}

}  // namespace

int main() {
  editorSide();
  bar();
  doneWays();
  manager();
  merging();
  places();
  forgetDevice();
  if (failures) {
    std::printf("editor_patches_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_patches_test: ok\n");
  return 0;
}
