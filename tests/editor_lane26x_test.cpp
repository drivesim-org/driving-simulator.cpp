// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor lane of 2.6.x (docs/EDITOR.md "as built (2.6.x, editor)"), without the real map:
 *
 *  - the price sign moved: the record (`price.sign`), the station's sheet (Move it → a tap; turned by 15°; as the map
 *    has it), what the game asks (`svc::signAt`), and the sign as drawn (render/services.cpp SiteView: its board where
 *    the patch put it);
 *  - a route drawn with the finger (GameDataPanel::dragged → the line laid onto the roads → its places) and a lesson's
 *    own route (the record's `way`; the game's lesson drives it first: `routePreset("lesson:<id>")`, not offered as a
 *    set route);
 *  - the rule monitor: parked in a bay for the disabled; on in a 2+1 road's passing lane with nobody to pass;
 *  - cones on a test place that are knocked over: a fault, and drawn lying where they fell;
 *  - the aerial picture on the ground: the grid follows the terrain, ground not loaded takes its neighbours', the
 *    picture's strength.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "core/geom.h"
#include "editor/editor.h"
#include "editor/tools/content26.h"
#include "editor_townmap.h"
#include "game/drillplay.h"
#include "game/lessonextra.h"
#include "game/routeextra.h"
#include "game/testplace.h"
#include "patch/content.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "reality/aerialdrape.h"
#include "render/drillyard.h"
#include "render/services.h"
#include "render/yard.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "town.h"
#include "ui/editor/gamedata.h"
#include "ui/editor/texts.h"
#include "world/fixedprices.h"
#include "world/lanes.h"
#include "world/services.h"

using namespace fs;
using namespace fs::ed;
using dom::El;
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

std::string en(const std::string& key, const TrParams& params) { return text(key, "en", params); }
bool near(double a, double b, double e = 1e-6) { return std::abs(a - b) <= e; }

void priceSign() {
  std::printf("  the price sign moved\n");
  // the record
  patch::FuelPriceRule p;
  p.osm = "n1";
  p.x = 10;
  p.z = 20;
  p.sign = std::array<double, 3>{25.004, 18, 1.5};
  const patch::Op po = patch::priceOp("a", p);
  CHECK(po.v.at("sign").array.size() == 3 && near(po.v.at("sign").array[0].asNum(), 25), "the price record: where the sign stands");

  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  svc::stationSignHook() = [&ed](const std::string& osm, double x, double z) -> std::optional<std::array<double, 3>> {
    const patch::FuelPriceRule* r = ed.content().station(osm, x, z);
    return r ? r->sign : std::nullopt;
  };
  const std::optional<std::array<double, 3>> own = std::array<double, 3>{40, 50, 0};
  CHECK(svc::signAt("n42", 50, 50, own) == own, "nothing set: where the map has it");
  CHECK(setStationSign(ed, "n42", 50, 50, std::array<double, 3>{60, 55, 0.5}), "moved: one step");
  const std::optional<std::array<double, 3>> now = svc::signAt("n42", 50, 50, own);
  CHECK(now && near((*now)[0], 60) && near((*now)[1], 55) && near((*now)[2], 0.5), "the game asks: where the patch put it");
  CHECK(!setStationSign(ed, "n42", 50, 50, std::array<double, 3>{300, 55, 0}), "200 m off the station: refused");
  CHECK(!setStationSign(ed, "n42", 50, 50, std::array<double, 3>{60, 55, 0.5}), "there already: nothing");

  // the sheet: Move it, a tap, turned, as the map has it
  GameDataHost h;
  h.editor = &ed;
  h.t = en;
  StationInfo station;
  station.osm = "n42";
  station.name = "Test";
  station.x = 50;
  station.z = 50;
  station.fuels = {"e5"};
  station.sign = own;
  h.stations = [&] { return std::vector<StationInfo>{station}; };
  h.fuelName = [](const std::string& f) { return f; };
  h.price = [](const StationInfo&, const std::string&) { return 1.799; };
  h.number = [](double v, int digits) { return toFixed(v, digits); };
  GameDataPanel ui(h);
  ui.station = "n42";
  const auto sheet = [&] {
    El into = dom::el("div");
    ui.pricesPanel(into);
    return into;
  };
  El s = sheet();
  const auto press = [](const El& in, const char* sel) {
    const El b = in.querySelector(sel);
    if (!b) return false;
    b.click();
    return true;
  };
  CHECK(s.querySelector(".ed-price-sign") && s.querySelector(".ed-price-sign-map") && s.textContent().find("Price sign") != std::string::npos, "the sheet: the price sign's row, back as the map has it");
  CHECK(press(s, ".ed-price-sign-move") && ui.signFor && ui.signFor->osm == "n42", "Move it: the next tap is its place");
  El bar = dom::el("div");
  ui.toolBar(bar);
  CHECK(bar.textContent().find("Tap where the price sign is to stand") != std::string::npos && bar.querySelector(".ed-price-sign-cancel"), "the bar says so, and can cancel");
  CHECK(ui.tapped(250, 0, 50) && ui.signFor && !ui.message.empty(), "a tap 200 m off: said, still moving");
  CHECK(ui.tapped(70, 0, 52) && !ui.signFor, "a tap: put there");
  const patch::FuelPriceRule* r = ed.content().station("n42", 50, 50);
  CHECK(r && r->sign && near((*r->sign)[0], 70) && near((*r->sign)[1], 52) && near((*r->sign)[2], 0.5), "where it was tapped, facing as before");
  s = sheet();
  CHECK(press(s, ".ed-price-sign-left"), "turned left");
  r = ed.content().station("n42", 50, 50);
  CHECK(r && r->sign && near((*r->sign)[2], 0.5 + 0.2617993877991494, 1e-3), "by 15° (%.3f)", r && r->sign ? (*r->sign)[2] : -1.0);

  // drawn: the board of the price sign where the patch put it (the site's model is built round its middle)
  svc::ServiceSite site;
  site.k = "fuel";
  site.osm = "n42";
  site.name = "Test";
  site.x = 50;
  site.z = 50;
  site.sign = own;
  site.sells = {"e5", "diesel"};
  const SiteView view(site, [](double, double) { return 0.0; }, false);
  bool at = false, atOwn = false;
  for (const auto& c : view.group->children) {
    at = at || (near(c->position.x, 20, 0.01) && near(c->position.z, 2, 0.01));
    atOwn = atOwn || (near(c->position.x, -10, 0.01) && near(c->position.z, 0, 0.01));
  }
  CHECK(at && !atOwn, "drawn where the patch put it, not where the map has it");
  CHECK(press(sheet(), ".ed-price-sign-map"), "as the map has it");
  CHECK(svc::signAt("n42", 50, 50, own) == own, "the map's place again");
  svc::stationSignHook() = nullptr;
}

