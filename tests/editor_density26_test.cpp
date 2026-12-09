// SPDX-License-Identifier: AGPL-3.0-only
/**
 * An area's rules "traffic" and "people" (2.6.0, lane x – the audit's rows of areas.cpp, docs/EDITOR.md 5.7): the
 * density INSIDE the area.  They scaled one number for the whole world by where the player stood; now
 *
 *  - patch::areaDensity: the mean and the most of the rule's factor over the ground round a place (no area: 1; the
 *    player in the middle of a large "none": 0; at the edge of one: between);
 *  - Traffic::density: cars come into being by what their place says – none in a half of the town that says "none",
 *    clearly fewer in one that says "less"; a car that drove into "none" goes, far from the player;
 *  - Crowd::density: the same for the people on foot.
 *
 * In the test town of tests/town.h (9 × 9 junctions, 100 m apart, with pavements).
 */
#include <cmath>
#include <cstdio>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "patch/arearules.h"
#include "sim/pedestrians.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "tests/town.h"
#include "world/lanes.h"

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

patch::AreaRule areaOf(double x0, double z0, double x1, double z1, const char* name, double factor) {
  patch::AreaRule a;
  a.p = "p-test0000:a1";
  a.ring = {x0, z0, x1, z0, x1, z1, x0, z1};
  a.x0 = x0;
  a.z0 = z0;
  a.x1 = x1;
  a.z1 = z1;
  a.rule = Json::makeObject();
  a.rule.set(name, Json(factor));
  return a;
}

void means() {
  std::printf("  the mean and the most of a rule round a place\n");
  patch::AreaRules none;
  patch::AreaDensity d = patch::areaDensity(none, "traffic", 0, 0, 330);
  CHECK(d.mean == 1 && d.most == 1 && patch::areaFactor(none, "traffic", 5, 5) == 1, "no area: as set");
  patch::AreaRules big;
  big.list.push_back(areaOf(-2000, -2000, 2000, 2000, "traffic", 0));
  d = patch::areaDensity(big, "traffic", 0, 0, 330);
  CHECK(d.mean == 0 && d.most == 0, "in the middle of a large \"none\": none (%g / %g)", d.mean, d.most);
  CHECK(patch::areaDensity(big, "people", 0, 0, 140).mean == 1, "another rule is not meant");
  // the western half of the world says "none": about half of the ring is in it
  patch::AreaRules half;
  half.list.push_back(areaOf(-5000, -5000, 0, 5000, "traffic", 0));
  d = patch::areaDensity(half, "traffic", 0, 0, 330);
  CHECK(d.mean > 0.35 && d.mean < 0.65 && d.most == 1, "at the edge of a \"none\": about half (%g), the most 1", d.mean);
  d = patch::areaDensity(half, "traffic", 600, 0, 330);
  CHECK(d.mean == 1, "well outside it: as set (%g)", d.mean);
  // a small square of "more" far smaller than the ring: the count hardly changes, the place itself says 2
  patch::AreaRules small;
  small.list.push_back(areaOf(-40, -40, 40, 40, "traffic", 2));
  d = patch::areaDensity(small, "traffic", 0, 0, 330);
  CHECK(d.mean > 1 && d.mean < 1.1 && d.most == 2 && patch::areaFactor(small, "traffic", 0, 0) == 2, "a small \"more\": %g, the most %g", d.mean, d.most);
  // out of range values are held to 0 … 3
  patch::AreaRules wild;
  wild.list.push_back(areaOf(-40, -40, 40, 40, "traffic", 99));
  CHECK(patch::areaFactor(wild, "traffic", 0, 0) == 3, "never more than three times");
}

struct Counted {
  int west = 0;
  int east = 0;
  /** cars left in the western half far from the player when it ended */
  int farWest = 0;
};

