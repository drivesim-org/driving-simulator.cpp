// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Collision in the world editor (slice B3 – docs/EDITOR.md 5.8 "Collision"; lane F), on the small map of
 * editor_things.h:
 *
 *  - a lamp, a tree, a sign, a parked car, a building and a wall of the tile switched off and on again: out of the
 *    collisions as the game makes them (the same functions Game::onTile calls), back with undo; a copy of a thing
 *    without collision has none either;
 *  - a box and a post of a patch's own: put there, sized, turned, moved (also into the next tile), deleted – each
 *    one step; in the collisions as walls and a post; what the traffic goes round;
 *  - the patch: written, read again by a game – the same collisions; `needs` says "collision";
 *  - the Collision layer: what collides near a place, what is switched off; a tap selects a box or a wall;
 *  - the screens: a thing's switch, a box round it, the inspector of a box, several things switched at once;
 *  - the texts in every language.
 */
#include <algorithm>
#include <filesystem>
#include <fstream>

#include "editor/pick.h"
#include "editor/tools/baked.h"
#include "editor/tools/building.h"
#include "editor/tools/collision.h"
#include "editor/tools/object.h"
#include "editor_things.h"
#include "engine/engine.h"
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

std::string wordsOf(const El& e) { return e.textContent(); }

/** What collides in the loaded tiles, made as Game::onTile makes it (its lane F parts are these functions). */
std::unique_ptr<SceneryCollider> collide(Place& p, patch::PatchSet& set) {
  auto c = std::make_unique<SceneryCollider>();
  for (auto& [key, ptr] : p.tiles->tiles) {
    LoadedTile& tile = *ptr;
    const patch::TileCollision* coll = set.collision(key);
    std::vector<double> discs;
    for (const SignPost& s : tile.header.signs)
      if (!(coll && coll->signs.count(s.ed))) discs.insert(discs.end(), {s.x, s.y, s.z, 0.06});
    for (const TileObject& o : tile.header.objects)
      if (const double post = propPost(o.k); post > 0 && !(coll && coll->objects.count(o.ed))) discs.insert(discs.end(), {o.x, o.y, o.z, post});
    if (const SectionArray* trees = tile.data.get("trees"))
      for (size_t i = 0; i + 4 < trees->f32.size(); i += 5) {
        if (coll && i / 5 < tile.data.treeIds.size() && coll->trees.count(tile.data.treeIds[i / 5])) continue;
        discs.insert(discs.end(), {trees->f32[i], trees->f32[i + 1], trees->f32[i + 2], 0.22});
      }
    const SectionArray* seg = tile.data.get("collSeg");
    const std::vector<float>* segments = seg ? &seg->f32 : nullptr;
    std::vector<float> carW, kept, all;
    if (tile.base) {
      const std::vector<ParkedCar>& now = tile.data.parkedCars();
      std::vector<ParkedCar> cars;
      std::vector<int32_t> ids;
      for (size_t i = 0; i < now.size(); i++)
        if (!(coll && coll->cars.count(tile.data.carIds[i]))) {
          cars.push_back(now[i]);
          ids.push_back(tile.data.carIds[i]);
        }
      if (patchCarWalls(segments, tile.base->cars, cars, ids, carW)) segments = &carW;
    }
    if (segments && wallsWithCollision(set, tile, *segments, kept)) segments = &kept;
    if (segments) all = *segments;
    if (coll) shapePrims(*coll, all, discs);
    std::vector<float> pts;
    std::vector<uint16_t> cnt;
    std::vector<uint8_t> skip;
    const SectionArray* rp = tile.data.get("collPts");
    const SectionArray* rc = tile.data.get("collCnt");
    const bool own = bakedRings(set, tile, pts, cnt, skip);
    c->add({.key = key, .rings = own ? &pts : rp ? &rp->f32 : nullptr, .ringCounts = own ? &cnt : rc ? &rc->u16 : nullptr, .ringSkip = nullptr, .segments = &all, .discs = discs});
  }
  return c;
}

bool hits(Place& p, patch::PatchSet& set, double x, double z, double r = 0.3) { return collide(p, set)->circleBlocked(x, 50, z, r); }

