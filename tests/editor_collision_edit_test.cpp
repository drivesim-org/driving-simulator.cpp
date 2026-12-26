// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A thing's collision found and changed (2.6.0, lane s – the user's request 12: "do not see how to change collision
 * box"; docs/EDITOR.md 5.8 "Collision"), on the small map of editor_things.h:
 *
 *  - the collider honours a shape's height: a beam whose foot is above a car's roof stops no car and nobody on foot,
 *    a lorry runs into it; a low kerb-high box stops all of them; the same for a post (sim/collision.h tallWalls);
 *  - a shape's record: `up` (its foot above the ground) written and read, absent when 0; the shapes with their
 *    heights as the collider takes them (shapeTall); the traffic goes under what begins above it (shapeBlocks);
 *  - a thing's sheet says how it collides (collisionOf): the game's own post of a lamp;
 *  - "Edit collision": one step – the lamp's own collision off, a shape of its size put round it, selected, the
 *    Collision layer on; again: the same shape, no second one; undone: the lamp collides as before;
 *  - the shape resized, lifted, another one beside it: what collides there follows;
 *  - the screens: the Collision block of a thing's sheet (the shape's picture, "Edit collision"), a shape's sheet
 *    (its foot above the ground, "Another shape for it");
 *  - the texts in every language.
 */
#include <cmath>
#include <iterator>
#include <fstream>
#include <filesystem>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/pick.h"
#include "editor/tools/collision.h"
#include "editor_things.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "render/props.h"
#include "physics/collision.h"
#include "ui/editor/collision.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

/** what the patches' shapes of the loaded tiles make in a collider, with the lamps' posts that still collide */
std::unique_ptr<SceneryCollider> collide(Place& p, patch::PatchSet& set) {
  auto c = std::make_unique<SceneryCollider>();
  for (auto& [key, ptr] : p.tiles->tiles) {
    LoadedTile& tile = *ptr;
    const patch::TileCollision* coll = set.collision(key);
    CollisionSource src;
    src.key = key;
    for (const TileObject& o : tile.header.objects)
      if (const double post = propPost(o.k); post > 0 && !(coll && coll->objects.count(o.ed))) src.discs.insert(src.discs.end(), {o.x, o.y, o.z, post});
    if (coll) shapeTall(*coll, src.tallWalls, src.tallPosts);
    c->add(src);
  }
  return c;
}

void heights() {
  // a beam across the way: from (0, 10) to (10, 10), its foot `y0` above the ground at 50 m, `h` high
  const auto beam = [](double y0, double h) {
    auto c = std::make_unique<SceneryCollider>();
    CollisionSource src;
    src.key = "t";
    src.tallWalls = {0, 10, 10, 10, 50 + y0, 50 + y0 + h};
    c->add(src);
    return c;
  };
  {
    const auto c = beam(3, 0.4);
    c->bodyHeight = 1.6;
    CHECK(!c->blocked(5, 50, 10, 0), "a car goes under a beam 3 m up");
    CHECK(!c->circleBlocked(5, 50, 10, 0.4), "somebody on foot too");
    c->bodyHeight = 3.6;
    CHECK(c->blocked(5, 50, 10, 0), "a lorry of 3.6 m does not");
  }
  {
    const auto c = beam(1.7, 0.3);
    c->bodyHeight = 1.6;
    CHECK(!c->blocked(5, 50, 10, 0) && c->circleBlocked(5, 50, 10, 0.4), "a bar at 1.7 m: the car passes, a head does not");
  }
  {
    const auto c = beam(0, 0.25);
    CHECK(c->blocked(5, 50, 10, 0) && c->circleBlocked(5, 50, 10, 0.4), "a kerb-high box on the ground stops both");
    CHECK(!c->blocked(5, 53, 10, 0) && !c->circleBlocked(5, 51, 10, 0.4), "… but nobody who is above it (a bridge over it)");
    CHECK(!c->blocked(5, 50, 30, 0), "and nobody beside it");
  }
  {
    SceneryCollider c;
    CollisionSource src;
    src.key = "t";
    src.tallPosts = {5, 10, 0.3, 52.5, 53.5};
    c.add(src);
    CHECK(!c.blocked(5, 50, 10, 0) && !c.circleBlocked(5, 50, 10, 0.4), "a post that begins 2.5 m up is passed under");
    c.remove("t");
    src.tallPosts = {5, 10, 0.3, 50, 51};
    c.add(src);
    CHECK(c.blocked(5, 50, 10, 0) && c.circleBlocked(5, 50, 10, 0.4), "one on the ground is not");
  }
  // the walls and posts of the map are as they were: within 2.6 m of their foot
  {
    SceneryCollider c;
    CollisionSource src;
    src.key = "t";
    std::vector<float> seg = {0, 10, 10, 10, 50};
    src.segments = &seg;
    c.add(src);
    CHECK(c.blocked(5, 50, 10, 0) && c.blocked(5, 52, 10, 0) && !c.blocked(5, 53, 10, 0), "a wall of the map: as ever");
  }
  // the record
  patch::CollShape s;
  s.x = 5;
  s.z = 10;
  s.y = 50;
  s.w = 0.4;
  s.l = 10;
  s.h = 0.5;
  CHECK(!patch::shapeRecord(s).has("up"), "a shape on the ground: no `up` in its record");
  s.up = 3;
  const Json rec = patch::shapeRecord(s);
  patch::CollShape back;
  patch::shapeFrom(rec, back);
  CHECK(rec.at("up").asNum() == 3 && back.up == 3 && back.h == 0.5, "`up` written and read");
  patch::TileCollision tc;
  tc.shapes = {s};
  std::vector<double> walls, posts;
  shapeTall(tc, walls, posts);
  CHECK(walls.size() == 24 && posts.empty() && walls[4] == 53 && walls[5] == 53.5, "a box as four walls from 53 to 53.5 m");
  CHECK(shapeBlocks(tc).empty(), "the traffic goes under it");
  tc.shapes[0].up = 0;
  tc.shapes[0].cyl = true;
  walls.clear();
  shapeTall(tc, walls, posts);
  CHECK(walls.empty() && posts.size() == 5 && posts[2] == 0.2 && posts[3] == 50 && posts[4] == 50.5, "a cylinder as a post");
  CHECK(shapeBlocks(tc).size() == 1, "the traffic goes round one on the ground");
}

