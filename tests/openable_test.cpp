// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The things that open (2.6, lane g – game/openables.h, render/garages.h; docs/EDITOR.md 5.8.2), without a game:
 *
 *  - a tile's things: a double garage is two doors, a model with `op` one; a garage placed "open" is open;
 *  - a ray at a door means that door, a ray at the garage's side its nearest door, a ray past it nothing; the nearest
 *    to a place;
 *  - a toggle: the door moves – half a second on it is partly open, after its time open – and the picture moves with it
 *    (each kind of door: its lower edge rises, the leaves swing out);
 *  - the collisions follow: shut, a car in the doorway is stopped; partly open, still (its roof is higher than the
 *    door's edge), a low thing is not; open, the car is free – and stays stopped by the walls beside the door;
 *  - what was done is kept: the tile comes again – the door is as it was left; a replay's clock puts it as it was then;
 *  - playing together: a door another player moved moves here (`told`), one whose tile is not here stands so when it comes;
 *  - a model that opens: it turns round its hinge (the hinge stays where it is) or slides; its box for the collisions
 *    is where the picture is.
 */
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include "game/openables.h"
#include "patch/garage.h"
#include "patch/object3d.h"
#include "render/garages.h"
#include "physics/collision.h"
#include "world/assets.h"

using namespace fs;

namespace {

int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

const char* const GATE = "a-00000000000000000000d00a";
const double HALF_PI = 1.5707963267948966;

bool near(double a, double b, double eps = 1e-6) { return std::abs(a - b) <= eps; }

/** a double garage at (100, 50, 200), its doors looking north (−z); `open`: open when the game starts */
TileObject garage(const std::string& p, bool open) {
  TileObject o;
  o.k = "garage";
  o.x = 100;
  o.y = 50;
  o.z = 200;
  o.yaw = 0;
  o.p = p;
  o.op = patch::garageOpens(patch::garageFrom(p), open);
  return o;
}

/** a gate: a model 3 m wide, 1.2 m high, 10 cm thick, its origin at the middle of its foot – hinged at its left end */
TileObject gate() {
  TileObject o;
  o.k = "model";
  o.a = GATE;
  o.x = 150;
  o.y = 50;
  o.z = 200;
  ObjectOpens op;
  op.k = "swing";
  op.at = {-1.5, 0, 0};
  op.ax = {0, 1, 0};
  op.by = HALF_PI;
  op.t = 2;
  o.op = op;
  return o;
}

void collide(SceneryCollider& c, const Openables& all) {
  c.remove("open:t");
  std::vector<double> walls;
  all.walls("t", walls);
  c.add({.key = "open:t", .rings = nullptr, .ringCounts = nullptr, .ringSkip = nullptr, .segments = nullptr, .discs = {}, .tallWalls = walls, .tallPosts = {}});
}

void doors() {
  patch::AssetMeta m;
  m.id = GATE;
  m.kind = "model";
  m.name = "gate";
  m.box = {-1.5, 0, -0.05, 1.5, 1.2, 0.05};
  patch::Assets::get().put(m, nullptr, false);

  const patch::GarageSpec spec = patch::garageFrom("n=2");
  const double front = 200 + patch::garageFrontZ(spec), x0 = 100 + patch::garageDoorX(spec, 0), x1 = 100 + patch::garageDoorX(spec, 1);
  TileObject lamp;
  lamp.k = "lamp";
  lamp.x = 90;
  lamp.z = 190;
  Openables all;
  all.tile("t", {lamp, garage("n=2", false), gate()});
  CHECK(all.list.size() == 3, "two doors and a gate (%zu)", all.list.size());
  CHECK(!Openables::opens(lamp) && Openables::opens(gate()), "a lamp does not open, a gate does");
  CHECK(all.list[0].garage() && all.list[0].bay == 0 && all.list[1].bay == 1 && !all.list[2].garage() && all.list[0].thing == 0 && all.list[2].thing == 1, "which is which");
  CHECK(near(all.list[0].at[0], x0) && near(all.list[0].at[2], front) && near(all.list[0].at[1], 50), "a door's place (%.2f, %.2f)", all.list[0].at[0], all.list[0].at[2]);
  CHECK(!all.list[0].open && near(all.list[0].v, 0), "shut as placed");

  // --- a ray: at a door, at the garage's side, past it ---
  CHECK(all.pick({x0, 51, front - 10}, {0, 0, 1}) == 0, "a ray at the first door");
  CHECK(all.pick({x1, 51, front - 10}, {0, 0, 1}) == 1, "a ray at the second");
  CHECK(all.pick({100 + 30, 51, 201}, {-1, 0, 0}) == 1, "a ray at its east wall: the door nearest");
  CHECK(all.pick({x0, 70, 200}, {0, -1, 0}) == 0, "from above onto the roof over the first bay: its door");
  CHECK(all.pick({100, 51, front - 10}, {0, 0, -1}) == -1, "a ray the other way: nothing");
  CHECK(all.pick({150, 50.6, 190}, {0, 0, 1}) == 2, "a ray at the gate");
  CHECK(all.near(x0, 50, front - 2, 4) == 0 && all.near(x1 + 0.5, 50, front - 2, 4) == 1 && all.near(120, 50, 150, 4) == -1, "the nearest to a place");
  CHECK(all.near(x0, 60, front - 2, 4) == -1, "not from three storeys up");

  // --- the collisions: shut, a car in the doorway is stopped ---
  SceneryCollider coll;
  collide(coll, all);
  // (a car standing half in the first doorway, looking into the garage: yaw π – forward is +z)
  const double PI = 3.14159265358979323846;
  CHECK(coll.blocked(x0, 50, front, PI), "shut: the car is stopped in the doorway");
  CHECK(!coll.blocked(x0, 50, front - 6, PI), "before the garage: free");
  CHECK(coll.circleBlocked(x0, 50, front + 0.1, 0.35), "shut: nobody walks through");
  CHECK(!coll.blocked(x0, 50, 200, PI), "inside the bay, between its walls: free");
  CHECK(coll.blocked(x0 - 1.2, 50, 200, PI), "against the bay's side wall: stopped");

  // --- a toggle: it moves, the collisions follow ---
  CHECK(all.toggle(0, 10) && all.list[0].open && all.list[0].moving(), "toggled: it begins to open");
  std::vector<int> arrived;
  std::vector<int> moved = all.step(0.5, &arrived);
  CHECK(moved.size() == 1 && moved[0] == 0 && arrived.empty() && all.list[0].v > 0.1 && all.list[0].v < 0.5, "half a second on: partly open (%.2f)", all.list[0].v);
  collide(coll, all);
  CHECK(coll.blocked(x0, 50, front, PI), "partly open: the car's roof is higher than the door's edge");
  for (int i = 0; i < 40 && all.list[0].moving(); i++) all.step(0.1, &arrived);
  CHECK(near(all.list[0].v, 1) && arrived.size() == 1 && arrived[0] == 0, "after its time: open");
  CHECK(all.step(0.1).empty(), "at rest: nothing moves");
  collide(coll, all);
  CHECK(!coll.blocked(x0, 50, front, PI) && !coll.blocked(x0, 50, 200, PI), "open: the car drives in");
  CHECK(!coll.circleBlocked(x0, 50, front + 0.1, 0.35), "… and one walks in");
  CHECK(coll.blocked(x1, 50, front, PI), "the other door is still shut");
  CHECK(coll.blocked(x0 - 1.25, 50, front, PI), "beside the door: the wall");
  // (a truck is higher than the door: the wall over it stops it)
  coll.bodyHeight = 3.6;
  CHECK(coll.blocked(x0, 50, front, PI), "what is higher than the door does not fit");
  coll.bodyHeight = 1.6;
  // half open: what is lower than the door's edge passes (a door that goes straight up: a roller)
  {
    Openables r;
    r.tile("t", {garage("door=roller", false)});
    r.toggle(0, 0);
    r.step(r.list[0].t * 0.5);
    SceneryCollider c2;
    collide(c2, r);
    const double f1 = 200 + patch::garageFrontZ(patch::garageFrom("door=roller"));
    c2.bodyHeight = 0.9;
    CHECK(!c2.blocked(100, 50, f1, PI), "half open: something 0.9 m high passes under the door's edge (at %.2f m)", patch::garageDoorEdge(r.list[0].spec, r.list[0].v));
    c2.bodyHeight = 1.6;
    CHECK(c2.blocked(100, 50, f1, PI), "… a car does not yet");
  }

  // --- kept for the session; a replay ---
  all.toggle(1, 20);
  all.toggle(1, 30);
  all.tile("t", {lamp, garage("n=2", false), gate()});
  CHECK(all.list.size() == 3 && all.list[0].open && near(all.list[0].v, 1) && !all.list[1].open, "the tile came again: as it was left");
  all.showAt(5);
  CHECK(!all.list[0].open && !all.list[1].open, "a replay at 5 s: both shut");
  all.showAt(25);
  CHECK(all.list[0].open && all.list[1].open, "at 25 s: both open");
  all.showAt(std::numeric_limits<double>::infinity());
  CHECK(all.list[0].open && !all.list[1].open, "back in the drive: as it was left");
  // (placed "open" in the editor meanwhile: what was chosen against "shut" is forgotten)
  all.tile("t", {garage("n=2", true)});
  CHECK(all.list.size() == 2 && all.list[0].open && all.list[1].open && near(all.list[1].v, 1), "placed open: open");
  all.remove("t");
  CHECK(all.list.empty(), "the tile went");

  // --- playing together: another player's door (the world event "door") ---
  all.tile("t", {garage("n=2", false)});
  CHECK(all.list.size() == 2 && !all.list[0].open && !all.list[1].open, "placed shut again: shut");
  const std::string first = all.list[0].id, second = all.list[1].id;
  const size_t logged = all.log.size();
  CHECK(all.told(second, true, 40) && all.list[1].open && near(all.list[1].v, 0) && !all.list[0].open, "heard: the second begins to open, seen moving");
  CHECK(all.log.size() == logged + 1 && all.log.back().id == second && all.log.back().open, "… noted for a replay");
  CHECK(all.told(second, true, 41) && all.log.size() == logged + 1, "heard again as it is: nothing new");
  all.remove("t");
  CHECK(!all.told(first, true, 42), "the first's tile is not here: noted");
  all.tile("t", {garage("n=2", false)});
  CHECK(all.list.size() == 2 && all.list[0].open && near(all.list[0].v, 1) && all.list[1].open, "its tile came: open, as the other player left it");

  // --- 2.6.x lane editor: what a newcomer is told (the doors that differ from their record) ---
  {
    const auto of = [](const std::vector<std::pair<std::string, bool>>& c, const std::string& id) {
      int n = 0;
      for (const auto& [i, open] : c) n += i == id ? (open ? 1 : 10) : 0;
      return n;
    };
    const auto c = all.chosen();
    CHECK(of(c, first) == 1 && of(c, second) == 1, "both open, both told to a newcomer (%zu)", c.size());
    all.set(0, false, 50);
    const auto d = all.chosen();
    CHECK(of(d, first) == 0 && of(d, second) == 1, "the first shut again as its record says: only the second (%zu)", d.size());
    Openables late;
    CHECK(!late.told(second, true, 0), "a newcomer told before its tile came");
    late.tile("t", {garage("n=2", false)});
    CHECK(late.list.size() == 2 && !late.list[0].open && late.list[1].open && late.chosen().size() == 1, "… sees it as the host has it");
  }
  all.remove("t");
}

void pictures() {
  for (const std::string& kind : patch::garageDoorKinds())
    for (const std::string& roof : patch::garageRoofKinds()) {
      GarageModel g(garage("n=2;door=" + kind + ";roof=" + roof, false));
      CHECK(g.doors() == 2 && g.root->children.size() >= 5, "%s / %s: its parts (%zu)", kind.c_str(), roof.c_str(), g.root->children.size());
      const Vector3 shut = g.doorEdge(0);
      g.pose(0, 0.5);
      const Vector3 half = g.doorEdge(0);
      g.pose(0, 1);
      const Vector3 open = g.doorEdge(0);
      CHECK(near(g.shown(0), 1) && near(g.shown(1), 0), "one door open, the other shut");
      const double front = 200 + patch::garageFrontZ(g.spec);
      if (kind == "leaves") {
        CHECK(near(shut.y, 50, 0.01) && half.z < shut.z - 0.4 && open.z < half.z - 0.2 && open.z < front - 1, "%s: the leaf swings out before the garage (%.2f → %.2f → %.2f)", kind.c_str(), shut.z, half.z, open.z);
      } else {
        CHECK(near(shut.y, 50, 0.06) && half.y > shut.y + 0.4 && open.y > half.y + 0.3 && open.y > 50 + g.spec.dh - 0.35, "%s: the door's edge rises (%.2f → %.2f → %.2f)", kind.c_str(), shut.y, half.y, open.y);
      }
      // (the picture's edge and the collisions' agree while it goes up)
      if (kind == "roller" || kind == "up") CHECK(near(half.y - 50, patch::garageDoorEdge(g.spec, 0.5), 0.12), "%s: the picture's edge is the collisions' (%.2f, %.2f)", kind.c_str(), half.y - 50, patch::garageDoorEdge(g.spec, 0.5));
    }
  // placed open: drawn open
  GarageModel open(garage("", true));
  CHECK(open.doors() == 1 && near(open.shown(0), 1), "placed open: drawn open");
  // a door alone, for a house's wall
  GarageModel door(garage("body=0", false));
  CHECK(door.doors() == 1 && door.root->children.size() >= 3, "a door alone: frame, dark, panel");

  // a model that opens: round its hinge
  const TileObject g = gate();
  const std::shared_ptr<Group> nodePtr = make<Group>();
  Object3D& node = *nodePtr;
  poseOpening(node, g, 0);
  CHECK(near(node.position.x, 150) && near(node.position.z, 200) && near(node.position.y, 50), "shut: where it stands");
  poseOpening(node, g, 1);
  node.updateMatrixWorld(true);
  // the hinge (own −1.5, 0, 0) stays at 148.5; the free end (own +1.5) swung a quarter round it: to z = 197 (own x → −z)
  const Vector3 hinge = Vector3(-1.5, 0, 0).applyMatrix4(node.matrixWorld), end = Vector3(1.5, 0, 0).applyMatrix4(node.matrixWorld);
  CHECK(near(hinge.x, 148.5, 1e-6) && near(hinge.z, 200, 1e-6), "the hinge stays (%.3f, %.3f)", hinge.x, hinge.z);
  CHECK(near(end.x, 148.5, 1e-6) && near(end.z, 197, 1e-6), "the free end swung round it (%.3f, %.3f)", end.x, end.z);
  const TileObject now = openedObject(g, 1);
  const patch::ObjectBox box = patch::objectBox(now);
  CHECK(near(box.c[0], 148.5, 1e-6) && near(box.c[2], 198.5, 1e-6) && near(box.reach({0, 0, 1}), 1.5, 1e-6), "its box is where the picture is (%.3f, %.3f)", box.c[0], box.c[2]);
  // … and the collisions: shut it bars the way, open the way is free
  Openables all;
  all.tile("t", {g});
  SceneryCollider coll;
  collide(coll, all);
  CHECK(coll.circleBlocked(150.8, 50, 200.1, 0.3), "shut: the gate bars the way");
  all.toggle(0, 0);
  for (int i = 0; i < 30; i++) all.step(0.1);
  collide(coll, all);
  CHECK(!coll.circleBlocked(150.8, 50, 200.1, 0.3) && coll.circleBlocked(148.5, 50, 198.5, 0.3), "open: the way is free, the gate stands aside");
  // sliding: along its own x by its `by`
  TileObject slide = gate();
  slide.op->k = "slide";
  slide.op->ax = {1, 0, 0};
  slide.op->by = 3;
  slide.yaw = HALF_PI;
  poseOpening(node, slide, 1);
  CHECK(near(node.position.x, 150, 1e-6) && near(node.position.z, 197, 1e-6), "slid three metres along its own x (%.3f, %.3f)", node.position.x, node.position.z);
  const TileObject slid = openedObject(slide, 1);
  CHECK(near(slid.x, 150, 1e-6) && near(slid.z, 197, 1e-6), "… and so its record");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  doors();
  pictures();
  if (failures) {
    std::printf("openable_test: %d failed\n", failures);
    return 1;
  }
  std::puts("openable_test: ok");
  return 0;
}
