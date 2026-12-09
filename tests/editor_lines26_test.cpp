// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The buses' lines, what 2.5.0 left (2.6.0, lane n – docs/EDITOR.md 5.8 "Not built" of the lines, 5.11), on the test
 * town with three bus stops:
 *
 *  - the selected line is drawn along the roads it drives (`busLineOutline`): every point of it on a road's centre
 *    line, round the corner the buses take – not straight from stop to stop; a line with no way has none;
 *  - a timetable per day type (`BusLineEditor::setHeadway` with a day): Saturday every 30 minutes while Monday to
 *    Friday stays at 10 – the patch's `tt` has three entries, the buses' timetable three sets of departures; "every
 *    day" makes them alike again; the panel's row of days through the in-memory DOM;
 *  - a stop of a new line tapped where no bus stop is: one is made with the line (`BusLinesUiHost::newStop`) and is
 *    the line's – the line routed over it.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/busline.h"
#include "editor_place.h"
#include "editor_townmap.h"
#include "patch/busedit.h"
#include "platform/dom.h"
#include "sim/timetable.h"
#include "town.h"
#include "ui/editor/buslines.h"
#include "ui/editor/texts.h"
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
  for (int i = 0; i < 3; i++) s->poles.emplace_back(i, std::get<3>(s->places[static_cast<size_t>(i)]), std::get<4>(s->places[static_cast<size_t>(i)]), std::get<2>(s->places[static_cast<size_t>(i)]));
  return s;
}