void routes() {
  std::printf("  a route drawn with the finger; a lesson's own route\n");
  edtest::forgetDevice();
  patch::PatchStore store;
  TownMap m;
  Editor ed(m.host(&store));
  GameDataHost h;
  h.editor = &ed;
  h.t = en;
  std::vector<double> drawn;
  // (the roads stand in: the line's first, middle and last point are its places)
  h.strokePlaces = [&drawn](const std::vector<double>& line) {
    drawn = line;
    std::vector<patch::RoutePlace> out;
    if (line.size() < 4) return out;
    const size_t mid = (line.size() / 4) * 2;
    for (const size_t i : {size_t(0), mid, line.size() - 2}) out.push_back(patch::RoutePlace{line[i], line[i + 1], "street"});
    return out;
  };
  GameDataPanel ui(h);
  ui.beginRoute("");
  CHECK(ui.drawing && !ui.stroke && !ui.dragged(0, 0, 0, 0), "a new route: places are tapped, a drag moves the view");
  El bar = dom::el("div");
  ui.toolBar(bar);
  const El pen = bar.querySelector(".ed-tool-stroke");
  CHECK(pen, "the bar has the pen");
  if (pen) pen.click();
  CHECK(ui.stroke, "the pen: one finger draws");
  CHECK(ui.dragged(0, 0, 0, 0), "the finger down: the route's");
  for (int i = 1; i <= 50; i++) ui.dragged(1, i * 4.0, 0, 0);
  CHECK(ui.outlines().size() >= 1, "the line is drawn while the finger moves");
  CHECK(ui.dragged(2, 200, 0, 0) && ui.places.size() == 3 && drawn.size() > 50, "let go: laid onto the roads – three places (%zu)", ui.places.size());
  CHECK(ui.finishRoute() && ed.content().routes.size() == 1 && ed.content().routes[0].points.size() == 3, "finished: a set route through them");
  // off: one finger is the view's again
  ui.beginRoute("");
  ui.stroke = false;
  CHECK(!ui.dragged(0, 0, 0, 0), "drawing off: a drag moves the view");
  ui.cancelRoute();

  // a lesson's own route
  patch::LessonRule l;
  l.kind = "route";
  l.title = "Own way";
  l.targets = {"home"};
  std::vector<patch::RoutePlace> got;
  ui.stroke = true;
  ui.beginRouteFor([&got](std::vector<patch::RoutePlace> places) { got = std::move(places); });
  ui.dragged(0, 0, 0, 100);
  for (int i = 1; i <= 30; i++) ui.dragged(1, i * 5.0, 0, 100);
  ui.dragged(2, 160, 0, 100);
  CHECK(ui.finishRoute() && got.size() == 3 && ed.content().routes.size() == 1, "drawn for a lesson: its places go to the lesson, no set route is made");
  l.way = got;
  CHECK(ed.putLesson(l), "the lesson kept with its own route");
  const patch::LessonRule* kept = ed.content().lessons.empty() ? nullptr : &ed.content().lessons.back();
  CHECK(kept && kept->way.size() == 3 && kept->route.empty(), "the record has its way");
  patch::LessonRule back;
  CHECK(kept && patch::lessonOf(patch::lessonOp("x", *kept).v, back) && back.way.size() == 3, "the record read back");
  if (kept) {
    const CustomLesson c = gameLessonOf(*kept);
    CHECK(c.def.route == lessonRouteId(kept->id) && !c.def.targets.empty() && c.def.targets[0] == "route:" + lessonRouteId(kept->id), "the game's lesson drives it first (%s)", c.def.route.c_str());
    lessonHooks([&ed]() -> const patch::Content* { return &ed.content(); });
    const RoutePreset* r = routePreset(lessonRouteId(kept->id));
    CHECK(r && r->points.size() == 3 && near(r->points[0].x, 0) && near(r->points[0].z, 100), "found by its id: its places");
    bool offered = false;
    for (const RoutePreset& p : routePresets()) offered = offered || p.id == lessonRouteId(kept->id);
    CHECK(!offered, "not offered as a set route");
    lessonHooks(nullptr);
    CHECK(!routePreset(lessonRouteId(kept->id)), "without the patches: none");
  }
}

