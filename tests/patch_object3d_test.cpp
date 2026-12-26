// SPDX-License-Identifier: AGPL-3.0-only
// LINK: patch world core platform geo
/**
 * An object's place in 3D (2.6, lane p – world/tilefmt.h TileObject, patch/object3d.h, patch/assets.h modelShape):
 *
 *  - the record: an object of a 2.5 patch reads and writes unchanged (none of the new members appears); the new
 *    members – dy, pitch, roll, sx / sy / sz, on, g, tex, op, f – go through the JSON and back;
 *  - the applier: an `add` with them, a `set` of them, a `set` of null that takes one away; a move keeps `dy` and
 *    finds the ground anew; an old patch's operations do what they did;
 *  - the arithmetic: the axes of yaw, pitch and roll (Euler YXZ), the box of a model that is lifted, tipped and sized
 *    per axis, the box for the collisions (its foot above the ground: a window on the second storey is in nobody's
 *    way on the pavement), boxes too near each other with a clearance per axis, a ray into a box.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

#include "patch/apply.h"
#include "patch/assets.h"
#include "patch/object3d.h"
#include "world/assets.h"
#include "spatial/grid.h"

using namespace fs;
using namespace fs::patch;

namespace {

const char* const BUILD = "2026-11-12T10:00:00.000Z";
const double P3D_PI = 3.14159265358979323846;

bool near(double a, double b, double eps = 1e-6) { return std::abs(a - b) <= eps; }

std::shared_ptr<PatchDoc> doc(const std::string& opsJson, const char* id = "p-object3d") {
  auto d = std::make_shared<PatchDoc>();
  std::string why;
  const std::string text = std::string("{\"fspatch\":1,\"id\":\"") + id + "\",\"title\":\"t\",\"base\":[{\"region\":\"\",\"generated\":\"" + BUILD + "\"}],\"ops\":[" + opsJson + "]}";
  if (!parsePatch(text, *d, &why)) {
    std::printf("patch: %s\n%s\n", why.c_str(), text.c_str());
    assert(false);
  }
  return d;
}

OpState stateOf(const PatchSet& set, size_t patch, size_t op) { return set.patches[patch].report[op].state; }

/** a window: 1.2 m wide, 1.4 m high, 10 cm thick, its origin at the middle of its foot */
const char* const WINDOW = "a-00000000000000000000aaaa";
/** a crate: 1 × 1.5 × 2 m, its origin at a corner of its foot */
const char* const CRATE = "a-00000000000000000000bbbb";

void assets() {
  AssetMeta w;
  w.id = WINDOW;
  w.kind = "model";
  w.name = "window";
  w.box = {-0.6, 0, -0.05, 0.6, 1.4, 0.05};
  assert(Assets::get().put(w, nullptr, false));
  AssetMeta c;
  c.id = CRATE;
  c.kind = "model";
  c.name = "crate";
  c.box = {0, 0, 0, 1, 1.5, 2};
  assert(Assets::get().put(c, nullptr, false));
}

void record() {
  // an object as 2.5 wrote it: read, written – the same text, none of the new members
  const std::string old = R"({"k":"model","x":12.5,"y":7,"z":3,"yaw":1.5708,"p":"","a":"a-00000000000000000000bbbb","s":2})";
  TileObject o;
  assert(jsonParse(old, o));
  assert(jsonText(o) == old);
  assert(!o.dy && !o.pitch && !o.roll && !o.sx && !o.on && !o.g && !o.tex && !o.op && !o.f);
  assert(near(objectY(o), 7) && objectScale(o) == (std::array<double, 3>{2, 2, 2}) && !objectTipped(o));
  // the new members, through the text and back
  const std::string now =
      R"({"k":"model","x":1,"y":50,"z":2,"yaw":0.5,"p":"","a":"a-00000000000000000000aaaa","s":2,"dy":4.25,"pitch":0.1,"roll":-0.2,"sx":1.5,"sy":0.5,"sz":3,)"
      R"("on":{"k":"wall","b":{"k":"building","tile":"3_4","n":2,"at":[[10,20]],"len":40},"w":1,"u":2.5,"v":3.8,"d":0.05},"g":"shop front","tex":{"*":{"a":"a-00000000000000000000cccc","m":2}},)"
      R"("op":{"k":"swing","at":[0.5,0,0],"ax":[0,1,0],"by":1.2,"t":2,"open":true},"f":"p-1:f1"})";
  TileObject n;
  assert(jsonParse(now, n));
  assert(near(*n.dy, 4.25) && near(*n.pitch, 0.1) && near(*n.roll, -0.2) && near(*n.sx, 1.5) && near(*n.sy, 0.5) && near(*n.sz, 3));
  assert(n.on && n.on->k == "wall" && n.on->w == 1 && near(n.on->u, 2.5) && near(n.on->v, 3.8) && near(n.on->d, 0.05) && n.on->b.at("tile").asStr() == "3_4");
  assert(*n.g == "shop front" && n.tex && n.tex->at("*").at("m").asNum() == 2 && n.op && n.op->k == "swing" && n.op->open && near(n.op->by, 1.2) && near(n.op->at[0], 0.5) && *n.f == "p-1:f1");
  TileObject back;
  assert(jsonParse(jsonText(n), back) && jsonText(back) == jsonText(n));
  assert(near(objectY(n), 54.25) && near(objectScale(n)[0], 3) && near(objectScale(n)[1], 1) && near(objectScale(n)[2], 6) && objectTipped(n));
}

