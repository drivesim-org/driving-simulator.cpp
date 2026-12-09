// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Several things together (2.6, lane p – editor/tools/group.h; docs/EDITOR.md 5.8.1), on the small made-up map of
 * editor_things.h with its two houses (240…260 east, 150…160 south):
 *
 *  - three crates and a tree moved by a typed offset – dx, dy up (the crates only: a tree stands on the ground), dz –
 *    as one step, undone as one; over a tile's edge (written as del + add);
 *  - turned round their middle by a quarter: their places go round it, the crates turn with it; made twice as large
 *    from their middle;
 *  - a named group: a tap on one selects all; a free name; single things again;
 *  - "all like this one" tells a crate from a window (both are of kind 'model');
 *  - a box selection's buildings and collision shapes; a house moved with the things selected – the window fixed to
 *    it goes along.
 */
#include <algorithm>
#include <cmath>
#include <string>

#include "editor/tools/attach.h"
#include "editor/tools/collision.h"
#include "editor/tools/group.h"
#include "editor/tools/object.h"
#include "editor_place3d.h"

using namespace fs;
using namespace fs::ed;
using namespace tmap;
using namespace p3d;

namespace {

const double P3D_PI = 3.14159265358979323846;

void group() {
  forgetDevice();
  tmap::built = true;
  models();
  patch::PatchStore store;
  Place p;
  Editor ed(p.host(&store));
  installAttach(ed);
  const PickWorld world = ed.world();
  std::vector<patch::Ref> refs;
  const auto now = [&] {
    std::vector<Thing> out;
    for (const patch::Ref& r : refs)
      if (std::optional<Thing> t = findThing(r, world)) out.push_back(std::move(*t));
    return out;
  };
  for (const auto& [x, z] : std::vector<std::pair<double, double>>{{120, 80}, {124, 80}, {120, 84}}) {
    CHECK(placeModel(ed, CRATE, x, z), "a crate at %.0f, %.0f", x, z);
    refs.push_back(ed.selected->ref);
  }
  CHECK(ed.add("tree", 124, 84), "a tree");
  refs.push_back(ed.selected->ref);
  CHECK(now().size() == 4, "three crates and a tree");

  // --- a typed offset ---
  {
    const std::array<double, 3> mid = middleOf(now());
    CHECK(near(mid[0], 122) && near(mid[2], 82) && near(mid[1], 50), "their middle: %.2f %.2f %.2f", mid[0], mid[1], mid[2]);
    const size_t cursor = ed.session.cursor;
    CHECK(offsetThings(ed, now(), 2.5, 0.75, -1) && ed.session.cursor == cursor + 1, "moved by 2.5, 0.75 up, −1: one step");
    const std::vector<Thing> moved = now();
    CHECK(moved.size() == 4 && near(moved[0].x, 122.5) && near(moved[0].z, 79) && near(moved[1].x, 126.5) && near(moved[2].z, 83) && near(moved[3].x, 126.5) && near(moved[3].z, 83), "each by the same way");
    CHECK(near(objectOf(moved[0]).dy.value_or(0), 0.75) && near(objectOf(moved[2]).dy.value_or(0), 0.75) && !moved[3].record.has("dy"), "the crates lifted, the tree on the ground");
    CHECK(ed.undo() && ed.session.cursor == cursor && near(now()[0].x, 120) && near(now()[3].z, 84) && !objectOf(now()[0]).dy, "undone as one");
    CHECK(!offsetThings(ed, now(), 0, 0, 0), "no way: nothing to do");
    // only up: nothing for the tree, a step for the crates
    CHECK(offsetThings(ed, now(), 0, 1, 0) && near(objectOf(now()[1]).dy.value_or(0), 1) && ed.undo(), "lifted only");
  }

  // --- turned round their middle ---
  {
    const std::vector<Thing> before = now();
    const std::array<double, 3> mid = middleOf(before);
    CHECK(turnThings(ed, before, 90), "turned a quarter");
    const std::vector<Thing> after = now();
    CHECK(after.size() == 4, "all there");
    for (size_t i = 0; i < after.size() && i < before.size(); i++) {
      const double rx = before[i].x - mid[0], rz = before[i].z - mid[2];
      // (anticlockwise seen from above: what was east of the middle is north of it now)
      CHECK(near(after[i].x, mid[0] + rz, 0.02) && near(after[i].z, mid[2] - rx, 0.02), "thing %zu went round the middle: %.2f %.2f", i, after[i].x, after[i].z);
    }
    CHECK(near(objectOf(after[0]).yaw.value_or(0), P3D_PI / 2, 1e-3) && !after[3].record.has("yaw"), "the crates turned with it; a tree has no way to look");
    const std::array<double, 3> still = middleOf(after);
    CHECK(near(still[0], mid[0], 0.02) && near(still[2], mid[2], 0.02), "the middle stays");
    CHECK(ed.undo(), "back");
  }

  // --- made larger from their middle ---
  {
    const std::vector<Thing> before = now();
    const std::array<double, 3> mid = middleOf(before);
    CHECK(scaleThings(ed, before, 2), "twice as large");
    const std::vector<Thing> after = now();
    for (size_t i = 0; i < after.size() && i < before.size(); i++)
      CHECK(near(after[i].x - mid[0], 2 * (before[i].x - mid[0]), 0.02) && near(after[i].z - mid[2], 2 * (before[i].z - mid[2]), 0.02), "thing %zu twice as far from the middle", i);
    CHECK(near(objectOf(after[0]).s.value_or(1), 2) && near(objectScale(objectOf(after[1]))[1], 2), "the crates twice their size");
    CHECK(!scaleThings(ed, after, 1) && !scaleThings(ed, after, 0), "no factor: nothing");
    CHECK(ed.undo() && near(now()[1].x, 124) && !objectOf(now()[1]).s, "back");
  }

  // --- over a tile's edge ---
  {
    CHECK(placeModel(ed, CRATE, 495, 100), "a crate near the tile's eastern edge");
    const Thing t = *ed.selected;
    const size_t west = p.west().header.objects.size(), east = p.east().header.objects.size();
    CHECK(offsetThings(ed, {t}, 10, 0.5, 0), "moved over the edge");
    CHECK(p.west().header.objects.size() == west - 1 && p.east().header.objects.size() == east + 1, "gone from the western tile, in the eastern");
    const TileObject& o = p.east().header.objects.back();
    CHECK(near(o.x, 505) && near(o.z, 100) && near(o.dy.value_or(0), 0.5) && o.a.value_or("") == CRATE, "there, lifted: %.2f %.2f", o.x, o.z);
    CHECK(ed.undo() && ed.undo(), "gone again");
  }

  // --- a named group ---
  {
    const std::vector<Thing> all = now();
    CHECK(freeGroupName(world, "Group") == "Group 1", "a free name");
    CHECK(nameGroup(ed, all, "stall"), "a group of that name");
    CHECK(groupOf(now()[0]) == "stall" && groupOf(now()[2]) == "stall" && groupOf(now()[3]).empty(), "the crates are of it; a tree cannot be");
    CHECK(groupMembers(world, "stall").size() == 3 && groupMembers(world, "other").empty(), "its three things");
    ed.others.clear();
    ed.select(now()[1]);
    CHECK(selectGroup(ed) && ed.selectedCount() == 3 && patch::sameThing(ed.selected->ref, refs[1]), "one selected: all of them are, that one first");
    CHECK(!selectGroup(ed), "they are selected already");
    CHECK(!nameGroup(ed, {now()[0], now()[1], now()[2]}, "stall"), "they have that name");
    CHECK(freeGroupName(world, "stall") == "stall 1" && nameGroup(ed, {now()[0]}, "Group 1") && freeGroupName(world, "Group") == "Group 2", "the next free name");
    CHECK(nameGroup(ed, now(), "") && groupOf(now()[0]).empty() && groupMembers(world, "stall").empty(), "single things again");
    ed.others.clear();
    ed.select(now()[1]);
    CHECK(!selectGroup(ed), "no group: only itself");
  }

  // --- all like this one ---
  {
    CHECK(placeModel(ed, WINDOW, 130, 80), "a window among the crates");
    refs.push_back(ed.selected->ref);
    const std::vector<Thing> like = thingsLike(world, now()[0]);
    CHECK(like.size() == 3, "three crates like this one, the window not (%zu)", like.size());
    CHECK(thingsLike(world, *ed.selected).size() == 1 && likeness(*ed.selected) != likeness(now()[0]), "the window is like itself only");
  }

  // --- buildings and collision shapes in a box; a house moved with what is selected ---
  {
    const std::vector<double> box{235, 145, 265, 145, 265, 165, 235, 165};
    std::vector<Thing> solids = solidsInArea(world, box);
    CHECK(solids.size() == 2 && solids[0].kind == "building" && solids[1].kind == "building", "the two houses in the box (%zu)", solids.size());
    patch::CollShape s;
    s.x = 245;
    s.z = 147;
    s.y = JS_NAN;
    s.w = 0.4;
    s.l = 3;
    CHECK(addShape(ed, s) && solidsInArea(world, box).size() == 3, "and a barrier put there");
    CHECK(solidsInArea(world, {0, 0, 10, 0, 10, 10, 0, 10}).empty(), "none in an empty corner");
    // the western house, a window fixed to it, the barrier and a crate: moved 3 m north together
    const std::optional<WallHit> hit = pickWall(Vector3(245, 54.5, 140), Vector3(0, 0, 1), world);
    CHECK(hit.has_value(), "the wall");
    if (!hit) return;
    const patch::Ref window = refs.back();
    ed.others.clear();
    ed.select(findThing(window, world));
    CHECK(ed.selected && attachToWall(ed, *hit), "the window fixed to the house");
    std::vector<Thing> together;
    for (const Thing& t : solidsInArea(world, box))
      if (t.kind == "collider" || (t.kind == "building" && t.ref.n == 0)) together.push_back(t);
    together.push_back(now()[0]);
    CHECK(together.size() == 3, "a house, a barrier, a crate");
    const size_t cursor = ed.session.cursor;
    CHECK(offsetThings(ed, together, 0, 0, -3) && ed.session.cursor == cursor + 1, "moved together: one step");
    const std::optional<BuildingSpec> spec = buildingSpecOf(world, hit->building.ref);
    double north = 1e300;
    if (spec)
      for (size_t i = 1; i < spec->p.size(); i += 2) north = std::min(north, spec->p[i]);
    CHECK(spec && near(north, 147), "the house stands 3 m further north (%.2f)", north);
    CHECK(near(now()[0].z, 77), "the crate too");
    bool barrier = false;
    for (const Thing& t : solidsInArea(world, {235, 140, 265, 140, 265, 165, 235, 165}))
      if (t.kind == "collider") barrier = near(t.z, 144);
    CHECK(barrier, "and the barrier");
    const std::optional<Thing> win = findThing(window, world);
    CHECK(win && near(objectOf(*win).z, 146.95), "the window went with its house (%.2f)", win ? objectOf(*win).z : 0);
    CHECK(ed.undo() && ed.session.cursor == cursor, "undone as one");
    const std::optional<Thing> back = findThing(window, world);
    CHECK(back && near(objectOf(*back).z, 149.95), "the window on the wall where it was");
  }
  tmap::built = false;
}

}  // namespace

int main() {
  group();
  if (tmap::failures) {
    std::printf("editor_group_test: %d failure(s)\n", tmap::failures);
    return 1;
  }
  std::puts("editor_group_test: ok");
  return 0;
}