// ---------------------------------------------------------------- the rule monitor

bool has(const std::vector<Violation>& log, const std::string& id) {
  return std::any_of(log.begin(), log.end(), [&](const Violation& v) { return v.id == id; });
}

void rules() {
  std::printf("  the rule monitor: a disabled bay; keep right on a 2+1 road\n");
  TownOptions o;
  o.cols = 3;
  o.rows = 3;
  o.block = 400;
  o.wide = {{0, 1, 1, 1}};
  Town town = makeTown(o);
  // parked in a bay for the disabled (beside the town, off the roads)
  {
    SignalSystem signals(town.world->signals);
    Traffic traffic(*town.world, *town.lanes, signals);
    traffic.targetCount = 0;
    const auto standFor = [&](double seconds, bool handbrake, bool inBay) {
      RuleMonitor rules(*town.world, *town.lanes, signals, traffic);
      rules.disabledBayAt = [](double x, double z) { return std::abs(x + 60) < 1.75 && std::abs(z + 60) < 2.5; };
      PlayerSnapshot snap;
      snap.x = inBay ? -60 : -70;
      snap.z = -60;
      snap.seatbelt = true;
      snap.handbrake = handbrake ? 1 : 0;
      snap.length = 4.3;
      for (double t = 0; t < seconds; t += 1.0 / 30) rules.update(1.0 / 30, snap, {});
      return has(rules.log, "disabledBay");
    };
    CHECK(!standFor(RuleMonitor::DISABLED_STAND - 5, false, true), "letting someone out (a short stop): nothing");
    CHECK(standFor(RuleMonitor::DISABLED_STAND + 2, false, true), "standing in it: reported");
    CHECK(standFor(RuleMonitor::DISABLED_STAND / 4 + 1, true, true), "parked with the handbrake on: reported sooner");
    CHECK(!standFor(RuleMonitor::DISABLED_STAND + 2, true, false), "beside it: nothing");
  }
  // on in the passing lane of a 2+1 road
  {
    Edge& e = *town.world->edges[town.street(0, 1, 1, 1)];
    const LaneGraph::EdgeLanes* el = town.lanes->edgeLanes[e.id];
    CHECK(el && el->fwd.size() == 2, "a street with two lanes this way");
    if (!el || el->fwd.size() != 2) return;
    const Lane* kerb = el->fwd[0]->idx == 0 ? el->fwd[0] : el->fwd[1];
    const Lane* passing = kerb == el->fwd[0] ? el->fwd[1] : el->fwd[0];
    const auto drive = [&](const Lane* lane, double seconds, bool twoPlusOne) {
      if (twoPlusOne) e.flags |= EF_PASSING;
      else e.flags &= ~EF_PASSING;
      SignalSystem signals(town.world->signals);
      Traffic traffic(*town.world, *town.lanes, signals);
      traffic.targetCount = 0;
      RuleMonitor rules(*town.world, *town.lanes, signals, traffic);
      const double DT = 1.0 / 30;
      double s = e.cutA + 15;
      for (double t = 0; t < seconds; t += DT) {
        PolySample p;
        samplePolyline(e.pl, s, p);
        PlayerSnapshot snap;
        snap.x = p.x + p.tz * lane->off;
        snap.y = p.y;
        snap.z = p.z - p.tx * lane->off;
        snap.yaw = std::atan2(-p.tx, -p.tz);
        snap.speed = 12;
        snap.seatbelt = true;
        snap.length = 4.3;
        rules.update(DT, snap, {});
        s += 12 * DT;
      }
      e.flags &= ~EF_PASSING;
      return has(rules.log, "keepRight");
    };
    CHECK(e.len > 300, "long enough (%.0f m)", e.len);
    CHECK(drive(passing, RuleMonitor::PASSING_FREE + 3, true), "on in the passing lane with nobody to pass: reported");
    CHECK(!drive(passing, RuleMonitor::PASSING_FREE - 3, true), "a short while (passing someone): nothing");
    CHECK(!drive(kerb, RuleMonitor::PASSING_FREE + 3, true), "in the lane at the kerb: nothing");
    CHECK(!drive(passing, RuleMonitor::PASSING_FREE + 3, false), "two lanes that are no 2+1 road: nothing");
  }
}

