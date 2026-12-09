// LINK: render engine sim world game core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The game's site on the vehicles (2.1.2's playtest, issue #2 item 4: "DriveSim.org should be visible on all sides
 * of every car" – 1.7.7 wrote "maureranton.com" on the bumpers of the driving-school car and on the boxes of the
 * trucks, on the front, sides and back of nothing):
 *
 *   every vehicle the player drives on the road (car, the trucks, the semi with its trailer, bus, minibus, tractor),
 *   a car of the traffic in each of its styles and a city bus of the traffic carry lettering facing each of the four
 *   sides – to the front (−z), the back (+z), the left (−x) and the right (+x) – and it says "DriveSim.org";
 *   a car of the traffic taken anew in another paint has its ink turned with it (dark on light, light on dark).
 *
 * Nothing is drawn: the canvases of the native host keep the texts they were asked to write.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "platform/native/canvas_native.h"
#include "render/actors.h"
#include "render/car.h"
#include "render/fleet.h"
#include "render/semitruck.h"
#include "render/truck.h"
#include "sim/traffic.h"
#include "sim/vehicle/fleet.h"

using namespace fs;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

/** the texts written on the texture of a mesh's material (its map, or its alpha map) */
std::vector<std::string> textsOf(const Mesh& m) {
  const Material& mat = *m.material;
  const TexturePtr t = mat.map ? mat.map : mat.alphaMap;
  if (!t || !t->canvas) return {};
  return canvasNative::texts(t->canvas.getContext2D());
}

/** Which sides of `top` (in its own frame) carry the site: "front", "back", "left", "right". */
std::set<std::string> sidesWithSite(Object3D& top) {
  std::set<std::string> sides;
  top.updateMatrixWorld(true);
  Matrix4 inv;
  inv.copy(top.matrixWorld).invert();
  top.traverse([&](Object3D& o) {
    if (o.type != ObjectType::Mesh || !o.visible) return;
    const Mesh& m = static_cast<Mesh&>(o);
    bool site = false;
    for (const std::string& s : textsOf(m)) site = site || s == "DriveSim.org";
    if (!site) return;
    // which way the plate faces (a plane faces +z), in the vehicle's frame
    Matrix4 local;
    local.multiplyMatrices(inv, o.matrixWorld);
    std::vector<Vector3> facing{Vector3(0, 0, 1)};
    // (2.6 lane perf: the strips of a car of the traffic merged into one mesh – render/vehicleparts.h: each strip's
    //  way is in its vertices' normals)
    if (o.userData.count("merged") && m.geometry && m.geometry->normal()) {
      facing.clear();
      const BufferAttribute& nor = *m.geometry->normal();
      for (size_t i = 0; i < nor.count(); i++) facing.push_back(Vector3(nor.getX(i), nor.getY(i), nor.getZ(i)));
    }
    for (Vector3 n : facing) {
      n.transformDirection(local);
      if (n.z < -0.9) sides.insert("front");
      else if (n.z > 0.9) sides.insert("back");
      else if (n.x < -0.9) sides.insert("left");
      else if (n.x > 0.9) sides.insert("right");
    }
  });
  return sides;
}

void allSides(const std::string& what, std::vector<Object3D*> parts) {
  std::set<std::string> sides;
  for (Object3D* p : parts)
    for (const std::string& s : sidesWithSite(*p)) sides.insert(s);
  std::string got;
  for (const std::string& s : sides) got += s + " ";
  std::printf("%-22s %s\n", what.c_str(), got.c_str());
  for (const char* side : {"front", "back", "left", "right"}) CHECK(sides.count(side), "%s: no DriveSim.org to the %s (has: %s)", what.c_str(), side, got.c_str());
}

}  // namespace

int main() {
  {
    PlayerCar car;
    allSides("the car", {car.root.get()});
    // (and the lettering of 1.7.7 is gone)
    bool old = false;
    car.root->traverse([&](Object3D& o) {
      if (o.type == ObjectType::Mesh)
        for (const std::string& s : textsOf(static_cast<Mesh&>(o))) old = old || s.find("maureranton") != std::string::npos;
    });
    CHECK(!old, "the car still says maureranton.com");
  }
  {
    PlayerTruck truck;
    // (its trailer stands behind it: the back of the truck itself is what counts)
    allSides("the truck", {truck.root.get()});
    PlayerTruck light(LIGHT_TRUCK);
    allSides("the 7.5-tonner", {light.root.get()});
  }
  {
    PlayerRigid rigid;
    allSides("the rigid truck", {rigid.root.get()});
    // the semi: its tractor unit to the front, its trailer to the back, both along the sides
    PlayerSemi semi;
    SemiTrailerModel trailer;
    Group both;
    both.add(semi.root, trailer.group);
    allSides("the semi", {&both});
  }
  {
    PlayerBus bus;
    allSides("the bus", {bus.root.get()});
    // (with its line on the displays the sign over the windscreen gives way to them: the front keeps the site below)
    bus.setLine("52", "Baunatal");
    allSides("the bus on a line", {bus.root.get()});
    PlayerBus mini(MINIBUS);
    allSides("the minibus", {mini.root.get()});
    PlayerTractor tractor;
    allSides("the tractor", {tractor.root.get()});
  }
  // the cars of the traffic, in each style, and one taken anew from the pool in another paint
  {
    TrafficRenderer traffic;
    std::vector<std::unique_ptr<TrafficCar>> own;
    std::vector<TrafficCar*> cars;
    for (int style = 0; style < 3; style++) {
      auto c = std::make_unique<TrafficCar>();
      c->id = style + 1;
      c->style = style;
      c->color = style == 0 ? 0xd9dadc : 0x1b3fa0;
      c->x = style * 10.0;
      cars.push_back(c.get());
      own.push_back(std::move(c));
    }
    traffic.update(cars, {}, 0);
    int seen = 0;
    for (const ObjectPtr& g : traffic.group->children) {
      if (g.get() == traffic.people->group.get() || g->name == "emergency vehicles") continue;
      seen++;
      allSides("a car of the traffic", {g.get()});
    }
    CHECK(seen == 3, "%d cars of the traffic drawn", seen);
    // the light car leaves, a dark one of its style comes: its model, the ink light now
    auto dark = std::make_unique<TrafficCar>();
    dark->id = 9;
    dark->style = 0;
    dark->color = 0x111111;
    traffic.update({dark.get(), cars[1], cars[2]}, {}, 1);
    int light = 0;
    for (const ObjectPtr& g : traffic.group->children)
      g->traverse([&](Object3D& o) {
        if (o.name.rfind("lettering", 0) == 0 && o.type == ObjectType::Mesh && static_cast<Mesh&>(o).material->color.getHex() == 0xf2f3f0)
          light += o.userData.count("merged") ? static_cast<int>(o.userData.at("merged")) : 1;   // (2.6 lane perf: merged strips)
      });
    // (the dark car's four strips, and the two blue cars' eight)
    CHECK(light == 12, "%d strips with light ink", light);
    // a city bus of the traffic
    auto bus = std::make_unique<TrafficCar>();
    bus->id = 20;
    bus->style = BUS_STYLE;
    bus->bus = TrafficCar::Bus{};
    bus->bus->line = BusOnLine{.ref = "52", .to = "Baunatal"};
    traffic.update({bus.get()}, {}, 2);
    for (const ObjectPtr& g : traffic.group->children)
      if (g->name == "bus") allSides("a bus of the traffic", {g.get()});
  }

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("render_lettering: ok\n");
  return 0;
}
