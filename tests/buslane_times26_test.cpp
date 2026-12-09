// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A bus lane at times only (2.6.0, lane n – docs/EDITOR.md 5.5 "bus lanes", "Not built" of 2.4.0: "times on the sign
 * (a bus lane from 7 to 9 only)"; world/types.h BL_PEAK / BL_DAY, busLaneTimes):
 *
 *  - the record: the section's "Bus lane holds" (always / Mon–Fri 7–9, 16–19 h / Mon–Sat 6–20 h) sets the bits, only
 *    on a road with a bus lane; the sign gets the panel 1042-33 with the times, which the signs' times read back;
 *  - the traffic (`Traffic::busLaneNow` by the game's clock): at the junction before a road whose kerb lane is a bus
 *    lane, the cars on the kerb lane keep out of it while it holds – on Tuesday at 8 – and may drive straight into it
 *    on Sunday at noon; one that holds always (no times) keeps them out at noon as well; no clock: it always holds;
 *  - the rule monitor: driving along it is a fault while it holds, none outside its times.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "editor/tools/buslane.h"
#include "editor/tools/section.h"
#include "platform/json.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/signtime.h"
#include "sim/traffic.h"
#include "town.h"
#include "world/lanes.h"
#include "world/types.h"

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

/** Tuesday 8 December 2026, 8:00 in Kassel; the same day at 13:00; Sunday 6 December, 12:00 */
const double TUESDAY_8 = 1796713200000.0, TUESDAY_13 = 1796731200000.0, SUNDAY_12 = 1796554800000.0;

/** the test town, both streets of the middle row two lanes a way, the one east of the middle with bus lanes */
Town busTown(int bl) {
  TownOptions o;
  o.cols = 3;
  o.rows = 3;
  o.wide = {{0, 1, 1, 1}, {1, 1, 2, 1}};
  o.pavement = 2;
  Town town = makeTown(o);
  town.world->edges[town.street(1, 1, 2, 1)]->busLanes = bl;
  town.lanes = std::make_unique<LaneGraph>(*town.world);
  return town;
}

Lane* laneOf(Town& town, int edge, int dir, int idx) {
  const LaneGraph::EdgeLanes* el = town.lanes->edgeLanes[edge];
  if (!el) return nullptr;
  const std::vector<Lane*>& list = dir > 0 ? el->fwd : el->back;
  return idx < static_cast<int>(list.size()) ? list[static_cast<size_t>(idx)] : nullptr;
}

/** twelve cars put on the kerb lane west of the middle, driving east: how many of them went into the bus lane east of it */
int intoBusLane(int bl, std::optional<double> clock) {
  Town town = busTown(bl);
  const int west = town.street(0, 1, 1, 1), east = town.street(1, 1, 2, 1);
  const Edge& we = *town.world->edges[west];
  // (east along the west street: a → b when its a is the west end)
  const int dir = we.a->x < we.b->x ? 1 : -1;
  Lane* kerb = laneOf(town, west, dir, 0);
  const Edge& ee = *town.world->edges[east];
  const int edir = ee.a->x < ee.b->x ? 1 : -1;
  Lane* bus = laneOf(town, east, edir, 0);
  CHECK(kerb && bus && bus->bus == ((bl & (edir > 0 ? BL_FORWARD : BL_BACKWARD)) != 0), "the kerb lane and the bus lane beyond the junction");
  if (!kerb || !bus) return -1;
  SignalSystem signals(town.world->signals);
  Traffic traffic(*town.world, *town.lanes, signals);
  traffic.targetCount = 0;
  traffic.taxiShare = 0;
  if (clock) {
    const double at = *clock;
    traffic.clockMs = [at] { return at; };
  }
  const PlayerState player{.x = 50, .y = 100, .z = 150, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
  int went = 0;
  for (int k = 0; k < 12; k++) {
    TrafficCar* car = traffic.addCar(*kerb, kerb->len - 20);
    const auto alive = [&] { return std::find(traffic.cars.begin(), traffic.cars.end(), car) != traffic.cars.end(); };
    bool in = false;
    for (int step = 0; step < 30 * 20 && alive() && !in; step++) {
      traffic.update(1.0 / 30, player);
      if (!alive()) break;
      in = (car->lane && car->lane == bus) || (car->conn && car->conn->to == bus) || (car->next && car->next->to == bus);
    }
    if (in) went++;
    if (alive()) traffic.removeCar(car);
  }
  return went;
}

void record() {
  CHECK(std::string(busLaneTimes(0)).empty() && std::string(busLaneTimes(BL_FORWARD | BL_TAXI)).empty(), "no times: none");
  for (const int bit : {BL_PEAK, BL_DAY}) {
    const std::optional<TimeWindow> w = parseTimeWindow(busLaneTimes(bit));
    CHECK(w && hasDays(*w), "%s: a time the signs read, with days", busLaneTimes(bit));
  }
  const std::optional<TimeWindow> peak = parseTimeWindow(busLaneTimes(BL_PEAK));
  if (peak) {
    CHECK(holds(*peak, signTimeOf(TUESDAY_8)) && !holds(*peak, signTimeOf(TUESDAY_13)) && !holds(*peak, signTimeOf(SUNDAY_12)), "the rush hours: Tuesday at 8, not at 13, not on Sunday");
    CHECK(windowText(*peak).find("7") != std::string::npos, "its panel: %s", windowText(*peak).c_str());
  }
  // the plates
  const std::vector<std::string> plates = ed::busLanePlates(BL_FORWARD | BL_TAXI | BL_PEAK);
  CHECK(plates.size() == 3 && plates[0] == "245" && plates[1] == "1026-30" && plates[2].rfind("1042-33:", 0) == 0, "245, taxis, the times (%zu)", plates.size());
  if (plates.size() == 3) CHECK(parseTimeWindow(plates[2].substr(8)) == peak, "the panel's times read back as the lane's");
  CHECK(ed::busLanePlates(BL_FORWARD).size() == 1, "always: the 245 alone");
  // the section's choice
  Json rec = Json::makeObject();
  rec.set("lf", Json(2));
  rec.set("lb", Json(2));
  rec.set("w", Json(13));
  rec.set("lw", Json(3.25));
  ed::Section s = ed::sectionOf(rec);
  CHECK(!ed::setBandOption(s, "lane", 1, "bw", BL_PEAK), "no bus lane: no times");
  CHECK(ed::setBandOption(s, "lane", 1, "bus", 1) && (s.bl & BL_FORWARD), "a bus lane");
  CHECK(ed::bandOption(s, "lane", 1, "bw") == 0, "always, as it comes");
  CHECK(ed::setBandOption(s, "lane", 1, "bw", BL_PEAK) && ed::bandOption(s, "lane", 1, "bw") == BL_PEAK && (s.bl & BL_FORWARD), "the rush hours");
  CHECK(ed::setBandOption(s, "lane", 1, "bw", BL_DAY) && (s.bl & (BL_PEAK | BL_DAY)) == BL_DAY, "by day, in place of the rush hours");
  CHECK(!ed::setBandOption(s, "lane", 1, "bw", BL_DAY) && !ed::setBandOption(s, "lane", 1, "bw", 3), "the same again, or no such time: nothing");
  CHECK(ed::setBandOption(s, "lane", 1, "bw", 0) && ed::bandOption(s, "lane", 1, "bw") == 0, "always again");
}

void traffic() {
  const int lanes = BL_FORWARD | BL_BACKWARD;
  const int none = intoBusLane(0, SUNDAY_12);
  CHECK(none >= 1, "no bus lane: the kerb lane's cars drive on straight in it (%d of 12)", none);
  const int peak = intoBusLane(lanes | BL_PEAK, TUESDAY_8);
  CHECK(peak == 0, "the rush hours, Tuesday at 8: they keep out of the bus lane (%d of 12)", peak);
  const int sunday = intoBusLane(lanes | BL_PEAK, SUNDAY_12);
  CHECK(sunday >= 1, "Sunday at noon: a lane for everybody (%d of 12)", sunday);
  const int always = intoBusLane(lanes, SUNDAY_12);
  CHECK(always == 0, "a bus lane at all times: out of it on Sunday too (%d of 12)", always);
  const int noClock = intoBusLane(lanes | BL_DAY, std::nullopt);
  CHECK(noClock == 0, "no clock: a bus lane with times holds (%d of 12)", noClock);
}

std::vector<std::string> drive(int bl, double clock) {
  Town town = busTown(bl);
  const int east = town.street(1, 1, 2, 1);
  const Edge& ee = *town.world->edges[east];
  Lane* lane = laneOf(town, east, ee.a->x < ee.b->x ? 1 : -1, 0);
  if (!lane || !lane->bus) return {"no bus lane"};
  SignalSystem signals(town.world->signals);
  Traffic traffic(*town.world, *town.lanes, signals);
  traffic.targetCount = 0;
  traffic.clockMs = [clock] { return clock; };
  RuleMonitor rules(*town.world, *town.lanes, signals, traffic);
  rules.noUse = NO_ALL | NO_MOTOR | NO_NOT_BUS;
  const double DT = 1.0 / 30, speed = 7;
  for (double d = 2; d < lane->len - 5; d += speed * DT) {
    PolySample p;
    lanePoint(*lane, d, p);
    PlayerSnapshot snap;
    snap.x = p.x;
    snap.y = p.y;
    snap.z = p.z;
    snap.yaw = std::atan2(-p.tx, -p.tz);
    snap.speed = speed;
    snap.seatbelt = true;
    snap.length = 4.3;
    rules.update(DT, snap, {});
    signals.update(DT);
  }
  std::vector<std::string> out;
  for (const Violation& v : rules.log) out.push_back(v.id);
  return out;
}

bool has(const std::vector<std::string>& list, const std::string& id) { return std::find(list.begin(), list.end(), id) != list.end(); }

void rules() {
  const int lanes = BL_FORWARD | BL_BACKWARD;
  CHECK(has(drive(lanes | BL_PEAK, TUESDAY_8), "busLane"), "along it on Tuesday at 8: a fault");
  CHECK(!has(drive(lanes | BL_PEAK, SUNDAY_12), "busLane"), "along it on Sunday at noon: none");
  CHECK(!has(drive(lanes | BL_DAY, TUESDAY_8 - 3 * 3600000.0), "busLane"), "by day only: at 5 in the morning none");
  CHECK(has(drive(lanes, SUNDAY_12), "busLane"), "a bus lane at all times: a fault on Sunday too");
}

}  // namespace

int main() {
  record();
  traffic();
  rules();
  if (failures) {
    std::printf("buslane_times26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("buslane_times26_test: all passed\n");
  return 0;
}
