// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The crossings of tracks on the real map (2.1.2, issue #1 item 5 – beyond the original's tests): found quickly
 * when the rail traffic is made, and round the busiest of them the trams of the traffic, ten minutes of play,
 * neither run into each other nor wait for ever before one.  (Without the map the case is left out.)
 *
 * Two trams running at each other on a single track (without a timetable the traffic sends them either way) – or one
 * turning back at the end of its line into the one behind it – stood nose to nose for good, as in 1.7.7; since 2.2.0
 * (issue #3 item 10) one waits before a single track held the other way, and one that stands nose to nose all the
 * same changes ends after a while (railcollide_test).  The test prints how deep two running at each other got.
 */
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>

#include "sim/rail.h"
#include "tests/game_realmap.h"

using namespace fs;

namespace {

double overlap(const RailVehicle& a, const RailVehicle& b) {
  const std::vector<CarRole>& ra = carLayout(*a.consist);
  const std::vector<CarRole>& rb = carLayout(*b.consist);
  double worst = 0;
  for (size_t i = 0; i < a.cars.size(); i++)
    for (size_t j = 0; j < b.cars.size(); j++) {
      const RailCar& p = a.cars[i];
      const RailCar& q = b.cars[j];
      if (std::abs(p.x - q.x) > 40 || std::abs(p.z - q.z) > 40) continue;
      double nx, nz, depth;
      if (boxOverlap(p.x, p.z, p.yaw, ra[i].len / 2, a.consist->width / 2, q.x, q.z, q.yaw, rb[j].len / 2, b.consist->width / 2, nx, nz, depth))
        worst = std::max(worst, depth);
    }
  return worst;
}

uint32_t seed = 4711;
double seeded() {
  seed = seed * 1103515245u + 12345u;
  return static_cast<double>((seed >> 8) & 0xffffff) / 16777216.0;
}

}  // namespace

int main() {
  const std::string dir = realMapDir();
  if (dir.empty()) {
    std::printf("(no map: left out)\n");
    return 0;
  }
  std::shared_ptr<MapLoader> map = plat::native::wait(MapLoader::open(diskFiles(dir)));
  const std::shared_ptr<const std::vector<RailJson>> rails = plat::native::wait(map->rails());
  const auto t0 = std::chrono::steady_clock::now();
  RailTraffic t(*rails, seeded);
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  size_t diamonds = 0;
  for (const RailNetwork::Crossing& x : t.net.crossings)
    if (x.at.size() == 2 && x.at[0].second > 0 && x.at[1].second > 0) diamonds++;
  std::printf("%zu pieces of track, %zu crossings (%zu on the level between two pieces); the traffic made in %.0f ms\n", t.net.paths.size(), t.net.crossings.size(), diamonds, ms);
  int failures = 0;
  const auto ok = [&](bool c, const std::string& what) {
    std::printf("  %s %s\n", c ? "ok  " : "FAIL", what.c_str());
    if (!c) failures++;
  };
  ok(!t.net.crossings.empty(), "there are crossings of tracks");
  ok(ms < 4000, "found quickly");
  // the place: where most crossings lie within 300 m (of the trams)
  double bx = 0, bz = 0;
  int most = -1;
  for (size_t i = 0; i < t.net.crossings.size(); i += 3) {
    const RailNetwork::Crossing& a = t.net.crossings[i];
    if (t.net.paths[static_cast<size_t>(a.at[0].first)].kind == RAIL_TRAIN) continue;
    int n = 0;
    for (const RailNetwork::Crossing& b : t.net.crossings)
      if (std::abs(a.x - b.x) < 300 && std::abs(a.z - b.z) < 300) n++;
    if (n > most) {
      most = n;
      bx = a.x;
      bz = a.z;
    }
  }
  std::printf("round %.0f, %.0f: %d crossings within 300 m\n", bx, bz, most);
  // the player (a point, without a car: nothing in the trams' way) beside the place, the trams of the traffic round it
  const RailPlayer player{bx + 10, 0, bz + 10, 0, 0, 0};
  t.target = 10;
  t.ringMin = 0;
  t.ringMax = 500;
  t.far = 900;
  double worst = 0, headOn = 0;
  std::map<int, double> standing;
  double longest = 0;
  int longestId = -1;
  int seen = 0;
  const double DT = 0.05;
  for (int i = 0; i < static_cast<int>(600 / DT); i++) {
    t.update(DT, player);
    for (size_t a = 0; a < t.vehicles.size(); a++)
      for (size_t b = a + 1; b < t.vehicles.size(); b++) {
        const double o = overlap(*t.vehicles[a], *t.vehicles[b]);
        // (two running at each other on a single track – or one turning back at the end of its line into the one
        // behind it – stand nose to nose: that is not a crossing's doing, and as in 1.7.7 – counted apart)
        if (t.vehicles[a]->path == t.vehicles[b]->path && t.vehicles[a]->dir != t.vehicles[b]->dir) {
          headOn = std::max(headOn, o);
          continue;
        }
        if (o > 0.3 && worst <= 0.3) {
          for (const RailVehicle* v : {t.vehicles[a].get(), t.vehicles[b].get()}) {
            std::printf("    overlap at %.1f s: tram %d on piece %d at %.1f dir %d, %.1f m/s, blocked %d, dwell %.1f, front %.1f, %.1f; asks for", i * DT, v->id, v->path, v->s, v->dir,
                        v->speed, v->blocked, v->dwell, v->cars[0].x, v->cars[0].z);
            for (int x : v->crossingsAhead) std::printf(" %d", x);
            std::printf("\n");
          }
        }
        worst = std::max(worst, o);
      }
    for (const auto& v : t.vehicles) {
      double& s = standing[v->id];
      // (standing with nothing on the track before it: waiting for a crossing)
      s = v->speed < 0.05 && v->dwell <= 0 && !v->blocked ? s + DT : 0;
      if (s > longest) {
        longest = s;
        longestId = v->id;
      }
    }
    seen = std::max(seen, static_cast<int>(t.vehicles.size()));
  }
  if (const RailVehicle* v = longest >= 120 ? t.byId(longestId) : nullptr)
    std::printf("    tram %d now on piece %d at %.1f dir %d, %.1f m/s, front %.1f, %.1f\n", v->id, v->path, v->s, v->dir, v->speed, v->cars[0].x, v->cars[0].z);
  char what[200];
  std::snprintf(what, sizeof what, "up to %d trams about: none ran into another (deepest %.2f m)", seen, worst);
  ok(seen >= 3 && worst < 0.3, what);
  std::snprintf(what, sizeof what, "none waited for good before a crossing (longest %.0f s, tram %d)", longest, longestId);
  ok(longest < 120, what);
  std::printf("  (head on, on one track: %.2f m deep at worst)\n", headOn);
  return failures ? 1 : 0;
}
