// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The buses' lines in the editor (2.5.0, lane z – docs/EDITOR.md 5.8 "as built (2.5.0, lane z)"; patch/busedit.h,
 * editor/tools/busline.h), on the test town with three bus stops:
 *
 *  - the way over the roads (`routeOverWays`): over three stops, each on the way it is driven by;
 *  - a new line and the line back (one step): routed, its stops the stop places, its headway; refused without a way;
 *  - a stop taken out, put in again where it fits; the headway changed; the number; the line deleted; undone;
 *  - the timetables: the headway lines' patterns (parseTimetable finds them); the traffic: a bus on the line's first
 *    road runs the line and drives its way to the next stop's road.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/busline.h"
#include "editor_place.h"
#include "editor_townmap.h"
#include "patch/busedit.h"
#include "sim/signals.h"
#include "sim/timetable.h"
#include "sim/traffic.h"
#include "town.h"
#include "world/buslines.h"
#include "world/lanes.h"
#include "world/routegraph.h"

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

/** three bus stops beside the town's streets: on the first row west and east of the middle, and up the east side */
std::shared_ptr<const StopsJson> townStops() {
  auto s = std::make_shared<StopsJson>();
  s->v = 1;
  s->towns = {"Town"};
  s->places.emplace_back("West", 0, STOP_FLAG_BUS, 50.0, 5.0);
  s->places.emplace_back("East", 0, STOP_FLAG_BUS, 150.0, 5.0);
  s->places.emplace_back("Hill", 0, STOP_FLAG_BUS, 205.0, 150.0);
  // (a tram stop: not a bus stop)
  s->places.emplace_back("Tram", 0, STOP_FLAG_TRAM, 100.0, 105.0);
  for (int i = 0; i < 4; i++) s->poles.emplace_back(i, std::get<3>(s->places[static_cast<size_t>(i)]), std::get<4>(s->places[static_cast<size_t>(i)]), std::get<2>(s->places[static_cast<size_t>(i)]));
  return s;
}

}  // namespace

