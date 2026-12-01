// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Trams do not run through each other (2.1.2, issue #1 item 5 – beyond the original's tests):
 *
 *  - two trams on one track: the one behind, quicker, comes up behind the other and keeps its distance;
 *  - two lines crossing on the level (a diamond: two tracks over each other without a switch), two trams
 *    reaching it at the same time: one waits until the other is over;
 *  - the player's tram (driven by TramDriver, full power) does not run into a tram standing ahead of it.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>

#include "sim/rail.h"
#include "sim/signals.h"
#include "sim/tramdrive.h"
#include "tests/town.h"

using namespace fs;

namespace {

int failures = 0;
void ok(bool cond, const char* what) {
  std::printf("  %s %s\n", cond ? "ok  " : "FAIL", what);
  if (!cond) failures++;
}

/** A straight piece of track from (x0, z0) to (x1, z1), a point every 5 m. */
RailJson piece(double x0, double z0, double x1, double z1, const std::vector<int>& a = {}, const std::vector<int>& b = {}) {
  const double len = std::hypot(x1 - x0, z1 - z0);
  const int n = std::max(1, static_cast<int>(std::lround(len / 5)));
  RailJson r;
  r.k = RAIL_TRAM;
  for (int i = 0; i <= n; i++) {
    r.p.push_back(x0 + (x1 - x0) * i / n);
    r.p.push_back(100);
    r.p.push_back(z0 + (z1 - z0) * i / n);
  }
  r.a = a;
  r.b = b;
  return r;
}

const RailPlayer far = {5000, 100, 5000, 0, 4.3, 1.8};

double seeded() {
  static uint32_t s = 12345;
  s = (s * 1103515245u + 12345u) % 2147483648u;
  return static_cast<double>(s) / 2147483648.0;
}

/** Do two rail vehicles overlap (any of their cars, as boxes)? The depth of the deepest overlap. */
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

void oneTrack() {
  std::printf("two trams on one track: the one behind keeps its distance\n");
  RailTraffic t({piece(0, 0, 0, -1500)}, seeded);
  t.target = 0;
  t.far = 1e9;
  RailVehicle* ahead = t.spawnAt(0, 400, 1);
  RailVehicle* behind = t.spawnAt(0, 150, 1);
  assert(ahead && behind);
  ahead->speed = 2;
  behind->speed = 15;
  double worst = 0;
  for (int i = 0; i < 60 * 50; i++) {
    // the one ahead crawls (as if held at a signal)
    if (ahead->speed > 2) ahead->speed = 2;
    t.update(0.02, far);
    worst = std::max(worst, overlap(*ahead, *behind));
  }
  ok(worst == 0, "they never overlap");
  ok(behind->s < ahead->s - 20, "the one behind stays behind");
}

void crossing() {
  std::printf("two lines crossing on the level: one waits for the other\n");
  // line A north–south through (0, -300), line B west–east through it: no switch, a diamond
  for (int lag = 0; lag < 6; lag++) {
    RailTraffic t({piece(0, 0, 0, -600), piece(-300, -300, 300, -300)}, seeded);
    t.target = 0;
    t.far = 1e9;
    RailVehicle* a = t.spawnAt(0, 150 + lag * 3, 1);
    RailVehicle* b = t.spawnAt(1, 150, 1);
    assert(a && b);
    a->speed = 10;
    b->speed = 10;
    double worst = 0, aMax = 0, bMax = 0;
    for (int i = 0; i < 60 * 50; i++) {
      t.update(0.02, far);
      worst = std::max(worst, overlap(*a, *b));
      // (each runs on to the end of its line, and back: how far it came)
      if (a->dir > 0) aMax = std::max(aMax, a->s);
      if (b->dir > 0) bMax = std::max(bMax, b->s);
    }
    char what[160];
    std::snprintf(what, sizeof what, "lag %d m: no overlap (%.2f m deep); both over the crossing (A to %.0f, B to %.0f)", lag * 3, worst, aMax, bMax);
    ok(worst == 0 && aMax > 380 && bMax > 380, what);
  }
}

void playersTram() {
  std::printf("the player's tram does not run into one standing ahead\n");
  TownOptions o;
  o.cols = 2;
  o.rows = 1;
  Town town = makeTown(o);
  SignalSystem signals(town.world->signals);
  RailTraffic t({piece(0, 0, 0, -1500)}, seeded);
  t.target = 0;
  t.far = 1e9;
  RailVehicle* ahead = t.spawnAt(0, 300, 1);
  RailVehicle* mine = t.spawnAt(0, 100, 1);
  assert(ahead && mine);
  mine->player = true;
  ahead->speed = 0;
  ahead->dwell = 1000;
  TramDriver d(t, *mine, *town.world, signals, seeded);
  d.lever = 1;
  std::vector<TramEvent> ev;
  double worst = 0;
  for (int i = 0; i < 60 * 50; i++) {
    ev.clear();
    d.step(0.02, ev);
    const RailCar& f = mine->cars[0];
    t.update(0.02, RailPlayer{f.x, f.y, f.z, f.yaw, mine->consist->carLen, mine->consist->width});
    worst = std::max(worst, overlap(*ahead, *mine));
  }
  char what[120];
  std::snprintf(what, sizeof what, "no overlap (%.2f m deep), it stands behind (%.0f < %.0f)", worst, mine->s, ahead->s);
  ok(worst < 0.05 && mine->s < ahead->s, what);
}

}  // namespace

int main() {
  oneTrack();
  crossing();
  playersTram();
  std::printf(failures ? "railcollide: %d FAILED\n" : "railcollide: all checks passed\n", failures);
  return failures ? 1 : 0;
}
