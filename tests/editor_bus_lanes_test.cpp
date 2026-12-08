// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Bus lanes (2.4.0, lane u – docs/EDITOR.md 5.5 "as built (2.4.0, lane u)"; world/types.h BusLaneBits, EdgeJson.bl),
 * on the test town:
 *
 *  - the section model: the lane next to the kerb of a direction with two lanes becomes a bus lane (and whom else it
 *    lets on, red), the presets "busLanes" and "busStreet", turned round, a direction left with one lane loses it;
 *  - the lane graph: the bus lane is lane 0 of its direction; who turns right does so from the lane beside it too;
 *    no path from another lane leads into a bus lane; a car's way never goes into one, a bus's may; a street for
 *    buses only is not one for the traffic;
 *  - the traffic: a car on the lane beside it stays out of it; a bus there moves over into it;
 *  - the rule monitor: a car along the bus lane is reported (`busLane`), along the other lane, in the last metres
 *    before the junction (turning right) or as a bus not;
 *  - the mesher: the broad line between the lanes, "BUS" in the bus lane, its surface red;
 *  - the editor: the preset "busLanes" on a street of the town map – one step, the world's road and its lanes have
 *    them, undone.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/buslane.h"
#include "editor/tools/section.h"
#include "editor_place.h"
#include "editor_townmap.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "town.h"
#include "world/lanes.h"
#include "worldgen/roadmesh.h"
#include "worldgen/streetpaint.h"

using namespace fs;
using namespace fs::ed;
using edtest::TownMap;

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

void settle(Editor& ed) { plat::native::wait(ed.settled()); }

// --- the section model -------------------------------------------------------------------------------------------

void model() {
  Json record = Json::makeObject();
  record.set("lf", Json(1));
  record.set("lb", Json(1));
  record.set("w", Json(6.5));
  record.set("lw", Json(3.25));
  record.set("bl", Json(0));
  Section s = sectionOf(record);
  CHECK(!setBandOption(s, "lane", 1, "bus", 1), "one lane a way: no bus lane");
  CHECK(!setBandOption(s, "lane", 1, "bt", 1), "no taxis without a bus lane");
  CHECK(addBand(s, "lane", 1) && s.lf == 2, "a second lane forwards");
  CHECK(setBandOption(s, "lane", 1, "bus", 1) && s.bl == BL_FORWARD && bandOption(s, "lane", 1, "bus") == 1, "the outer one a bus lane: %d", s.bl);
  CHECK(bandOption(s, "lane", -1, "bus") == 0, "not backwards");
  CHECK(setBandOption(s, "lane", 1, "bt", 1) && setBandOption(s, "lane", 1, "br", 1) && s.bl == (BL_FORWARD | BL_TAXI | BL_RED), "taxis too, red: %d", s.bl);
  Json change = sectionChange(record, s);
  CHECK(change.at("bl").asNum() == (BL_FORWARD | BL_TAXI | BL_RED) && change.at("lf").asNum() == 2, "the change sets bl: %s", jsonText(change).c_str());
  const Section t = turned(s);
  CHECK(t.bl == (BL_BACKWARD | BL_TAXI | BL_RED) && t.lb == 2, "turned round: backwards (%d)", t.bl);
  // one lane again: no bus lane – and none of its plates
  CHECK(removeBand(s, "lane", 1), "a lane less");
  change = sectionChange(record, s);
  CHECK(change.at("bl").isNull() || change.at("bl").asNum() == 0, "no bus lane left: %s", jsonText(change).c_str());
  // off again
  Section u = sectionOf(record);
  addBand(u, "lane", 1);
  setBandOption(u, "lane", 1, "bus", 1);
  CHECK(setBandOption(u, "lane", 1, "bus", 0) && u.bl == 0, "switched off: %d", u.bl);
  // the presets
  const Section p = presetSection("busLanes", sectionOf(record));
  CHECK(p.lf == 2 && p.lb == 2 && p.bl == (BL_FORWARD | BL_BACKWARD), "busLanes: two lanes a way, both outer ones bus lanes");
  const Json pf = presetFlags("busLanes");
  CHECK(pf.at("f&64").asNum() == 1 && pf.at("no&64").asNum() == 0, "busLanes: marked, for everybody");
  CHECK(presetFlags("busStreet").at("no&64").asNum() == 1 && presetFlags("town").at("no&64").asNum() == 0, "busStreet: buses only; another preset: no longer");
  const std::vector<std::string>& list = sectionPresets();
  CHECK(std::find(list.begin(), list.end(), "busLanes") != list.end() && std::find(list.begin(), list.end(), "busStreet") != list.end(), "both offered");
  CHECK(busLanePlates(BL_FORWARD).size() == 1 && busLanePlates(BL_FORWARD | BL_TAXI | BL_BICYCLE) == std::vector<std::string>({"245", "1026-30", "1022-10"}), "the sign's plates");
}