void switches() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const PickWorld w = ed.world();
  patch::PatchSet& set = *p.set;
  // --- a lamp ---
  CHECK(hits(p, set, 140, 100), "the lamp stands in the way");
  CHECK(ed.tap(above(140, 100.2), DOWN) && ed.selected->kind == "object" && switchable(*ed.selected) && hasCollision(w, *ed.selected), "the lamp, with collision");
  CHECK(setCollision(ed, {*ed.selected}, false), "switched off");
  CHECK(!hits(p, set, 140, 100) && ed.session.steps.size() == 1 && ed.session.steps[0].ops[0].v.at("col").number == 0 && ed.session.steps[0].ops[0].was.at("col").number == 1, "no more in the way: one step, a `set` of col");
  CHECK(ed.selected && !hasCollision(w, *ed.selected) && ed.selected->record.at("col").number == 0, "it says so (its record too)");
  CHECK(!setCollision(ed, {*ed.selected}, false), "off again: nothing to do");
  // a copy of it has none either
  CHECK(pasteThings(ed, copyThings({*ed.selected}), 140, 80) && p.west().header.objects.size() == 2 && !hits(p, set, 140, 80), "a copy of it: no collision either");
  CHECK(ed.undo() && ed.undo() && hits(p, set, 140, 100) && ed.session.empty(), "undone: in the way again");
  // --- a tree, a sign, a parked car: several at once ---
  std::vector<Thing> three;
  for (Thing& t : thingsNear(w, {}, 190, 200, 200))
    if ((t.kind == "tree" && t.x < 190) || (t.kind == "sign" && t.label == "274-50") || (t.kind == "parked" && t.x < 205)) three.push_back(t);
  CHECK(three.size() == 3, "a tree, a sign, a car (%zu)", three.size());
  // (a car's walls are its outline's: 0.85 m either side of its middle)
  CHECK(hits(p, set, 180, 100) && hits(p, set, 100, 100) && hits(p, set, 200, 305.85, 0.1), "all three in the way");
  CHECK(setCollision(ed, three, false) && ed.session.steps.back().ops.size() == 3, "off, one step of three");
  CHECK(!hits(p, set, 180, 100) && !hits(p, set, 100, 100) && !hits(p, set, 200, 305.85, 0.1) && hits(p, set, 210, 305.85, 0.1) && hits(p, set, 220, 100), "none of them, the others still");
  CHECK(setCollision(ed, three, true) && hits(p, set, 180, 100) && hits(p, set, 200, 305.85, 0.1), "on again");
  CHECK(ed.undo() && ed.undo() && ed.session.empty(), "undone");
  // --- a wall of the tile ---
  {
    LoadedTile& west = p.west();
    const std::optional<Thing> wall = collisionAt(w, 55, 50.2, 1);
    CHECK(wall && wall->kind == "wall" && wall->ref.n == 0 && std::abs(wall->ref.len - 10) < 0.01 && hasCollision(w, *wall), "the fence, by a tap near it");
    CHECK(hits(p, set, 55, 50, 0.3), "the fence is in the way");
    CHECK(wall && setCollision(ed, {*wall}, false) && !hits(p, set, 55, 50, 0.3), "switched off");
    std::optional<Thing> now = wall ? findThing(wall->ref, w) : std::nullopt;
    CHECK(now && now->kind == "wall" && !hasCollision(w, *now), "found again, off");
    // (after a rebuild: by its middle and its length, not its number)
    patch::Ref moved = wall->ref;
    moved.n = 5;
    CHECK(findWall(west, moved, false) == 0 && findWall(west, moved, true) == 0, "by its place");
    moved.len = 30;
    CHECK(findWall(west, moved, false) == -1, "not one of another length");
    CHECK(ed.undo() && hits(p, set, 55, 50, 0.3), "undone");
  }
}

