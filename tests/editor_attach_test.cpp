// SPDX-License-Identifier: AGPL-3.0-only
/**
 * "Attach to" and the exact place (2.6, lane p – editor/tools/attach.h, place3d.h; docs/EDITOR.md 5.8.1), on the small
 * made-up map of editor_things.h, whose western tile has two houses wall to wall (240…250 and 250…260 east, 150…160
 * south, 6 m to a flat roof, on ground at 50 m):
 *
 *  - a ray into the northern wall of the western house: the wall, where on it, its normal, its storey;
 *  - a window model put down in front of the house and fixed to that wall in one step: turned to look out of it, its
 *    back flush on it, at the sill of the upper storey, in the middle of the wall; where it is drawn (the renderer's
 *    object: place, turn, size) and where it collides (up there – not on the pavement below);
 *  - nudged by a centimetre typed, along the wall; off the wall; lifted by a typed height; tipped; sized along one axis;
 *    a place copied and pasted;
 *  - a second window beside it clings to the first one's edge and height;
 *  - the house moved and turned: the windows go with it in the same step, undone with it;
 *  - on the ground again; on top of a crate, which is moved – the thing on it goes along; on the roof;
 *  - the patch in another game: the window where it was, with its anchor.
 */
#include <algorithm>
#include <cmath>
#include <string>

#include "editor/pick.h"
#include "editor/tools/attach.h"
#include "editor/tools/building.h"
#include "editor/tools/collision.h"
#include "editor/tools/facade.h"
#include "editor/tools/object.h"
#include "editor_place3d.h"
#include "patch/assets.h"
#include "render/props.h"
#include "physics/collision.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using namespace p3d;

