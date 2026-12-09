// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Finding things in the editor (2.6.0, lane s – docs/EDITOR.md 5.1, 5.2): three of the user's fifteen requests were
 * for things the editor had and they did not find (collision, a door in an existing house, several things moved
 * together).  On the small map of editor_things.h:
 *
 *  - the search's matching (ui/editor/commands.h): every word typed, in any case, in the player's language or by
 *    the English key words; Cyrillic and Greek capitals; nothing typed finds everything;
 *  - the panel "More" begins with the search: "collision", "door", "several" typed find their commands with a
 *    line that says where the control is; a tap does it (the Collision layer comes on) and says so in the hint
 *    line; an entry of "More" is found by its name; nonsense finds nothing and says so; the field emptied: the
 *    entries as ever;
 *  - first-use cards (ui/editor/cards.h): the editor's own card when it first opens, a thing's card when a thing
 *    is first selected ("Collision … Edit collision"), each once – "Got it" keeps it away on this device, also in
 *    the next editor; none while a panel is open; "Show the tips again" of the search brings them back;
 *  - the texts in every language, and the hints name the controls by the words the controls have.
 */
#include <cmath>
#include <iterator>
#include <fstream>
#include <filesystem>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/collision.h"
#include "editor_things.h"
#include "engine/engine.h"
#include "i18n/index.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/plat.h"
#include "ui/editor/cards.h"
#include "ui/editor/commands.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

/** every language's texts read from web/lang/editor (the program has only English until one is fetched); false: the files are not here */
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

void matching() {
  const auto en = [](const std::string& key) { return text(key, "en"); };
  const ShellCommand coll{"ed.s26.cmd.collision", "ed.s26.cmd.collisionHint", "collision collide hitbox box collider", "collision", nullptr};
  CHECK(commandMatches(coll, "", en) && commandMatches(coll, "   ", en), "nothing typed: everything");
  CHECK(commandMatches(coll, "collision", en) && commandMatches(coll, "COLLIS", en) && commandMatches(coll, "hitbox", en), "by its name, in any case, by a key word");
  CHECK(commandMatches(coll, "edit collision", en) && commandMatches(coll, "thing  coll", en), "every word typed, wherever it is");
  CHECK(!commandMatches(coll, "door", en) && !commandMatches(coll, "collision door", en), "not what it does not have");
  CHECK(searchFold("  Tür  UND Tor ") == "tür und tor" && searchFold("ДВЕРЬ Ёж") == "дверь ёж" && searchFold("ΠΌΡΤΑ Πόρτα").find("πόρτα") != std::string::npos, "folded: %s | %s",
        searchFold("  Tür  UND Tor ").c_str(), searchFold("ДВЕРЬ Ёж").c_str());
  if (!allLanguages()) return;
  const auto de = [](const std::string& key) { return text(key, "de"); };
  const ShellCommand door{"ed.s26.cmd.door", "ed.s26.cmd.doorHint", "door entrance", "edit", nullptr};
  CHECK(commandMatches(door, "tür", de) && commandMatches(door, "TÜR haus", de) && commandMatches(door, "door", de), "in German, and by the English key word");
  const auto ru = [](const std::string& key) { return text(key, "ru"); };
  CHECK(commandMatches(door, "ДВЕРЬ", ru), "Cyrillic capitals");
}

void cards() {
  plat::localStorage().removeItem(CARDS_KEY);
  {
    Cards c;
    CHECK(c.due("") == "bar" && c.due("object") == "thing" && c.due("tree") == "thing" && c.due("building") == "building" && c.due("edge") == "road" && c.due("collider").empty(),
          "which card is due");
    c.seen("thing");
    CHECK(c.due("sign").empty() && c.due("") == "bar", "seen: not again");
  }
  {
    Cards next;
    CHECK(next.due("parked").empty() && next.due("building") == "building", "kept on the device");
    next.forget();
    CHECK(next.due("parked") == "thing", "forgotten: all of them again");
    Cards::off = true;
    CHECK(next.due("parked").empty(), "switched off");
    Cards::off = false;
  }
  plat::localStorage().removeItem(CARDS_KEY);
}

