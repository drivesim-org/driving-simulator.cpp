// SPDX-License-Identifier: AGPL-3.0-only
/**
 * "Turn around" in the tram (2.1.2, the port's – 1.7.7 greys nothing out and cannot turn a tram round: its
 * canTurnAround refuses the tram): standing, with its doors shut, the player's tram changes ends – the back end becomes
 * the front, it runs the other way along the same track, the controller at 0, the stops ahead looked at anew, its line
 * the line back –; moving, with its doors open, or with another tram right behind it, it does not.  Driving off the
 * other way it does not run into the tram behind it.
 */
// LINK: sim game world core platform geo
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "sim/rail.h"
#include "sim/signals.h"
#include "sim/tramdrive.h"
#include "world/world.h"

using namespace fs;

namespace {

constexpr double DT = 1.0 / 30;
constexpr double PI2 = std::numbers::pi;

/** A straight track east for 2 km, a stop at 300 m and one at 1200 m. */
std::vector<RailJson> network() {
  RailJson r;
  r.k = RAIL_TRAM;
  for (double x = 0; x <= 2000; x += 10) r.p.insert(r.p.end(), {x, 100, 0});
  r.st = {300, 1200};
  return {r};
}

WorldJson emptyWorld() {
  WorldJson json;
  json.version = 1;
  json.meta.name = "Test";
  json.meta.minX = -100;
  json.meta.maxX = 2100;
  json.meta.minZ = -100;
  json.meta.maxZ = 100;
  json.meta.tileSize = 500;
  return json;
}

double half() { return 0.5; }

struct Setup {
  std::unique_ptr<World> world;
  std::unique_ptr<SignalSystem> signals;
  std::unique_ptr<RailTraffic> rail;
  std::unique_ptr<TramDriver> tram;
};

Setup setup(double s = 800) {
  Setup u;
  u.world = std::make_unique<World>(emptyWorld());
  u.signals = std::make_unique<SignalSystem>(Sparse<SignalControllerJson>());
  u.rail = std::make_unique<RailTraffic>(network(), half);
  u.rail->target = 0;
  RailVehicle* v = u.rail->spawnAt(0, s, 1, 0);
  assert(v);
  u.tram = std::make_unique<TramDriver>(*u.rail, *v, *u.world, *u.signals, half);
  return u;
}

void run(TramDriver& tram, double seconds, std::vector<TramEvent>& events, const std::function<void()>& each = nullptr) {
  for (double t = 0; t < seconds; t += DT) {
    if (each) each();
    tram.step(DT, events);
  }
}

bool has(const std::vector<TramEvent>& ev, const std::string& fault) {
  return std::any_of(ev.begin(), ev.end(), [&fault](const TramEvent& e) { return e.fault == fault; });
}

double angle(double a) { return std::abs(std::remainder(a, 2 * PI2)); }

/** Do two rail vehicles overlap (any of their cars, as boxes)?  The depth of the deepest overlap. */
double overlap(const RailVehicle& a, const RailVehicle& b) {
  const std::vector<CarRole>& ra = carLayout(*a.consist);
  const std::vector<CarRole>& rb = carLayout(*b.consist);
  double worst = 0;
  for (size_t i = 0; i < a.cars.size(); i++)
    for (size_t j = 0; j < b.cars.size(); j++) {
      const RailCar& p = a.cars[i];
      const RailCar& q = b.cars[j];
      double nx, nz, depth;
      if (boxOverlap(p.x, p.z, p.yaw, ra[i].len / 2, a.consist->width / 2, q.x, q.z, q.yaw, rb[j].len / 2, b.consist->width / 2, nx, nz, depth)) worst = std::max(worst, depth);
    }
  return worst;
}

}  // namespace

