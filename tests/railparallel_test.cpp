// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Trams on two parallel tracks (a double track, 3 m between the middles of the tracks – straight, in a tight curve,
 * and past a switch on one of them) pass each other without minding each other (2.1.2, issue #1: they braked, waited
 * and counted as a crash) – a tram on the neighbouring track is not in the way; only where the tracks really cross or
 * join do they matter to each other.  The player's tram (RailTraffic::clearAhead, TramDriver::step) and those of the
 * traffic (RailTraffic::update).
 */
// LINK: sim game world core platform geo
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
constexpr double GAP = 3.0;

int failures = 0;
void ok(bool cond, const char* what) {
  std::printf("  %s %s\n", cond ? "ok  " : "FAIL", what);
  if (!cond) failures++;
}

RailJson piece(std::vector<std::pair<double, double>> pts, std::vector<int> a = {}, std::vector<int> b = {}) {
  RailJson r;
  r.k = RAIL_TRAM;
  for (const auto& [x, z] : pts) r.p.insert(r.p.end(), {x, 100, z});
  r.a = std::move(a);
  r.b = std::move(b);
  return r;
}

std::vector<std::pair<double, double>> straight(double z, double x0, double x1) {
  std::vector<std::pair<double, double>> out;
  for (double x = x0; x <= x1 + 0.01; x += 5) out.push_back({x, z});
  return out;
}

/** a half circle round (0, 1000) of radius r, then straight on back west – a track 800 m long with a tight curve in its middle */
std::vector<std::pair<double, double>> bend(double r) {
  std::vector<std::pair<double, double>> out;
  for (double x = -300; x < 0; x += 5) out.push_back({x, 1000 - r});
  for (int i = 0; i <= 36; i++) {
    const double a = -std::numbers::pi / 2 + std::numbers::pi * i / 36;
    out.push_back({r * std::cos(a), 1000 + r * std::sin(a)});
  }
  for (double x = -5; x >= -300; x -= 5) out.push_back({x, 1000 + r});
  return out;
}

WorldJson emptyWorld() {
  WorldJson json;
  json.version = 1;
  json.meta.name = "Test";
  json.meta.minX = -400;
  json.meta.maxX = 1100;
  json.meta.minZ = -100;
  json.meta.maxZ = 1100;
  json.meta.tileSize = 500;
  return json;
}

double half() { return 0.5; }
/** the player's car: near enough that the traffic's trams stay (they go when further than 900 m), off the tracks */
RailPlayer near(double x, double z) { return RailPlayer{x, 100, z, 0, 4.3, 1.8}; }

struct Net {
  std::unique_ptr<RailTraffic> rail;
  explicit Net(std::vector<RailJson> json) {
    rail = std::make_unique<RailTraffic>(json, half);
    rail->target = 0;
  }
};

/** a tram of the traffic runs `seconds` along its track: did it ever stop for something (blocked) – and how far did it get */
struct Run {
  bool blocked = false;
  double moved = 0;
};
Run run(RailTraffic& rail, RailVehicle& v, double seconds, const RailPlayer& player) {
  Run r;
  const double s0 = v.s;
  const int p0 = v.path;
  for (double t = 0; t < seconds; t += DT) {
    rail.update(DT, player);
    if (v.blocked && !r.blocked) std::printf("    (blocked at %.1f s: piece %d, %.1f m, %.1f m/s)\n", t, v.path, v.s, v.speed);
    if (v.blocked) r.blocked = true;
  }
  r.moved = v.path == p0 ? std::abs(v.s - s0) : 1e9;
  return r;
}

}  // namespace

