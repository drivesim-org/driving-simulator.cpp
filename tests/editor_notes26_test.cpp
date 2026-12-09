// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Notes of 2.6.0 (lane x – src/editor/tools/note_edit.cpp, src/ui/editor/notes.*, docs/EDITOR.md 4.8), on the small
 * map of editor_things.h:
 *
 *  - a note has a **kind** (plain, to do, question, fault, idea): chosen for the next note in the panel, changed
 *    on a note's card by a tap; the pin over the picture has the kind's colour (its class);
 *  - a note **about a thing**: while a thing is selected the panel offers it – the note stands at the thing, its
 *    card names the thing, "Go there" selects it;
 *  - a note **to myself only**: kept in the patch on the device, left out of what is sent to a server
 *    (patch::sendPatch's request) and of a file handed out (patch::withoutOwnNotes) – with the operation that took
 *    such a note away again;
 *  - "done" set on a note keeps its kind, its thing and "to myself only"; a patch of 2.5 without these members reads
 *    as plain notes;
 *  - the words in every language.
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor_things.h"
#include "i18n/index.h"
#include "patch/store.h"
#include "patch/store_upload.h"
#include "platform/dom.h"
#include "platform/native/native.h"
#include "ui/editor/notes.h"
#include "ui/editor/shell.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

/** the note of those words (a copy: the list it is found in is often made for the asking) */
std::optional<patch::Note> noteOf(const std::vector<patch::Note>& all, const std::string& words) {
  for (const patch::Note& n : all)
    if (n.text == words) return n;
  return std::nullopt;
}

void model() {
  std::printf("  a note's kind, its thing, \"to myself only\"\n");
  forgetDevice();
  auto store = std::make_shared<patch::PatchStore>();
  Place p;
  Editor ed(p.host(store.get()));
  CHECK(Editor::noteCats().size() == 5 && Editor::noteCats()[0].empty(), "five kinds, the plain one first");
  patch::Note a;
  a.x = 120;
  a.z = 90;
  a.text = "Kerb too high here";
  a.cat = "fix";
  CHECK(ed.addNote(a), "a fault noted");
  patch::Note b;
  b.x = 130;
  b.z = 90;
  b.text = "Ask the neighbour about the hedge";
  b.cat = "ask";
  b.own = true;
  CHECK(ed.addNote(b), "a question, to myself only");
  patch::Note bad;
  bad.x = 1;
  bad.z = 1;
  bad.text = "   ";
  CHECK(!ed.addNote(bad), "no words: no note");
  CHECK(ed.addNote(125, 95, "A plain one"), "a plain note as ever");
  std::vector<patch::Note> all = ed.notes();
  const std::optional<patch::Note> fault = noteOf(all, "Kerb too high here");
  const std::optional<patch::Note> ask = noteOf(all, "Ask the neighbour about the hedge");
  const std::optional<patch::Note> plain = noteOf(all, "A plain one");
  CHECK(all.size() == 3 && fault && fault->cat == "fix" && !fault->own && ask && ask->cat == "ask" && ask->own && plain && plain->cat.empty() && !plain->own && plain->of.isNull(), "read back as they were put");
  // an unknown kind is none
  patch::Note odd = a;
  odd.text = "Odd";
  odd.cat = "shouting";
  CHECK(ed.addNote(odd) && noteOf(ed.notes(), "Odd") && noteOf(ed.notes(), "Odd")->cat.empty(), "a kind the game does not know is the plain one");
  ed.undo();

  // done: the rest stays
  if (ask) {
    const std::string name = ask->patch + ":" + ask->id;
    CHECK(ed.setNote(name, ask->text, true), "the question dealt with");
    const std::optional<patch::Note> now = noteOf(ed.notes(), "Ask the neighbour about the hedge");
    CHECK(now && now->done && now->cat == "ask" && now->own && std::abs(now->x - 130) < 0.01, "done: its kind and \"to myself only\" stay");
    if (now) {
      patch::Note next = *now;
      next.cat = "idea";
      CHECK(ed.putNote(now->patch + ":" + now->id, next) && noteOf(ed.notes(), next.text)->cat == "idea" && noteOf(ed.notes(), next.text)->done, "another kind: the rest stays");
      CHECK(!ed.putNote(noteOf(ed.notes(), next.text)->patch + ":" + noteOf(ed.notes(), next.text)->id, *noteOf(ed.notes(), next.text)), "the same again is no step");
    }
  }

  // what leaves the device: without the note to myself
  const std::shared_ptr<patch::PatchDoc> doc = ed.session.doc(true, "2.6.0");
  size_t notes = 0, own = 0;
  for (const patch::Op& o : doc->ops)
    if (o.op == "content" && o.k == "note") {
      notes++;
      own += o.v.at("own").isBool() && o.v.at("own").boolean ? 1 : 0;
    }
  CHECK(notes == 3 && own == 1, "the patch on the device has all three (%zu, %zu to myself)", notes, own);
  const patch::PatchDoc out = patch::withoutOwnNotes(*doc);
  size_t left = 0;
  bool hedge = false;
  for (const patch::Op& o : out.ops) {
    left += o.op == "content" && o.k == "note" ? 1 : 0;
    hedge = hedge || o.v.at("text").asStr().find("hedge") != std::string::npos || (o.op == "del" && o.t.k == "note");
  }
  CHECK(left == 2 && !hedge && out.id == doc->id, "what is handed out: two notes, nothing of the one to myself (%zu)", left);
  CHECK(patch::patchText(patch::withoutOwnNotes(out)) == patch::patchText(out), "nothing to take out: as it is");
  // … and what sendPatch sends
  const std::optional<Finished> done = ed.finish("Notes of 2.6", false);
  CHECK(done && done->stored, "finished, kept on the device");
  if (done) {
    std::string sent;
    const patch::PatchFetch fetch = [&sent](plat::Request req) -> Task<plat::Response> {
      plat::Response res;
      res.status = 200;
      std::string body = R"({"capabilities":["patches"]})";
      if (req.method == "POST") {
        sent.assign(req.body.begin(), req.body.end());
        body = R"({"patch":{"id":"x","state":"new"}})";
      }
      res.body.assign(body.begin(), body.end());
      co_return res;
    };
    const patch::PatchSent s = plat::native::wait(patch::sendPatch(store, done->doc->id, "https://example.org", "", fetch));
    CHECK(s.ok, "sent (%d %s)", s.status, s.error.c_str());
    CHECK(sent.find("Kerb too high here") != std::string::npos && sent.find("A plain one") != std::string::npos && sent.find("hedge") == std::string::npos, "the request has the two notes, not the one to myself");
    const std::shared_ptr<patch::PatchDoc> kept = store->get(done->doc->id);
    bool here = false;
    if (kept)
      for (const patch::Op& o : kept->ops) here = here || o.v.at("text").asStr().find("hedge") != std::string::npos;
    CHECK(here, "the device still has it");
  }
  forgetDevice();
}

void screen() {
  std::printf("  the panel\n");
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  int drawn = 0;
  std::array<double, 2> looked{0, 0};
  NotesHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  h.redraw = [&drawn] { drawn++; };
  h.goTo = [&looked](double x, double z) { looked = {x, z}; };
  h.center = [] { return std::array<double, 2>{150, 120}; };
  NotesPanel panel(h);
  const auto draw = [&] {
    const El into = dom::el("div");
    panel.panel(into);
    return into;
  };
  El into = draw();
  CHECK(into.querySelectorAll(".ed-note-cat").size() == 5 && into.querySelector(".ed-note-own") && !into.querySelector(".ed-note-of"), "the kinds, \"to myself only\"; nothing selected: no \"about\"");
  CHECK(into.querySelectorAll(".ed-note-cat")[0].getAttribute("aria-pressed") == "true" && into.querySelectorAll(".ed-note-cat")[0].textContent().find("Note") != std::string::npos, "the plain kind is chosen at first");
  // a fault, to myself
  for (const El& b : into.querySelectorAll(".ed-note-cat"))
    if (b.dataset("cat") == "fix") b.click();
  CHECK(panel.newCat == "fix" && drawn == 1, "the kind chosen");
  into = draw();
  into.querySelector(".ed-note-own").click();
  into = draw();
  CHECK(into.querySelector(".ed-note-own").getAttribute("aria-pressed") == "true", "to myself only: on");
  into.querySelector(".ed-note-text").value("Pothole");
  into.querySelector(".ed-note-add").click();
  std::vector<patch::Note> all = ed.notes();
  CHECK(all.size() == 1 && all[0].cat == "fix" && all[0].own && std::abs(all[0].x - 150) < 0.01 && std::abs(all[0].z - 120) < 0.01 && all[0].of.isNull(), "a fault to myself, where the view looks");
  // its pin
  {
    const std::vector<ShellOutline> pins = panel.outlines();
    CHECK(pins.size() == 1 && pins[0].pin && pins[0].active && pins[0].cls == "note-fix note-own", "its pin has the kind's colour and the rim of one to myself (%s)", pins.empty() ? "-" : pins[0].cls.c_str());
  }
  // its card: the kind by a tap, to myself off
  into = draw();
  El card = into.querySelector(".ed-note");
  CHECK(card && card.dataset("cat") == "fix" && card.querySelector(".ed-note-kind") && card.querySelector(".ed-note-kind").textContent().find("Fault") != std::string::npos && !card.querySelector(".ed-note-about"),
        "the card says its kind");
  if (card) card.querySelector(".ed-note-kind").click();
  CHECK(ed.notes().size() == 1 && ed.notes()[0].cat == "idea" && ed.notes()[0].own, "a tap: the next kind (%s)", ed.notes().empty() ? "-" : ed.notes()[0].cat.c_str());
  into = draw();
  card = into.querySelector(".ed-note");
  CHECK(card && card.querySelector(".ed-note-private") && card.querySelector(".ed-note-private").getAttribute("aria-checked") == "true", "its switch \"to myself only\" is on");
  if (card) card.querySelector(".ed-note-private").click();
  CHECK(ed.notes().size() == 1 && !ed.notes()[0].own && ed.notes()[0].cat == "idea", "switched off: for everybody who gets the patch");
  CHECK(panel.outlines().size() == 1 && panel.outlines()[0].cls == "note-idea", "the pin follows");

  // about the lamp
  CHECK(ed.tap(above(140, 100.2), DOWN) && ed.selected->kind == "object", "the lamp selected");
  panel.newCat.clear();
  panel.newOwn = false;
  into = draw();
  El of = into.querySelector(".ed-note-of");
  CHECK(of && of.getAttribute("aria-pressed") == "true" && of.textContent().find("About what is selected") != std::string::npos, "a thing is selected: \"about what is selected\" is offered, on");
  into.querySelector(".ed-note-text").value("Lamp leans");
  into.querySelector(".ed-note-add").click();
  const std::optional<patch::Note> lamp = noteOf(ed.notes(), "Lamp leans");
  CHECK(lamp && lamp->of.isObject() && lamp->of.at("k").asStr() == "object" && std::abs(lamp->x - 140) < 0.01 && std::abs(lamp->z - 100) < 0.01, "the note is about the lamp and stands at it");
  ed.select(std::nullopt);
  into = draw();
  card = El();
  for (const El& c : into.querySelectorAll(".ed-note"))
    if (c.textContent().find("Lamp leans") != std::string::npos) card = c;
  CHECK(card && card.querySelector(".ed-note-about") && card.querySelector(".ed-note-about").textContent().find("About: ") == 0 && card.querySelector(".ed-note-about").textContent().size() > 7,
        "its card names the thing: %s", card && card.querySelector(".ed-note-about") ? card.querySelector(".ed-note-about").textContent().c_str() : "-");
  if (card) card.querySelector(".ed-note-goto").click();
  CHECK(std::abs(looked[0] - 140) < 0.01 && ed.selected && ed.selected->kind == "object" && std::abs(ed.selected->x - 140) < 0.01, "\"Go there\": the view goes to it and the lamp is selected");
  // switched off: a note at the place looked at, about nothing
  into = draw();
  into.querySelector(".ed-note-of").click();
  into = draw();
  into.querySelector(".ed-note-text").value("Just here");
  into.querySelector(".ed-note-add").click();
  const std::optional<patch::Note> here = noteOf(ed.notes(), "Just here");
  CHECK(here && here->of.isNull() && std::abs(here->x - 150) < 0.01, "\"about\" off: a note of the place");
  forgetDevice();
}

void words() {
  const std::string dir = "web/lang/editor/";
  if (!std::filesystem::exists(dir + "en.json")) {
    std::printf("  (web/lang/editor is not here: the languages are not looked at)\n");
    return;
  }
  for (const LangInfo& l : LANGS) {
    std::ifstream in(dir + l.code + ".json");
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(putTexts(l.code, json), "the texts of %s", l.code.c_str());
    for (const std::string& cat : Editor::noteCats()) {
      const std::string key = "ed.x26.note.cat." + (cat.empty() ? std::string("none") : cat);
      CHECK(text(key, l.code) != key, "%s: %s", l.code.c_str(), key.c_str());
    }
    for (const char* key : {"ed.x26.note.own", "ed.x26.note.ofSel", "ed.x26.note.of"})
      CHECK(text(key, l.code) != key && (l.code == "en" || text(key, l.code) != text(key, "en")), "%s: %s is not translated", l.code.c_str(), key);
  }
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  model();
  screen();
  words();
  if (failures) {
    std::printf("editor_notes26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_notes26_test: ok\n");
  return 0;
}