namespace {


/** the renderer's objects of a tile that are models (render/props.cpp names them) */
std::vector<ObjectPtr> drawnModels(LoadedTile& tile) {
  PropRenderer props;
  // (a group of its own: what the game's renderer hangs into the tile's)
  const size_t before = tile.group->children.size();
  props.add(tile);
  std::vector<ObjectPtr> out;
  if (tile.group->children.size() > before)
    for (const ObjectPtr& c : tile.group->children.back()->children)
      if (c->name == "objects:model") out.push_back(c);
  props.remove(tile);
  if (tile.group->children.size() > before) {
    const ObjectPtr made = tile.group->children.back();
    tile.group->remove(made);
  }
  return out;
}

/** is somebody on foot at a place and height in the way of the tile's model boxes? */
bool inTheWay(LoadedTile& tile, double x, double y, double z) {
  patch::TileCollision models;
  for (const TileObject& o : tile.header.objects) {
    patch::CollShape box;
    if (patch::modelShape(o, box)) models.shapes.push_back(box);
  }
  std::vector<float> walls;
  std::vector<double> discs;
  shapePrims(models, walls, discs);
  SceneryCollider collider;
  collider.add({.key = tile.key, .rings = nullptr, .ringCounts = nullptr, .ringSkip = nullptr, .segments = &walls, .discs = discs});
  return collider.circleBlocked(x, y, z, 0.3);
}

void attach() {
  forgetDevice();
  tmap::built = true;
  models();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  installAttach(ed);
  LoadedTile& w = p.west();
  const PickWorld world = ed.world();

  // --- the wall a ray meets: the northern wall of the western house, from the street side, 4.5 m up ---
  const std::optional<WallHit> hit = pickWall(Vector3(245, 54.5, 140), Vector3(0, 0, 1), world);
  CHECK(hit.has_value(), "a ray into the house meets a wall");
  if (!hit) return;
  CHECK(hit->building.kind == "building" && hit->building.ref.n == 0 && hit->walls == 4, "of the western house (%d of %d walls)", hit->wall, hit->walls);
  CHECK(near(hit->len, 10) && near(hit->height, 6, 0.1) && near(hit->foot, 50, 0.05), "10 m long, 6 m high, its foot at 50 m: %.2f %.2f %.2f", hit->len, hit->height, hit->foot);
  CHECK(near(hit->nx, 0) && near(hit->nz, -1) && near(hit->z, 150, 0.05) && near(hit->x, 245, 0.05), "it looks north; met at %.2f, %.2f (normal %.2f, %.2f)", hit->x, hit->z, hit->nx, hit->nz);
  CHECK(near(hit->u, 5, 0.05) && near(hit->v, 4.5, 0.05) && hit->storey == 1, "5 m along, 4.5 m up, on the upper storey (%.2f, %.2f, %d)", hit->u, hit->v, hit->storey);
  CHECK(!pickWall(Vector3(245, 54.5, 140), Vector3(0, 0, -1), world), "a ray the other way meets none");
  {
    // the same place by its numbers
    const std::optional<WallHit> named = wallPlace(world, hit->building.ref, hit->wall, 5, 4.5);
    CHECK(named && near(named->x, hit->x) && near(named->z, hit->z) && near(named->y, 54.5) && near(named->yaw, hit->yaw, 1e-6), "the wall named by its number");
    CHECK(!wallPlace(world, hit->building.ref, 9, 1, 1), "no ninth wall");
  }

  // --- a window put down on the pavement, then fixed to the wall: one step ---
  CHECK(placeModel(ed, WINDOW, 245, 140) && ed.selected && ed.selected->record.at("k").asStr() == "model", "a window put down");
  const size_t before = ed.session.cursor;
  CHECK(attachToWallSnapped(ed, *hit) && ed.session.cursor == before + 1, "fixed to the wall: one step");
  TileObject o = selectedObject(ed);
  // (the place tapped is where its middle goes: 4.5 m − 0.7 m = 3.8 m, the sill of the upper storey; the wall's middle)
  CHECK(o.on && o.on->k == "wall" && o.on->w == hit->wall && near(o.on->u, 5) && near(o.on->v, 3.8) && near(o.on->d, 0), "its anchor: wall %d, %.2f along, %.2f up", o.on ? o.on->w : -1, o.on ? o.on->u : 0,
        o.on ? o.on->v : 0);
  CHECK(near(o.x, 245) && near(o.z, 149.95) && near(o.y, 50) && near(o.dy.value_or(0), 3.8) && near(std::cos(o.yaw.value_or(0)), -1, 1e-3), "flush on the wall, looking north: %.2f %.2f, %.2f up, yaw %.3f", o.x, o.z,
        o.dy.value_or(0), o.yaw.value_or(0));
  {
    // its back face lies in the wall's plane, its front 10 cm before it
    const patch::ObjectBox box = patch::objectBox(o);
    CHECK(near(box.c[2] + box.reach({0, 0, 1}), 150) && near(box.c[2] - box.reach({0, 0, 1}), 149.9) && near(box.lo(), 53.8) && near(box.hi(), 55.2), "its back on the wall (%.3f … %.3f)",
          box.c[2] - box.reach({0, 0, 1}), box.c[2] + box.reach({0, 0, 1}));
  }
  // the house's own window behind it is not drawn any more (lane b's blank, in the same step): the rectangle is there
  {
    const std::optional<std::array<double, 4>> r = wallRectOf(o);
    CHECK(r && near((*r)[0], 4.4) && near((*r)[1], 5.6) && near((*r)[2], 3.8) && near((*r)[3], 5.2), "what it covers of the wall");
    if (r) {
      const size_t wall = static_cast<size_t>(hit->wall);
      CHECK(!blankFacadeOp(ed, hit->building.ref, wall, (*r)[0], (*r)[1], (*r)[2], (*r)[3]).has_value(), "the wall is plain there already");
      CHECK(unblankFacadeOp(ed, hit->building.ref, wall, (*r)[0], (*r)[1], (*r)[2], (*r)[3]).has_value(), "… and could be given back");
    }
  }
  // drawn there
  {
    const std::vector<ObjectPtr> drawn = drawnModels(w);
    CHECK(drawn.size() == 1, "one model drawn (%zu)", drawn.size());
    if (drawn.size() == 1) {
      const Object3D& m = *drawn[0];
      Vector3 front(0, 0, 1);
      front.applyQuaternion(m.quaternion);
      CHECK(near(m.position.x, 245) && near(m.position.y, 53.8) && near(m.position.z, 149.95), "drawn at %.2f %.2f %.2f", m.position.x, m.position.y, m.position.z);
      CHECK(near(front.x, 0, 1e-3) && near(front.z, -1, 1e-3) && near(front.y, 0, 1e-3), "its front looks out of the wall");
    }
  }
  // it collides up there, and is in nobody's way below
  CHECK(inTheWay(w, 245, 53.8, 149.8) && !inTheWay(w, 245, 50, 149.8), "in the way at its height, not on the pavement");
  // a tap meets it where it hangs (a ray from the street at its height); the same ray lower meets the house
  ed.select(std::nullopt);
  CHECK(ed.tap(Vector3(245, 54.4, 140), Vector3(0, 0, 1)) && ed.selected && ed.selected->kind == "object", "a tap at its height selects it");
  CHECK(ed.tap(Vector3(245, 51.5, 140), Vector3(0, 0, 1)) && ed.selected && ed.selected->kind == "building", "below it: the house");
  CHECK(ed.tap(Vector3(245, 54.4, 140), Vector3(0, 0, 1)) && ed.selected->kind == "object", "the window again");

  // --- the exact place: typed values ---
  {
    const Place3d onWall = placeIn(ed, *ed.selected, PlaceFrame::Wall);
    CHECK(onWall.frame == PlaceFrame::Wall && near(onWall.at[0], 5) && near(onWall.at[1], 3.8) && near(onWall.at[2], 0), "relative to the wall: 5 m along, 3.8 m up, on it");
    const Place3d onMap = placeIn(ed, *ed.selected, PlaceFrame::Map);
    CHECK(near(onMap.at[0], 245) && near(onMap.at[1], 53.8) && near(onMap.at[2], 149.95) && near(onMap.turn[0], 180, 0.1), "on the map: %.2f, at %.2f m, %.2f, %.1f°", onMap.at[0], onMap.at[1], onMap.at[2], onMap.turn[0]);
    const Place3d onGround = placeIn(ed, *ed.selected, PlaceFrame::Ground);
    CHECK(near(onGround.at[1], 3.8) && near(onGround.at[2], 149.95), "above the ground: 3.8 m");
  }
  // a centimetre along the wall
  CHECK(setPlaceValue(ed, PlaceFrame::Wall, 0, 5.01), "5.01 m along the wall, typed");
  o = selectedObject(ed);
  CHECK(o.on && near(o.on->u, 5.01, 1e-6) && near(std::abs(o.x - 245), 0.01, 1e-6) && near(o.z, 149.95, 1e-6), "moved by one centimetre: x %.3f", o.x);
  CHECK(setPlaceValue(ed, PlaceFrame::Wall, 0, 5) && near(selectedObject(ed).x, 245, 1e-6), "and back");
  // 30 cm higher; 5 cm off the wall
  CHECK(setPlaceValue(ed, PlaceFrame::Wall, 1, 4.1) && near(selectedObject(ed).dy.value_or(0), 4.1, 1e-6), "4.1 m up the wall");
  CHECK(setPlaceValue(ed, PlaceFrame::Wall, 2, 0.05) && near(selectedObject(ed).z, 149.9, 1e-6) && near(selectedObject(ed).on->d, 0.05, 1e-6), "5 cm off the wall");
  CHECK(setWallDepth(ed, 0) && setPlaceValue(ed, PlaceFrame::Wall, 1, 3.8), "flush again, at the sill");
  // its size along its own x: twice as wide – still flush, still at its place
  CHECK(setPlaceValue(ed, PlaceFrame::Map, 6, 2) && near(selectedObject(ed).sx.value_or(1), 2, 1e-6), "twice as wide");
  {
    const patch::ObjectBox box = patch::objectBox(selectedObject(ed));
    CHECK(near(box.reach({1, 0, 0}), 1.2) && near(box.reach({0, 1, 0}), 0.7), "2.4 m wide, as high as before");
  }
  CHECK(setPlaceValue(ed, PlaceFrame::Map, 6, 1) && !selectedObject(ed).sx, "as imported again");
  CHECK(!setPlaceValue(ed, PlaceFrame::Map, 6, 0) && !setPlaceValue(ed, PlaceFrame::Map, 7, -1), "no size of nothing");

  // --- a second window clings to the first: edge on edge, at its height ---
  const patch::Ref first = ed.selected->ref;
  CHECK(placeModel(ed, WINDOW, 248, 140), "another window");
  {
    // (tapped 1.3 m beside the first one's middle and a little lower: within reach of "edge on edge" – 1.2 m – and of its height)
    const std::optional<WallHit> beside = wallPlace(world, hit->building.ref, hit->wall, 6.3, 4.4);
    WallSnap toOthers;
    toOthers.grid = false;
    CHECK(beside && attachToWallSnapped(ed, *beside, 0, toOthers), "fixed beside the first");
    const TileObject second = selectedObject(ed);
    CHECK(second.on && near(std::abs(second.on->u - 5), 1.2, 1e-3) && near(second.on->v, 3.8, 1e-3), "edge on edge, level with it: %.2f along, %.2f up", second.on ? second.on->u : 0, second.on ? second.on->v : 0);
    CHECK(near(std::abs(second.x - 245), 1.2) && near(second.z, 149.95), "1.2 m beside it on the wall");
    CHECK(attachedTo(world, hit->building.ref).size() == 2, "two things fixed to the house");
  }

  // --- the house moved: its windows go with it, in the same step ---
  {
    CHECK(ed.tap(above(245, 155), DOWN) && ed.selected->kind == "building", "the house selected");
    const size_t cursor = ed.session.cursor;
    CHECK(moveBuilding(ed, 0, -5) && ed.session.cursor == cursor + 1, "moved 5 m north: one step");
    const std::optional<Thing> win = findThing(first, world);
    CHECK(win.has_value(), "the first window is there");
    if (win) {
      const TileObject moved = objectOf(*win);
      CHECK(near(moved.z, 144.95) && near(moved.x, 245) && near(moved.dy.value_or(0), 3.8) && moved.on && moved.on->w == hit->wall, "on the wall where it stands now: %.2f %.2f", moved.x, moved.z);
    }
    for (const TileObject& m : modelsIn(p)) CHECK(near(m.z, 144.95), "every window went along (%.2f)", m.z);
    CHECK(ed.undo() && ed.session.cursor == cursor, "undone as one");
    for (const TileObject& m : modelsIn(p)) CHECK(near(m.z, 149.95), "the windows back with the house (%.2f)", m.z);
    CHECK(ed.redo(), "done again");
    // turned by a quarter: the wall looks another way, and so do they
    CHECK(ed.tap(above(245, 150), DOWN) && ed.selected->kind == "building" && turnBuilding(ed, 90), "the house turned a quarter");
    const std::optional<Thing> turned = findThing(first, world);
    CHECK(turned.has_value(), "the window is there");
    if (turned) {
      const TileObject t = objectOf(*turned);
      const std::optional<WallHit> at = wallPlace(world, hit->building.ref, t.on ? t.on->w : -1, t.on ? t.on->u : 0, t.on ? t.on->v : 0);
      CHECK(at && near(std::abs(at->nx), 1, 1e-3) && near(std::sin(t.yaw.value_or(0)), at->nx, 1e-3) && near(std::cos(t.yaw.value_or(0)), at->nz, 1e-3), "it looks out of the turned wall");
      CHECK(at && near(std::hypot(t.x - at->x, t.z - at->z), 0.05, 0.02), "its back on it");
    }
    CHECK(ed.undo() && ed.undo(), "the house where it was");
  }

  // --- on the ground again; on top of a thing; on the roof ---
  {
    CHECK(findThing(first, world).has_value(), "the first window");
    ed.select(findThing(first, world));
    const std::optional<std::array<double, 4>> covered = wallRectOf(selectedObject(ed));
    const size_t steps = ed.session.cursor;
    CHECK(detach(ed) && !selectedObject(ed).on && !selectedObject(ed).dy && near(selectedObject(ed).y, 50), "to the ground: free, at the wall's foot");
    CHECK(ed.session.cursor == steps + 1 && covered && !unblankFacadeOp(ed, hit->building.ref, static_cast<size_t>(hit->wall), (*covered)[0], (*covered)[1], (*covered)[2], (*covered)[3]).has_value(),
          "in the same step the house has its own window there again");
    CHECK(ed.undo(), "undone");
    ed.select(findThing(first, world));
    CHECK(selectedObject(ed).on.has_value(), "fixed again");
    // a crate on the pavement, the window put on it
    CHECK(placeModel(ed, CRATE, 120, 80), "a crate");
    const Thing crate = *ed.selected;
    ed.select(findThing(first, world));
    CHECK(attachOnTop(ed, crate), "the window on the crate");
    TileObject on = selectedObject(ed);
    CHECK(on.on && on.on->k == "top" && near(on.x, 120) && near(on.z, 80) && near(on.dy.value_or(0), 1), "over its middle, a metre up (%.2f %.2f %.2f)", on.x, on.z, on.dy.value_or(0));
    // the crate goes 4 m east and half a metre up: what stands on it goes along
    ed.select(findThing(crate.ref, world));
    Json v = Json::makeObject();
    v.set("x", Json(124));
    v.set("dy", Json(0.5));
    CHECK(ed.place(v), "the crate moved and lifted");
    const std::optional<Thing> win = findThing(first, world);
    CHECK(win && near(objectOf(*win).x, 124) && near(objectOf(*win).dy.value_or(0), 1.5), "the window with it (%.2f, %.2f up)", win ? objectOf(*win).x : 0, win ? objectOf(*win).dy.value_or(0) : 0);
    // onto the roof of the house, 2 m in from its north-west corner
    ed.select(win);
    CHECK(ed.selected && attachToRoof(ed, hit->building, 242, 152), "onto the roof");
    on = selectedObject(ed);
    CHECK(on.on && on.on->k == "roof" && near(on.x, 242) && near(on.z, 152) && near(on.dy.value_or(0), 6, 0.1), "on the roof: %.2f %.2f, %.2f up", on.x, on.z, on.dy.value_or(0));
  }

  // --- a place copied and given to another thing ---
  {
    CHECK(copyPlace(ed) && hasPlaceCopy(ed), "its place copied");
    CHECK(placeModel(ed, CRATE, 130, 90) && pastePlace(ed, false, true, false), "a crate takes its turn only");
    CHECK(near(selectedObject(ed).x, 130) && near(std::cos(selectedObject(ed).yaw.value_or(0)), -1, 1e-3) && !selectedObject(ed).dy, "turned as the window, where it was");
    CHECK(pastePlace(ed) && near(selectedObject(ed).x, 242) && near(selectedObject(ed).dy.value_or(0), 6, 0.1), "and its whole place");
    CHECK(ed.undo() && ed.undo() && ed.undo(), "the crate gone again");
  }

  // --- the patch in another game ---
  {
    ed.select(findThing(first, world));
    CHECK(ed.selected && detach(ed), "free");
    const std::optional<WallHit> again = wallPlace(world, hit->building.ref, hit->wall, 5, 3.8);
    CHECK(again && attachToWall(ed, *again, 0.02), "fixed at 5 m, 3.8 m, 2 cm off the wall");
    const std::shared_ptr<patch::PatchDoc> doc = ed.session.doc(true, "test");
    const std::string text = patch::patchText(*doc);
    CHECK(text.find("\"on\":{\"k\":\"wall\"") != std::string::npos && text.find("\"dy\":3.8") != std::string::npos, "the patch says the anchor and the height");
    patch::PatchDoc back;
    CHECK(patch::parsePatch(text, back), "the patch read again");
    auto set = std::make_shared<patch::PatchSet>();
    set->add(std::make_shared<patch::PatchDoc>(back), true);
    Place q(set);
    bool found = false;
    for (const TileObject& m : modelsIn(q))
      if (m.a.value_or("") == WINDOW && m.on && m.on->k == "wall" && near(m.on->u, 5)) {
        found = true;
        CHECK(near(m.x, 245) && near(m.z, 149.93) && near(m.dy.value_or(0), 3.8) && near(m.y, 50) && near(m.on->d, 0.02), "where it was: %.2f %.2f, %.2f up", m.x, m.z, m.dy.value_or(0));
        CHECK(drawnModels(q.west()).size() >= 1, "and drawn");
      }
    CHECK(found, "the window is in the other game's tile");
  }
  tmap::built = false;
}

}  // namespace

int main() {
  attach();
  if (tmap::failures) {
    std::printf("editor_attach_test: %d failure(s)\n", tmap::failures);
    return 1;
  }
  std::puts("editor_attach_test: ok");
  return 0;
}
