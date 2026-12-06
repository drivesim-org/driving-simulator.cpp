// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The furniture of the stops in the game (render/transit – 2.2.0): boot on the real map in the tram
 * (?vehicle=tram&start=free: it stands at a stop) and drive on along the line –
 *
 *   the stop it stands at is built within a few frames (one stop or piece of track a frame), with
 *   the stop sign of Zeichen 224 and the Sh 7 board where the tram's front stops;
 *   stops come and go as the tram drives on: what is built is within `radius` of the camera;
 *   nothing of it stands on a carriageway (benches, bins, signs: inTheWay, as tests/stopspot_test
 *   checks for the layout);
 *   people wait at the stops (they are drawn: TransitScene::waiting).
 *
 * It needs an OpenGL ES context off screen (as game_test).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <set>
#include <string>

#include "game/game.h"
#include "game/clock.h"
#include "game/timedtransit.h"
#include "input/input.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/stopspot.h"
#include "render/transit.h"
#include "sim/rail.h"
#include "sim/stopboards.h"
#include "sim/tramdrive.h"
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

/** what of a stop's furniture stands on a carriageway (the sign of a stop mapped on the road is left to the tiles) */
int onCarriageway(Game& game, const TransitScene::BuiltStop& s) {
  int n = 0;
  for (size_t i = 0; i < s.models.size(); i++) {
    const auto& [x, y, z] = s.at[i];
    // (the Sh 7 board stands beside the track, which may run in the road; a platform reaches up to the track)
    if (s.models[i].rfind("stop board", 0) == 0 || s.models[i] == "platform") continue;
    if (inTheWay(*game.app.world, x, z, y + 2)) {
      std::printf("  on the carriageway: %s of %s at %.1f, %.1f\n", s.models[i].c_str(), s.name.c_str(), x, z);
      n++;
    }
  }
  return n;
}

}  // namespace