Counted cars(const std::function<double(double, double)>& density, double most, double seconds) {
  TownOptions o;
  o.cols = 9;
  o.rows = 9;
  o.block = 100;
  Town town = makeTown(o);
  SignalSystem signals(town.world->signals);
  Traffic traffic(*town.world, *town.lanes, signals);
  traffic.targetCount = 60;
  traffic.density = density;
  traffic.densityMax = most;
  const PlayerState player{.x = 400, .y = 40, .z = 400, .yaw = 0, .speed = 0, .length = 0.2, .width = 0.2};
  std::set<int> seen;
  Counted c;
  for (double t = 0; t < seconds; t += 0.1) {
    signals.update(0.1);
    traffic.update(0.1, player);
    for (const TrafficCar* car : traffic.cars) {
      if (!seen.insert(car->id).second) continue;
      // (first seen a step after it came into being: a metre or two from the place)
      if (car->x < 397) c.west++;
      else if (car->x > 403) c.east++;
    }
  }
  for (const TrafficCar* car : traffic.cars)
    if (car->x < 400 && std::hypot(car->x - 400, car->z - 400) > 300) c.farWest++;
  return c;
}

void traffic() {
  std::printf("  cars come into being by what their place says\n");
  const Counted plain = cars(nullptr, 1, 120);
  CHECK(plain.west >= 10 && plain.east >= 10, "no rule: both halves of the town get cars (%d west, %d east)", plain.west, plain.east);
  const Counted none = cars([](double x, double) { return x < 400 ? 0.0 : 1.0; }, 1, 240);
  CHECK(none.west == 0 && none.east >= 20, "\"none\" in the west: no car comes into being there (%d west, %d east)", none.west, none.east);
  CHECK(none.farWest == 0, "those that drove into it are gone, far from the player (%d left)", none.farWest);
  const Counted less = cars([](double x, double) { return x < 400 ? 0.25 : 1.0; }, 1, 120);
  CHECK(less.west > 0 && less.east >= 20 && less.west * 2 < less.east, "\"less\" in the west: some, clearly fewer (%d west, %d east)", less.west, less.east);
  const Counted more = cars([](double x, double) { return x < 400 ? 1.0 : 2.0; }, 2, 120);
  CHECK(more.west > 0 && more.west < more.east, "\"more\" in the east: more there than in the west (%d west, %d east)", more.west, more.east);
}

void people() {
  std::printf("  people come out by what their place says\n");
  const auto count = [](const std::function<double(double, double)>& density) {
    TownOptions o;
    o.cols = 5;
    o.rows = 5;
    o.block = 100;
    o.pavement = 2.2;
    Town town = makeTown(o);
    SignalSystem signals(town.world->signals);
    Traffic traffic(*town.world, *town.lanes, signals);
    traffic.targetCount = 0;
    traffic.crowd->clock = [] { return 12.0; };
    traffic.crowd->target = 120;
    traffic.crowd->density = density;
    const PlayerState player{.x = 200, .y = 0, .z = 200, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
    std::set<const Walker*> seen;
    Counted c;
    for (double t = 0; t < 30; t += 0.1) {
      traffic.update(0.1, player);
      for (const Walker* w : traffic.crowd->people()) {
        if (!seen.insert(w).second) continue;
        // (a pavement of the street along x = 200 is neither half's)
        if (w->x < 190) c.west++;
        else if (w->x > 210) c.east++;
      }
    }
    return c;
  };
  const Counted plain = count(nullptr);
  CHECK(plain.west >= 8 && plain.east >= 8, "no rule: people in both halves (%d west, %d east)", plain.west, plain.east);
  const Counted none = count([](double x, double) { return x < 200 ? 0.0 : 1.0; });
  CHECK(none.west == 0 && none.east >= 8, "\"none\" in the west: nobody comes out there (%d west, %d east)", none.west, none.east);
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  means();
  traffic();
  people();
  if (failures) {
    std::printf("editor_density26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_density26_test: ok\n");
  return 0;
}