void edit() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const PickWorld w = ed.world();
  patch::PatchSet& set = *p.set;
  const auto hits = [&](double x, double z, double r = 0.3) { return collide(p, set)->circleBlocked(x, 50, z, r); };
  CHECK(ed.tap(above(140, 100.2), DOWN) && ed.selected && ed.selected->kind == "object", "the lamp selected");
  if (!ed.selected) return;
  const Thing lamp = *ed.selected;
  // how it collides as the game makes it
  {
    const ThingCollision c = collisionOf(w, lamp);
    CHECK(c.own && !c.none && c.shapes.size() == 1 && c.shapes[0].cyl && c.shapes[0].h == 5, "the lamp: the game's own post");
    CHECK(shapesOf(w, lamp).empty(), "no shape put round it");
  }
  CHECK(hits(140, 100) && !hits(141.2, 100), "the post is in the way, a metre beside it nothing");
  CHECK(!ed.layerShown("collision"), "the Collision layer is off");
  // "Edit collision"
  CHECK(editCollision(ed, lamp), "Edit collision");
  CHECK(ed.session.steps.size() == 1 && ed.session.steps[0].ops.size() == 2 && ed.session.steps[0].ops[0].op == "set" && ed.session.steps[0].ops[0].v.at("col").asNum() == 0 &&
            ed.session.steps[0].ops[1].op == "add" && ed.session.steps[0].ops[1].k == "collider",
        "one step: the lamp's own collision off, a shape put round it");
  CHECK(ed.selected && ed.selected->kind == "collider" && ed.selected->record.at("of").isObject(), "the shape is selected");
  CHECK(ed.layerShown("collision"), "the Collision layer is shown");
  {
    const std::optional<Thing> now = findThing(lamp.ref, w);
    CHECK(now && !hasCollision(w, *now), "the lamp's own collision is off");
    const ThingCollision c = now ? collisionOf(w, *now) : ThingCollision();
    CHECK(!c.own && c.shapes.size() == 1 && c.shapes[0].cyl, "it collides by its shape now");
    CHECK(now && shapesOf(w, *now).size() == 1, "one shape of its own");
    CHECK(hits(140, 100), "still in the way: one obstacle");
    // again: the shape it has
    const size_t steps = ed.session.steps.size();
    ed.select(std::nullopt);
    CHECK(now && editCollision(ed, *now) && ed.session.steps.size() == steps && ed.selected && ed.selected->kind == "collider", "again: the same shape in hand, no second one");
  }
  // resized: a box of 2.5 m across
  if (ed.selected) {
    Json v = Json::makeObject();
    v.set("shape", Json("box"));
    v.set("w", Json(2.5));
    v.set("l", Json(1));
    CHECK(changeShape(ed, *ed.selected, v) && hits(141.2, 100) && !hits(140, 102), "made a box 2.5 m across: in the way a metre beside the lamp, not along the road");
    // lifted: everybody passes under it
    Json up = Json::makeObject();
    up.set("up", Json(2.5));
    CHECK(ed.selected && changeShape(ed, *ed.selected, up), "its foot 2.5 m above the ground");
    CHECK(!hits(141.2, 100) && !hits(140, 100), "passed under (the lamp itself has no collision any more)");
    const patch::TileCollision* c = set.collision(tileKey(IX, IZ));
    CHECK(c && c->shapes.size() == 1 && c->shapes[0].up == 2.5, "the applier has it");
    CHECK(ed.undo() && hits(141.2, 100), "undone: on the ground again");
    // another shape beside it
    if (const std::optional<Thing> again = findThing(lamp.ref, w)) editCollision(ed, *again);
    CHECK(ed.selected && ed.selected->kind == "collider" && addShapeBeside(ed, *ed.selected) && ed.selected && ed.selected->kind == "collider", "another shape for the lamp");
    const std::optional<Thing> now = findThing(lamp.ref, w);
    CHECK(now && shapesOf(w, *now).size() == 2 && collisionOf(w, *now).shapes.size() == 2, "two shapes of its own");
    CHECK(ed.undo(), "taken away again");
  }
  // the shape follows its thing: the lamp moved three metres on and turned a quarter – the shape with it
  {
    // (a box of 0.6 m is four walls: met at its east side)
    const auto boxAt = [&](double x, double z) { return hits(x + 0.3, z, 0.1); };
    while (ed.session.cursor > 1 && ed.undo()) {
    }
    std::optional<Thing> now = findThing(lamp.ref, w);
    CHECK(now && shapesOf(w, *now).size() == 1, "the lamp with its one shape again");
    // (a box beside the lamp: a metre ahead of it – north, the way a thing of yaw 0 faces)
    if (now) editCollision(ed, *now);
    Json v = Json::makeObject();
    v.set("shape", Json("box"));
    v.set("z", Json(99));
    v.set("w", Json(0.6));
    v.set("l", Json(0.6));
    CHECK(ed.selected && ed.selected->kind == "collider" && changeShape(ed, *ed.selected, v) && boxAt(140, 99) && !boxAt(143, 99), "its shape made a small box a metre north of it");
    ed.select(now);
    CHECK(ed.moveTo(143, 100), "the lamp moved 3 m east");
    CHECK(!boxAt(140, 99) && boxAt(143, 99), "its shape went with it");
    now = findThing(lamp.ref, w);
    const std::vector<Thing> mine = now ? shapesOf(w, *now) : std::vector<Thing>();
    CHECK(mine.size() == 1 && std::abs(mine[0].x - 143) < 0.02 && std::abs(mine[0].z - 99) < 0.02, "found again by its thing, where it stands now (%.2f, %.2f)", mine.empty() ? 0 : mine[0].x,
          mine.empty() ? 0 : mine[0].z);
    // turned a quarter to the left: what stood ahead of the lamp (north) stands west of it now
    if (now) {
      ed.select(now);
      CHECK(ed.set("yaw", Json(HALF_PI)), "the lamp turned a quarter to the left");
      CHECK(!boxAt(143, 99) && boxAt(142, 100), "its shape turned round it");
    }
    // the shape changed after that keeps its place (its place is said anew for the lamp as it stands)
    now = findThing(lamp.ref, w);
    const std::vector<Thing> turned = now ? shapesOf(w, *now) : std::vector<Thing>();
    if (!turned.empty()) {
      Json wider = Json::makeObject();
      wider.set("h", Json(2));
      CHECK(changeShape(ed, turned[0], wider) && boxAt(142, 100) && !boxAt(143, 99), "made higher: it stays where it stands");
      CHECK(ed.undo() && boxAt(142, 100), "undone: still there");
    }
    CHECK(ed.undo() && boxAt(143, 99) && ed.undo() && boxAt(140, 99), "the turn and the move undone: the shape back with the lamp");
  }
  while (ed.undo()) {
  }
  {
    const std::optional<Thing> now = findThing(lamp.ref, w);
    CHECK(now && hasCollision(w, *now) && shapesOf(w, *now).empty() && hits(140, 100) && !hits(141.2, 100), "all undone: the lamp's own post again");
  }
}