void applier() {
  const std::string key = tileKey(gridIndex(10, TILE), gridIndex(10, TILE));
  const auto ground = [](double x, double) { return x < 100 ? 7.0 : 9.0; };
  PatchSet set;
  set.generated = BUILD;
  // an old patch's operations, and the new members: added, set, taken away
  set.add(doc(std::string("{\"op\":\"add\",\"id\":\"l1\",\"k\":\"object\",\"v\":{\"k\":\"lamp\",\"x\":33,\"z\":6}},") +
              "{\"op\":\"add\",\"id\":\"w1\",\"k\":\"object\",\"v\":{\"k\":\"model\",\"a\":\"" + WINDOW + "\",\"x\":40,\"z\":8,\"dy\":4.3,\"yaw\":1.5708,\"on\":{\"k\":\"wall\",\"b\":{\"k\":\"building\",\"tile\":\"" + key +
              "\",\"n\":0},\"w\":2,\"u\":3,\"v\":4.3,\"d\":0}}}," + "{\"op\":\"set\",\"t\":{\"k\":\"object\",\"p\":\"p-object3d:w1\",\"at\":[[40,8]]},\"v\":{\"pitch\":0.2,\"sx\":2,\"g\":\"row\"}}," +
              "{\"op\":\"set\",\"t\":{\"k\":\"object\",\"p\":\"p-object3d:w1\",\"at\":[[40,8]]},\"v\":{\"pitch\":null,\"x\":140},\"was\":{\"pitch\":0.2}}," +
              "{\"op\":\"set\",\"t\":{\"k\":\"object\",\"p\":\"p-object3d:l1\",\"at\":[[33,6]]},\"v\":{\"dy\":0.5}}"));
  std::vector<SignPost> signs;
  std::vector<TileObject> objects;
  std::vector<float> trees;
  std::vector<int32_t> ids;
  set.applyLists(key, 250, 250, 500, signs, objects, trees, ids, ground);
  for (size_t i = 0; i < 5; i++) {
    if (stateOf(set, 0, i) != OpState::Applied) std::printf("operation %zu: %d %s\n", i, static_cast<int>(stateOf(set, 0, i)), set.patches[0].report[i].why.c_str());
    assert(stateOf(set, 0, i) == OpState::Applied);
  }
  assert(objects.size() == 2);
  const TileObject& lamp = objects[0];
  const TileObject& win = objects[1];
  // the lamp of the old kind of `add`: on the ground; lifted by the last `set`
  assert(lamp.k == "lamp" && near(lamp.y, 7) && near(*lamp.dy, 0.5) && near(objectY(lamp), 7.5) && !lamp.on);
  // the window: moved to where the ground is at 9 m – `y` follows, `dy` stays; the pitch set and taken away again
  assert(near(win.x, 140) && near(win.y, 9) && near(*win.dy, 4.3) && near(objectY(win), 13.3) && !win.pitch && near(*win.sx, 2) && *win.g == "row");
  assert(win.on && win.on->k == "wall" && win.on->w == 2 && near(win.on->u, 3) && win.on->b.at("n").asNum() == 0);
  // applied again from the tile's own lists: the same
  std::vector<TileObject> again;
  set.applyLists(key, 250, 250, 500, signs, again, trees, ids, ground);
  assert(jsonText(again) == jsonText(objects));
}

