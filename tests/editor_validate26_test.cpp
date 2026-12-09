// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The checks of 2.6.0's things (lane x – editor/validate.h, docs/EDITOR.md 4.8 "validation"), on the small map of
 * editor_things.h, each with its one-tap fix looked at in the tile's own list (what is drawn and collided with):
 *
 *  - **anchorGone**: a thing fixed to a wall of a building that is not there – "Let it stand free" takes the anchor
 *    out of its record (it stays where it is), undone as one step;
 *  - **stacked**: a lamp put exactly onto another – "Delete it" takes the copy away, the first stays;
 *  - **thingsOverlap**: a model whose middle stands inside another model's box – "Move it out beside the other"
 *    puts it clear of it; none for a thing lifted off the ground (a thing on a table);
 *  - **modelMissing** / **pictureMissing**: a thing whose model, or a picture on it, is not on this device – the
 *    picture is taken off; the finding goes when the asset arrives;
 *  - **orphanOp**: a change of the work in progress whose thing another patch took away – "Take the change out"
 *    drops the operation from the session; with "fix all" the sure ones go in one go;
 *  - the findings' words and the fixes' names in every language.
 */
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "core/sha256.h"
#include "editor/editor.h"
#include "editor/validate.h"
#include "editor_things.h"
#include "i18n/index.h"
#include "patch/assets.h"
#include "patch/store.h"
#include "platform/dom.h"
#include "ui/editor/findings.h"
#include "ui/editor/texts.h"
#include "world/assets.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;

