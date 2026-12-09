// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The shell's leftovers of F3 (2.6.0, lane x – docs/EDITOR.md 5.1, 5.4) on the small map of editor_things.h:
 *
 *  - **one change taken back by itself** (Editor::revertStep, editor/revert.cpp): three changes of three things – the
 *    middle one is taken back, the world is as without it, the other two stay; "Redo" brings it back; a change that
 *    builds on another (a thing put up, then moved; a tree changed twice) goes with the one it builds on;
 *  - the list "Changes": a "Take back" button per change; one that later changes build on asks once more and says how
 *    many go with it;
 *  - **"The world runs"** of the panel More: a switch that shows what it is and tells the host;
 *  - **"May map data be derived from it?"** is read: a patch traced from a source that says no is not sent – "Done"
 *    says so before it is pressed, and patch::sendPatch asks no server;
 *  - the texts of all this in every language.
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor_things.h"
#include "engine/engine.h"
#include "i18n/index.h"
#include "patch/store.h"
#include "patch/store_upload.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "ui/editor/cards.h"
#include "ui/editor/shell.h"
#include "ui/editor/signs.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

size_t lamps(Place& p) {
  size_t n = 0;
  for (const TileObject& o : p.west().header.objects) n += o.k == "lamp" ? 1 : 0;
  return n;
}

double treeHeight(Editor& ed) {
  ed.tap(above(180, 100), DOWN);
  return ed.selected && ed.selected->kind == "tree" ? ed.selected->record.at("h").asNum() : -1;
}

void core() {
  std::printf("  one change taken back by itself\n");
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  CHECK(ed.tap(above(100.2, 100.1), DOWN) && ed.selected->kind == "sign" && ed.set("h", Json(3)), "the sign's height");
  CHECK(ed.add("object", 70, 70) && lamps(p) == 2, "a lamp put up");
  CHECK(ed.tap(above(180, 100), DOWN) && ed.selected->kind == "tree" && ed.set("h", Json(14)), "the tree taller");
  CHECK(ed.session.cursor == 3, "three changes");
  CHECK(ed.stepFollowers(0).empty() && ed.stepFollowers(1).empty() && ed.stepFollowers(2).empty(), "of three things: none builds on another");
  CHECK(!ed.revertStep(3) && !ed.revertStep(99), "no such change");

  CHECK(ed.revertStep(1), "the middle one taken back");
  CHECK(lamps(p) == 1, "the lamp is gone (%zu lamps)", lamps(p));
  CHECK(p.west().header.signs[0].h == 3 && treeHeight(ed) == 14, "the other two changes stay");
  CHECK(ed.session.cursor == 2 && ed.session.steps.size() == 3 && ed.session.canRedo(), "two in force, one to be done again");
  {
    // (what is kept on the device says the same)
    Session kept(ed.session.region, ed.session.generated, ed.session.patched);
    CHECK(kept.restore() && kept.cursor == 2 && kept.steps.size() == 3, "kept on the device");
  }
  CHECK(ed.redo() && lamps(p) == 2 && ed.session.cursor == 3 && !ed.session.canRedo(), "\"Redo\" brings it back");

  // a change that builds on another: the lamp put up (now the last change) is moved
  CHECK(ed.tap(above(70, 70), DOWN) && ed.selected->kind == "object", "the new lamp");
  CHECK(ed.moveTo(76, 70) && ed.session.cursor == 4, "moved");
  CHECK(ed.stepFollowers(2) == std::vector<size_t>{3}, "the move builds on the putting up");
  CHECK(ed.stepFollowers(0).empty() && ed.stepFollowers(1).empty(), "nothing builds on the sign's or the tree's change");
  // the tree changed once more: builds on its first change
  CHECK(ed.tap(above(180, 100), DOWN) && ed.set("h", Json(6)) && ed.session.cursor == 5, "the tree lower again");
  CHECK(ed.stepFollowers(1) == std::vector<size_t>{4}, "the tree's second change builds on its first");
  CHECK(ed.revertStep(2) && lamps(p) == 1 && ed.session.cursor == 3, "the lamp taken back: its move goes with it");
  CHECK(treeHeight(ed) == 6 && p.west().header.signs[0].h == 3, "the rest stays");
  CHECK(ed.redo() && ed.redo() && lamps(p) == 2 && ed.session.cursor == 5, "done again, both");
  {
    bool at76 = false;
    for (const TileObject& o : p.west().header.objects) at76 = at76 || (o.k == "lamp" && std::abs(o.x - 76) < 0.01);
    CHECK(at76, "the lamp stands where it was moved to");
  }
  CHECK(ed.revertStep(1) && ed.session.cursor == 3 && treeHeight(ed) != 14 && treeHeight(ed) != 6, "the tree's first change taken back: both of its changes are gone (%g m)", treeHeight(ed));
  CHECK(lamps(p) == 2 && p.west().header.signs[0].h == 3, "the lamp and the sign stay");
  forgetDevice();
}