void screen() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const El ui = dom::el("div");
  dom::body().append(ui);
  CollisionHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  h.reach = [] { return 1.0; };
  h.center = [] { return std::array<double, 2>{150, 100}; };
  CollisionUi c(h);
  const auto press = [](const El& where, const char* attr, const std::string& value) {
    for (const El& b : where.querySelectorAll(".ed-btn"))
      if (b.dataset(attr) == value) {
        b.click();
        return true;
      }
    return false;
  };
  ed.tap(above(140, 100.2), DOWN);
  CHECK(ed.selected && ed.selected->kind == "object", "the lamp");
  if (!ed.selected) return;
  // the layer is off: the sheet says how the lamp collides all the same
  El into = dom::el("div");
  c.extra(into, *ed.selected);
  const El is = into.querySelector(".ed-coll-is");
  CHECK(is && is.dataset("shape") == "cyl" && is.children().size() == 2 && is.textContent().find("Cylinder") != std::string::npos && is.textContent().find("5 m") != std::string::npos,
        "the Collision block: a picture of the shape and its size (%s)", is ? is.textContent().c_str() : "-");
  El editBtn;
  for (const El& b : into.querySelectorAll(".ed-btn"))
    if (b.dataset("act") == "collEdit") editBtn = b;
  CHECK(editBtn && editBtn.textContent().find("Edit collision") != std::string::npos, "\"Edit collision\"");
  CHECK(press(into, "act", "collEdit") && ed.selected && ed.selected->kind == "collider" && ed.layerShown("collision"), "pressed: the shape in hand, the layer on");
  // the shape's sheet: its foot above the ground, another shape
  into = dom::el("div");
  c.inspector(into, *ed.selected);
  bool lifted = false;
  for (const El& r : into.querySelectorAll(".ed-row"))
    if (r.dataset("key") == "up") {
      CHECK(r.textContent().find("Foot above the ground") != std::string::npos, "the row: %s", r.textContent().c_str());
      r.querySelectorAll(".ed-btn")[1].click();
      lifted = true;
    }
  CHECK(lifted && ed.selected && ed.selected->record.at("up").asNum() == 0.25, "its foot a quarter metre up");
  into = dom::el("div");
  c.inspector(into, *ed.selected);
  CHECK(press(into, "act", "collMore") && ed.selected && ed.selected->kind == "collider", "\"Another shape for it\"");
  const patch::TileCollision* tc = p.set->collision(tileKey(IX, IZ));
  CHECK(tc && tc->shapes.size() == 2, "two shapes");
  // the lamp's sheet lists both
  ed.tap(above(140, 100.2), DOWN);
  const std::optional<Thing> lamp = ed.selected && ed.selected->kind == "object" ? ed.selected : std::nullopt;
  if (lamp) {
    into = dom::el("div");
    c.extra(into, *lamp);
    CHECK(into.querySelectorAll(".ed-coll-is").size() == 2, "the lamp's sheet shows both shapes (%zu)", into.querySelectorAll(".ed-coll-is").size());
  }
  // a shape on its own has no "another"
  patch::CollShape alone;
  alone.x = 120;
  alone.z = 60;
  alone.y = JS_NAN;
  CHECK(addShape(ed, alone), "a barrier of its own");
  into = dom::el("div");
  c.inspector(into, *ed.selected);
  bool another = false;
  for (const El& b : into.querySelectorAll(".ed-btn")) another = another || b.dataset("act") == "collMore";
  CHECK(!another, "a barrier of its own: no \"another shape\"");
}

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

void words() {
  if (!allLanguages()) return;
  for (const char* key : {"ed.s26.coll.edit", "ed.s26.coll.up", "ed.s26.coll.more"}) {
    for (const LangInfo& l : LANGS) {
      const std::string v = text(key, l.code);
      CHECK(!v.empty() && v != key && (l.code == "en" || v != text(key, "en")), "%s in %s", key, l.code.c_str());
    }
  }
}

}  // namespace

int main() {
  heights();
  edit();
  screen();
  words();
  if (failures) {
    std::printf("editor_collision_edit_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_collision_edit_test: ok\n");
  return 0;
}
