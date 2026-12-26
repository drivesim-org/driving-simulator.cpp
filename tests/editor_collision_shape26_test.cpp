// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A collision shape's size, typed and pulled (2.6.0, lane x – what lane s left of the user's request 12;
 * docs/EDITOR.md 5.8 "Collision"), on the small map of editor_things.h, looked at through what collides
 * (the SceneryCollider made of the patches' shapes, as Game::onTile makes it):
 *
 *  - the rows of a shape's sheet have a field one can type into: "2,35" (a comma or a point) makes the box 2.35 m
 *    wide – something stands in the way where nothing did; what is no number changes nothing; too much is held to
 *    the row's limits; −/+ are still there;
 *  - a corner of the selected box pulled with a finger: the corner across stays where it is, the box keeps its
 *    turn, the size and the middle follow; while it is pulled the Collision layer draws the shape as it would be,
 *    the corner in hand larger; lifted: one step, undone as one;
 *  - a post's rim pulled: it grows round its middle;
 *  - a drag that begins away from a corner, or with nothing selected, is the view's.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "core/js.h"
#include "editor/editor.h"
#include "editor/tools/collision.h"
#include "editor_things.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "physics/collision.h"
#include "ui/editor/collision.h"
#include "ui/editor/texts.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using dom::El;

namespace {

/** does something of the patches' shapes stand in the way of a small circle there? */
bool blocked(Place& p, double x, double z) {
  SceneryCollider c;
  // (kept until the collider is asked)
  std::vector<std::vector<float>> walls;
  walls.reserve(p.tiles->tiles.size());
  for (auto& [key, tile] : p.tiles->tiles) {
    const patch::TileCollision* coll = p.set->collision(key);
    if (!coll) continue;
    walls.emplace_back();
    std::vector<double> discs;
    shapePrims(*coll, walls.back(), discs);
    c.add({.key = key, .rings = nullptr, .ringCounts = nullptr, .ringSkip = nullptr, .segments = &walls.back(), .discs = discs});
  }
  return c.circleBlocked(x, 50, z, 0.1);
}

El rowOf(const El& into, const std::string& key) {
  for (const El& r : into.querySelectorAll(".ed-row"))
    if (r.dataset("key") == key) return r;
  return El();
}

void type(const El& field, const std::string& words) {
  field.value(words);
  dom::Event e;
  e.type = "change";
  dom::native::dispatch(field, e);
}

double member(const Editor& ed, const char* key) {
  if (!ed.selected) return -1;
  // (where it is: the thing's own place)
  if (std::string(key) == "x") return ed.selected->x;
  if (std::string(key) == "z") return ed.selected->z;
  return ed.selected->record.at(key).asNum();
}

void typed() {
  std::printf("  a size typed\n");
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  CollisionHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  h.reach = [] { return 0.5; };
  h.center = [] { return std::array<double, 2>{170, 120}; };
  CollisionUi c(h);
  ed.showLayer("collision", true);
  c.tool = "place";
  CHECK(c.tapped(170, 50, 120) && ed.selected && ed.selected->kind == "collider" && member(ed, "l") == 3 && member(ed, "w") == 0.4, "a barrier of 3 m × 0.4 m");
  // (as it is put: its length runs north–south, its width east–west)
  CHECK(blocked(p, 170.15, 120) && !blocked(p, 171.15, 120), "it stands in the way where it is, not a metre beside it");
  El into = dom::el("div");
  c.inspector(into, *ed.selected);
  El field = rowOf(into, "w") ? rowOf(into, "w").querySelector("input.ed-num") : El();
  CHECK(field && field.value() == "0.4" && field.getAttribute("inputmode") == "decimal", "the width's row has a field with the number (%s)", field ? field.value().c_str() : "-");
  CHECK(rowOf(into, "w").querySelectorAll(".ed-btn").size() == 2 && rowOf(into, "l").querySelector("input.ed-num") && rowOf(into, "h").querySelector("input.ed-num") &&
            rowOf(into, "up").querySelector("input.ed-num"),
        "−/+ are still there; length, height and the foot have fields too");
  const size_t steps = ed.session.cursor;
  if (field) type(field, "2,35");
  CHECK(member(ed, "w") == 2.35 && ed.session.cursor == steps + 1, "typed \"2,35\": 2.35 m wide, one step (%g)", member(ed, "w"));
  CHECK(blocked(p, 171.15, 120) && !blocked(p, 171.45, 120), "its side stands 1.175 m from its middle now, nothing beyond it");
  into = dom::el("div");
  c.inspector(into, *ed.selected);
  field = rowOf(into, "w").querySelector("input.ed-num");
  if (field) type(field, "wide");
  CHECK(member(ed, "w") == 2.35 && ed.session.cursor == steps + 1 && field && field.value() == "2.35", "what is no number changes nothing, the field says the size again");
  if (field) type(field, "2.35");
  CHECK(ed.session.cursor == steps + 1, "the same number: no step");
  if (field) type(field, "5000");
  CHECK(member(ed, "w") == 100, "too much: held to the row's limit (%g)", member(ed, "w"));
  CHECK(ed.undo() && member(ed, "w") == 2.35, "undone: 2.35 m again");
  into = dom::el("div");
  c.inspector(into, *ed.selected);
  field = rowOf(into, "h").querySelector("input.ed-num");
  if (field) type(field, "0.01");
  CHECK(member(ed, "h") == 0.25, "too little: the least the row allows (%g)", member(ed, "h"));
  into = dom::el("div");
  c.inspector(into, *ed.selected);
  rowOf(into, "l").querySelectorAll(".ed-btn")[1].click();
  CHECK(member(ed, "l") == 3.5, "+ steps as ever (%g)", member(ed, "l"));
}

void pulled() {
  std::printf("  a corner pulled\n");
  forgetDevice();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  CollisionHost h;
  h.editor = &ed;
  h.t = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  h.reach = [] { return 0.5; };
  h.center = [] { return std::array<double, 2>{170, 120}; };
  CollisionUi c(h);
  CHECK(!c.dragged(0, 171, 50, 118.5), "the layer is off: a drag is the view's");
  ed.showLayer("collision", true);
  patch::CollShape s;
  s.x = 170;
  s.z = 120;
  s.y = JS_NAN;
  s.w = 2;
  s.l = 3;
  s.h = 1.2;
  CHECK(addShape(ed, s) && ed.selected && ed.selected->kind == "collider", "a box of 3 m × 2 m, selected");
  patch::shapeFrom(ed.selected->record, s);
  const std::vector<double> was = shapeOutline(s);
  // (its corner at +length, +width – the first of its outline)
  CHECK(std::abs(was[0] - 171) < 0.01 && std::abs(was[1] - 118.5) < 0.01 && std::abs(was[4] - 169) < 0.01 && std::abs(was[5] - 121.5) < 0.01, "its corners (%g, %g) … (%g, %g)", was[0], was[1], was[4], was[5]);
  {
    bool corners = false;
    for (const ShellOutline& o : c.outlines()) corners = corners || (o.active && o.corners && o.xz.size() == 8);
    CHECK(corners, "the box in hand shows its corners");
  }
  CHECK(!c.dragged(0, 170, 50, 120), "a drag from its middle is the view's");
  CHECK(!c.dragged(1, 175, 50, 120) && !c.dragged(2, 175, 50, 120), "… and stays the view's");
  const size_t steps = ed.session.cursor;
  CHECK(c.dragged(0, 171.2, 50, 118.4) && c.corner == 0, "a drag from the corner is taken (corner %d)", c.corner);
  CHECK(c.dragged(1, 173, 50, 117.5) && c.pulled.l == 4 && c.pulled.w == 4 && c.pulled.x == 171 && c.pulled.z == 119.5, "pulled out: 4 m × 4 m round (171, 119.5) – %g × %g round (%g, %g)", c.pulled.l,
        c.pulled.w, c.pulled.x, c.pulled.z);
  CHECK(ed.session.cursor == steps && member(ed, "w") == 2, "nothing is changed while it is pulled");
  {
    const ShellOutline* shown = nullptr;
    const std::vector<ShellOutline> lines = c.outlines();
    for (const ShellOutline& o : lines)
      if (o.cls.find("pull") != std::string::npos) shown = &o;
    CHECK(shown && shown->corners && shown->mark == 0 && shown->xz.size() == 8 && std::abs(shown->xz[0] - 173) < 0.01 && std::abs(shown->xz[1] - 117.5) < 0.01, "the layer draws it as it would be, the corner in hand marked");
  }
  CHECK(!blocked(p, 172.5, 119), "nothing stands there yet");
  CHECK(c.dragged(2, 173, 50, 117.5) && c.corner == -1, "lifted");
  CHECK(ed.session.cursor == steps + 1 && member(ed, "w") == 4 && member(ed, "l") == 4 && std::abs(member(ed, "x") - 171) < 0.001 && std::abs(member(ed, "z") - 119.5) < 0.001, "one step: %g × %g at (%g, %g)",
        member(ed, "l"), member(ed, "w"), member(ed, "x"), member(ed, "z"));
  {
    patch::CollShape now;
    patch::shapeFrom(ed.selected->record, now);
    const std::vector<double> o = shapeOutline(now);
    CHECK(std::abs(o[4] - 169) < 0.011 && std::abs(o[5] - 121.5) < 0.011 && std::abs(o[0] - 173) < 0.011 && std::abs(o[1] - 117.5) < 0.011, "the corner across stayed, the pulled one is where the finger was");
  }
  CHECK(blocked(p, 172.95, 119) && blocked(p, 171, 117.55) && !blocked(p, 173.6, 119), "its sides stand where they were pulled to");
  CHECK(ed.undo() && member(ed, "w") == 2 && member(ed, "l") == 3 && !blocked(p, 172.95, 119), "undone as one");
  // pulled across the corner that stays: the box lies on the other side, never inside out
  CHECK(c.dragged(0, 171, 50, 118.5) && c.dragged(2, 168, 50, 122.5), "pulled across");
  CHECK(member(ed, "w") == 1 && member(ed, "l") == 1 && std::abs(member(ed, "x") - 168.5) < 0.001 && std::abs(member(ed, "z") - 122) < 0.001, "a box of 1 m × 1 m on the other side (%g × %g at %g, %g)", member(ed, "l"),
        member(ed, "w"), member(ed, "x"), member(ed, "z"));
  ed.undo();
  // a drag broken off changes nothing
  CHECK(c.dragged(0, 171, 50, 118.5) && c.dragged(1, 180, 50, 110) && c.dragged(3, 180, 50, 110) && c.corner == -1 && member(ed, "w") == 2, "broken off: as it was");

  // a turned box keeps its turn, the corner across stays
  {
    patch::CollShape t;
    t.x = 0;
    t.z = 0;
    t.yaw = 0.5;
    t.w = 2;
    t.l = 6;
    const std::vector<double> o = shapeOutline(t);
    const patch::CollShape q = CollisionUi::pullCorner(t, 1, o[2] + 1.3, o[3] - 0.7);
    const std::vector<double> n = shapeOutline(q);
    CHECK(q.yaw == 0.5 && std::abs(n[6] - o[6]) < 0.02 && std::abs(n[7] - o[7]) < 0.02 && std::abs(n[2] - (o[2] + 1.3)) < 0.02 && std::abs(n[3] - (o[3] - 0.7)) < 0.02,
          "turned by 0.5: the corner across (%g, %g → %g, %g) stays, the pulled one follows", o[6], o[7], n[6], n[7]);
  }

  // a post: its rim
  ed.select(std::nullopt);
  CHECK(!c.dragged(0, 150.15, 50, 120), "nothing selected: the view's");
  c.tool = "place";
  c.placeCyl = true;
  CHECK(c.tapped(150, 50, 120) && ed.selected && member(ed, "w") == 0.3, "a post of 0.3 m");
  CHECK(!blocked(p, 150.9, 120), "nothing 0.9 m from its middle");
  CHECK(c.dragged(0, 150.2, 50, 120) && c.corner == 4 && c.dragged(2, 151, 50, 120), "its rim pulled a metre out");
  CHECK(member(ed, "w") == 2 && std::abs(member(ed, "x") - 150) < 0.001, "2 m across, round the same middle (%g)", member(ed, "w"));
  CHECK(blocked(p, 150.9, 120), "it stands in the way there now");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  typed();
  pulled();
  if (failures) {
    std::printf("editor_collision_shape26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_collision_shape26_test: ok\n");
  return 0;
}