/** every language's texts read from web/lang/editor; false: the files are not here */
bool allLanguages() {
  const std::string dir = "web/lang/editor/";
  if (!std::filesystem::exists(dir + "en.json")) return false;
  for (const LangInfo& l : LANGS) {
    std::ifstream in(dir + l.code + ".json");
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(putTexts(l.code, json), "the texts of %s", l.code.c_str());
  }
  return true;
}

void screen() {
  std::printf("  the list \"Changes\", \"The world runs\", \"Done\" with a source that may not be derived from\n");
  forgetDevice();
  // (no first-use card over the panels)
  Cards::off = true;
  auto store = std::make_shared<patch::PatchStore>();
  Place p;
  Editor ed(p.host(store.get()));
  const El ui = dom::el("div");
  const El canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const auto camera = perspectiveCamera(60, 2, 0.1, 3000);
  camera->position.set(100, 80, 140);
  camera->lookAt(100, 50, 100);
  camera->updateMatrixWorld();
  bool runs = false;
  std::vector<std::string> sent;
  std::string left;
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [&p](double x, double z) { return p.tiles->heightAt(x, z); };
  host.leave = [&left](const std::string& saved) { left = saved.empty() ? "-" : saved; };
  host.worldRuns = [&runs] { return runs; };
  host.setWorldRuns = [&runs](bool on) { runs = on; };
  host.saveMode = [] { return std::string("server"); };
  host.canSend = [] { return true; };
  host.licenceOk = [] { return true; };
  host.send = [&sent](const std::string& id) { sent.push_back(id); };
  Shell shell(host);
  shell.open(100, 50, 100);

  // --- three changes; the list ---
  ed.tap(above(100.2, 100.1), DOWN);
  ed.set("h", Json(3));
  ed.add("object", 70, 70);
  ed.tap(above(70, 70), DOWN);
  ed.moveTo(76, 70);
  ed.select(std::nullopt);
  shell.changesBtn.click();
  const auto rows = [&] { return shell.panel.querySelectorAll(".ed-steps li.ed-step"); };
  const auto backOf = [&](size_t i) { return rows().size() > i ? rows()[i].querySelector(".ed-step-revert") : El(); };
  CHECK(rows().size() == 3 && backOf(0) && backOf(1) && backOf(2), "three changes, each with its \"Take back\" (%zu)", rows().size());
  CHECK(backOf(0) && backOf(0).textContent() == "Take back" && rows()[0].dataset("step") == "0", "the button's words: %s", backOf(0) ? backOf(0).textContent().c_str() : "-");
  // the lamp's putting up: its move builds on it – asked once more
  if (backOf(1)) backOf(1).click();
  CHECK(lamps(p) == 2 && ed.session.cursor == 3, "one press: nothing taken back yet");
  CHECK(!shell.hint.hidden() && shell.hint.textContent().find("1") != std::string::npos, "the hint line says how many go with it: %s", shell.hint.textContent().c_str());
  CHECK(backOf(1) && backOf(1).hasClass("on") && backOf(1).textContent().find("1") != std::string::npos, "the button says so too: %s", backOf(1) ? backOf(1).textContent().c_str() : "-");
  if (backOf(1)) backOf(1).click();
  CHECK(lamps(p) == 1 && ed.session.cursor == 1 && rows().size() == 1, "pressed again: the lamp and its move are taken back (%zu lamps, %zu changes)", lamps(p), ed.session.cursor);
  CHECK(!shell.hint.hidden() && shell.hint.textContent().find("Redo") != std::string::npos, "the hint line names Redo: %s", shell.hint.textContent().c_str());
  CHECK(!shell.redoBtn.disabled(), "Redo is offered");
  shell.redoBtn.click();
  shell.redoBtn.click();
  CHECK(lamps(p) == 2 && ed.session.cursor == 3, "Redo twice: all back");
  // the sign's change: nothing builds on it – one press
  if (backOf(0)) backOf(0).click();
  CHECK(ed.session.cursor == 2 && p.west().header.signs[0].h != 3 && lamps(p) == 2, "the sign's change taken back at once");
  shell.changesBtn.click();

  // --- "The world runs" ---
  shell.moreBtn.click();
  El sw = shell.panel.querySelector(".ed-world-runs");
  CHECK(sw && sw.getAttribute("aria-pressed") == "false" && sw.textContent().find("world runs") != std::string::npos, "More has the switch, off: %s", sw ? sw.textContent().c_str() : "-");
  if (sw) sw.click();
  sw = shell.panel.querySelector(".ed-world-runs");
  CHECK(runs && sw && sw.getAttribute("aria-pressed") == "true" && sw.hasClass("on"), "pressed: the host is told, the switch shows it");
  CHECK(!shell.hint.hidden() && !shell.hint.textContent().empty(), "and the hint line says what runs: %s", shell.hint.textContent().c_str());
  if (sw) sw.click();
  CHECK(!runs, "pressed again: it stands still");
  shell.moreBtn.click();

  // --- the signs along the selected road, as a selection (ui/editor/signs.h) ---
  ed.select(std::nullopt);
  CHECK(signsAlongRoads(ed).empty(), "no road selected: none");
  CHECK(ed.tap(above(200, 300.5), DOWN) && ed.selected->kind == "edge", "the street selected");
  {
    const std::vector<Thing> posts = signsAlongRoads(ed);
    CHECK(posts.size() == 1 && posts[0].kind == "sign" && std::abs(posts[0].x - 150) < 0.5 && std::abs(posts[0].z - 296) < 0.5, "the give-way sign beside it – not the sign a block away (%zu)", posts.size());
    shell.refresh();
    const El pick = shell.inspector.querySelector(".ed-road-signs-select");
    CHECK(pick && pick.textContent().find("1") != std::string::npos, "the street's sheet offers \"Select the signs along it: 1\"");
    if (pick) pick.click();
    CHECK(ed.selected && ed.selected->kind == "sign" && ed.selectedCount() == 1 && std::abs(ed.selected->x - 150) < 0.5, "tapped: the post is what is selected");
  }
  ed.select(std::nullopt);

  // --- "Done": traced from a picture whose owner does not allow deriving ---
  ed.tracing = [] { return std::vector<TraceSource>{TraceSource{"own", "Town survey 2024", "all rights reserved", 0}}; };
  ed.tap(above(180, 100), DOWN);
  ed.set("h", Json(12));
  ed.select(std::nullopt);
  {
    const std::vector<std::string> from = patch::notDerivable(*ed.session.doc(true, "2.6.0"));
    CHECK(from.size() == 1 && from[0] == "Town survey 2024", "the patch names the source that does not allow it");
  }
  shell.doneBtn.click();
  El no = shell.dialog.querySelector(".ed-no-send");
  CHECK(!shell.dialog.hidden() && no && no.textContent().find("Town survey 2024") != std::string::npos, "\"Done\" says that it is not sent, and why: %s", no ? no.textContent().c_str() : "-");
  const std::string sessionId = ed.session.id;
  if (shell.dialog.querySelector(".ed-btn.ed-done")) shell.dialog.querySelector(".ed-btn.ed-done").click();
  CHECK(sent.empty() && !left.empty(), "done: kept, not sent");
  CHECK(store->byId(sessionId) != nullptr, "the patch is on the device");
  // … and by the patch manager's "Send": no server is asked
  int asked = 0;
  const patch::PatchFetch fetch = [&asked](plat::Request) -> Task<plat::Response> {
    asked++;
    plat::Response res;
    res.status = 200;
    const std::string body = R"({"capabilities":["patches"]})";
    res.body.assign(body.begin(), body.end());
    co_return res;
  };
  const patch::PatchSent s = plat::native::wait(patch::sendPatch(store, sessionId, "https://example.org", "", fetch));
  CHECK(!s.ok && s.error == "not_derivable" && s.detail == "Town survey 2024" && asked == 0, "sendPatch: refused before any request (%s, %d requests)", s.error.c_str(), asked);
  // a source that allows it, or says nothing: sent as ever
  {
    patch::PatchDoc d = *store->get(sessionId);
    d.sources.array[0].set("derive", Json(true));
    CHECK(patch::notDerivable(d).empty(), "\"yes\": may be sent");
    d.sources.array[0] = Json::makeObject();
    d.sources.array[0].set("id", Json("own"));
    CHECK(patch::notDerivable(d).empty(), "not said: may be sent");
    d.sources.array[0].set("derive", Json(false));
    for (patch::Op& o : d.ops) o.src.clear();
    CHECK(patch::notDerivable(d).empty(), "\"no\", but no change is traced from it: may be sent");
  }
  shell.close();
  Cards::off = false;
  forgetDevice();
}

