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
 *  - (second pass) **buildingInRoad**: a street drawn through two houses – "Delete the building" takes one out of the
 *    tile's picture and collisions; **doorBlocked**: a crate in front of a door that opens upwards (not one behind
 *    it) – moved clear; **routePlaceGone** – onto the nearest road; **lessonRouteGone** / **lessonYardGone** – put
 *    right with "fix all"; **areaPictureMissing** – the picture taken off (the area, only a picture, goes);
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
#include "editor/tools/baked.h"
#include "editor/validate.h"
#include "editor_things.h"
#include "i18n/index.h"
#include "patch/assets.h"
#include "patch/content.h"
#include "patch/garage.h"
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

// --- 2.6 lane x, second pass ------------------------------------------------------------------------------------

/** the test map's street, but along z 155 – through the two houses of the western tile (240…260 east, 150…160 south) */
std::shared_ptr<MemoryFiles> streetThroughHouses() {
  WorldChunkJson c;
  NodeJson a, b;
  a.x = 100;
  a.z = 155;
  a.y = 50;
  a.o = 9100;
  b = a;
  b.x = 300;
  b.o = 9101;
  a.arms = {ArmJson{0, ROLE_NONE, -1, 0}};
  b.arms = {ArmJson{0, ROLE_NONE, -1, 0}};
  a.fr = {0};
  b.fr = {0};
  c.nodes = {{0, a}, {1, b}};
  EdgeJson e;
  e.a = 0;
  e.b = 1;
  e.c = RESIDENTIAL;
  e.n = "Hausweg";
  e.q = packEdgePoints({100, 50, 155, 200, 50, 155, 300, 50, 155});
  e.lf = e.lb = 1;
  e.lw = 3;
  e.w = 6;
  e.mf = e.mb = 50;
  e.o = 701;
  c.edges = {{0, e}};
  const int cx = gridIndex(100, CHUNK), cz = gridIndex(155, CHUNK);
  MapIndexJson index;
  index.version = 2;
  index.meta.name = "test";
  index.meta.generated = BUILD;
  index.tiles = GridSet::of({}).toJSON();
  index.chunks = GridSet::of({{cx, cz}}).toJSON();
  index.nodes = 2;
  index.edges = 1;
  auto files = std::make_shared<MemoryFiles>();
  files->files["map.json"] = jsonText(index);
  files->files["w/" + std::to_string(cx) + "_" + std::to_string(cz) + ".json.gz"] = jsonText(c);
  return files;
}

void buildings() {
  std::printf("  a building standing in a road\n");
  forgetDevice();
  {
    patch::PatchStore store;
    built = true;
    Place p;
    Editor ed(p.host(&store));
    Validator v(ed);
    v.update();
    CHECK(ofKind(v, "buildingInRoad").empty(), "the houses beside the street of the test map are no finding");
  }
  patch::PatchStore store;
  Place p(nullptr, streetThroughHouses());
  built = false;
  Editor ed(p.host(&store));
  Validator v(ed);
  v.update();
  std::vector<const Finding*> found = ofKind(v, "buildingInRoad");
  CHECK(found.size() == 2 && found[0]->thing == "building" && found[0]->road == "Hausweg" && found[0]->fixes == std::vector<std::string>{"delBuilding"} && !found[0]->sure,
        "both houses stand in the street (%zu)", found.size());
  if (!found.empty()) {
    const std::optional<Thing> t = findingThing(ed, *found[0]);
    CHECK(t && t->kind == "building" && v.ofThing(*t).size() == 1, "it leads to the house, whose sheet has it");
    CHECK(fixFinding(ed, *found[0]), "\"Delete the building\"");
    const BakedGone gone = p.set ? bakedGone(*p.set, p.west()) : BakedGone();
    CHECK(gone.rings.size() == 1 && gone.ringsForGood.size() == 1 && gone.ringsForGood[0], "the house is taken out of the tile's picture and its collisions (%zu)", gone.rings.size());
    v.update();
    CHECK(ofKind(v, "buildingInRoad").size() == 1, "one house is left in the street");
    CHECK(ed.undo(), "undone");
    v.update();
    CHECK(ofKind(v, "buildingInRoad").size() == 2, "both again");
  }
  forgetDevice();
}