void arithmetic() {
  // the axes: yaw turns x towards −z (as the renderer's rotation about y does), pitch tips z down, roll tips x up
  {
    const auto a = objectAxes(P3D_PI / 2);
    assert(near(a[0][0], 0) && near(a[0][2], -1) && near(a[2][0], 1) && near(a[2][2], 0) && near(a[1][1], 1));
    const auto p = objectAxes(0, P3D_PI / 2);
    assert(near(p[1][2], 1) && near(p[2][1], -1) && near(p[0][0], 1));
    const auto r = objectAxes(0, 0, P3D_PI / 2);
    assert(near(r[0][1], 1) && near(r[1][0], -1) && near(r[2][2], 1));
    // every one a rotation: the axes at right angles, of length 1
    const auto q = objectAxes(0.7, -0.4, 1.1);
    for (size_t i = 0; i < 3; i++)
      for (size_t j = 0; j < 3; j++) {
        const double d = q[i][0] * q[j][0] + q[i][1] * q[j][1] + q[i][2] * q[j][2];
        assert(near(d, i == j ? 1 : 0, 1e-9));
      }
  }
  // the crate as 2.5 had it: its box for the collisions from its origin up (as before)
  TileObject c;
  c.k = "model";
  c.a = CRATE;
  c.x = 10;
  c.y = 50;
  c.z = 20;
  c.s = 2;
  CollShape s;
  assert(modelShape(c, s));
  assert(near(s.x, 11) && near(s.z, 22) && near(s.y, 50) && near(s.w, 2) && near(s.l, 4) && near(s.h, 3) && near(s.yaw, 0) && !s.cyl);
  // turned a quarter: its middle goes round its origin
  c.yaw = P3D_PI / 2;
  assert(modelShape(c, s) && near(s.x, 12) && near(s.z, 19) && near(s.w, 2) && near(s.l, 4) && near(s.yaw, P3D_PI / 2));
  // lifted and sized along each axis: the box follows
  c.yaw.reset();
  c.dy = 4;
  c.sx = 0.5;
  c.sy = 2;
  assert(modelShape(c, s) && near(s.y, 54) && near(s.w, 1) && near(s.h, 6) && near(s.l, 4) && near(s.x, 10.5));
  ObjectBox box = objectBox(c);
  assert(near(box.lo(), 54) && near(box.hi(), 60) && near(box.c[0], 10.5) && near(box.c[1], 57) && near(box.c[2], 22) && near(box.h[0], 0.5) && near(box.h[1], 3) && near(box.h[2], 2));
  // tipped on its side (a quarter roll): what was up lies along −x; the collision box is what it covers now
  c.sx.reset();
  c.sy.reset();
  c.dy.reset();
  c.roll = P3D_PI / 2;
  box = objectBox(c);
  assert(near(box.hi() - box.lo(), 2) && near(box.reach({1, 0, 0}), 1.5) && near(box.lo(), 50));
  assert(modelShape(c, s) && near(s.w, 3) && near(s.h, 2) && near(s.l, 4) && near(s.x, 8.5) && near(s.y, 50));
  // a window four metres up a wall: in nobody's way on the pavement (the collider minds what is within 2.6 m of its foot)
  TileObject w;
  w.k = "model";
  w.a = WINDOW;
  w.x = 30;
  w.y = 50;
  w.z = 40;
  w.dy = 4.3;
  assert(modelShape(w, s) && near(s.y, 54.3) && near(s.w, 1.2) && near(s.h, 1.4) && s.y - 50 > 2.6);
  // boxes too near: side by side on the ground with half a metre asked for along x
  TileObject a = w, b = w;
  a.dy.reset();
  b.dy.reset();
  b.x = 31.6;  // (1.2 m wide each: 0.4 m of air between them)
  assert(!boxesTooNear(objectBox(a), objectBox(b)));
  assert(boxesTooNear(objectBox(a), objectBox(b), {0.5, 0, 0}));
  assert(!boxesTooNear(objectBox(a), objectBox(b), {0.3, 0, 0}));
  // (the clearance is per axis: one asked for along z does not count between things side by side along x)
  assert(!boxesTooNear(objectBox(a), objectBox(b), {0, 0, 5}));
  b.x = 31;
  assert(boxesTooNear(objectBox(a), objectBox(b)));
  // one above the other: free unless a clearance up is asked for
  b.x = 30;
  b.dy = 1.6;
  assert(!boxesTooNear(objectBox(a), objectBox(b)) && boxesTooNear(objectBox(a), objectBox(b), {0, 0.5, 0}));
  // turned boxes: corner to corner they do not touch, though the upright boxes round them would
  a.yaw = P3D_PI / 4;
  b = a;
  b.x = 30.8;
  b.z = 40.8;
  assert(!boxesTooNear(objectBox(a), objectBox(b)));
  // a ray into a box: from the south, at the height of its middle
  a.yaw.reset();
  assert(near(rayBox({30, 50.7, 45}, {0, 0, -1}, objectBox(a)), 4.95));
  assert(rayBox({30, 52, 45}, {0, 0, -1}, objectBox(a)) < 0 && rayBox({30, 50.7, 45}, {0, 0, 1}, objectBox(a)) < 0);
  // a thing without a model of its own: the shape its caller knows
  TileObject lamp;
  lamp.k = "lamp";
  lamp.x = 5;
  lamp.z = 5;
  const std::array<double, 6> post{-0.1, 0, -0.1, 0.1, 8, 0.1};
  assert(near(objectBox(lamp, &post).hi(), 8) && near(objectBox(lamp).hi(), 1));
  assert(!modelShape(lamp, s));
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  assets();
  record();
  applier();
  arithmetic();
  std::puts("patch_object3d_test: ok");
  return 0;
}