// --- the world: lanes, ways, traffic, rules, paint ----------------------------------------------------------------

/** the test town with the street west of the middle two lanes a way – with bus lanes both ways */
Town busTown(int bl = BL_FORWARD | BL_BACKWARD) {
  TownOptions o;
  o.cols = 3;
  o.rows = 3;
  o.wide = {{0, 1, 1, 1}, {1, 1, 2, 1}};
  o.pavement = 2;
  Town town = makeTown(o);
  town.world->edges[town.street(0, 1, 1, 1)]->busLanes = bl;
  town.lanes = std::make_unique<LaneGraph>(*town.world);
  return town;
}

Lane* laneOf(Town& town, int edge, int dir, int idx) {
  const LaneGraph::EdgeLanes* el = town.lanes->edgeLanes[edge];
  if (!el) return nullptr;
  const std::vector<Lane*>& list = dir > 0 ? el->fwd : el->back;
  return idx < static_cast<int>(list.size()) ? list[static_cast<size_t>(idx)] : nullptr;
}

void laneGraph() {
  Town town = busTown();
  const int id = town.street(0, 1, 1, 1);
  const Edge& e = *town.world->edges[id];
  CHECK(busLaneOf(e, 1) && busLaneOf(e, -1), "both directions have one");
  int buses = 0;
  for (int dir : {1, -1})
    for (int i = 0; i < 2; i++) {
      Lane* l = laneOf(town, id, dir, i);
      CHECK(l && l->bus == (i == 0), "lane %d of direction %d: bus %d", i, dir, l ? l->bus : -1);
      buses += l && l->bus ? 1 : 0;
    }
  CHECK(buses == 2, "two bus lanes");
  // a road of one lane a way does not have one, whatever its record says
  Edge& narrow = *town.world->edges[town.street(1, 0, 1, 1)];
  narrow.busLanes = BL_FORWARD | BL_BACKWARD;
  CHECK(!busLaneOf(narrow, 1) && !busLaneOf(narrow, -1), "one lane a way: none");
  narrow.busLanes = 0;
  // into the junction in the middle: right from the bus lane and from the lane beside it
  int rightFromOther = 0, intoBus = 0;
  for (Lane* l : town.lanes->lanes) {
    if (!l) continue;
    for (Connector* c : l->out) {
      if (!l->bus && c->to->bus) intoBus++;
      if (l->edge->id == id && !l->bus && l->idx == 1 && c->turn == TURN_RIGHT) rightFromOther++;
    }
  }
  CHECK(rightFromOther >= 1, "who turns right does so from the lane beside the bus lane too: %d", rightFromOther);
  CHECK(intoBus == 0, "no path from another lane into a bus lane: %d", intoBus);
  // a car's way from the west along the street: never into the bus lane – from the east into it neither
  Lane* start = laneOf(town, town.street(0, 0, 0, 1), 1, 0);
  if (!start) start = laneOf(town, town.street(0, 0, 0, 1), -1, 0);
  const Edge& goal = *town.world->edges[town.street(1, 1, 2, 1)];
  LaneGraph& g = *town.lanes;
  g.noUse = NO_ALL | NO_MOTOR;
  bool carInBus = false, found = false;
  for (Lane* l : g.lanes) {
    if (!l || l->edge->id != town.street(2, 1, 2, 2) || l->len < 10) continue;
    const std::vector<Connector*> way = g.route(*l, *town.world->edges[town.street(0, 0, 0, 1)]);
    found = found || !way.empty();
    for (const Connector* c : way) carInBus = carInBus || c->to->bus;
  }
  CHECK(found && !carInBus, "a car's ways across the town: none along a bus lane (found %d)", found);
  (void)start;
  (void)goal;
  // a street for buses only: not for the traffic
  Edge& only = *town.world->edges[town.street(1, 1, 1, 2)];
  CHECK(LaneGraph::drivable(only, true), "an ordinary street");
  only.no = NO_NOT_BUS;
  CHECK(!LaneGraph::drivable(only, true) && LaneGraph::drivable(only, false), "buses only: not for the traffic");
  only.no = 0;
}