namespace {

std::vector<const Finding*> ofKind(const Validator& v, const std::string& kind) {
  std::vector<const Finding*> out;
  for (const Finding& f : v.all())
    if (f.kind == kind) out.push_back(&f);
  return out;
}

const TileObject* objectAt(Place& p, double x, double z) {
  for (const TileObject& o : p.west().header.objects)
    if (std::hypot(o.x - x, o.z - z) < 0.05) return &o;
  return nullptr;
}

size_t objectsNear(Place& p, double x, double z, double r) {
  size_t n = 0;
  for (const TileObject& o : p.west().header.objects) n += std::hypot(o.x - x, o.z - z) < r ? 1 : 0;
  return n;
}

/** a model of 2 m × 2 m × 2 m known to the game, its bytes here (they are never read by these checks) */
std::string model(const std::string& words) {
  auto bytes = std::make_shared<Bytes>(words.begin(), words.end());
  patch::AssetMeta m;
  m.kind = "model";
  m.name = words;
  m.mime = "model/gltf-binary";
  m.bytes = bytes->size();
  m.sha256 = sha256Hex(bytes->data(), bytes->size());
  m.id = "a-" + m.sha256.substr(0, 24);
  m.box = {-1, 0, -1, 1, 2, 1};
  CHECK(patch::Assets::get().put(m, bytes), "a model for the test");
  return m.id;
}

void things() {
  std::printf("  things fixed to what is gone, on top of each other, in each other\n");
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  Validator v(ed);
  v.update();
  const size_t clean = v.all().size();
  CHECK(ofKind(v, "anchorGone").empty() && ofKind(v, "stacked").empty() && ofKind(v, "thingsOverlap").empty() && ofKind(v, "modelMissing").empty() && ofKind(v, "orphanOp").empty(),
        "the map as it is has none of them");

  // --- a bench fixed to a wall of a house that is not there ---
  {
    Json rec = Json::makeObject();
    rec.set("k", Json("bench"));
    Json on = Json::makeObject();
    on.set("k", Json("wall"));
    Json b = Json::makeObject();
    b.set("k", Json("building"));
    b.set("p", Json("p-gone00000000:a9"));
    on.set("b", b);
    on.set("w", Json(1));
    on.set("u", Json(2.5));
    on.set("v", Json(1));
    rec.set("on", on);
    CHECK(ed.add("object", 60, 60, rec), "a bench with an anchor");
  }
  CHECK(objectAt(p, 60, 60) && objectAt(p, 60, 60)->on.has_value(), "it is in the tile, fixed to a wall");
  v.update();
  std::vector<const Finding*> found = ofKind(v, "anchorGone");
  CHECK(found.size() == 1 && found[0]->thing == "object" && found[0]->code == "bench" && found[0]->sure && found[0]->fixes.size() == 2 && found[0]->fixes[0] == "standFree", "found: fixed to something that is gone (%zu)",
        found.size());
  if (!found.empty()) {
    const std::optional<Thing> t = findingThing(ed, *found[0]);
    CHECK(t && t->kind == "object" && std::abs(t->x - 60) < 0.01, "it leads to the bench");
    if (t) CHECK(v.ofThing(*t).size() == 1, "the bench's own sheet has the finding");
    const size_t steps = ed.session.cursor;
    CHECK(fixFinding(ed, *found[0]), "\"Let it stand free\"");
    CHECK(ed.session.cursor == steps + 1 && objectAt(p, 60, 60) && !objectAt(p, 60, 60)->on.has_value(), "one step: it stands where it stood, fixed to nothing");
    v.update();
    CHECK(ofKind(v, "anchorGone").empty(), "the finding is gone");
    CHECK(ed.undo() && objectAt(p, 60, 60) && objectAt(p, 60, 60)->on.has_value(), "undone: fixed again");
    v.update();
    found = ofKind(v, "anchorGone");
    CHECK(found.size() == 1 && fixFinding(ed, *found[0], "delThing") && !objectAt(p, 60, 60), "… or deleted");
    v.update();
  }

  // --- a lamp put exactly onto another ---
  CHECK(ed.add("object", 80, 60) && ed.add("object", 80.05, 60) && objectsNear(p, 80, 60, 0.3) == 2, "two lamps in one place");
  CHECK(ed.add("object", 82, 60), "a third beside them");
  v.update();
  found = ofKind(v, "stacked");
  CHECK(found.size() == 1 && found[0]->sure && found[0]->fixes[0] == "delThing" && std::abs(found[0]->x - 80.05) < 0.01, "found once: the later of the two (%zu)", found.size());
  if (!found.empty()) {
    CHECK(fixFinding(ed, *found[0]) && objectsNear(p, 80, 60, 0.3) == 1 && objectAt(p, 80, 60) && objectAt(p, 82, 60), "\"Delete it\": the copy is gone, the first and the neighbour stay");
    v.update();
    CHECK(ofKind(v, "stacked").empty(), "the finding is gone");
  }

  // --- a model whose middle is inside another model's box ---
  const std::string crate = model("a crate of two metres");
  const auto put = [&](double x, double z, double dy) {
    Json rec = Json::makeObject();
    rec.set("k", Json("model"));
    rec.set("a", Json(crate));
    if (dy != 0) rec.set("dy", Json(dy));
    return ed.add("object", x, z, rec);
  };
  CHECK(put(60, 80, 0) && put(60.6, 80, 0), "two crates, one 0.6 m from the other");
  CHECK(put(70, 80, 0) && put(70, 80.3, 2.1), "a crate, and one standing on it");
  CHECK(put(66, 80, 0), "one beside them, clear of both");
  v.update();
  found = ofKind(v, "thingsOverlap");
  CHECK(found.size() == 1 && !found[0]->sure && found[0]->fixes[0] == "moveApart" && std::abs(found[0]->x - 60.6) < 0.01, "found once: the crate inside the other – not the one lifted onto another (%zu)", found.size());
  if (!found.empty()) {
    CHECK(fixFinding(ed, *found[0]), "\"Move it out beside the other\"");
    const TileObject* first = objectAt(p, 60, 80);
    double moved = 0;
    for (const TileObject& o : p.west().header.objects)
      if (o.a && *o.a == crate && std::abs(o.z - 80) < 0.01 && o.x > 60.1 && o.x < 64.9) moved = o.x;
    CHECK(first && moved > 62 && moved < 64, "it stands beside the first now, clear of it (at %g)", moved);
    v.update();
    CHECK(ofKind(v, "thingsOverlap").empty(), "no crate in another any more");
  }

  // --- a model, and a picture, that are not on this device ---
  {
    Json rec = Json::makeObject();
    rec.set("k", Json("model"));
    rec.set("a", Json("a-00000000000000000000beef"));
    CHECK(ed.add("object", 60, 90, rec), "a thing whose model is not here");
    Json withTex = Json::makeObject();
    withTex.set("k", Json("model"));
    withTex.set("a", Json(crate));
    Json tex = Json::makeObject();
    Json one = Json::makeObject();
    one.set("a", Json("a-0000000000000000000decaf"));
    one.set("m", Json(2));
    tex.set("*", one);
    withTex.set("tex", tex);
    CHECK(ed.add("object", 70, 90, withTex) && objectAt(p, 70, 90) && objectAt(p, 70, 90)->tex.has_value(), "a crate with a picture that is not here");
  }
  v.update();
  found = ofKind(v, "modelMissing");
  CHECK(found.size() == 1 && std::abs(found[0]->x - 60) < 0.01 && !found[0]->sure && found[0]->fixes[0] == "delThing", "the model that is not here is found (%zu)", found.size());
  found = ofKind(v, "pictureMissing");
  CHECK(found.size() == 1 && std::abs(found[0]->x - 70) < 0.01 && found[0]->sure && found[0]->fixes[0] == "dropPicture", "the picture that is not here is found (%zu)", found.size());
  if (!found.empty()) {
    CHECK(fixFinding(ed, *found[0]) && objectAt(p, 70, 90) && !(objectAt(p, 70, 90)->tex && objectAt(p, 70, 90)->tex->isObject()) && objectAt(p, 70, 90)->a.has_value(),
          "\"Take the picture off\": the crate stays, without it");
    v.update();
    CHECK(ofKind(v, "pictureMissing").empty(), "the finding is gone");
  }
  CHECK(v.all().size() >= clean, "the rest of the findings are as they were");
  forgetDevice();
}

void orphans() {
  std::printf("  a change whose thing is gone\n");
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  Validator v(ed);
  // two changes of the work in progress: the lamp moved a metre, a tree made taller
  CHECK(ed.tap(above(140, 100.2), DOWN) && ed.selected->kind == "object" && ed.moveTo(141, 100), "the lamp moved a metre");
  CHECK(ed.tap(above(180, 100), DOWN) && ed.set("h", Json(14)), "a tree taller");
  ed.select(std::nullopt);
  v.update();
  CHECK(ofKind(v, "orphanOp").empty(), "both apply: no finding");
  // another patch of the player's, applied before the work in progress, takes the lamp away
  {
    auto doc = std::make_shared<patch::PatchDoc>();
    doc->id = "p-takesaway0001";
    doc->title = "Lamp away";
    doc->created = "2026-12-09T12:00:00Z";
    doc->game = "2.6.0";
    doc->licence = "CC0-1.0";
    doc->base.push_back(patch::Base{ed.session.region, ed.session.generated, ed.session.patched});
    patch::Op del;
    del.op = "del";
    del.t = ed.session.steps[0].ops[0].t;
    doc->ops.push_back(del);
    patch::describe(*doc);
    // (the work in progress applies last: taken out, the other patch put in – the next step of the editor puts the
    //  session in again, after it, and makes the tile's lists anew)
    p.set->remove(ed.session.id);
    p.set->add(doc, true);
    CHECK(ed.add("tree", 60, 60), "one more change: the tile is made anew with both patches");
  }
  bool lamp = false;
  for (const TileObject& o : p.west().header.objects) lamp = lamp || std::hypot(o.x - 140, o.z - 100) < 0.5;
  CHECK(!lamp, "the lamp is gone from the tile");
  v.update();
  std::vector<const Finding*> found = ofKind(v, "orphanOp");
  CHECK(found.size() == 1 && found[0]->sure && found[0]->fixes == std::vector<std::string>{"dropOp"} && std::abs(found[0]->x - 140) < 0.5 && found[0]->code == "object",
        "the change of the lamp has nothing to apply to: found, where the lamp was (%zu)", found.size());
  if (!found.empty()) {
    CHECK(ed.session.cursor == 3, "three changes in the work in progress");
    CHECK(fixAll(ed, found) == 1, "\"fix all\" takes it out");
    CHECK(ed.session.cursor == 2 && ed.session.ops().size() == 2 && ed.session.ops()[0].t.k == "tree" && ed.session.ops()[1].op == "add", "the session keeps the two changes that apply");
    v.update();
    CHECK(ofKind(v, "orphanOp").empty(), "the finding is gone");
    CHECK(p.set->count(patch::OpState::Orphaned) == 0, "the applier reports no orphaned operation any more");
  }
  forgetDevice();
}

void words() {
  const std::string dir = "web/lang/editor/";
  if (!std::filesystem::exists(dir + "en.json")) {
    std::printf("  (web/lang/editor is not here: the languages are not looked at)\n");
    return;
  }
  std::printf("  the words\n");
  for (const LangInfo& l : LANGS) {
    std::ifstream in(dir + l.code + ".json");
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(putTexts(l.code, json), "the texts of %s", l.code.c_str());
    for (const char* key : {"ed.find.anchorGone", "ed.find.stacked", "ed.find.thingsOverlap", "ed.find.modelMissing", "ed.find.pictureMissing", "ed.find.orphanOp", "ed.fix.standFree", "ed.fix.dropPicture",
                            "ed.fix.moveApart", "ed.fix.dropOp"}) {
      const std::string own = text(key, l.code);
      CHECK(own != key && (l.code == "en" || own != text(key, "en")), "%s: %s is not translated", l.code.c_str(), key);
    }
  }
  // every kind of finding has its words, every fix of these its name
  for (const std::string& kind : findingKinds()) CHECK(text("ed.find." + kind, "en") != "ed.find." + kind, "no words for the finding %s", kind.c_str());
  // the panel's row: the finding in words, its fix by name
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  ed.add("object", 80, 60);
  ed.add("object", 80.05, 60);
  FindingsHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  h.center = [] { return std::array<double, 2>{80, 60}; };
  FindingsUi ui(h);
  ui.validator.update();
  const dom::El into = dom::el("div");
  ui.panel(into);
  dom::El row;
  for (const dom::El& c : into.querySelectorAll(".ed-finding"))
    if (c.dataset("kind") == "stacked") row = c;
  CHECK(row && row.textContent().find("Two in the same place: ") != std::string::npos && row.textContent().find("{what}") == std::string::npos && row.textContent().find("lamp") != std::string::npos,
        "the row says it, the thing by its name: %s", row ? row.textContent().c_str() : "-");
  const dom::El fix = row ? row.querySelector(".ed-finding-fix") : dom::El();
  CHECK(fix && fix.dataset("fix") == "delThing" && fix.textContent().find("Delete it") != std::string::npos, "its fix by name");
  if (fix) fix.click();
  size_t lamps = 0;
  for (const TileObject& o : p.west().header.objects) lamps += std::hypot(o.x - 80, o.z - 60) < 0.3 ? 1 : 0;
  CHECK(lamps == 1, "tapped: one lamp is left there (%zu)", lamps);
  forgetDevice();
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  things();
  orphans();
  words();
  if (failures) {
    std::printf("editor_validate26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_validate26_test: ok\n");
  return 0;
}
