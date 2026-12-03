// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The tram teleported and sent to a place (2.1.2, the port's – 1.7.7 offers neither for the tram): the track nearest a
 * place tapped, facing the way asked; put there – or at the nearest free place along the track where another tram
 * stands; and "drive here": by itself over the switches to the place, where it stops (from the other end where the
 * place lies behind it).
 */
// LINK: sim game world core platform geo
#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <vector>

#include "sim/rail.h"
#include "sim/signals.h"
#include "sim/tramdrive.h"
#include "world/world.h"

using namespace fs;

namespace {

constexpr double DT = 1.0 / 30;
constexpr double END = 2000;

std::vector<double> line(const std::vector<std::pair<double, double>>& pts) {
  std::vector<double> out;
  for (const auto& [x, z] : pts) out.insert(out.end(), {x, 100, z});
  return out;
}

RailJson piece(std::vector<double> p, std::vector<int> a, std::vector<int> b) {
  RailJson r;
  r.k = RAIL_TRAM;
  r.p = std::move(p);
  r.a = std::move(a);
  r.b = std::move(b);
  return r;
}

/** A straight track east for 2 km, forking at its end to the north-east and the south-east; and a piece of its own far away. */
std::vector<RailJson> network() {
  std::vector<double> main;
  for (double x = 0; x <= END; x += 10) main.insert(main.end(), {x, 100, 0});
  return {
      piece(main, {}, {1 * 2, 2 * 2}),
      piece(line({{END, 0}, {END + 30, -3}, {END + 60, -12}, {END + 100, -30}, {END + 200, -80}}), {0 * 2 + 1, 2 * 2}, {}),
      piece(line({{END, 0}, {END + 30, 3}, {END + 60, 12}, {END + 100, 30}, {END + 200, 80}}), {0 * 2 + 1, 1 * 2}, {}),
      piece(line({{0, 3000}, {100, 3000}, {200, 3000}}), {}, {}),
  };
}

WorldJson emptyWorld() {
  WorldJson json;
  json.version = 1;
  json.meta.name = "Test";
  json.meta.minX = -100;
  json.meta.maxX = 2300;
  json.meta.minZ = -200;
  json.meta.maxZ = 3100;
  json.meta.tileSize = 500;
  return json;
}

double half() { return 0.5; }

struct Setup {
  std::unique_ptr<World> world = std::make_unique<World>(emptyWorld());
  std::unique_ptr<SignalSystem> signals = std::make_unique<SignalSystem>(Sparse<SignalControllerJson>());
  std::unique_ptr<RailTraffic> rail;
  std::unique_ptr<TramDriver> tram;
  explicit Setup(double s) {
    rail = std::make_unique<RailTraffic>(network(), half);
    rail->target = 0;
    RailVehicle* v = rail->spawnAt(0, s, 1, 0);
    assert(v);
    tram = std::make_unique<TramDriver>(*rail, *v, *world, *signals, half);
  }
};

/** drives by itself until it says it has arrived (or `seconds` have gone) */
bool driveThere(TramDriver& tram, double seconds) {
  std::vector<TramEvent> ev;
  for (double t = 0; t < seconds && !tram.arrived; t += DT) {
    tram.drive(ev);
    tram.step(DT, ev);
  }
  return tram.arrived;
}

}  // namespace

int main() {
  const double PI = std::numbers::pi;
  const std::vector<int> kinds = {RAIL_TRAM, RAIL_LIGHT};

  // ---- the track nearest a place: on it, facing the way asked (yaw 0 = north; −π/2 east)
  {
    Setup u(1500);
    const std::optional<TrackSpot> east = nearestTrack(*u.rail, 500, 30, 150, kinds, -PI / 2);
    assert(east && east->path == 0 && std::abs(east->s - 500) < 0.01 && std::abs(east->dist - 30) < 0.01 && east->dir == 1);
    assert(std::abs(east->x - 500) < 0.01 && std::abs(east->z) < 0.01);
    const std::optional<TrackSpot> west = nearestTrack(*u.rail, 500, -20, 150, kinds, PI / 2);
    assert(west && west->path == 0 && west->dir == -1);
    // (the branch to the south-east: on it)
    const std::optional<TrackSpot> se = nearestTrack(*u.rail, END + 150, 60, 150, kinds, -PI / 2);
    assert(se && se->path == 2 && se->dist < 5);
    // nothing within reach
    assert(!nearestTrack(*u.rail, 500, 400, 150, kinds));
    std::printf("  the nearest track: ok\n");
  }

  // ---- put there – where another tram stands, at the nearest free place along the track, without touching it
  {
    Setup u(1500);
    RailTraffic& rail = *u.rail;
    const TrackSpot at{0, 800, 1, 800, 0, 0};
    RailVehicle* a = placeFree(rail, at);
    assert(a && a->path == 0 && a->dir == 1 && std::abs(a->s - 800) < 0.01 && !rail.overlaps(*a, 1.0));
    RailVehicle* b = placeFree(rail, at);
    assert(b && b != a && b->path == 0 && b->dir == 1 && std::abs(b->s - 800) > 5 && std::abs(b->s - 800) <= 150);
    assert(!rail.overlaps(*b, 1.0) && !rail.overlaps(*a, 0.9));
    // (no place free anywhere within the search: none)
    assert(!placeFree(rail, at, "single", 0));
    std::printf("  put on the track: at the place, else beside the other – no overlap\n");
  }

  // ---- drive here: over the switch to the south-east branch, and it stops there
  {
    Setup u(1500);
    TramDriver& tram = *u.tram;
    assert(tram.setGoal(2, 150));
    assert(tram.goal && tram.goal->route.size() == 2 && tram.goal->route.back().path == 2 && !tram.arrived);
    assert(driveThere(tram, 400));
    assert(tram.v.path == 2 && std::abs(tram.v.s - 150) < 2 && tram.speed() < 0.3 && !tram.goal);
    std::printf("  drive here: over the switch, stops at %.1f m of the branch\n", tram.v.s);
  }
  // … and to the north-east one
  {
    Setup u(1500);
    TramDriver& tram = *u.tram;
    assert(tram.setGoal(1, 120));
    assert(driveThere(tram, 400));
    assert(tram.v.path == 1 && std::abs(tram.v.s - 120) < 2);
  }

  // ---- a place behind it: it changes ends and drives back there
  {
    Setup u(1500);
    TramDriver& tram = *u.tram;
    assert(tram.setGoal(0, 1000));
    assert(tram.v.dir == -1);
    assert(driveThere(tram, 400));
    assert(tram.v.path == 0 && std::abs(tram.v.s - 1000) < 2 && tram.speed() < 0.3);
    std::printf("  a place behind it: changes ends, stops at %.1f m\n", tram.v.s);
  }

  // ---- a track that does not join its own: no way there – nothing changed
  {
    Setup u(1500);
    TramDriver& tram = *u.tram;
    assert(!tram.setGoal(3, 100));
    assert(!tram.goal && tram.v.dir == 1 && tram.v.path == 0 && std::abs(tram.v.s - 1500) < 1.5);
    std::printf("  no way there: refused\n");
  }

  std::printf("tramgoto_test: ok\n");
  return 0;
}
