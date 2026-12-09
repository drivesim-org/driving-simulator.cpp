// SPDX-License-Identifier: AGPL-3.0-only
// LINK: patch world core platform geo
/**
 * Bulk filling and the garage's record (2.6, lane g – patch/fillset.h, patch/garage.h; docs/EDITOR.md 5.8.2):
 *
 *  - a filling: the same record gives the same things (the same seed → the same things), another seed others; no two
 *    of its things reach into each other or come nearer than the gap, none reaches out of the outline or through the
 *    ceiling; stacked, things lie on each other – each on something its middle is over; "tops" puts things only onto
 *    what stood there; what stood there is not reached into;
 *  - the operation: written and read back unchanged; the applier makes its things in every tile its outline reaches
 *    into (each thing once), names them "<patch>:<id>#<i>" – one of them changed and one taken away by later
 *    operations –, and a `del` of the filling takes all of them away;
 *  - a garage: its text and back, its sizes, its walls with the doors' openings, a door's wall as it opens.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "core/geom.h"
#include "patch/apply.h"
#include "patch/fillset.h"
#include "patch/garage.h"
#include "patch/object3d.h"
#include "world/assets.h"
#include "world/grid.h"

using namespace fs;
using namespace fs::patch;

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

const char* const BUILD = "2026-11-12T10:00:00.000Z";
const char* const CRATE = "a-0000000000000000000000c1";
const char* const BARREL = "a-0000000000000000000000b2";
const char* const CHAIR = "a-0000000000000000000000c3";

bool near(double a, double b, double eps = 1e-6) { return std::abs(a - b) <= eps; }

/** a room of 6 × 5 m at (100 … 106, 200 … 205), its floor at 50 m, 2.4 m high */
FillSet room() {
  FillSet f;
  f.items = {FillItem{CRATE, 2, {-0.4, 0, -0.3, 0.4, 0.5, 0.3}}, FillItem{BARREL, 1, {-0.3, 0, -0.3, 0.3, 0.9, 0.3}}, FillItem{CHAIR, 1, {-0.25, 0, -0.25, 0.25, 0.8, 0.25}}};
  f.count = 40;
  f.seed = 7;
  f.outline = {100, 200, 106, 200, 106, 205, 100, 205};
  f.y = 50;
  f.h = 2.4;
  f.gap = 0.05;
  return f;
}

std::array<Vec3, 8> cornersOf(const ObjectBox& b) {
  std::array<Vec3, 8> out{};
  size_t n = 0;
  for (const double sx : {-1.0, 1.0})
    for (const double sy : {-1.0, 1.0})
      for (const double sz : {-1.0, 1.0}) {
        Vec3 p = b.c;
        for (size_t k = 0; k < 3; k++) p[k] += b.axis[0][k] * b.h[0] * sx + b.axis[1][k] * b.h[1] * sy + b.axis[2][k] * b.h[2] * sz;
        out[n++] = p;
      }
  return out;
}

/** how many pairs of a filling's things come nearer than `gap`, and how many of its things reach out of the volume */
void judge(const FillSet& f, const std::vector<TileObject>& things, int& nearPairs, int& outside) {
  nearPairs = outside = 0;
  std::vector<ObjectBox> boxes;
  for (const TileObject& o : things) boxes.push_back(fillBox(f, o));
  for (size_t i = 0; i < boxes.size(); i++) {
    for (size_t j = i + 1; j < boxes.size(); j++)
      if (boxesTooNear(boxes[i], boxes[j], {f.gap - 0.011, 0, f.gap - 0.011})) nearPairs++;
    bool out = false;
    for (const Vec3& c : cornersOf(boxes[i])) out = out || !pointInRing(c[0], c[2], f.outline) || c[1] < f.y - 0.011 || (f.h > 0 && c[1] > f.y + f.h + 0.001);
    if (out) outside++;
    for (const ObjectBox& ob : f.obstacles)
      if (boxesTooNear(boxes[i], ob)) nearPairs++;
  }
}