void shapes() {
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  const PickWorld w = ed.world();
  patch::PatchSet& set = *p.set;
  CHECK(!hits(p, set, 260, 200, 0.2), "nothing there yet");
  patch::CollShape s;
  s.x = 260;
  s.z = 200;
  s.l = 4;
  s.w = 0.4;
  CHECK(addShape(ed, s) && ed.selected && ed.selected->kind == "collider" && ed.selected->ref.p.rfind(ed.session.id + ":", 0) == 0, "a barrier, selected");
  const patch::TileCollision* c = set.collision(tileKey(IX, IZ));
  CHECK(c && c->shapes.size() == 1 && std::abs(c->shapes[0].y - 50) < 0.01, "in the tile, on the ground");
  // facing north: four metres along z, 0.4 across
  // (its sides are walls: what touches one of them is stopped – 0.2 m either side of its middle, its ends 2 m along it)
  CHECK(hits(p, set, 260.2, 201.5, 0.05) && hits(p, set, 260, 202, 0.05) && !hits(p, set, 261, 200, 0.2) && !hits(p, set, 260, 203, 0.2), "its sides are walls");
  {
    const std::vector<PlayerState> b = shapeBlocks(*c);
    CHECK(b.size() == 1 && b[0].parked && b[0].length == 4 && std::abs(b[0].width - 0.4) < 1e-9, "the traffic sees a box standing for good");
  }
  // sized, turned
  Json v = Json::makeObject();
  v.set("yaw", Json(1.5708));
  CHECK(changeShape(ed, *ed.selected, v) && ed.session.steps.back().ops[0].op == "set" && ed.session.steps.back().ops[0].v.object.size() == 1, "turned: a `set` of yaw only");
  CHECK(hits(p, set, 261.5, 200.2, 0.05) && !hits(p, set, 260.2, 201.5, 0.05), "lies east–west now");
  v = Json::makeObject();
  v.set("shape", Json("cyl"));
  v.set("w", Json(1));
  CHECK(changeShape(ed, *ed.selected, v) && hits(p, set, 260.4, 200, 0.05) && !hits(p, set, 261.5, 200, 0.1), "a post of a metre across");
  // moved, also into the next tile
  const double east = gridStart(IX + 1, TILE) + 20;
  v = Json::makeObject();
  v.set("x", Json(east));
  CHECK(changeShape(ed, *ed.selected, v) && ed.session.steps.back().ops.size() == 2 && ed.session.steps.back().ops[0].op == "del" && ed.session.steps.back().ops[1].op == "add", "into the next tile: del + add");
  CHECK(!set.collision(tileKey(IX, IZ)) && set.collision(tileKey(IX + 1, IZ)) && set.collision(tileKey(IX + 1, IZ))->shapes[0].cyl && ed.selected && ed.selected->kind == "collider" && std::abs(ed.selected->x - east) < 0.01, "there, and still selected");
  CHECK(hits(p, set, east, 200, 0.1), "in the way there");
  const patch::Ref postRef = ed.selected->ref;
  // the layer: the post, the fence, the lamp's post …
  {
    const std::vector<CollDraw> near = collisionNear(w, east, 200, 30);
    CHECK(!near.empty() && near[0].kind == "shape" && near[0].own && near[0].xz.size() == 32, "the nearest line is the post");
    const std::optional<Thing> tapped = collisionAt(w, east + 0.2, 200, 0.5);
    CHECK(tapped && tapped->kind == "collider" && tapped->ref.p == ed.selected->ref.p, "a tap inside it selects it");
    bool fence = false, offShown = false;
    for (const CollDraw& d : collisionNear(w, 55, 50, 20)) fence = fence || (d.kind == "wall" && !d.closed);
    CHECK(fence, "the fence is a line of the layer");
    ed.tap(above(140, 100.2), DOWN);
    setCollision(ed, {*ed.selected}, false);
    for (const CollDraw& d : collisionNear(w, 140, 100, 5)) offShown = offShown || (d.kind == "post" && d.off);
    CHECK(offShown, "a post switched off is shown as such");
    ed.undo();
  }
  // deleted; undo brings it back
  std::optional<Thing> post = findThing(postRef, w);
  CHECK(post && removeShape(ed, *post) && !set.collision(tileKey(IX + 1, IZ)) && !hits(p, set, east, 200, 0.1), "deleted");
  CHECK(ed.undo() && set.collision(tileKey(IX + 1, IZ)) && hits(p, set, east, 200, 0.1), "back");
  // --- the patch, read by a game ---
  {
    const std::shared_ptr<patch::PatchDoc> doc = ed.session.doc(true);
    patch::describe(*doc);
    CHECK(std::find(doc->needs.begin(), doc->needs.end(), "collision") != doc->needs.end(), "the patch needs 'collision'");
    patch::PatchDoc again;
    CHECK(patch::parsePatch(patch::patchText(*doc), again), "read again");
    bool add = false;
    for (const patch::Op& o : again.ops) add = add || (o.op == "add" && o.k == "collider" && o.v.at("shape").asStr() == "cyl");
    CHECK(add, "a post is an `add` of kind collider: %s", patch::patchText(again).c_str());
    auto game = std::make_shared<patch::PatchSet>();
    game->generated = BUILD;
    // (the player's own: those of the map's index are what attach reads from it)
    game->add(std::make_shared<patch::PatchDoc>(again), true);
    Place other(game);
    CHECK(game->collision(tileKey(IX + 1, IZ)) && hits(other, *game, east, 200, 0.1) && game->count(patch::OpState::Orphaned) == 0, "the game has the post (%s; %s; %d applied, %d pending; %s)", game->collision(tileKey(IX + 1, IZ)) ? "there" : "not there", game->reportText().c_str(),
          game->count(patch::OpState::Applied), game->count(patch::OpState::Pending), patch::patchText(again).c_str());
  }
}

