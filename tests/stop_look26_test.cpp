// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A stop's tactile paving and its lamp (2.6.0, lane n; docs/EDITOR.md 5.11 – the audit's rows "ed-tr-look (new stop:
 * tactile, lit)" and "stop: ed-tr-look-tactile / ed-tr-look-lit"): the flags STOP_FLAG_TACTILE and STOP_FLAG_LIT of a
 * stop's pole are drawn – white ribbed slabs along the kerb, a post with a lamp that is grey by day and lit from dusk
 * with its pool of light on the ground – by the scene of the stops (render/transit.h), beside the road and not on it.
 *
 * (No "LINK" line: the scene of the stops needs the traffic's and the timetables' layers.)
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "render/stopmodels.h"
#include "render/transit.h"
#include "sim/signals.h"
#include "town.h"
#include "world/stops.h"
#include "world/types.h"
#include "world/world.h"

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

const Mesh* meshNamed(const Group& g, const std::string& name) {
  for (const ObjectPtr& o : g.children)
    if (o && o->name == name && o->type == ObjectType::Mesh) return static_cast<const Mesh*>(o.get());
  return nullptr;
}

void models() {
  const std::shared_ptr<Group> slabs = tactilePaving();
  CHECK(slabs && slabs->name == "stop tactile paving" && slabs->children.size() == 1, "the paving: one mesh");
  if (slabs && !slabs->children.empty()) {
    const Mesh& m = static_cast<const Mesh&>(*slabs->children[0]);
    m.geometry->computeBoundingBox();
    const Box3& b = *m.geometry->boundingBox;
    CHECK(std::abs(b.max.x - b.min.x - 4) < 1e-4 && std::abs(b.max.z - b.min.z - 0.3) < 1e-4 && std::abs(b.min.y) < 1e-4 && b.max.y > 0.02 && b.max.y < 0.05, "4 m long, 0.3 m deep, ribbed: %.3f high", b.max.y);
  }
  const std::shared_ptr<Group> lamp = stopLamp();
  CHECK(lamp && lamp->name == "stop lamp" && lamp->children.size() == 3, "the lamp: its post, its glass, its light");
  if (!lamp) return;
  const Mesh* glass = meshNamed(*lamp, "stop lamp glass");
  const Mesh* pool = meshNamed(*lamp, "stop lamp light");
  CHECK(glass && pool, "glass and light");
  if (!glass || !pool) return;
  {
    const Mesh& post = static_cast<const Mesh&>(*lamp->children[0]);
    post.geometry->computeBoundingBox();
    CHECK(std::abs(post.geometry->boundingBox->min.y) < 1e-4 && post.geometry->boundingBox->max.y > 4 && post.geometry->boundingBox->max.y < 4.5, "a post of 4.2 m");
    pool->geometry->computeBoundingBox();
    const Box3& b = *pool->geometry->boundingBox;
    CHECK(b.max.y - b.min.y < 1e-4 && b.max.x - b.min.x > 6 && b.max.z - b.min.z > 6, "its light lies flat on the ground, 6.8 m across");
  }
  // by day: the glass grey, no light on the ground; at night: warm white and a pool of light
  stopLampsNight(0);
  CHECK(stopLampsLit() == 0 && glass->material->color.r < 0.3 && pool->material->color.r == 0 && pool->material->color.g == 0, "by day: off");
  stopLampsNight(0.3);
  CHECK(stopLampsLit() > 0.4 && stopLampsLit() < 0.7, "at dusk: coming on (%.2f)", stopLampsLit());
  stopLampsNight(1);
  CHECK(stopLampsLit() == 1 && glass->material->color.r > 0.95 && glass->material->color.b < glass->material->color.r && pool->material->color.r > 0.25, "at night: lit, warm");
  CHECK(pool->material->transparent && !pool->material->depthWrite && pool->material->blending == Blending::Additive, "the light adds to the ground's colour");
  // (every stop's lamp shares the two materials: all come on together)
  const std::shared_ptr<Group> other = stopLamp();
  CHECK(meshNamed(*other, "stop lamp glass") && meshNamed(*other, "stop lamp glass")->material.get() == glass->material.get(), "one glass for all");
  stopLampsNight(0);
}

void scene() {
  TownOptions o;
  o.pavement = 2.2;
  Town town = makeTown(o);
  World& world = *town.world;
  SignalSystem signals(world.signals, world.lightsOut);
  // two stops at the kerb of the street (1, 1) – (2, 1): a plain one, and one with tactile paving and a lamp
  StopsJson json;
  json.v = 1;
  json.towns = {"Town"};
  json.places = {{"Plain", 0, STOP_FLAG_BUS, 130, 103.5}, {"Dressed", 0, STOP_FLAG_BUS, 170, 103.5}};
  json.poles = {{0, 130, 103.5, STOP_FLAG_BUS | STOP_FLAG_BENCH}, {1, 170, 103.5, STOP_FLAG_BUS | STOP_FLAG_BENCH | STOP_FLAG_TACTILE | STOP_FLAG_LIT}};
  const Stops stops(json);
  TransitScene transit(world, [](double, double, double) { return 100.0; });
  transit.setStops(&stops);
  // (a few frames: the places come one after the other)
  for (int i = 0; i < 20; i++) transit.update(150, 100, i / 30.0, 1.0 / 30, signals, {});
  const std::vector<TransitScene::BuiltStop> built = transit.built();
  CHECK(built.size() == 2, "both stops are built (%zu)", built.size());
  const Edge* street = world.edges[town.street(1, 1, 2, 1)];
  for (const TransitScene::BuiltStop& s : built) {
    const auto has = [&](const std::string& name) { return std::find(s.models.begin(), s.models.end(), name) != s.models.end(); };
    CHECK(has("bench"), "%s: its bench", s.name.c_str());
    if (s.name == "Plain") {
      CHECK(!has("stop tactile paving") && !has("stop lamp"), "the plain stop: no paving, no lamp");
      continue;
    }
    CHECK(has("stop tactile paving") && has("stop lamp"), "the dressed stop: tactile paving and a lamp");
    for (size_t i = 0; i < s.models.size(); i++) {
      if (s.models[i] != "stop tactile paving" && s.models[i] != "stop lamp") continue;
      PolyProjection pr;
      projectOnPolyline(street->pl, s.at[i][0], s.at[i][2], pr);
      // (behind the kerb, on the pavement or just behind it – not on the carriageway; the paving nearer the kerb than the lamp)
      CHECK(std::abs(pr.off) > street->width / 2 && std::abs(pr.off) < street->width / 2 + 6 && std::abs(s.at[i][0] - 170) < 8, "%s beside the road at the stop (%.2f m off, x %.1f)", s.models[i].c_str(), pr.off,
            s.at[i][0]);
    }
    const auto place = [&](const std::string& name) {
      const size_t i = static_cast<size_t>(std::find(s.models.begin(), s.models.end(), name) - s.models.begin());
      PolyProjection pr;
      projectOnPolyline(street->pl, s.at[i][0], s.at[i][2], pr);
      return std::abs(pr.off);
    };
    if (has("stop tactile paving") && has("stop lamp")) CHECK(place("stop tactile paving") < place("stop lamp"), "the paving at the kerb, the lamp behind those waiting");
  }
}

}  // namespace

int main() {
  models();
  scene();
  if (failures) {
    std::printf("stop_look26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("stop_look26_test: ok");
  return 0;
}