double lengthOf(const std::vector<double>& xz) {
  double l = 0;
  for (size_t i = 2; i + 1 < xz.size(); i += 2) l += std::hypot(xz[i] - xz[i - 2], xz[i + 1] - xz[i - 1]);
  return l;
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

  std::string why;
  CHECK(be.addLine({0, 1, 2}, "", "#0069b4", patch::Headway{6 * 3600, 22 * 3600, 15}, false, &why), "a new line West – East – Hill (%s)", why.c_str());
  const patch::BusResult* r = &be.now();
  CHECK(r->lines && r->lines->lines.size() == 1 && r->broken.empty(), "one line with a way");
  if (!r->lines || r->lines->lines.size() != 1) return 1;

  // --- drawn along its roads ---
  {
    const std::vector<double> xz = busLineOutline(&w, *r, 0);
    CHECK(xz.size() >= 8, "the line's outline: %zu points", xz.size() / 2);
    double worst = 0;
    for (size_t i = 0; i + 1 < xz.size(); i += 2) {
      SurfaceHit hit;
      double off = 1e9;
      if (w.nearestRoad(xz[i], xz[i + 1], 10, 0, hit) && hit.edge) {
        PolyProjection p;
        projectOnPolyline(hit.edge->pl, xz[i], xz[i + 1], p);
        off = std::sqrt(p.d2);
      }
      worst = std::max(worst, off);
    }
    CHECK(worst < 0.05, "every point of it on a road's centre line (%.2f m off at most)", worst);
    // (West at x 50 and East at x 150 on the first row, Hill up the east side at z 150: straight it is 100 m + 155 m;
    //  along the roads it goes on to the corner at x 200 and round it)
    const double straight = 100 + std::hypot(205.0 - 150, 150.0 - 5);
    const double along = lengthOf(xz);
    CHECK(along > straight + 30, "longer than from stop to stop straight: %.0f m (%.0f m)", along, straight);
    bool corner = false, cuts = false;
    for (size_t i = 0; i + 1 < xz.size(); i += 2) {
      corner = corner || (std::abs(xz[i] - 200) < 1 && std::abs(xz[i + 1]) < 1);
      // (the straight line from East to Hill crosses the block: no point of the outline is inside it)
      cuts = cuts || (xz[i] > 110 && xz[i] < 190 && xz[i + 1] > 10 && xz[i + 1] < 90);
    }
    CHECK(corner && !cuts, "round the corner the buses take, not across the block");
    CHECK(busLineOutline(nullptr, *r, 0).empty() && busLineOutline(&w, *r, 5).empty(), "no world, no such line: no outline");
  }

  // --- a timetable per day type ---
  CHECK(r->headways[0].size() == 3 && r->headways[0][0].every == 15 && r->headways[0][1].every == 15, "every 15 minutes, every day");
  CHECK(be.setHeadway(0, patch::Headway{5 * 3600, 24 * 3600, 10}), "every 10 minutes, every day");
  CHECK(be.setHeadway(0, patch::Headway{8 * 3600, 20 * 3600, 30}, 1), "Saturday: every 30 minutes from 8 to 20");
  r = &be.now();
  CHECK(r->headways[0].size() == 3 && r->headways[0][0].every == 10 && r->headways[0][1].every == 30 && r->headways[0][1].from == 8 * 3600 && r->headways[0][2].every == 10,
        "Monday to Friday and Sunday stay at 10, Saturday has 30 (%.0f, %.0f, %.0f)", r->headways[0][0].every, r->headways[0][1].every, r->headways[0][2].every);
  {
    const patch::Op& o = ed.session.steps.back().ops.back();
    CHECK(o.op == "set" && o.v.at("tt").isArray() && o.v.at("tt").array.size() == 3, "the patch's tt has the three day types");
    TimetableJson tt;
    tt.version = 2;
    patch::addBusHeadways(tt, *r);
    std::unique_ptr<Timetable> t = parseTimetable(tt);
    const TimetableLine* tl = t ? t->bus(0) : nullptr;
    CHECK(tl && tl->patterns.size() == 1, "the line in the buses' timetable");
    if (tl && !tl->patterns.empty()) {
      const auto& starts = tl->patterns[0].starts;
      CHECK(starts[0].size() == 115 && starts[2].size() == 115, "Monday to Friday, Sunday: a bus every 10 minutes from 5 to 24 (%zu, %zu)", starts[0].size(), starts[2].size());
      CHECK(starts[1].size() == 25 && starts[1][0] == 8 * 3600, "Saturday: a bus every 30 minutes from 8 to 20 (%zu, the first at %.0f)", starts[1].size(), starts[1].empty() ? 0.0 : starts[1][0]);
    }
  }
  CHECK(be.setHeadway(0, patch::Headway{6 * 3600, 22 * 3600, 20}, 7), "a day that is none: all days");
  r = &be.now();
  CHECK(r->headways[0][0].every == 20 && r->headways[0][1].every == 20 && r->headways[0][2].every == 20, "alike again");
  CHECK(ed.undo() && be.now().headways[0][1].every == 30, "undone: Saturday's own again");

  // --- the line's sheet: the row of days, pressed through the in-memory DOM ---
  const auto tr = [](const std::string& key, const TrParams& params) { return text(key, "en", params); };
  int made = 0;
  BusLinesUiHost bh;
  bh.editor = &ed;
  bh.buses = [&be] { return &be; };
  bh.t = tr;
  bh.reach = [] { return 3.0; };
  bh.newStop = [&edits, &made](double x, double z) {
    auto s = std::make_shared<StopsJson>(*edits.base.stops);
    const int i = static_cast<int>(s->places.size());
    s->places.emplace_back("Middle", 0, STOP_FLAG_BUS, x, z);
    s->poles.emplace_back(i, x, z, STOP_FLAG_BUS);
    edits.base.stops = s;
    made++;
    return true;
  };
  BusLinesUi ui(bh);
  {
    const dom::El into = dom::el("div");
    dom::body().append(into);
    const auto sheet = [&] {
      into.replaceChildren();
      if (const std::optional<Thing> line = be.lineThing(0)) ui.lineInspector(into, *line);
    };
    sheet();
    const std::vector<dom::El> days = into.querySelectorAll(".ed-bus-day .ed-choice");
    CHECK(days.size() == 4 && days[0].className().find(" on") != std::string::npos, "four day types, every day chosen (%zu)", days.size());
    CHECK(into.querySelector(".ed-bus-differ"), "the days differ: said so");
    if (days.size() == 4) days[3].click();
    sheet();
    CHECK(ui.day == 2 && into.querySelector(".ed-bus-day .ed-choice.on") && into.querySelectorAll(".ed-bus-day .ed-choice")[3].className().find(" on") != std::string::npos, "Sundays chosen");
    const std::vector<dom::El> every = into.querySelectorAll(".ed-bus-every .ed-choice");
    // (5, 10, 15, 20, 30, 60 minutes: Sunday's 10 is on)
    CHECK(every.size() == 6 && every[1].className().find(" on") != std::string::npos, "Sunday's timetable shown: every 10 minutes");
    if (every.size() == 6) every[3].click();
    r = &be.now();
    CHECK(r->headways[0][2].every == 20 && r->headways[0][0].every == 10 && r->headways[0][1].every == 30, "pressed: Sundays every 20, the others as they were (%.0f, %.0f, %.0f)", r->headways[0][0].every, r->headways[0][1].every,
          r->headways[0][2].every);
    into.remove();
  }

  // --- a stop of a new line where no bus stop is: made with the line ---
  {
    const size_t lines = be.now().lines ? be.now().lines->lines.size() : 0;
    ui.back = false;
    ui.begin("busline");
    CHECK(ui.tapped(50, 0, 5) && ui.picked.size() == 1 && ui.picked[0] == 0 && made == 0, "the stop West tapped");
    CHECK(ui.tapped(100, 0, 5) && made == 1 && ui.picked.size() == 2 && ui.picked[1] == 3, "no stop there: one made, and it is the line's (%zu, %d)", ui.picked.size(), made);
    CHECK(ui.message == text("ed.n26.bus.stopMade", "en"), "said so: %s", ui.message.c_str());
    CHECK(ui.tapped(150, 0, 5) && ui.picked.size() == 3 && made == 1, "the stop East tapped – none made");
    CHECK(ui.finish(), "finished");
    r = &be.now();
    const size_t now = r->lines ? r->lines->lines.size() : 0;
    CHECK(now == lines + 1 && r->calls.size() == now && r->calls[now - 1].size() == 3 && std::abs(r->calls[now - 1][1].x - 100) < 1, "a line over West, the new stop and East (%zu lines)", now);
    CHECK(r->broken.empty(), "it has its way over the roads");
    BusLinesUiHost none = bh;
    none.newStop = nullptr;
    BusLinesUi old(none);
    old.begin("busline");
    CHECK(old.tapped(100, 0, 100) && old.picked.empty() && old.message == text("ed.bus.noStop", "en"), "without a way to make one: no bus stop there, as before");
  }

  // --- the texts ---
  for (const char* key : {"ed.n26.bus.days", "ed.n26.bus.all", "ed.n26.bus.week", "ed.n26.bus.sat", "ed.n26.bus.sun", "ed.n26.bus.differ", "ed.n26.bus.stopMade"})
    CHECK(text(key, "en") != key && !text(key, "en").empty(), "%s has its text", key);

  if (failures) {
    std::printf("editor_lines26_test: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("editor_lines26_test: ok");
  return 0;
}
