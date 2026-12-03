// LINK: render engine sim world game core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The dirt on the player's vehicle (render/dirt) is the player's vehicle's only (2.1.3's playtest, issue #3 item 3:
 * "in my bus mode the dirt looked fine, but when I attached the camera to a public-transport bus, the dirt didn't
 * move with the bus like a texture – it stayed put"):
 *
 *   the player drives a bus, a bus of the traffic is the same model (render/fleet's PlayerBus, whose paint is one
 *   material for every bus – as in 1.7.7's module-level materials); the dirt is worked out in the frame of the
 *   player's vehicle, so on any other model sharing its materials it lay where the player's bus stood, not on that
 *   bus.  Now: no material of the bus of the traffic is dirty; the player's own are, and they still follow what the
 *   model does to its materials (the cabin made see-through, a colour set) – their copies take it over as drawn.
 */
#include <cmath>
#include <cstdio>
#include <memory>
#include <set>
#include <string>

#include "engine/engine.h"
#include "render/car.h"
#include "render/dirt.h"
#include "render/fleet.h"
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

bool dirty(const Material& m) { return m.patch && m.patch->key.find("|dirt") != std::string::npos; }

/** the materials of a model's meshes, and how many of them carry the dirt */
struct Mats {
  std::set<const Material*> all;
  int dirty = 0;
};
Mats matsOf(Object3D& top) {
  Mats out;
  top.traverse([&out](Object3D& o) {
    if (o.type != ObjectType::Mesh && o.type != ObjectType::InstancedMesh) return;
    Mesh& mesh = static_cast<Mesh&>(o);
    const auto add = [&out](const MaterialPtr& m) {
      if (!m || !out.all.insert(m.get()).second) return;
      if (dirty(*m)) out.dirty++;
    };
    add(mesh.material);
    for (const MaterialPtr& m : mesh.materials) add(m);
  });
  return out;
}

}  // namespace

int main() {
  // (the hooks of the materials here look at the camera only: no renderer is made – there is no GL here)
  alignas(16) static unsigned char noRenderer[64];
  Renderer& none = *reinterpret_cast<Renderer*>(noRenderer);
  Scene scene;
  Camera cam;
  // ---- the player's bus and a bus of the traffic
  {
    PlayerBus mine;
    PlayerBus theirs;
    DirtLook dirt;
    dirt.apply(*mine.root);
    mine.root->position.set(100, 0, 50);
    mine.root->updateMatrixWorld(true);
    dirt.update(0.8, *mine.root, 3.1);
    const Mats a = matsOf(*mine.root);
    const Mats b = matsOf(*theirs.root);
    std::printf("player's bus: %zu materials, %d dirty; the traffic's bus: %zu materials, %d dirty\n", a.all.size(), a.dirty, b.all.size(), b.dirty);
    CHECK(a.dirty > 3, "the player's bus has only %d dirty materials", a.dirty);
    CHECK(b.dirty == 0, "%d materials of the traffic's bus carry the player's dirt (worked out where the player's bus stands)", b.dirty);
    int shared = 0;
    for (const Material* m : a.all)
      if (dirty(*m) && b.all.count(m)) shared++;
    CHECK(shared == 0, "%d dirty materials are the traffic's bus's too", shared);
    // a second bus of the traffic made after the dirt: clean as well
    PlayerBus later;
    CHECK(matsOf(*later.root).dirty == 0, "a bus made later wears the dirt");
    // the cabin made see-through (the bus's own lining and fittings): its dirty copies follow as they are drawn
    mine.setCabinOpacity(0.4);
    int follow = 0, wrong = 0;
    mine.root->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      Material& m = *static_cast<Mesh&>(o).material;
      if (!dirty(m) || !m.onBeforeRender) return;
      m.onBeforeRender(none, scene, cam);
      follow++;
      if (m.transparent && std::abs(m.opacity - 0.4) > 1e-9) wrong++;
    });
    int seeThrough = 0;
    mine.root->traverse([&](Object3D& o) {
      if (o.type == ObjectType::Mesh && dirty(*static_cast<Mesh&>(o).material) && static_cast<Mesh&>(o).material->transparent) seeThrough++;
    });
    CHECK(follow > 0, "the dirty copies do not follow their originals");
    CHECK(seeThrough > 0 && wrong == 0, "the see-through cabin: %d dirty materials see-through, %d at the wrong opacity", seeThrough, wrong);
  }
  // ---- a car: its paint set after the dirt came on – the dirty paint takes the colour
  {
    PlayerCar car;
    DirtLook dirt;
    dirt.apply(*car.exterior.group);
    car.exterior.setPaint(0x2050c0);
    const Material* paint = nullptr;
    car.exterior.group->traverse([&](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      Material& m = *static_cast<Mesh&>(o).material;
      if (!dirty(m) || !m.onBeforeRender) return;
      m.onBeforeRender(none, scene, cam);
      const Color want(0x2050c0);
      if (std::abs(m.color.r - want.r) + std::abs(m.color.g - want.g) + std::abs(m.color.b - want.b) < 1e-6) paint = &m;
    });
    CHECK(paint != nullptr, "the car's dirty paint did not take the colour set");
  }
  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("render_dirt: ok\n");
  return 0;
}
