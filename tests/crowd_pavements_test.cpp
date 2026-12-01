// SPDX-License-Identifier: AGPL-3.0-only
// LINK: game sim render i18n audio input engine world core platform geo
/**
 * The people on foot keep to the pavements on the real map (2.1.2, issue #1 item 6 – beyond the original's tests,
 * which hold it on a test town: pedestrians_test "a whole town"): round the middle of Baunatal, with the traffic and
 * a full crowd, a minute of play – whoever is not crossing a street stands or walks off the carriageway (beside the
 * lanes of the cars, on a pavement), and the people do cross, too.  (Without the map the case is left out.)
 *
 *   tools/t.sh crowd_pavements_test [X Z]     (another place of the map)
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>

#include "sim/pedestrians.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "tests/game_realmap.h"

using namespace fs;

int main(int argc, char** argv) {
  std::unique_ptr<RealMap> r = openRealMap();
  if (!r) return 0;
  const double x = argc > 2 ? std::atof(argv[1]) : 0, z = argc > 2 ? std::atof(argv[2]) : 0;
  r->loadAround(x, z, 800);
  SignalSystem signals(r->world->signals);
  Traffic traffic(*r->world, *r->lanes, signals);
  traffic.targetCount = 20;
  traffic.crowd->clock = [] { return 12.0; };
  traffic.crowd->target = 120;
  PlayerState player;
  player.x = x;
  player.z = z;
  player.length = 0.6;
  player.width = 0.6;
  player.onFoot = true;
  SurfaceHit hit;
  const double DT = 1.0 / 30;
  std::map<std::string, int> byMode, onRoadBy;
  std::set<int> crossers;
  int samples = 0, onRoad = 0, onLanes = 0;
  for (double t = 0; t < 60; t += DT) {
    signals.update(DT);
    traffic.update(DT, player);
    if (t < 10) continue;
    for (const Walker* w : traffic.crowd->people()) {
      const std::string m = w->state + "/" + traffic.crowd->modeOf(*w);
      byMode[m]++;
      if (w->state == "cross") {
        crossers.insert(w->id);
        continue;
      }
      samples++;
      if (r->world->surfaceAt(w->x, w->z, w->y + 1, hit) && hit.zone == 0) {
        onRoad++;
        onRoadBy[m]++;
        // (on the carriageway of a street – not of a junction, whose area reaches round the corners they walk round)
        if (hit.edge) onLanes++;
      }
    }
  }
  std::printf("%zu people; %d samples of people not crossing, %d of them on a carriageway (%d along a street), %zu crossed\n", traffic.crowd->people().size(), samples,
              onRoad, onLanes, crossers.size());
  for (const auto& [k, n] : byMode) std::printf("  %-12s %6d (on the carriageway %d)\n", k.c_str(), n, onRoadBy[k]);
  int failures = 0;
  const auto ok = [&](bool c, const char* what) {
    std::printf("  %s %s\n", c ? "ok  " : "FAIL", what);
    if (!c) failures++;
  };
  ok(samples > 50000, "people walked about");
  ok(onRoad < samples / 100, "fewer than one in a hundred of those not crossing on a carriageway (corners of junctions)");
  ok(onLanes < samples / 1000, "almost nobody along the lanes of a street but to cross it");
  ok(crossers.size() > 10, "they cross the streets");
  return failures ? 1 : 0;
}
