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

/** A polyline of track through the corners given (x, z, …), a point every 5 m. */
RailJson line(const std::vector<double>& xz, const std::vector<int>& a, const std::vector<int>& b) {
  RailJson r;
  r.k = RAIL_TRAM;
  for (size_t k = 0; k + 3 < xz.size(); k += 2) {
    const RailJson seg = piece(xz[k], xz[k + 1], xz[k + 2], xz[k + 3]);
    for (size_t i = k == 0 ? 0 : 3; i < seg.p.size(); i++) r.p.push_back(seg.p[i]);
  }
  r.a = a;
  r.b = b;
  return r;
}

/**
 * 2.2.0 (issue #3 item 10: "a tram stopped between stops and then did not drive any more"): a single track between two
 * stretches of double track, a tram coming to it from each end at the same time – they met nose to nose on it and
 * stood there for good (1.7.7 too).  Now the one that comes second waits before the switch until the other is out.
 */
void singleTrack() {
  std::printf("a single track, a tram coming from each end: one waits at the switch, both get through\n");
  // 0, 1: the double track in the west (1 swings in to the switch at 0, 0); 2: the single track; 3, 4: the double track in the east
  RailTraffic t({line({-400, 0, 0, 0}, {}, {3, 4}), line({-400, 4, -30, 4, 0, 0}, {}, {1, 4}), line({0, 0, 600, 0}, {1, 3}, {6, 8}),
                 line({600, 0, 630, -4, 1000, -4}, {5, 8}, {}), line({600, 0, 630, 4, 1000, 4}, {5, 6}, {})},
                seeded);
  t.target = 0;
  t.far = 1e9;
  ok(t.net.paths[2].way == 0 && t.net.paths[0].way != 0 && t.net.paths[3].way != 0, "the middle piece is a single track, the others double");
  // (each on its line: east on the southern tracks, west on the northern – keeping right)
  t.setLines({RailLine{"E", "W", "E", "", 0, {{0, 1}, {2, 1}, {4, 1}}}, RailLine{"W", "E", "W", "", 0, {{3, -1}, {2, -1}, {1, -1}}}});
  RailVehicle* east = t.spawnAt(0, 300, 1);
  RailVehicle* west = t.spawnAt(3, 100, -1);
  assert(east && west);
  t.assignLine(*east);
  t.assignLine(*west);
  const int eastId = east->id, westId = west->id;
  double worst = 0, longest = 0, still = 0;
  bool eastThrough = false, westThrough = false;
  for (int i = 0; i < 60 * 240 && !(eastThrough && westThrough); i++) {
    t.update(1.0 / 60, far);
    const RailVehicle* e = t.byId(eastId);
    const RailVehicle* w = t.byId(westId);
    if (!e || !w) break;
    worst = std::max(worst, overlap(*e, *w));
    // (through: its rear end beyond the switch at the other end)
    if (e->cars.back().x > 640) eastThrough = true;
    if (w->cars.back().x < -40) westThrough = true;
    still = e->speed < 0.05 && w->speed < 0.05 ? still + 1.0 / 60 : 0;
    longest = std::max(longest, still);
  }
  char what[160];
  std::snprintf(what, sizeof what, "both through the single track within four minutes (east-bound %d, west-bound %d; both standing for %.0f s at most)", eastThrough, westThrough, longest);
  ok(eastThrough && westThrough, what);
  std::snprintf(what, sizeof what, "they did not run into each other (deepest %.2f m)", worst);
  ok(worst < 0.3, what);
}

/**
 * The last way out (2.2.0): two trams already nose to nose on the single track (the timetable may put them so) – after a
 * while one of them changes ends and goes back the way it came, the other follows it out; they do not run through each
 * other.
 */
void noseToNose() {
  std::printf("two trams nose to nose on a single track: one changes ends and goes back, the other follows it out\n");
  RailTraffic t({line({-400, 0, 0, 0}, {}, {3, 4}), line({-400, 4, -30, 4, 0, 0}, {}, {1, 4}), line({0, 0, 600, 0}, {1, 3}, {6, 8}),
                 line({600, 0, 630, -4, 1000, -4}, {5, 8}, {}), line({600, 0, 630, 4, 1000, 4}, {5, 6}, {})},
                seeded);
  t.target = 0;
  t.far = 1e9;
  RailVehicle* a = t.spawnAt(2, 250, 1);
  RailVehicle* b = t.spawnAt(2, 400, -1);
  assert(a && b);
  const int aId = a->id, bId = b->id;
  double worst = 0;
  bool bThrough = false;
  for (int i = 0; i < 60 * 240 && !bThrough; i++) {
    t.update(1.0 / 60, far);
    const RailVehicle* x = t.byId(aId);
    const RailVehicle* y = t.byId(bId);
    if (!x || !y) break;
    worst = std::max(worst, overlap(*x, *y));
    // (both off the single track: every car beyond one of its switches)
    const auto off = [](const RailVehicle& v) {
      for (const RailCar& c : v.cars)
        if (c.x > -40 && c.x < 640) return false;
      return true;
    };
    if (off(*x) && off(*y)) bThrough = true;
  }
  ok(bThrough, "both off the single track within four minutes");
  char what[160];
  std::snprintf(what, sizeof what, "they did not run through each other (deepest %.2f m)", worst);
  ok(worst < 0.3, what);
}

int main() {
  singleTrack();
  noseToNose();
  oneTrack();
  crossing();
  playersTram();
  std::printf(failures ? "railcollide: %d FAILED\n" : "railcollide: all checks passed\n", failures);
  return failures ? 1 : 0;
}