void expanding() {
  const FillSet f = room();
  const std::vector<TileObject> a = expandFill(f, "p-1:f1"), b = expandFill(f, "p-1:f1");
  CHECK(a.size() == 40, "forty things fit into 30 m² (%zu)", a.size());
  CHECK(jsonText(a) == jsonText(b), "the same record: the same things");
  FillSet other = f;
  other.seed = 8;
  CHECK(jsonText(expandFill(other, "p-1:f1")) != jsonText(a), "another seed: other things");
  int nearPairs = 0, outside = 0;
  judge(f, a, nearPairs, outside);
  CHECK(nearPairs == 0, "none nearer than the gap to another (%d pairs)", nearPairs);
  CHECK(outside == 0, "none out of the room (%d)", outside);
  std::set<std::string> kinds;
  int lifted = 0;
  for (const TileObject& o : a) {
    kinds.insert(o.a.value_or(""));
    CHECK(o.k == "model" && o.f.value_or("") == "p-1:f1" && near(o.y, 50), "a model of the filling, on the floor's height");
    if (o.dy.value_or(0) > 0.05) lifted++;
  }
  CHECK(kinds.size() == 3, "all three models drawn (%zu)", kinds.size());
  CHECK(lifted == 0, "on the floor: none lifted (%d)", lifted);

  // more than fit side by side: on the floor fewer come; stacked they lie on each other
  FillSet many = f;
  many.count = 150;
  const size_t flat = expandFill(many, "x").size();
  many.on = "stack";
  const std::vector<TileObject> piled = expandFill(many, "x");
  int high = 0;
  for (const TileObject& o : piled) high += o.dy.value_or(0) > 0.3 ? 1 : 0;
  CHECK(flat < 150 && piled.size() > flat && high > 5, "stacked: more than fit on the floor (%zu on it, %zu stacked, %d of them on others)", flat, piled.size(), high);
  judge(many, piled, nearPairs, outside);
  CHECK(nearPairs == 0 && outside == 0, "stacked: none in another, none through a wall or the ceiling (%d, %d)", nearPairs, outside);
  // each stacked thing rests on one below it: its lowest point is the top of something its middle lies over
  {
    int hanging = 0;
    std::vector<ObjectBox> boxes;
    for (const TileObject& o : piled) boxes.push_back(fillBox(many, o));
    for (size_t i = 0; i < piled.size(); i++) {
      if (piled[i].dy.value_or(0) < 0.3) continue;
      bool carried = false;
      for (size_t j = 0; j < i && !carried; j++) {
        const ObjectBox pl = planBox(boxes[j]);
        const double dx = piled[i].x - pl.c[0], dz = piled[i].z - pl.c[2];
        carried = std::abs(boxes[i].lo() - boxes[j].hi()) < 0.02 && std::abs(dx * pl.axis[0][0] + dz * pl.axis[0][2]) <= pl.h[0] + 1e-6 && std::abs(dx * pl.axis[2][0] + dz * pl.axis[2][2]) <= pl.h[2] + 1e-6;
      }
      if (!carried) hanging++;
    }
    CHECK(hanging == 0, "nothing hangs in the air (%d)", hanging);
  }

  // a table stands in the room (2 × 1 m, its top at 0.8 m): on the floor nothing reaches into it; "tops": only onto it
  FillSet table = f;
  ObjectBox t;
  t.c = {103, 50.4, 202.5};
  t.h = {1, 0.4, 0.5};
  table.obstacles.push_back(t);
  const std::vector<TileObject> round = expandFill(table, "x");
  judge(table, round, nearPairs, outside);
  CHECK(!round.empty() && nearPairs == 0, "round the table: nothing in it (%d)", nearPairs);
  table.on = "tops";
  table.count = 6;
  const std::vector<TileObject> onTop = expandFill(table, "x");
  CHECK(!onTop.empty(), "things on the table");
  for (const TileObject& o : onTop) {
    const ObjectBox b = fillBox(table, o);
    CHECK(near(b.lo(), 50.8, 0.012) && std::abs(o.x - 103) <= 1.001 && std::abs(o.z - 202.5) <= 0.501, "on the table's top (%.2f at %.2f, %.2f)", b.lo(), o.x, o.z);
  }

  // turned, tipped and sized at random within what was asked
  FillSet wild = f;
  wild.yaw0 = 0;
  wild.yaw1 = 1;
  wild.tilt = 0.3;
  wild.s0 = 0.5;
  wild.s1 = 1.5;
  bool sized = false, tipped = false;
  for (const TileObject& o : expandFill(wild, "x")) {
    CHECK(*o.yaw >= 0 && *o.yaw <= 1.0001 && std::abs(o.pitch.value_or(0)) <= 0.3001 && std::abs(o.roll.value_or(0)) <= 0.3001 && o.s.value_or(1) >= 0.499 && o.s.value_or(1) <= 1.501, "within the ranges");
    sized = sized || std::abs(o.s.value_or(1) - 1) > 0.1;
    tipped = tipped || std::abs(o.pitch.value_or(0)) > 0.05;
  }
  CHECK(sized && tipped, "sizes and tilts differ");
  // no floor named: the ground at each place
  FillSet open = f;
  open.y = std::nan("");
  open.h = 0;
  const std::vector<TileObject> outdoors = expandFill(open, "x", [](double x, double) { return x < 103 ? 60.0 : 61.0; });
  bool low = false, up = false;
  for (const TileObject& o : outdoors) {
    low = low || near(o.y, 60);
    up = up || near(o.y, 61);
  }
  CHECK(!outdoors.empty() && low && up, "outdoors: each on the ground at its place");
  CHECK(expandFill(open, "x").empty(), "no ground known: nothing");
}