void words() {
  if (!allLanguages()) {
    std::printf("  (web/lang/editor is not here: the languages are not looked at)\n");
    return;
  }
  for (const LangInfo& l : LANGS) {
    for (const char* key : {"ed.x26.revert", "ed.x26.revert.withMore", "ed.x26.revert.ask", "ed.x26.revert.done", "ed.x26.world.runs", "ed.x26.world.on", "ed.x26.world.off", "ed.x26.world.hint",
                            "ed.x26.derive.noSend"}) {
      const std::string v = text(key, l.code);
      CHECK(v != key && !v.empty(), "%s: %s", l.code.c_str(), key);
      if (l.code != "en") CHECK(v != text(key, "en"), "%s: %s is left in English", l.code.c_str(), key);
    }
    CHECK(text("ed.x26.revert.ask", l.code, {{"n", "3"}}).find("3") != std::string::npos, "%s: the count is said", l.code.c_str());
    // (the hint names "Redo" by the word its button has)
    CHECK(text("ed.x26.revert.done", l.code).find(text("ed.redo", l.code)) != std::string::npos, "%s: the hint names Redo as its button does (%s / %s)", l.code.c_str(),
          text("ed.x26.revert.done", l.code).c_str(), text("ed.redo", l.code).c_str());
  }
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  core();
  screen();
  words();
  if (failures) {
    std::printf("editor_changes26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_changes26_test: ok\n");
  return 0;
}