// ---------------------------------------------------------------- cones that can be hit

void cones() {
  std::printf("  cones on a test place that are knocked over\n");
  TestPlace place;
  place.id = "tp";
  place.yard = YardJson{.x = 1000, .z = 1000, .len = 60, .wid = 24, .rot = 0};
  place.su = -20;
  place.sw = 0;
  place.syaw = EAST;
  place.goal = {20, -3, 26, 3};
  place.pieces = {TestPlacePiece{.k = "cone", .u = 10, .w = 0}, TestPlacePiece{.k = "cone", .u = 10, .w = 6}};
  const LessonYard ly(place);
  YardScene yard;
  DrillScene scene;
  DrillRun run({"place"}, ly.frame, CarShape{.front = 3.6, .rear = 0.9, .hw = 0.9, .axles = {0, 2.7}, .track = 0.75}, yard, scene, [] { return std::string("en"); });
  run.placeLayout(ly.layout);
  const auto ground = [](double, double) { return 0.0; };
  bool fault = false;
  // driven along +u through the first cone (the second stands 6 m beside the way)
  for (double u = -15; u < 16; u += 0.2) {
    const auto [x, z] = ly.frame.toWorld(u, 0);
    const DrillEvents& ev = run.update(0.1, DrillDrive{.x = x, .z = z, .yaw = ly.frame.yawToWorld(EAST), .speed = 2}, ground);
    for (const DrillFault& f : ev.faults) fault = fault || f.id == "drillCone";
  }
  CHECK(fault, "a cone met: the fault drillCone");
  CHECK(run.conesDown() == 1, "one cone lies, the other stands (%zu)", run.conesDown());
  // drawn: one cone upright, one lying on its side
  int lying = 0;
  yard.group->traverse([&](Object3D& o) {
    if (!dynamic_cast<Mesh*>(&o)) return;
    // (its own up turned to lie flat: the quaternion's up has no height left)
    Vector3 up(0, 1, 0);
    up.applyQuaternion(o.quaternion);
    if (std::abs(up.y) < 1e-3) lying++;
  });
  CHECK(lying >= 1, "drawn lying where it fell (%d parts)", lying);
}

// ---------------------------------------------------------------- the aerial picture on the ground

void drape() {
  std::printf("  the aerial picture laid onto the ground\n");
  AerialDrape d;
  const Canvas picture(64, 64);
  const auto hill = [](double x, double z) { return 5 + 0.05 * (x - 100) + 0.02 * (z - 200); };
  CHECK(d.lay(picture, 100, 200, 400, hill, 8), "laid where the ground is loaded");
  CHECK(d.shown() && d.mesh() && d.mesh()->geometry->getAttribute("position")->count() == 81, "a grid of 9 × 9 points, shown");
  CHECK(near(d.heightNear(100, 200), 5 + 0.12, 1e-4) && near(d.heightNear(150, 250), hill(150, 250) + 0.12, 1e-4), "it follows the ground (a hand's width over it)");
  const auto half = [&](double x, double z) { return x > 250 ? std::nan("") : hill(x, z); };
  CHECK(!d.lay(picture, 100, 200, 400, half, 8), "ground missing at its east edge: said (laid again later)");
  CHECK(std::isfinite(d.heightNear(300, 200)) && near(d.heightNear(300, 200), d.heightNear(250, 200), 1e-4), "where none is: its neighbour's height, never sea level");
  d.strength(0);
  CHECK(!d.shown(), "strength 0: not drawn");
  d.strength(0.6);
  CHECK(d.shown(), "strength again: drawn");
  d.show(false);
  CHECK(!d.shown(), "the mode left: hidden");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  priceSign();
  routes();
  rules();
  cones();
  drape();
  if (failures) {
    std::printf("editor_lane26x_test: %d failed\n", failures);
    return 1;
  }
  std::puts("editor_lane26x_test: ok");
  return 0;
}