std::shared_ptr<PatchDoc> docOf(const std::vector<Op>& ops, const char* id) {
  auto d = std::make_shared<PatchDoc>();
  d->id = id;
  d->title = "t";
  d->base = {Base{"", BUILD, ""}};
  d->ops = ops;
  // (through its text: as a file has it)
  auto back = std::make_shared<PatchDoc>();
  std::string why;
  if (!parsePatch(patchText(*d), *back, &why)) {
    std::printf("FAIL patch text: %s\n", why.c_str());
    failures++;
    return d;
  }
  return back;
}

void applying() {
  const FillSet f = room();
  const Op made = fillOp(f, "f1");
  // written and read: the same filling
  {
    const std::shared_ptr<PatchDoc> d = docOf({made}, "p-fillset-a");
    FillSet back;
    CHECK(d->ops.size() == 1 && fillFrom(d->ops[0], back), "a fill read back");
    CHECK(jsonText(expandFill(back, "x")) == jsonText(expandFill(f, "x")), "… gives the same things");
    describe(*d);
    CHECK(std::find(d->needs.begin(), d->needs.end(), "fill") != d->needs.end() && d->tiles.size() == 1, "the patch says what it needs and where it acts (%zu tiles)", d->tiles.size());
  }
  const std::string key = tileKey(gridIndex(100, TILE), gridIndex(200, TILE));
  const auto lists = [&](PatchSet& set, const std::string& k, double mx, double mz) {
    std::vector<SignPost> signs;
    std::vector<TileObject> objects;
    std::vector<float> trees;
    std::vector<int32_t> ids;
    set.applyLists(k, mx, mz, TILE, signs, objects, trees, ids, [](double, double) { return 50.0; });
    return objects;
  };
  // the middle of the tile the room lies in
  const double mx = gridStart(gridIndex(100, TILE), TILE) + TILE / 2, mz = gridStart(gridIndex(200, TILE), TILE) + TILE / 2;
  {
    PatchSet set;
    set.generated = BUILD;
    set.add(docOf({made}, "p-fillset-a"));
    const std::vector<TileObject> objects = lists(set, key, mx, mz);
    CHECK(objects.size() == 40, "the applier makes its forty things (%zu)", objects.size());
    CHECK(set.patches[0].report[0].state == OpState::Applied, "applied (%s)", set.patches[0].report[0].why.c_str());
    std::set<int32_t> eds;
    for (const TileObject& o : objects) {
      eds.insert(o.ed);
      const Ref r = set.madeBy(o.ed);
      CHECK(o.ed <= -2 && r.k == "object" && r.p.rfind("p-fillset-a:f1#", 0) == 0 && o.f.value_or("") == "p-fillset-a:f1", "named by its filling (%s)", r.p.c_str());
    }
    CHECK(eds.size() == 40, "each its own name");
    CHECK(jsonText(lists(set, key, mx, mz)) == jsonText(objects), "made again: the same");
  }
  // later operations on single things of it; then the filling taken away
  {
    Op move;
    move.op = "set";
    move.t.k = "object";
    move.t.p = "p-fillset-b:f1#0";
    const std::vector<TileObject> things = expandFill(f, "x");
    move.t.at = {things[0].x, things[0].z};
    move.v = Json::makeObject();
    move.v.set("yaw", Json(1.25));
    Op gone;
    gone.op = "del";
    gone.t.k = "object";
    gone.t.p = "p-fillset-b:f1#1";
    gone.t.at = {things[1].x, things[1].z};
    PatchSet set;
    set.generated = BUILD;
    set.add(docOf({made, move, gone}, "p-fillset-b"));
    const std::vector<TileObject> objects = lists(set, key, mx, mz);
    CHECK(objects.size() == 39, "one taken away (%zu)", objects.size());
    bool turned = false;
    for (const TileObject& o : objects) turned = turned || (near(o.x, things[0].x) && near(o.z, things[0].z) && near(o.yaw.value_or(0), 1.25));
    CHECK(turned, "one turned by a later operation");
    for (size_t i = 0; i < 3; i++) CHECK(set.patches[0].report[i].state == OpState::Applied, "operation %zu applied (%s)", i, set.patches[0].report[i].why.c_str());
    Op del;
    del.op = "del";
    del.t.k = "fill";
    del.t.p = "p-fillset-b:f1";
    del.t.at = made.p;
    set.add(docOf({del}, "p-fillset-c"));
    CHECK(lists(set, key, mx, mz).empty(), "the filling taken away: nothing of it left");
    CHECK(set.patches[1].report[0].state == OpState::Applied && set.patches[0].report[0].state == OpState::Obsolete, "the del applied, the fill obsolete");
    // (made and taken away in one patch: compacted to nothing)
    PatchDoc both;
    both.ops = {made, del};
    both.ops[1].t.p = "x:f1";
    compact(both.ops);
    CHECK(both.ops.empty(), "made and deleted in the same patch: nothing (%zu operations left)", both.ops.size());
  }
  // an outline across the line between two tiles: each thing in the tile it stands in, none twice
  {
    FillSet wide = f;
    const double edge = gridStart(gridIndex(100, TILE) + 1, TILE);
    wide.outline = {edge - 4, 200, edge + 4, 200, edge + 4, 205, edge - 4, 205};
    wide.count = 50;
    const size_t all = expandFill(wide, "x").size();
    PatchSet set;
    set.generated = BUILD;
    set.add(docOf({fillOp(wide, "w1")}, "p-fillset-d"));
    const std::string west = tileKey(gridIndex(edge - 1, TILE), gridIndex(200, TILE)), east = tileKey(gridIndex(edge + 1, TILE), gridIndex(200, TILE));
    const std::vector<TileObject> a = lists(set, west, mx, mz), b = lists(set, east, mx + TILE, mz);
    CHECK(west != east && !a.empty() && !b.empty() && a.size() + b.size() == all, "both tiles have theirs: %zu + %zu of %zu", a.size(), b.size(), all);
    for (const TileObject& o : a) CHECK(o.x < edge, "west of the line");
    for (const TileObject& o : b) CHECK(o.x >= edge, "east of the line");
  }
  // a filling that is none
  {
    Op bad = made;
    bad.v.object.erase("set");
    PatchSet set;
    set.generated = BUILD;
    set.add(docOf({bad}, "p-fillset-e"));
    CHECK(lists(set, key, mx, mz).empty() && set.patches[0].report[0].state == OpState::Unsupported, "without a set: unsupported");
  }
}