int main() {
  World world(emptyWorld());
  SignalSystem signals{Sparse<SignalControllerJson>()};

  // ---- a straight double track: the player's tram stands on one, one of the traffic passes it on the other
  {
    Net n({piece(straight(0, 0, 1000)), piece(straight(GAP, 0, 1000))});
    RailTraffic& rail = *n.rail;
    RailVehicle* mine = rail.spawnAt(0, 500, 1, 0);
    RailVehicle* other = rail.spawnAt(1, 440, -1, 0);
    TramDriver tram(rail, *mine, world, signals, half);
    ok(rail.clearAhead(*mine, 150) == INFINITY, "straight: nothing on the player's track ahead");
    ok(!rail.overlaps(*mine, 1.0), "straight: the tram beside it does not overlap it");
    // (another one comes along the neighbouring track and passes it)
    rail.remove(other);
    other = rail.spawnAt(1, 400, 1, 8);
    const Run r = run(rail, *other, 25, near(500, -60));
    ok(!r.blocked && r.moved > 150, "straight: the traffic's tram passes the player's without stopping");
    // the player's drives past it the other way
    RailVehicle* oncoming = rail.spawnAt(1, 900, -1, 0);
    (void)oncoming;
    std::vector<TramEvent> ev;
    tram.lever = 1;
    for (double t = 0; t < 30; t += DT) tram.step(DT, ev);
    bool crash = false;
    for (const TramEvent& e : ev) crash = crash || e.fault == "crash";
    ok(!crash && tram.v.s > 750 && tram.ahead.vehicle == INFINITY, "straight: the player's tram passes the one beside it, no crash");
    // and changes ends beside it
    tram.lever = -1;
    for (double t = 0; t < 30; t += DT) tram.step(DT, ev);
    ok(tram.speed() < 0.1 && tram.changeEnds(), "straight: it changes ends beside the other");
  }

  // ---- a tight curve (18 m and 21 m round) on the double track
  {
    Net n({piece(bend(18)), piece(bend(18 + GAP))});
    RailTraffic& rail = *n.rail;
    const double mid = rail.net.paths[0].len / 2;
    const double midOut = rail.net.paths[1].len / 2;
    RailVehicle* inner = rail.spawnAt(0, mid + 15, 1, 0);
    RailVehicle* outer = rail.spawnAt(1, midOut + 15, 1, 0);
    ok(!rail.overlaps(*inner, 1.0) && !rail.overlaps(*outer, 1.0), "curve: two trams side by side do not overlap");
    ok(rail.clearAhead(*inner, 150) == INFINITY && rail.clearAhead(*outer, 150) == INFINITY, "curve: neither has the other in its way");
    // (the one on the outer track stands – the player's –, one of the traffic comes round the inner track past it:
    //  in the curve the middles of the outer cars come closer to the inner track)
    outer->player = true;
    rail.remove(inner);
    inner = rail.spawnAt(0, mid - 80, 1, 7);
    const Run r = run(rail, *inner, 30, near(-100, 940));
    ok(!r.blocked && r.moved > 150, "curve: the traffic's tram passes the one on the outer track without stopping");
  }

  // ---- a switch on one track (a branch leaving away from the other track): a tram on the other track near it does not hold it
  {
    Net n({
        piece(straight(0, 0, 500), {}, {1 * 2, 2 * 2}),
        piece(straight(0, 500, 1000), {0 * 2 + 1, 2 * 2}, {}),
        piece({{500, 0}, {530, -2}, {560, -8}, {600, -20}, {700, -60}}, {0 * 2 + 1, 1 * 2}, {}),
        piece(straight(GAP, 0, 1000)),
    });
    RailTraffic& rail = *n.rail;
    // (the other track's tram stands beside the switch)
    RailVehicle* beside = rail.spawnAt(3, 515, 1, 0);
    // (it stays there: the player's – not moved by the traffic)
    beside->player = true;
    RailVehicle* v = rail.spawnAt(0, 400, 1, 8);
    const Run r = run(rail, *v, 25, near(500, -100));
    ok(!r.blocked && (v->path == 1 || v->path == 2), "switch: the traffic's tram goes over the switch beside the other");
    // the player's: it claims the switch ahead though a tram stands beside it on the other track
    RailVehicle* mine = rail.spawnAt(0, 475, 1, 0);
    mine->player = true;
    rail.update(DT, near(500, -100));
    ok(!mine->crossingsAhead.empty(), "switch: the player's tram gets the switch ahead");
  }

  if (failures) {
    std::printf("railparallel_test: %d failed\n", failures);
    return 1;
  }
  std::printf("railparallel_test: ok\n");
  return 0;
}