void traffic() {
  Town town = busTown();
  const int id = town.street(0, 1, 1, 1);
  Lane* other = laneOf(town, id, 1, 1);
  Lane* bus = laneOf(town, id, 1, 0);
  CHECK(other && bus && bus->bus, "the two lanes");
  if (!other || !bus) return;
  SignalSystem signals(town.world->signals);
  {
    Traffic traffic(*town.world, *town.lanes, signals);
    traffic.targetCount = 0;
    const PlayerState player{.x = 50, .y = 100, .z = 150, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
    int inBus = 0;
    for (int k = 0; k < 6; k++) {
      TrafficCar* car = traffic.addCar(*other, 5);
      const auto alive = [&] { return std::find(traffic.cars.begin(), traffic.cars.end(), car) != traffic.cars.end(); };
      for (int step = 0; step < 30 * 25 && alive() && car->lane; step++) {
        traffic.update(1.0 / 30, player);
        if (!alive()) break;
        if (car->lane && car->lane->bus) inBus++;
        if (car->conn && car->conn->to->bus) inBus++;
      }
      if (alive()) traffic.removeCar(car);
    }
    CHECK(inBus == 0, "cars beside the bus lane stay out of it: %d steps in it", inBus);
  }
  {
    Traffic traffic(*town.world, *town.lanes, signals);
    traffic.targetCount = 0;
    const PlayerState player{.x = 50, .y = 100, .z = 150, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
    TrafficCar* b = traffic.addCar(*other, 5, true);
    CHECK(b && b->bus, "a bus on the lane beside it");
    bool moved = false;
    for (int step = 0; step < 30 * 15 && !moved && std::find(traffic.cars.begin(), traffic.cars.end(), b) != traffic.cars.end(); step++) {
      traffic.update(1.0 / 30, player);
      moved = std::find(traffic.cars.begin(), traffic.cars.end(), b) != traffic.cars.end() && b->lane == bus;
    }
    CHECK(moved, "the bus moved over into the bus lane");
  }
}

struct At {
  double x, y, z, tx, tz;
};

std::vector<std::string> drive(Town& town, const Lane& lane, double from, double to, int noUse) {
  SignalSystem signals(town.world->signals);
  Traffic traffic(*town.world, *town.lanes, signals);
  traffic.targetCount = 0;
  RuleMonitor rules(*town.world, *town.lanes, signals, traffic);
  rules.noUse = noUse;
  const double DT = 1.0 / 30, speed = 7;
  for (double d = from; d < to; d += speed * DT) {
    PolySample p;
    lanePoint(lane, d, p);
    PlayerSnapshot snap;
    snap.x = p.x;
    snap.y = p.y;
    snap.z = p.z;
    snap.yaw = std::atan2(-p.tx, -p.tz);
    snap.speed = speed;
    snap.indicator = 0;
    snap.hazard = false;
    snap.lookYaw = 0;
    snap.seatbelt = true;
    snap.handbrake = 0;
    snap.stalled = false;
    snap.hitScenery = 0;
    snap.length = 4.3;
    rules.update(DT, snap, {});
    signals.update(DT);
  }
  std::vector<std::string> out;
  for (const Violation& v : rules.log) out.push_back(v.id);
  return out;
}

bool has(const std::vector<std::string>& list, const std::string& id) { return std::find(list.begin(), list.end(), id) != list.end(); }

std::string joined(const std::vector<std::string>& list) {
  std::string out;
  for (const std::string& s : list) out += (out.empty() ? "" : ", ") + s;
  return out;
}

void rules() {
  Town town = busTown();
  const int id = town.street(0, 1, 1, 1);
  Lane& bus = *laneOf(town, id, 1, 0);
  Lane& other = *laneOf(town, id, 1, 1);
  const int car = NO_ALL | NO_MOTOR | NO_NOT_BUS;
  const std::vector<std::string> along = drive(town, bus, 2, bus.len - 2, car);
  CHECK(has(along, "busLane"), "a car along the bus lane: reported (%s)", joined(along).c_str());
  const std::vector<std::string> beside = drive(town, other, 2, other.len - 2, car);
  CHECK(!has(beside, "busLane"), "along the lane beside it: nothing (%s)", joined(beside).c_str());
  const std::vector<std::string> turning = drive(town, bus, bus.stopAt - BUS_LANE_OPEN + 2, bus.len - 1, car);
  CHECK(!has(turning, "busLane"), "only where its line is broken, to turn right: nothing (%s)", joined(turning).c_str());
  const std::vector<std::string> asBus = drive(town, bus, 2, bus.len - 2, NO_ALL | NO_MOTOR | NO_BUS);
  CHECK(!has(asBus, "busLane"), "a bus along it: nothing (%s)", joined(asBus).c_str());
}

/** the lateral place of a point beside a road (+ left of a → b) */
double offsetOf(const Edge& e, double x, double z) {
  PolyProjection pr;
  projectOnPolyline(e.pl, x, z, pr);
  PolySample s;
  samplePolyline(e.pl, pr.s, s);
  return (x - s.x) * s.tz - (z - s.z) * s.tx;
}

void paint() {
  for (const int bl : {0, BL_FORWARD | BL_BACKWARD | BL_RED}) {
    Town town = busTown(bl);
    World& w = *town.world;
    const Edge& e = *w.edges[town.street(0, 1, 1, 1)];
    gen::TileSet ts(-100, -100, 400, 400, TILE);
    gen::RoadMesher mesher(w, ts, {});
    mesher.markings(e);
    gen::StreetDetailStats stats;
    gen::streetDetailOf(w, ts, e, stats);
    // the boundary forwards: between lane 0 and 1, from the right edge of the lanes
    const double oR = -e.width / 2 + e.marginR;
    const double boundary = oR + e.laneW;
    int broad = 0, red = 0;
    for (const auto& t : ts.tiles) {
      const gen::MeshAcc& m = t->mark;
      for (size_t v = 0; v < m.count(); v++) {
        const double off = offsetOf(e, m.pos[v * 3], m.pos[v * 3 + 2]);
        if (std::abs(std::abs(off - boundary) - 0.125) < 0.01) broad++;
        if (static_cast<int>(m.a8[v]) == GM_PAINT_RED) red++;
      }
    }
    if (bl) {
      CHECK(broad > 10, "the broad line between the bus lane and the other: %d points", broad);
      CHECK(stats.texts >= 2, "\"BUS\" in both bus lanes: %d", stats.texts);
      CHECK(red > 10, "red: %d points", red);
    } else {
      CHECK(broad == 0 && stats.texts == 0 && red == 0, "without: none (%d, %d, %d)", broad, stats.texts, red);
    }
  }
}

// --- the editor --------------------------------------------------------------------------------------------------

void editor() {
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  World& w = m.map->world;
  const int id = m.town.street(0, 1, 1, 1);
  Edge* e = w.edges[id];
  CHECK(e && e->busLanes == 0 && e->lanesF == 1, "a street of one lane a way");
  if (!e) return;
  ed.select(edgeThing(*e, 50, 0, 100));
  CHECK(ed.selected && ed.selected->record.at("bl").asNum() == 0 && ed.selected->record.at("no&64").asNum() == 0, "its record: no bus lanes, for everybody");
  bool listed = false;
  for (const Property& p : propertiesOf("edge")) listed = listed || p.key == "no&64";
  CHECK(listed, "the inspector has \"Buses only\"");
  const size_t before = ed.session.steps.size();
  const bool done = ed.changeRoads([](const Thing& road) {
    Json c = sectionChange(road.record, presetSection("busLanes", sectionOf(road.record)));
    for (const auto& f : presetFlags("busLanes").object)
      if (!patch::sameValue(patch::memberAt(road.record, f.first), f.second)) c.set(f.first, f.second);
    return c;
  });
  CHECK(done && ed.session.steps.size() == before + 1, "the preset: one step");
  // (shown at once as it will be – while it is shown: the town map has no tiles, and once the road is made anew the
  // editor cannot find it again to show; the road's record is looked at below)
  CHECK(!ed.selected || ed.selected->record.at("bl").asNum() == 3, "the record shown says so");
  settle(ed);
  e = w.edges[id];
  CHECK(e && e->lanesF == 2 && e->lanesB == 2 && e->busLanes == (BL_FORWARD | BL_BACKWARD), "the world's road: two lanes a way, bus lanes (%d)", e ? e->busLanes : -1);
  int buses = 0;
  if (const LaneGraph::EdgeLanes* el = m.lanes->edgeLanes[id]) {
    for (Lane* l : el->fwd) buses += l->bus ? 1 : 0;
    for (Lane* l : el->back) buses += l->bus ? 1 : 0;
  }
  CHECK(buses == 2, "its lanes: two bus lanes (%d)", buses);
  CHECK(e && edgeThing(*e, 50, 0, 100).record.at("bl").asNum() == 3, "the road's record says so");
  CHECK(ed.undo(), "undone");
  settle(ed);
  e = w.edges[id];
  CHECK(e && e->busLanes == 0 && e->lanesF == 1, "none again");
  // buses only, by the inspector's switch
  ed.select(edgeThing(*w.edges[id], 50, 0, 100));
  CHECK(ed.set("no&64", Json(1)), "buses only");
  settle(ed);
  e = w.edges[id];
  CHECK(e && (e->no & NO_NOT_BUS) != 0 && !LaneGraph::drivable(*e, true), "the world's road: for buses only");
  edtest::forgetDevice();
}

}  // namespace

int main() {
  model();
  laneGraph();
  traffic();
  rules();
  paint();
  editor();
  edtest::forgetDevice();
  if (failures) {
    std::printf("editor_bus_lanes_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_bus_lanes_test: ok\n");
  return 0;
}