void garages() {
  const GarageSpec usual;
  CHECK(garageText(usual).empty(), "the usual garage needs no words");
  GarageSpec g = garageFrom("n=3;w=3.2;d=5.5;h=2.6;roof=gable;door=roller;dw=2.4;dh=2;wc=#aabbcc;wt=a-000000000000000000000001;lamp=0");
  CHECK(g.n == 3 && near(g.w, 3.2) && near(g.d, 5.5) && near(g.h, 2.6) && g.roof == "gable" && g.door == "roller" && near(g.dw, 2.4) && near(g.dh, 2) && g.wc == "#aabbcc" && !g.lamp && g.wt == "a-000000000000000000000001", "read");
  CHECK(garageText(garageFrom(garageText(g))) == garageText(g), "its text and back");
  // (nonsense is put right: a door fits into its bay's wall)
  const GarageSpec odd = garageFrom("n=99;w=1;dw=9;dh=9;roof=dome;door=curtain;wc=red");
  CHECK(odd.n == 12 && near(odd.w, 2.2) && odd.dw <= odd.w - 0.2 + 1e-9 && odd.dh <= odd.h - 0.15 + 1e-9 && odd.roof == "flat" && odd.door == "up" && odd.wc == usual.wc, "kept within what stands");
  CHECK(near(garageWidth(g), 3 * 3.2 + 4 * GARAGE_WALL) && near(garageDepth(g), 5.5 + 2 * GARAGE_WALL) && garageTop(g) > g.h + 0.5, "sizes");
  const std::array<double, 6> b = garageBounds(g);
  CHECK(near(b[3] - b[0], garageWidth(g)) && near(b[5] - b[2], garageDepth(g)) && near(b[1], 0), "bounds");
  CHECK(near(garageDoorX(g, 1), 0) && near(garageDoorX(g, 0), -(3.2 + GARAGE_WALL)) && near(garageDoorX(g, 2), 3.2 + GARAGE_WALL), "the doors' middles");
  // walls: back, two sides, two between the bays, the front's four piers and three lintels
  const std::vector<GarageWall> walls = garageWalls(g);
  CHECK(walls.size() == 3 + 2 + 4 + 3, "walls (%zu)", walls.size());
  int lintels = 0;
  for (const GarageWall& w : walls) lintels += near(w.y0, g.dh) ? 1 : 0;
  CHECK(lintels == 3, "over each door the wall begins at the door's height");
  // a door: shut it stops everything, half open only what is higher than its edge, open nothing
  CHECK(garageDoorWalls(g, 1, 0).size() == 1 && near(garageDoorWalls(g, 1, 0)[0].y0, 0) && near(garageDoorWalls(g, 1, 0)[0].y1, g.dh), "shut");
  CHECK(garageDoorWalls(g, 1, 0.5).size() == 1 && near(garageDoorWalls(g, 1, 0.5)[0].y0, 1), "half open: from a metre up");
  CHECK(garageDoorWalls(g, 1, 1).empty(), "open");
  GarageSpec leaves = usual;
  leaves.door = "leaves";
  const std::vector<GarageWall> lw = garageDoorWalls(leaves, 0, 0.5);
  CHECK(lw.size() == 2 && lw[0].z2 < lw[0].z1 - 0.5 && lw[1].z2 < lw[1].z1 - 0.5, "two leaves, swung out before the garage");
  const ObjectOpens op = garageOpens(leaves, true);
  CHECK(op.k == "swing" && op.open && op.t > 0.5, "how it opens");
  // a garage as a thing: its box turned with it; its walls in the world
  TileObject o;
  o.k = "garage";
  o.x = 100;
  o.y = 50;
  o.z = 200;
  o.yaw = 1.5707963267948966;
  const ObjectBox box = objectBox(o);
  CHECK(near(box.reach({1, 0, 0}), garageDepth(usual) / 2, 1e-6) && near(box.reach({0, 0, 1}), garageWidth(usual) / 2, 1e-6) && near(box.lo(), 50), "its box, turned");
  std::vector<double> tall;
  for (const GarageWall& w : garageWalls(usual)) garageWallInto(o, w, tall);
  CHECK(tall.size() == 6 * 6, "its six walls for the collisions (%zu numbers)", tall.size());
  // (turned a quarter: the doors look west – the front wall lies at x = 100 − depth / 2)
  bool front = false;
  for (size_t i = 0; i + 5 < tall.size(); i += 6) front = front || (near(tall[i], 100 - garageDepth(usual) / 2 + GARAGE_WALL / 2, 1e-6) && near(tall[i + 2], tall[i], 1e-6) && near(tall[i + 4], 50 + usual.dh, 1e-6));
  CHECK(front, "the lintel over the door, in the world");
  // a door alone (on a house's wall): no walls of its own, one door
  const GarageSpec door = garageFrom("body=0;n=4");
  CHECK(!door.body && door.n == 1 && garageWalls(door).empty() && garageDoorWalls(door, 0, 0).size() == 1, "a door alone");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  expanding();
  applying();
  garages();
  if (failures) {
    std::printf("patch_fillset_test: %d failed\n", failures);
    return 1;
  }
  std::puts("patch_fillset_test: ok");
  return 0;
}