int main() {
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m(nullptr, 100);
  World& w = m.map->world;
  patch::BusEdits edits;
  edits.base.stops = townStops();
  RouteGraph graph = routeGraphOf(*m.lanes);
  edits.router = [&](const std::vector<patch::LineCall>& calls) -> std::optional<patch::BusRoute> {
    std::vector<patch::RoadSpotAt> at;
    for (const patch::LineCall& c : calls) {
      SurfaceHit hit;
      if (!w.nearestRoad(c.x, c.z, 30, 0, hit) || !hit.edge) return std::nullopt;
      PolyProjection p;
      projectOnPolyline(hit.edge->pl, c.x, c.z, p);
      at.push_back(patch::RoadSpotAt{hit.edge->id, p.s, hit.edge->len});
    }
    return patch::routeOverWays(graph, at);
  };
  BusLineEditor* bep = nullptr;
  EditorHost host = m.host(&store);
  host.findMore = [&bep](const patch::Ref& ref) -> std::optional<Thing> { return bep ? bep->find(ref) : std::nullopt; };
  Editor ed(std::move(host));
  BusLineEditor be(ed, edits);
  bep = &be;

  // --- the stops and the way ---
  CHECK(be.stopNear(52, 4, 25) == 0 && be.stopNear(100, 104, 25) < 0, "bus stops found, a tram stop not");
  {
    const std::optional<patch::BusRoute> r = edits.router({{50, 5, "West"}, {150, 5, "East"}, {205, 150, "Hill"}});
    CHECK(r && r->k.size() == 3 && r->ways.size() >= 3, "a way over three stops (%zu ways)", r ? r->ways.size() : 0);
    if (r) {
      CHECK(r->metres[1] > 90 && r->metres[1] < 110 && r->metres[2] > r->metres[1] + 150 && r->metres[2] < r->metres[1] + 260, "its metres: %.0f, %.0f", r->metres[1], r->metres[2]);
      for (size_t i = 0; i + 1 < r->k.size(); i++) CHECK(r->k[i] <= r->k[i + 1], "the stops in order along it");
    }
  }

  // --- a new line and the line back ---
  std::string why;
  CHECK(!be.addLine({0}, "", "#0069b4", patch::Headway{6 * 3600, 22 * 3600, 15}, true, &why) && why == "stops", "one stop: refused (%s)", why.c_str());
  CHECK(be.addLine({0, 1, 2}, "", "#0069b4", patch::Headway{6 * 3600, 22 * 3600, 15}, true, &why), "a new line (%s)", why.c_str());
  CHECK(ed.session.steps.size() == 1 && ed.session.steps.back().ops.size() == 2, "one step of two operations");
  const patch::BusResult* r = &be.now();
  CHECK(r->lines && r->lines->lines.size() == 2 && r->broken.empty(), "two lines, both with a way");
  if (!r->lines || r->lines->lines.size() != 2) return 1;
  const BusLineJson& l0 = r->lines->lines[0];
  CHECK(l0.ref == "B1" && r->lines->lines[1].ref == "B1" && l0.from == "West" && l0.to == "Hill" && r->lines->lines[1].to == "West", "B1 West → Hill and back");
  CHECK(l0.st.size() == 9 && l0.st[0] == 0 && l0.st[3] == 1 && l0.st[6] == 2, "its stops: the stop places");
  CHECK(r->headways[0].size() == 3 && r->headways[0][0].every == 15 && r->metres[0].size() == 3, "its headway");
  CHECK(ed.selected && ed.selected->kind == "busline" && ed.selected->label == "B1 → Hill", "the line selected: %s", ed.selected ? ed.selected->label.c_str() : "(none)");
  CHECK(be.linesNear(150, 5, 50).size() == 2, "both call near the east stop");

  // --- its stops ---
  CHECK(be.removeCall(0, 1), "the middle stop taken out");
  r = &be.now();
  CHECK(r->calls[0].size() == 2 && r->lines->lines[0].st.size() == 6, "two stops left");
  CHECK(!be.removeCall(0, 0), "not fewer than two");
  CHECK(be.addCall(0, 1), "put in again");
  r = &be.now();
  CHECK(r->calls[0].size() == 3 && r->calls[0][1].name == "East", "where it fits: in the middle (%s)", r->calls[0].size() > 1 ? r->calls[0][1].name.c_str() : "-");
  CHECK(be.setHeadway(0, patch::Headway{5 * 3600, 24 * 3600, 10}), "every 10 minutes");
  CHECK(be.setLine(0, "ref", "42") && be.now().lines->lines[0].ref == "42", "number 42");
  CHECK(be.setLine(0, "colour", "#e3000f") && be.now().lines->lines[0].colour == "#e3000f", "red");
  r = &be.now();
  CHECK(r->headways[0][0].every == 10, "the headway");

  // --- the timetables ---
  {
    TimetableJson tt;
    tt.version = 2;
    patch::addBusHeadways(tt, *r);
    CHECK(tt.bus && tt.bus->lines.size() == 2, "two lines in the buses' timetable");
    std::unique_ptr<Timetable> t = parseTimetable(tt);
    const TimetableLine* tl = t ? t->bus(0) : nullptr;
    CHECK(tl && tl->patterns.size() == 1 && tl->patterns[0].places.size() == 3 && tl->patterns[0].starts[0].size() == 115, "line 0: one pattern, three stops, a trip every 10 minutes from 5 to 24 (%zu)", tl && !tl->patterns.empty() ? tl->patterns[0].starts[0].size() : 0);
    if (tl && !tl->patterns.empty()) CHECK(tl->patterns[0].dep[1] > 20 && tl->patterns[0].dep[2] > tl->patterns[0].dep[1] + 20, "the times between the stops");
  }

  // --- the traffic: a bus on the line's first road runs it ---
  {
    BusLines lines(*r->lines);
    CHECK(lines.lines.size() == 2 && lines.lines[0]->stops.size() == 3, "the game's lines");
    const int32_t w0 = lines.lines[0]->ways[0];
    const LaneGraph::EdgeLanes* el = m.lanes->edgeLanes[w0 / 2];
    Lane* start = el ? ((w0 & 1) == 0 ? el->fwd[0] : el->back[0]) : nullptr;
    CHECK(start && wayOf(*start) == w0, "the lane of its first way");
    if (start) {
      Traffic traffic(w, *m.lanes, *m.signals);
      traffic.targetCount = 0;
      traffic.setBusLines(&lines);
      const PlayerState player{.x = 100, .y = 100, .z = 60, .yaw = 0, .speed = 0, .length = 4.3, .width = 1.8};
      TrafficCar* bus = traffic.addCar(*start, 5, true);
      CHECK(bus && bus->bus && bus->bus->line && bus->bus->line->index == 0, "a bus on it runs line 0 (%d)", bus && bus->bus && bus->bus->line ? bus->bus->line->index : -1);
      const int32_t target = lines.lines[0]->ways[static_cast<size_t>(lines.lines[0]->stops[2].k)];
      bool reached = false;
      for (int step = 0; step < 30 * 120 && !reached && std::find(traffic.cars.begin(), traffic.cars.end(), bus) != traffic.cars.end(); step++) {
        m.signals->update(1.0 / 30);
        traffic.update(1.0 / 30, player);
        if (std::find(traffic.cars.begin(), traffic.cars.end(), bus) == traffic.cars.end()) break;
        reached = bus->lane && wayOf(*bus->lane) == target;
      }
      CHECK(reached, "it drove its way to the last stop's road");
    }
  }

  // --- no way: a stop beyond the town ---
  {
    auto far = std::make_shared<StopsJson>(*edits.base.stops);
    far->places.emplace_back("Nowhere", 0, STOP_FLAG_BUS, 900.0, 900.0);
    edits.base.stops = far;
    CHECK(!be.addLine({0, 4}, "", "#0069b4", patch::Headway{6 * 3600, 22 * 3600, 15}, false, &why) && why == "way", "no way: refused (%s)", why.c_str());
    edits.base.stops = townStops();
  }

  // --- deleted, undone ---
  CHECK(be.deleteLine(1), "the line back deleted");
  r = &be.now();
  CHECK(std::find(r->gone.begin(), r->gone.end(), 1) != r->gone.end() && r->lines->lines[1].w.empty() && r->lines->lines.size() == 2, "it runs no more, its place kept");
  CHECK(be.linesNear(150, 5, 50).size() == 1, "one line left there");
  CHECK(ed.undo(), "undone");
  r = &be.now();
  CHECK(r->gone.empty() && !r->lines->lines[1].w.empty(), "back");
  while (ed.undo()) {
  }
  r = &be.now();
  CHECK(r->lines->lines.empty(), "all undone: no lines");
  edtest::forgetDevice();
  if (failures) {
    std::printf("editor_buslines_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_buslines_test: ok\n");
  return 0;
}