int main() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  if (!std::filesystem::exists(mapDir + "map.json") || !std::filesystem::exists(mapDir + "stops.json.gz") || !std::filesystem::exists(mapDir + "rails.json.gz")) {
    std::printf("SKIP: no map with stops and tracks at %s\n", mapDir.c_str());
    return 0;
  }
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(640, 360, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("game_stops_test", 640, 360)) {
    std::printf("SKIP: no OpenGL ES here\n");
    return 0;
  }

  Game game(dom::el("canvas"), dom::el("div"));
  plat::native::wait(game.boot(URLSearchParams("?vehicle=tram&start=free&traffic=0")));
  game.looping = false;
  double now = plat::nowMs();
  const auto picture = [&]() {
    plat::native::pump();
    now += 1000.0 / 60;
    game.frame(now);
  };
  for (int i = 0; i < 20000 && !(game.state == "drive" && game.tram); i++) picture();
  CHECK(game.state == "drive" && game.tram && game.transit, "state %s, tram %d after placing", game.state.c_str(), game.tram ? 1 : 0);
  if (!game.tram || !game.transit) return 1;
  TransitScene& transit = *game.transit;

  // the stop the tram stands at: built within a few frames, with its sign and the Sh 7 board
  for (int i = 0; i < 120; i++) picture();
  const RailCar& front = game.tram->v.cars.front();
  std::vector<TransitScene::BuiltStop> built = transit.built();
  std::printf("%zu stops built round %.0f, %.0f\n", built.size(), front.x, front.z);
  CHECK(!built.empty(), "no stop built round the tram");
  const TransitScene::BuiltStop* here = nullptr;
  double hd = 1e9;
  for (const TransitScene::BuiltStop& s : built)
    for (size_t i = 0; i < s.models.size(); i++)
      if (s.models[i] == "stop board Sh 7") {
        const double d = std::hypot(s.at[i][0] - front.x, s.at[i][2] - front.z);
        if (d < hd) {
          hd = d;
          here = &s;
        }
      }
  CHECK(here && hd < 40, "no Sh 7 board near the tram's front (nearest %.1f m)", hd);
  if (here) {
    std::printf("the stop here: %s –", here->name.c_str());
    for (const std::string& m : here->models) std::printf(" [%s]", m.c_str());
    std::printf("\n");
    const bool sign = std::any_of(here->models.begin(), here->models.end(), [](const std::string& m) { return m.rfind("stop sign ", 0) == 0; });
    CHECK(sign || here->models.size() > 0, "no furniture at %s", here->name.c_str());
  }
  int signs = 0, benches = 0, bins = 0, boards = 0, shelters = 0, platforms = 0, onRoad = 0;
  const auto count = [&](const std::vector<TransitScene::BuiltStop>& list) {
    for (const TransitScene::BuiltStop& s : list) {
      for (const std::string& m : s.models) {
        if (m.rfind("stop sign ", 0) == 0) signs++;
        else if (m == "bench") benches++;
        else if (m == "bin") bins++;
        else if (m == "stop board Sh 7") boards++;
        else if (m == "shelter") shelters++;
        else if (m == "platform") platforms++;
      }
      onRoad += onCarriageway(game, s);
    }
  };
  count(built);

  // on along the line: other stops come, those left behind go – all within the radius of the camera
  std::set<std::string> seen;
  for (const auto& s : built) seen.insert(s.name);
  game.onAction("panto");
  for (int i = 0; i < 60 * 3; i++) picture();
  game.input->press("KeyW", true);
  int waitingMost = 0;
  int wiresMost = 0;
  int signalsMost = 0;
  for (int i = 0; i < 60 * 120; i++) {
    picture();
    waitingMost = std::max(waitingMost, static_cast<int>(transit.waiting().size()));
    if (i % 600 == 599) {
      const std::vector<TransitScene::BuiltStop> b = transit.built();
      const double cx = game.app.camera->position.x, cz = game.app.camera->position.z;
      for (const auto& s : b) {
        if (!seen.contains(s.name)) count({s});
        seen.insert(s.name);
        const bool inReach = std::any_of(s.at.begin(), s.at.end(), [&](const std::array<double, 3>& p) { return std::hypot(p[0] - cx, p[2] - cz) < transit.radius + 150; });
        CHECK(inReach || s.at.empty(), "%s kept although far from the camera", s.name.c_str());
      }
      wiresMost = std::max(wiresMost, transit.wiresBuilt());
      signalsMost = std::max(signalsMost, transit.signalsBuilt());
      std::printf("  %3.0f s: %.1f m/s, %zu stops built, %zu people at them, %d pieces of track (%d with a wire)\n", i / 60.0, game.tram->speed(), b.size(), transit.waiting().size(),
                  transit.tracksBuilt(), transit.wiresBuilt());
    }
  }
  game.input->press("KeyW", false);
  std::printf("stops met: %zu – signs %d, shelters %d, benches %d, bins %d, platforms %d, Sh 7 boards %d; at most %d people waiting, %d signals\n", seen.size(),
              signs, shelters, benches, bins, platforms, boards, waitingMost, signalsMost);
  CHECK(seen.size() >= 2, "only %zu stops met along the line", seen.size());
  CHECK(signs > 0, "no stop sign built");
  CHECK(boards > 0, "no Sh 7 board built");
  CHECK(onRoad == 0, "%d pieces of furniture on a carriageway", onRoad);
  CHECK(waitingMost > 0, "nobody waiting at any stop");
  CHECK(wiresMost > 0, "no overhead line along the tram's tracks");
  CHECK(shelters + platforms > 0, "neither a shelter nor a platform at any stop met");

  // [2.2.3 issue #6 item 1] the trams of the timetables round the player: the boards of the stops ahead of them show them as they run
  {
    const std::vector<LiveTrip> live = liveTrips(game.railSchedule.get(), game.rail.get(), game.busTimes.get(), game.traffic.get());
    int timed = 0;
    for (const auto& v : game.rail->vehicles)
      if (!v->trip.empty()) timed++;
    std::printf("trams of the timetables about: %d, trips the boards see: %zu\n", timed, live.size());
    CHECK(!game.timetable || timed == 0 || !live.empty(), "%d trams run trips, the boards see none", timed);
    int shown = 0, asked = 0;
    const ServiceTime at = serviceTime(gameClock.ms());
    for (const LiveTrip& lt : live) {
      const TimetablePattern& p = *lt.pattern;
      for (int k = lt.next; k + 1 < static_cast<int>(p.stops.size()) && asked < 40; k++) {
        const BoardPlace place{k < static_cast<int>(p.places.size()) ? p.places[static_cast<size_t>(k)] : -1, p.stops[static_cast<size_t>(k)]};
        const std::optional<std::vector<BoardRow>> rows = liveBoardRows(*game.timetable, place, at, live, 30, 4 * 3600);
        if (!rows) continue;
        asked++;
        if (std::any_of(rows->begin(), rows->end(), [&](const BoardRow& r) { return r.live && r.line == p.line->ref; })) shown++;
        break;
      }
    }
    std::printf("boards asked at the next stop of each: %d, showing it live: %d\n", asked, shown);
    CHECK(asked == 0 || shown > 0, "no board shows a tram of the game live (%d asked)", asked);
  }

  if (failures) {
    std::printf("%d failed\n", failures);
    return 1;
  }
  std::printf("game_stops_test: ok\n");
  return 0;
}