int main() {
  // ---- standing: it changes ends – the front where the back was, the other way along the same track
  {
    Setup u = setup();
    TramDriver& tram = *u.tram;
    RailVehicle& v = tram.v;
    std::vector<TramEvent> ev;
    run(tram, 0.5, ev);
    const double len = consistLength(*v.consist);
    const RailCar front = v.cars.front(), back = v.cars.back();
    const double s0 = v.s;
    tram.lever = -0.4;
    tram.wish = 1;
    assert(tram.canChangeEnds());
    assert(tram.changeEnds());
    assert(v.dir == -1 && v.player);
    assert(std::abs(v.s - (s0 - len)) < 1.0);
    // (the cars stay where they were: the first is the one that was last, turned round)
    assert(std::hypot(v.cars.front().x - back.x, v.cars.front().z - back.z) < 1.0);
    assert(std::hypot(v.cars.back().x - front.x, v.cars.back().z - front.z) < 1.0);
    assert(angle(v.cars.front().yaw - back.yaw - PI2) < 0.01);
    // the controller at 0, no way asked for, the stop ahead now the one at 300 m (that at 1200 m lies behind)
    assert(tram.lever == 0 && !tram.emergency && tram.wish == 0);
    assert(tram.ahead.stop == INFINITY || tram.ahead.stopMark == 300);
    // off the other way: to the west
    const double x0 = v.cars.front().x;
    tram.lever = 1;
    run(tram, 10, ev);
    assert(tram.speed() > 5 && v.dir == -1 && v.s < s0 - len - 20 && v.cars.front().x < x0 - 20);
    assert(v.cars.front().x < v.cars.back().x);
    assert(!has(ev, "tramStopMissed") && !has(ev, "crash"));
    // moving: it does not (the button is greyed out meanwhile – game_map.cpp canTurnAround)
    const int dir = v.dir;
    const double s1 = v.s;
    assert(!tram.canChangeEnds() && !tram.changeEnds());
    assert(v.dir == dir && v.s == s1);
    // stopped again: it changes ends once more – and heads east as at first
    tram.lever = -1;
    run(tram, 12, ev);
    assert(tram.speed() < 0.01);
    assert(tram.changeEnds() && v.dir == 1);
    tram.lever = 1;
    run(tram, 5, ev);
    assert(v.cars.front().x > v.cars.back().x && tram.speed() > 2);
    std::printf("  standing: changes ends, drives back west; moving: refused\n");
  }

  // ---- with its doors open it does not; shut, it does
  {
    Setup u = setup();
    TramDriver& tram = *u.tram;
    std::vector<TramEvent> ev;
    tram.toggleDoors(ev);
    run(tram, 2, ev);
    assert(tram.doorsOpen && !tram.canChangeEnds() && !tram.changeEnds() && tram.v.dir == 1);
    tram.toggleDoors(ev);
    run(tram, 2, ev);
    assert(!tram.doorsOpen && tram.changeEnds() && tram.v.dir == -1);
    std::printf("  doors open: refused\n");
  }

  // ---- at a stop, served: changing ends and driving off is not a stop missed
  {
    Setup u = setup(302);
    TramDriver& tram = *u.tram;
    std::vector<TramEvent> ev;
    run(tram, 0.2, ev);
    assert(tram.standingAtStop() || tram.atUnservedStop());
    tram.toggleDoors(ev);
    run(tram, 20, ev);
    assert(tram.passengers() == 0 && tram.served == 1);
    tram.toggleDoors(ev);
    run(tram, 2, ev);
    assert(tram.changeEnds());
    tram.lever = 1;
    run(tram, 20, ev);
    assert(!has(ev, "tramStopMissed") && !has(ev, "tramDoorsEarly"));
    std::printf("  at a stop: no stop missed after changing ends\n");
  }

  // ---- another tram right behind it: no room to change ends – nothing changed, nothing overlaps
  {
    Setup u = setup();
    TramDriver& tram = *u.tram;
    RailVehicle& v = tram.v;
    const double len = consistLength(*v.consist);
    RailVehicle* other = u.rail->spawnAt(0, v.s - len - 0.4, 1, 0);
    assert(other);
    const double s0 = v.s;
    assert(tram.canChangeEnds() && !tram.changeEnds());
    assert(v.dir == 1 && v.s == s0 && overlap(v, *other) == 0);
    std::printf("  a tram right behind: refused, untouched\n");
  }

  // ---- another tram 15 m behind it: it changes ends, drives towards it and stops short – no overlap
  {
    Setup u = setup();
    TramDriver& tram = *u.tram;
    RailVehicle& v = tram.v;
    const double len = consistLength(*v.consist);
    RailVehicle* other = u.rail->spawnAt(0, v.s - len - 15, 1, 0);
    assert(other);
    assert(tram.changeEnds() && v.dir == -1);
    assert(tram.ahead.vehicle < 16);
    std::vector<TramEvent> ev;
    tram.lever = 0.3;
    double worst = 0;
    run(tram, 20, ev, [&] { worst = std::max(worst, overlap(v, *other)); });
    assert(worst == 0);
    assert(tram.ahead.vehicle < 0.5);
    std::printf("  a tram 15 m behind: changes ends, runs up to it, no overlap\n");
  }

  // ---- its line: the line back from here
  {
    Setup u = setup();
    RailTraffic& rail = *u.rail;
    rail.setLines({RailLine{"1", "West", "East", "#c00", 0, {PathDir{0, 1}}}, RailLine{"1", "East", "West", "#c00", 0, {PathDir{0, -1}}}});
    TramDriver& tram = *u.tram;
    rail.assignLine(tram.v, "1");
    assert(tram.v.line && rail.lines[static_cast<size_t>(tram.v.line->index)].to == "East");
    assert(tram.changeEnds());
    assert(tram.v.line && rail.lines[static_cast<size_t>(tram.v.line->index)].to == "West");
    assert(rail.lines[static_cast<size_t>(tram.v.line->index)].seq[static_cast<size_t>(tram.v.line->k)] == (PathDir{0, -1}));
    std::printf("  its line: the line back\n");
  }

  std::printf("tramturn_test: ok\n");
  return 0;
}