void buildings() {
  forgetDevice();
  built = true;
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  patch::PatchSet& set = *p.set;
  CHECK(hits(p, set, 245, 150, 0.2), "the western house's wall is in the way");
  CHECK(ed.tap(above(245, 155), DOWN) && ed.selected && ed.selected->kind == "building" && hasCollision(ed.world(), *ed.selected), "the house");
  CHECK(setCollision(ed, {*ed.selected}, false) && !hits(p, set, 245, 150, 0.2) && hits(p, set, 255, 150, 0.2), "off: its walls go, the neighbour's stay");
  CHECK(remadeBuildings(set, p.west()).empty(), "it is not made anew for that");
  CHECK(ed.selected && !hasCollision(ed.world(), *ed.selected), "it says so");
  {
    const BuildingsOff off = buildingsWithoutCollision(set, p.west());
    CHECK(off.rings.size() == 1 && off.rings[0] == 0, "the first outline");
    reportCollision(set, p.west());
    CHECK(set.count(patch::OpState::Orphaned) == 0, "reported applied");
  }
  const patch::CollShape round = shapeRound(*ed.selected, ed.world());
  CHECK(!round.cyl && std::abs(round.x - 245) < 0.1 && std::abs(round.z - 155) < 0.1 && std::abs(std::max(round.l, round.w) - 10) < 0.1 && round.of.at("k").asStr() == "building", "a box round it: its outline's");
  CHECK(ed.undo() && hits(p, set, 245, 150, 0.2), "undone");
  built = false;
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
  CHECK(!c.shown() && c.outlines().empty() && !c.tapped(55, 50, 50.2), "the layer is off at first: no lines, a tap is the shell's");
  ed.showLayer("collision", true);
  CHECK(c.shown() && !c.outlines().empty() && c.outlines()[0].cls.rfind("coll", 0) == 0, "on: lines");
  CHECK(c.tapped(55, 50, 50.2) && ed.selected && ed.selected->kind == "wall", "a tap on the fence selects it");
  El into = dom::el("div");
  c.inspector(into, *ed.selected);
  CHECK(wordsOf(into).find("10 m long") != std::string::npos && into.querySelectorAll(".ed-btn").size() == 1, "its inspector: its length, the switch");
  into.querySelector(".ed-btn").click();
  CHECK(ed.session.steps.size() == 1 && ed.selected && !hasCollision(ed.world(), *ed.selected), "switched off");
  ed.undo();
  // a thing: the switch and a box round it
  ed.tap(above(140, 100.2), DOWN);
  into = dom::el("div");
  c.extra(into, *ed.selected);
  CHECK(press(into, "act", "collSwitch") && !hasCollision(ed.world(), *findThing(ed.selected->ref, ed.world())), "the lamp's switch");
  into = dom::el("div");
  c.extra(into, *ed.selected);
  CHECK(press(into, "act", "collEdit") && ed.selected && ed.selected->kind == "collider" && !ed.selected->record.at("shape").asStr().empty(), "a box round it, selected");
  // the inspector of a shape: box, sizes, turned, moved, deleted
  into = dom::el("div");
  c.inspector(into, *ed.selected);
  CHECK(wordsOf(into).find("Put round: Street lamp") != std::string::npos, "it says what it was put round: %s", wordsOf(into).c_str());
  CHECK(press(into, "shape", "box") && ed.selected->record.at("shape").asStr() == "box", "a box now");
  into = dom::el("div");
  c.inspector(into, *ed.selected);
  {
    const double l = ed.selected->record.at("l").number;
    for (const El& r : into.querySelectorAll(".ed-row"))
      if (r.dataset("key") == "l") r.querySelectorAll(".ed-btn")[1].click();
    CHECK(ed.selected->record.at("l").number > l, "longer");
  }
  into = dom::el("div");
  c.inspector(into, *ed.selected);
  CHECK(press(into, "act", "collMove") && c.tool == "move" && c.tapped(150, 50, 90) && std::abs(ed.selected->x - 150) < 0.01 && c.tool.empty(), "moved where one taps");
  into = dom::el("div");
  c.inspector(into, *ed.selected);
  CHECK(press(into, "act", "collDelete") && !ed.selected && (!p.set->collision(tileKey(IX, IZ)) || p.set->collision(tileKey(IX, IZ))->shapes.empty()), "deleted");
  // "Add": a barrier where one taps next
  El grid = dom::el("div");
  bool closed = false;
  c.addTiles(grid, [&] { closed = true; });
  CHECK(grid.querySelectorAll(".ed-kind").size() == 2 && press(grid, "kind", "collider:box") && closed && c.tool == "place", "the barrier armed");
  El bar = dom::el("div");
  c.toolBar(bar);
  CHECK(wordsOf(bar) == "Tap where the barrier goes", "the bar says what the tap does: %s", wordsOf(bar).c_str());
  CHECK(c.tapped(170, 50, 120) && ed.selected && ed.selected->kind == "collider" && ed.selected->record.at("l").number == 3, "a barrier of three metres there");
  // several: all off, all on
  std::vector<Thing> some = thingsNear(ed.world(), {}, 160, 100, 70);
  into = dom::el("div");
  c.many(into, some);
  CHECK(press(into, "act", "collAllOff"), "all off");
  size_t on = 0;
  for (const Thing& t : thingsNear(ed.world(), {}, 160, 100, 70)) on += hasCollision(ed.world(), t) ? 1 : 0;
  CHECK(on == 0, "none collides (%zu)", on);
  into = dom::el("div");
  c.many(into, thingsNear(ed.world(), {}, 160, 100, 70));
  CHECK(press(into, "act", "collAllOn"), "all on");
}

void words() {
  const std::string dir = "web/lang/editor/";
  if (!std::filesystem::exists(dir + "en.json")) return;
  for (const LangInfo& l : LANGS) {
    std::ifstream in(dir + l.code + ".json");
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(putTexts(l.code, json), "%s", l.code.c_str());
    for (const char* key : {"ed.layer.collision", "ed.coll.addBox", "ed.coll.addPost", "ed.coll.round", "ed.coll.hintBox", "ed.coll.allOff", "ed.kind.collider", "ed.step.collisionOff"}) {
      const std::string own = text(key, l.code);
      CHECK(own != key && (l.code == "en" || l.code == "fr" || own != text(key, "en")), "%s: %s is not translated", l.code.c_str(), key);
    }
  }
}

}  // namespace

int main() {
  switches();
  shapes();
  buildings();
  screen();
  words();
  if (failures) {
    std::printf("editor_collision_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_collision_test: ok");
  return 0;
}