void screen() {
  forgetDevice();
  plat::localStorage().removeItem(CARDS_KEY);
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const El ui = dom::el("div");
  const El canvas = dom::el("canvas");
  dom::body().append(canvas, ui);
  dom::native::setRect(canvas, {0, 0, 800, 400});
  dom::native::setRect(ui, {0, 0, 800, 400});
  const auto camera = perspectiveCamera(60, 2, 0.1, 3000);
  camera->position.set(100, 80, 140);
  camera->lookAt(100, 50, 100);
  camera->updateMatrixWorld();
  int parking = 0;
  std::unique_ptr<Shell> shellPtr;
  ShellHost host;
  host.ui = ui;
  host.canvas = canvas;
  host.camera = camera;
  host.editor = &ed;
  host.lang = [] { return std::string("en"); };
  host.heightAt = [&p](double x, double z) { return p.tiles->heightAt(x, z); };
  host.leave = [](const std::string&) {};
  host.more.push_back(ShellMore{"parking", "ed.park.title", [&parking] { parking++; }});
  host.more.push_back(ShellMore{"brush", "ed.ground.title", [] {}});
  host.commands.push_back(ShellCommand{"ed.s26.cmd.collision", "ed.s26.cmd.collisionHint", "collision collide hitbox box collider", "collision", [&ed] { ed.showLayer("collision", true); }});
  host.commands.push_back(ShellCommand{"ed.s26.cmd.door", "ed.s26.cmd.doorHint", "door entrance window", "edit", nullptr});
  host.commands.push_back(ShellCommand{"ed.s26.cmd.several", "ed.s26.cmd.severalHint", "select several multiple move together", "move", [&shellPtr] { shellPtr->selectBtn.click(); }});
  host.commands.push_back(ShellCommand{"ed.s26.cmd.tips", "", "help tips", "check", [&shellPtr] {
                                         shellPtr->tips.forget();
                                         shellPtr->refresh();
                                       }});
  shellPtr = std::make_unique<Shell>(host);
  Shell& shell = *shellPtr;
  shell.open(100, 50, 100);

  // --- the editor's own card, once ---
  El card = shell.cards.querySelector(".ed-card");
  CHECK(!shell.cards.hidden() && card && card.dataset("card") == "bar" && card.textContent().find("Select several") != std::string::npos && card.textContent().find("search") != std::string::npos,
        "the first time the editor opens: its card (%s)", card ? card.textContent().c_str() : "-");
  CHECK(card && card.querySelector(".ed-card-ok"), "\"Got it\"");
  // (a panel open: the card waits)
  shell.moreBtn.click();
  CHECK(shell.cards.hidden(), "no card over a panel");
  shell.moreBtn.click();
  card = shell.cards.querySelector(".ed-card");
  CHECK(card && card.dataset("card") == "bar", "shut: it is back");
  if (card) card.querySelector(".ed-card-ok").click();
  CHECK(shell.cards.hidden() && !shell.cards.querySelector(".ed-card"), "\"Got it\": gone");

  // --- a thing selected for the first time: where its collision is ---
  ed.tap(above(140, 100.2), DOWN);
  shell.refresh();
  card = shell.cards.querySelector(".ed-card");
  CHECK(card && card.dataset("card") == "thing" && card.textContent().find("Collision") != std::string::npos && card.textContent().find("Edit collision") != std::string::npos,
        "a thing's card says where its collision is changed (%s)", card ? card.textContent().c_str() : "-");
  if (card) card.querySelector(".ed-card-ok").click();
  ed.select(std::nullopt);
  ed.tap(above(140, 100.2), DOWN);
  shell.refresh();
  CHECK(shell.cards.hidden(), "the next thing: no card");
  ed.select(std::nullopt);
  // (2.6 fix – the look check: a collision shape's sheet said a raw "box" beside its kind)
  {
    patch::CollShape shape;
    shape.x = 160;
    shape.z = 120;
    shape.l = 4;
    shape.w = 0.4;
    CHECK(addShape(ed, shape) && ed.selected && ed.selected->kind == "collider", "an invisible barrier, selected");
    shell.refresh();
    const El head = shell.inspector.querySelector(".ed-head");
    const std::string words = head ? head.textContent() : std::string();
    CHECK(words.find("Collision shape") != std::string::npos && words.find("Box") != std::string::npos && words.find("box") == std::string::npos, "its sheet's heading: its kind and its shape's name (%s)", words.c_str());
    ed.undo();
    ed.select(std::nullopt);
    shell.refresh();
  }
  shell.refresh();

  // --- the search of "More" ---
  shell.moreBtn.click();
  const auto field = [&] { return shell.panel.querySelector(".ed-cmd-search"); };
  CHECK(field() && shell.panel.querySelectorAll(".ed-more-entry").size() == 2 && shell.panel.querySelectorAll(".ed-cmd").empty(), "\"More\": the search, and its entries as ever");
  const auto type = [&](const std::string& words) {
    const El f = field();
    if (!f) return;
    f.value(words);
    dom::Event e;
    e.type = "input";
    dom::native::dispatch(f, e);
  };
  const auto found = [&] {
    std::vector<std::string> keys;
    for (const El& b : shell.panel.querySelectorAll(".ed-cmd")) keys.push_back(b.dataset("cmd"));
    return keys;
  };
  type("collision");
  CHECK(found().size() == 1 && found()[0] == "ed.s26.cmd.collision", "\"collision\": its command (%zu)", found().size());
  CHECK(shell.panel.querySelector(".ed-cmd-hint") && shell.panel.querySelector(".ed-cmd-hint").textContent().find("Edit collision") != std::string::npos, "with where the control is");
  CHECK(field() && field().value() == "collision" && shell.panel.querySelectorAll(".ed-more-entry").empty(), "the field keeps what was typed; the entries make room");
  type("DOOR");
  CHECK(found().size() == 1 && found()[0] == "ed.s26.cmd.door" && shell.panel.querySelector(".ed-cmd-hint").textContent().find("Put a door") != std::string::npos, "\"door\": tap the house, Put a door, the wall");
  type("several");
  CHECK(found().size() == 1 && found()[0] == "ed.s26.cmd.several", "\"several\"");
  type("park");
  CHECK(found().size() == 1 && found()[0] == "ed.park.title", "an entry of More by its name");
  type("xyzzy");
  CHECK(found().empty() && shell.panel.querySelector(".ed-cmd-none"), "nonsense: nothing, and it says so");
  type("");
  CHECK(found().empty() && shell.panel.querySelectorAll(".ed-more-entry").size() == 2, "emptied: the entries as ever");
  // a tap does it and says where it is
  type("hitbox");
  CHECK(!ed.layerShown("collision") && found().size() == 1, "by a key word");
  if (!shell.panel.querySelectorAll(".ed-cmd").empty()) shell.panel.querySelectorAll(".ed-cmd")[0].click();
  CHECK(ed.layerShown("collision"), "tapped: the Collision layer is on");
  CHECK(shell.openedPanel().empty() && !shell.hint.hidden() && shell.hint.textContent().find("Edit collision") != std::string::npos, "the panel is shut, the hint line says where the control is: %s",
        shell.hint.textContent().c_str());
  shell.moreBtn.click();
  CHECK(field() && field().value().empty(), "the search begins empty again");
  type("park");
  if (!shell.panel.querySelectorAll(".ed-cmd").empty()) shell.panel.querySelectorAll(".ed-cmd")[0].click();
  CHECK(parking == 1, "an entry found by the search does what it does");
  shell.moreBtn.click();
  type("several");
  if (!shell.panel.querySelectorAll(".ed-cmd").empty()) shell.panel.querySelectorAll(".ed-cmd")[0].click();
  CHECK(shell.openedPanel() == "select", "\"Select several\": its panel is open (%s)", shell.openedPanel().c_str());
  shell.openPanel("");

  // --- the cards are kept away on this device – and brought back ---
  shell.close();
  {
    Shell again(host);
    again.open(100, 50, 100);
    CHECK(again.cards.hidden(), "the next editor: no card");
    again.close();
  }
  shell.open(100, 50, 100);
  shell.moreBtn.click();
  type("tips");
  CHECK(found().size() == 1 && found()[0] == "ed.s26.cmd.tips", "\"Show the tips again\"");
  if (!shell.panel.querySelectorAll(".ed-cmd").empty()) shell.panel.querySelectorAll(".ed-cmd")[0].click();
  card = shell.cards.querySelector(".ed-card");
  CHECK(card && card.dataset("card") == "bar", "the cards are back");
  shell.close();
  plat::localStorage().removeItem(CARDS_KEY);
}