void doors() {
  std::printf("  a door that cannot open\n");
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  Validator v(ed);
  const std::string crate = model("a crate of two metres");
  Json door = Json::makeObject();
  door.set("k", Json("model"));
  door.set("a", Json(crate));
  door.set("yaw", Json(0));
  Json opens = Json::makeObject();
  opens.set("k", Json("up"));
  opens.set("by", Json(1.5));
  door.set("op", opens);
  CHECK(ed.add("object", 120, 60, door) && objectAt(p, 120, 60) && objectAt(p, 120, 60)->op.has_value(), "a door that opens upwards and out, facing north");
  Json box = Json::makeObject();
  box.set("k", Json("model"));
  box.set("a", Json(crate));
  CHECK(ed.add("object", 120, 62.5, box), "a crate behind it (in the garage)");
  v.update();
  CHECK(ofKind(v, "doorBlocked").empty(), "what stands behind a door is no finding");
  CHECK(ed.add("object", 120, 58.5, box), "a crate in front of it");
  v.update();
  std::vector<const Finding*> found = ofKind(v, "doorBlocked");
  CHECK(found.size() == 1 && std::abs(found[0]->z - 58.5) < 0.01 && found[0]->fixes.size() == 2 && found[0]->fixes[0] == "moveApart", "the crate in front is found (%zu)", found.size());
  if (!found.empty()) {
    CHECK(fixFinding(ed, *found[0]), "\"Move it out\"");
    double z = 0;
    for (const TileObject& o : p.west().header.objects)
      if (o.a && *o.a == crate && std::abs(o.x - 120) < 0.01 && o.z < 60) z = o.z;
    CHECK(z < 57 && z > 55, "it stands clear of the door now (at %g)", z);
    v.update();
    CHECK(ofKind(v, "doorBlocked").empty(), "the door can open");
  }
  // lane g's garage: a crate before its up-and-over door, one inside it
  {
    Json garage = Json::makeObject();
    garage.set("k", Json("garage"));
    garage.set("yaw", Json(0));
    Json op = Json::makeObject();
    op.set("k", Json("up"));
    op.set("by", Json(1.5));
    garage.set("op", op);
    CHECK(ed.add("object", 160, 80, garage) && objectAt(p, 160, 80) && objectAt(p, 160, 80)->op.has_value(), "a garage with an up-and-over door");
    const double front = 80 + patch::garageFrontZ(patch::garageFrom(""));
    CHECK(ed.add("object", 160, 80 + 1, box), "a crate inside it");
    v.update();
    CHECK(ofKind(v, "doorBlocked").empty(), "what stands in the garage is no finding");
    CHECK(ed.add("object", 160, front - 0.5, box), "a crate before its door");
    v.update();
    found = ofKind(v, "doorBlocked");
    CHECK(found.size() == 1 && std::abs(found[0]->z - (front - 0.5)) < 0.01, "found: the garage's door cannot open (%zu)", found.size());
    if (!found.empty()) {
      CHECK(fixFinding(ed, *found[0]), "moved out");
      v.update();
      CHECK(ofKind(v, "doorBlocked").empty(), "the garage's door can open");
    }
  }
  forgetDevice();
}