void words() {
  if (!allLanguages()) return;
  const std::vector<std::string> keys = {"ed.s26.cmd.search", "ed.s26.cmd.none",       "ed.s26.cmd.collision", "ed.s26.cmd.collisionHint", "ed.s26.cmd.door",     "ed.s26.cmd.doorHint",
                                         "ed.s26.cmd.several", "ed.s26.cmd.severalHint", "ed.s26.cmd.tips",      "ed.s26.card.ok",           "ed.s26.card.bar",     "ed.s26.card.thing",
                                         "ed.s26.card.building", "ed.s26.card.road"};
  for (const LangInfo& l : LANGS) {
    for (const std::string& key : keys) {
      const std::string v = text(key, l.code);
      CHECK(!v.empty() && v != key && (l.code == "en" || v != text(key, "en")), "%s in %s", key.c_str(), l.code.c_str());
    }
    // the hints name the controls by the words the controls have in that language
    CHECK(text("ed.s26.cmd.collisionHint", l.code).find(text("ed.s26.coll.edit", l.code)) != std::string::npos && text("ed.s26.cmd.collisionHint", l.code).find(text("ed.coll.title", l.code)) != std::string::npos,
          "%s: the collision hint names \"%s\"", l.code.c_str(), text("ed.s26.coll.edit", l.code).c_str());
    CHECK(text("ed.s26.cmd.doorHint", l.code).find(text("ed.bldg.door", l.code)) != std::string::npos, "%s: the door hint names \"%s\"", l.code.c_str(), text("ed.bldg.door", l.code).c_str());
    CHECK(text("ed.s26.cmd.severalHint", l.code).find(text("ed.move", l.code)) != std::string::npos, "%s: the hint names \"%s\"", l.code.c_str(), text("ed.move", l.code).c_str());
    CHECK(text("ed.s26.card.bar", l.code).find(text("ed.select", l.code)) != std::string::npos && text("ed.s26.card.bar", l.code).find(text("ed.more", l.code)) != std::string::npos,
          "%s: the editor's card names its buttons", l.code.c_str());
    CHECK(text("ed.s26.card.road", l.code).find(text("ed.sec.title", l.code)) != std::string::npos, "%s: the road's card names \"%s\"", l.code.c_str(), text("ed.sec.title", l.code).c_str());
  }
}

}  // namespace

int main() {
  matching();
  cards();
  screen();
  words();
  if (failures) {
    std::printf("editor_shell26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_shell26_test: ok\n");
  return 0;
}