void content() {
  std::printf("  routes' and lessons' places, an area's picture\n");
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  Validator v(ed);
  v.gameRoute = [](const std::string& id) { return id == "city"; };
  // a route with a place far off the street
  patch::RouteRule r;
  r.name = "Runde";
  r.points = {{100, 300, "street"}, {200, 300, "street"}, {150, 250, "street"}};
  CHECK(ed.putRoute(r), "a route");
  v.update();
  std::vector<const Finding*> found = ofKind(v, "routePlaceGone");
  CHECK(found.size() == 1 && found[0]->index == 2 && found[0]->fixes.size() == 2 && found[0]->fixes[0] == "routeToRoad" && std::abs(found[0]->m - 50) < 1, "its third place has no road (%zu)", found.size());
  if (!found.empty()) {
    CHECK(fixFinding(ed, *found[0]), "\"Onto the nearest road\"");
    const patch::RouteRule* now = ed.content().routes.empty() ? nullptr : &ed.content().routes.back();
    CHECK(now && now->points.size() == 3 && std::abs(now->points[2].z - 300) < 0.5 && std::abs(now->points[2].x - 150) < 0.5, "the place is on the street");
    v.update();
    CHECK(ofKind(v, "routePlaceGone").empty(), "the finding is gone");
  }
  // lessons: a route there is not, a test place there is not; one with a route of the game's own
  patch::LessonRule a;
  a.title = "Ohne Strecke";
  a.kind = "route";
  a.route = "gone-route";
  patch::LessonRule b;
  b.title = "Ohne Platz";
  b.kind = "yard";
  b.yard = "gone-place";
  b.drills = {"parallel"};
  patch::LessonRule c;
  c.title = "Stadt";
  c.kind = "route";
  c.route = "city";
  CHECK(ed.putLesson(a) && ed.putLesson(b) && ed.putLesson(c), "three lessons");
  v.update();
  CHECK(ofKind(v, "lessonRouteGone").size() == 1 && ofKind(v, "lessonYardGone").size() == 1, "the route and the test place that are not there are found, the game's route is not");
  found = ofKind(v, "lessonRouteGone");
  CHECK(!found.empty() && found[0]->anywhere && v.near(-5000, -5000, 10).size() >= 2, "they have no place: listed near every place");
  std::vector<const Finding*> both = ofKind(v, "lessonRouteGone");
  for (const Finding* f : ofKind(v, "lessonYardGone")) both.push_back(f);
  CHECK(fixAll(ed, both) == 2, "\"fix all\" puts both right");
  bool routeLeft = false, yardLeft = false;
  for (const patch::LessonRule& l : ed.content().lessons) {
    routeLeft = routeLeft || l.route == "gone-route";
    yardLeft = yardLeft || l.yard == "gone-place";
  }
  CHECK(!routeLeft && !yardLeft, "no lesson names them any more");
  v.update();
  CHECK(ofKind(v, "lessonRouteGone").empty() && ofKind(v, "lessonYardGone").empty(), "the findings are gone");
  // an area whose picture is not on this device
  Json rule = Json::makeObject();
  rule.set("tex", patch::texRecord("a-0000000000000000000000bad", 3, 0, "ground"));
  CHECK(ed.addArea({60, 120, 80, 120, 80, 140, 60, 140}, rule) && ed.areas().size() == 1, "an area with a picture");
  v.update();
  found = ofKind(v, "areaPictureMissing");
  CHECK(found.size() == 1 && std::abs(found[0]->x - 70) < 0.01 && found[0]->sure, "its picture is not here (%zu)", found.size());
  if (!found.empty()) {
    CHECK(fixFinding(ed, *found[0]) && ed.areas().empty(), "\"Take the picture off\": the area, only a picture, goes with it");
    v.update();
    CHECK(ofKind(v, "areaPictureMissing").empty(), "the finding is gone");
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
                            "ed.fix.moveApart", "ed.fix.dropOp", "ed.find.cornersCross", "ed.find.buildingInRoad", "ed.find.signalConflict", "ed.find.signalNeverGreen", "ed.find.doorBlocked",
                            "ed.find.routePlaceGone", "ed.find.lessonRouteGone", "ed.find.lessonYardGone", "ed.find.areaPictureMissing", "ed.fix.smallerCorners", "ed.fix.delBuilding", "ed.fix.signalSplit",
                            "ed.fix.signalGreenWith", "ed.fix.routeToRoad", "ed.fix.routeDropPlace", "ed.fix.lessonNoRoute", "ed.fix.lessonMapYard", "ed.fix.dropAreaPicture"}) {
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
  buildings();
  doors();
  content();
  words();
  if (failures) {
    std::printf("editor_validate26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_validate26_test: ok\n");
  return 0;
}
