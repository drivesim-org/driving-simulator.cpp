// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The main menu as a stage (src/ui/stage.h): the order the vehicles come in
 * when swiped, the kinds of vehicle, the trailer that goes with a vehicle,
 * what can be done with each, where a drive begins, how the camera frames
 * the vehicle – and that the stage is the menu of new players while a menu
 * stored before stays.
 *
 * Origin: tests/ui/stage.test.ts @ v1.7.7
 */
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <numbers>
#include <set>
#include <string>
#include <vector>

#include "game/game.h"
#include "game/settings.h"
#include "game/vehicles.h"
#include "i18n/index.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/canvas_native.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/native/pageview.h"
#include "platform/plat.h"
#include "sim/vehicle/carmodels.h"
#include "ui/carousel.h"
#include "ui/hud.h"
#include "ui/stage.h"

using namespace fs;

static const char* const KEY = "fahrsim-baunatal.settings.v2";

static std::vector<std::string> ids(const VehicleKind& k, bool yard = true) {
  std::vector<std::string> out;
  for (const StageMode& m : stageModes(k, yard)) out.push_back(m.id);
  return out;
}
static bool has(const std::vector<std::string>& v, const std::string& x) { return std::find(v.begin(), v.end(), x) != v.end(); }

int main(int argc, char** argv) {
  const std::vector<StageGroup> groups = stageGroups();

  // the kinds of vehicle: every vehicle in one of them, in the order of the licence classes
  {
    std::vector<VehicleKind> all;
    for (const StageGroup& g : groups) all.insert(all.end(), g.kinds.begin(), g.kinds.end());
    std::vector<VehicleKind> a = all;
    std::vector<VehicleKind> b;
    for (const VehicleKind& k : VEHICLE_KINDS)
      if (VEHICLES.find(k)) b.push_back(k);
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    assert(a == b);
    assert(std::set<VehicleKind>(all.begin(), all.end()).size() == all.size());
    std::vector<std::string> gids;
    for (const StageGroup& g : groups) gids.push_back(g.id);
    for (const char* id : {"car", "moto", "truck", "bus", "tractor", "tram", "plane", "foot"}) assert(has(gids, id));
    assert((std::vector<std::string>(gids.begin(), gids.begin() + 5) == std::vector<std::string>{"car", "moto", "truck", "bus", "tractor"}));
    const auto kindsOf = [&groups](const std::string& id) {
      for (const StageGroup& g : groups)
        if (g.id == id) return g.kinds;
      return std::vector<VehicleKind>{};
    };
    assert((kindsOf("moto") == std::vector<VehicleKind>{"moped", "motorcycle125", "motorcycle35", "motorcycle"}));
    assert((kindsOf("truck") == std::vector<VehicleKind>{"lightTruck", "lightTruckTrailer", "truckSolo", "truck", "semi"}));
    assert((kindsOf("bus") == std::vector<VehicleKind>{"minibus", "minibusTrailer", "bus", "busTrailer"}));
    // a vehicle of a model the menu does not know is a kind of its own; a crane is known by its name
    assert(groupOf("mobileCrane", "crane") == "crane");
    assert(groupOf("crane", "truck") == "truck");
    assert(groupOf("digger", "excavator") == "excavator");
    KindTable more = vehicleInfo();
    more.push_back({"digger", KindInfo{.kind = "digger", .model = "excavator", .licence = "L", .trailer = false}});
    const std::vector<StageGroup> m = stageGroups({"car", "digger", "carTrailer"}, more);
    assert(m.size() == 2 && m[0].id == "car" && (m[0].kinds == std::vector<VehicleKind>{"car", "carTrailer"}) && m[1].id == "excavator" &&
           (m[1].kinds == std::vector<VehicleKind>{"digger"}));
  }

  // swiping goes through every vehicle kind by kind, and round again
  {
    std::vector<VehicleKind> order;
    for (const StageGroup& g : groups) order.insert(order.end(), g.kinds.begin(), g.kinds.end());
    assert(cycleVehicle(groups, "car", 1) == "carTrailer");
    assert(cycleVehicle(groups, "carTrailer", 1) == "moped");
    assert(cycleVehicle(groups, "car", -1) == order.back());
    assert(cycleVehicle(groups, order.back(), 1) == "car");
    std::set<VehicleKind> seen;
    VehicleKind k = "car";
    for (size_t i = 0; i < order.size(); i++) {
      seen.insert(k);
      k = cycleVehicle(groups, k, 1);
    }
    assert(k == "car");
    assert(seen.size() == order.size());
    assert(cycleVehicle({}, "bus", 1) == "bus");
  }

  // the kinds: the next kind brings the vehicle last chosen of it, else its first
  {
    assert(cycleGroup(groups, "car", 1) == "moped");
    assert(cycleGroup(groups, "carTrailer", 1) == "moped");
    assert(cycleGroup(groups, "car", 1, {{"moto", "motorcycle35"}}) == "motorcycle35");
    assert(cycleGroup(groups, "moped", -1, {{"car", "carTrailer"}}) == "carTrailer");
    assert(cycleGroup(groups, "car", -1) == groups.back().kinds[0]);
    // (a remembered vehicle that is not of that kind does not count)
    assert(cycleGroup(groups, "car", 1, {{"moto", "bus"}}) == "moped");
  }

  // the trailer that goes with a vehicle: its licence class with an E
  {
    for (const auto& [solo, pair] : std::vector<std::pair<VehicleKind, VehicleKind>>{{"car", "carTrailer"}, {"lightTruck", "lightTruckTrailer"}, {"truckSolo", "truck"}, {"minibus", "minibusTrailer"}, {"bus", "busTrailer"}}) {
      assert(trailerPartner(solo) == pair);
      assert(trailerPartner(pair) == solo);
    }
    for (const char* k : {"motorcycle", "moped", "tractor", "tractorSlow", "tram", "plane", "pedestrian"}) assert(!trailerPartner(k));
  }

  // the name beside the badge leaves out the licence class in brackets – in every script
  {
    assert(shortName("Car (class B)", "B") == "Car");
    assert(shortName("Car with trailer (class BE)", "BE") == "Car with trailer");
    assert(shortName("Light motorcycle, 125 cm³ (class A1)", "A1") == "Light motorcycle, 125 cm³");
    assert(shortName("Pkw (Klasse B)", "B") == "Pkw");
    assert(shortName("Light aeroplane (PPL)", "PPL") == "Light aeroplane");
    assert(shortName("小汽车（B 类）", "B") == "小汽车");
    assert(shortName("乗用車（Bクラス）", "B") == "乗用車");
    assert(shortName("سيارة (الفئة B)", "B") == "سيارة");
    assert(shortName("Truck 7.5 t (class C1)", "C1") == "Truck 7.5 t");
    // brackets that say something else, a class that is only part of a word, no class at all: as it is
    assert(shortName("Tram (Kassel)", "BOStrab") == "Tram (Kassel)");
    assert(shortName("Car (class BE)", "B") == "Car (class BE)");
    assert(shortName("On foot", "") == "On foot");
    assert(shortName("(class B)", "B") == "(class B)");
    // every vehicle of the game keeps a name
    for (const VehicleDef& d : VEHICLES.all()) assert(!shortName(d.kind, d.licence).empty());
  }

  // what can be done with a vehicle: as the other menus offer it
  {
    const std::vector<std::string> car = ids("car");
    assert((std::vector<std::string>(car.begin(), car.begin() + 4) == std::vector<std::string>{"free", "demo", "tour", "show"}));
    assert(car.back() == "exam");
    assert(has(car, "basics") && has(car, "rbl") && has(car, "motorway"));
    assert(!has(car, "ceExam") && !has(car, "busLine") && !has(car, "tramLine"));
    assert(!has(ids("car", false), "show"));
    const std::vector<std::string> truck = ids("truck");
    assert(truck[4] == "ceCouple");
    assert(truck.back() == "ceExam");
    assert(!has(truck, "exam"));
    for (const std::string& id : ids("truck", false)) assert(!(id.starts_with("ceC") || id == "ceRamp"));
    assert(has(ids("bus"), "busLine") && has(ids("minibusTrailer"), "busLine"));
    assert((ids("tram") == std::vector<std::string>{"free", "demo", "tramLine"}));
    assert((ids("plane") == std::vector<std::string>{"free", "demo"}));
    assert((ids("pedestrian") == std::vector<std::string>{"free", "show"}));
    // 2.7.2: cranes have crane-specific modes (construction site crane work, optional showroom; no street demo/tour/road lessons)
    assert((ids("mobileCrane") == std::vector<std::string>{"free", "show"}));
    assert((ids("loaderCrane") == std::vector<std::string>{"free", "show"}));
    assert((ids("towerCrane") == std::vector<std::string>{"free", "show"}));
    assert((ids("mobileCrane", false) == std::vector<std::string>{"free"}));
    assert(!has(ids("tractor"), "motorway") && has(ids("tractor"), "exam"));
    std::vector<std::string> groupsOf;
    for (const StageMode& m : stageModes("car", true))
      if (!has(groupsOf, m.group)) groupsOf.push_back(m.group);
    assert((groupsOf == std::vector<std::string>{"drive", "lesson", "exam"}));
  }

  // the way to play chosen is kept while the vehicle has it
  {
    assert(pickMode(ids("car"), "rbl") == "rbl");
    assert(pickMode(ids("tram"), "rbl") == "free");
    assert(pickMode(ids("tram"), "demo") == "demo");
    assert(pickMode({}, "exam") == "free");
  }

  const std::vector<SpawnJson> spawns = {
      SpawnJson{.name = "Marktplatz", .x = 10, .z = 20, .yaw = 0.5, .kind = "parking", .rough = false, .g = "Baunatal"},
      SpawnJson{.name = "Rathaus", .x = 30, .z = 40, .yaw = 1, .kind = "street", .rough = false, .g = "Baunatal"},
      SpawnJson{.name = "Königsplatz", .x = 6700, .z = -7000, .yaw = 2, .kind = "street", .rough = false, .g = "Kassel"},
  };
  const std::vector<TramStopChoice> stops = {
      {.name = "Rathaus", .town = "Baunatal", .x = 35, .z = 45},
      {.name = "Königsplatz", .town = "Kassel", .x = 6705, .z = -7004},
      {.name = "Wilhelmshöhe", .town = "Kassel", .x = 4000, .z = -6000},
  };
  const std::vector<RunwayChoice> runways = {
      {.field = "Flughafen Kassel (EDVK)", .end = "09", .x = -5000, .z = -20000, .yaw = 1.6},
      {.field = "Flughafen Kassel (EDVK)", .end = "27", .x = -3000, .z = -20000, .yaw = -1.5},
      {.field = "Segelfluggelände", .end = "04", .x = 9000, .z = 3000, .yaw = 0.7},
  };
  const std::vector<TramStopChoice> noStops;
  const auto lastStart = [](int spawn = 0) {
    Settings::LastStart l;
    l.spawn = spawn;
    return l;
  };
  const auto samePreview = [](const std::optional<MenuPreview>& p, const VehicleKind& kind, double x, double z, double yaw) {
    return p && p->kind == kind && p->x == x && p->z == z && p->yaw == yaw;
  };

  // where the drive begins: the start point, an address, a stop, the end of a runway
  {
    const StagePlace road = stagePlace("car", lastStart(1), spawns, nullptr, nullptr);
    assert(road.state == "ok");
    assert(road.request.spawn == 1 && !road.request.address);
    assert(samePreview(road.preview, "car", 30, 40, 1));
    assert(road.town == "Baunatal");
    assert(road.name == "Rathaus");
    assert(stagePlace("bus", lastStart(99), spawns, nullptr, nullptr).request.spawn == 2);
    const AddressHit address{.label = "Am Stadtpark 5, Baunatal", .street = "Am Stadtpark", .x = 55, .z = 66, .exact = true};
    Settings::LastStart withAddress = lastStart(2);
    withAddress.address = address;
    const StagePlace at = stagePlace("motorcycle", withAddress, spawns, nullptr, nullptr);
    assert(at.request.spawn == 2 && at.request.address && at.request.address->label == address.label);
    assert(samePreview(at.preview, "motorcycle", 55, 66, 2));
    assert(at.town.empty());
    assert(at.name == address.label);
    assert(stagePlace("car", lastStart(), {}, nullptr, nullptr).state == "none");

    // the tram: at the stop of the last drive – else in the middle of Kassel; its list read later
    assert(stagePlace("tram", lastStart(), spawns, nullptr, nullptr).state == "loading");
    assert(stagePlace("tram", lastStart(), spawns, &noStops, nullptr).state == "none");
    const StagePlace first = stagePlace("tram", lastStart(), spawns, &stops, nullptr);
    assert(first.name == "Königsplatz");
    assert(samePreview(first.preview, "tram", 6705, -7004, 0) && first.preview->stop && first.preview->stop->name == "Königsplatz");
    Settings::LastStart kept = lastStart();
    kept.tramStop = "Wilhelmshöhe|Kassel";
    const StagePlace k = stagePlace("tram", kept, spawns, &stops, nullptr);
    assert(k.request.stop && k.request.stop->name == "Wilhelmshöhe");
    assert(k.town == "Kassel");

    // the aeroplane: at the end of the runway of the last flight – else the first of the map's
    assert(stagePlace("plane", lastStart(), spawns, &stops, nullptr).state == "loading");
    Settings::LastStart flown = lastStart();
    flown.runway = "Segelfluggelände|04";
    const StagePlace plane = stagePlace("plane", flown, spawns, &stops, &runways);
    assert(plane.request.runway && plane.request.runway->end == "04" && plane.request.runway->field == "Segelfluggelände");
    assert(plane.runway == "04");
    assert(plane.town == "Segelfluggelände");
    assert(samePreview(plane.preview, "plane", 9000, 3000, 0.7));
    Settings::LastStart gone = lastStart();
    gone.runway = "gone|99";
    assert(stagePlace("plane", gone, spawns, &stops, &runways).request.runway->end == "09");
  }

  // a place tapped on the map: there – or the stop, the runway nearest to it
  {
    const SpawnJson spot{.name = "Kasseler Straße", .x = 6600, .z = -6900};
    Settings::LastStart car = lastStart();
    assert(startFromSpot("car", car, spot, &stops, &runways, "Road without a name"));
    assert(car.address && car.address->label == "Kasseler Straße" && car.address->street == "Kasseler Straße" && car.address->x == 6600 && car.address->z == -6900 && !car.address->exact);
    Settings::LastStart nameless = lastStart();
    startFromSpot("pedestrian", nameless, SpawnJson{.name = "", .x = 1, .z = 2}, nullptr, nullptr, "Road without a name");
    assert(nameless.address && nameless.address->label == "Road without a name");
    Settings::LastStart tram = lastStart();
    assert(startFromSpot("tram", tram, spot, &stops, &runways));
    assert(tram.tramStop == "Königsplatz|Kassel");
    assert(!tram.address);
    Settings::LastStart plane = lastStart();
    assert(startFromSpot("plane", plane, SpawnJson{.name = "", .x = -3100, .z = -19900}, &stops, &runways));
    assert(plane.runway == "Flughafen Kassel (EDVK)|27");
    Settings::LastStart none = lastStart();
    assert(!startFromSpot("tram", none, spot, nullptr, &runways));
  }

  // the camera: the vehicle large in the picture, whole, a little above its middle
  {
    const auto half = [](double fov) { return std::tan((fov * std::numbers::pi) / 360); };
    for (const auto& [kind, radius] : std::vector<std::pair<std::string, double>>{{"car", 8}, {"motorcycle", 5.5}, {"bus", 15}, {"truck", 25}, {"carTrailer", 12}, {"pedestrian", 4.2}, {"plane", 15}, {"tram", 23.5}}) {
      for (double aspect : {16.0 / 9, 844.0 / 390, 4.0 / 3, 390.0 / 844}) {
        const StageCam f = frameOf(100, kind, radius, aspect);
        const VehicleDef& d = VEHICLES.at(kind);
        // (how far it reaches from the middle the camera circles: its longer end, its half span – the trailer behind it)
        const double reach = kind == "tram" ? (radius - 7) / 1.1 : std::max({d.outline.front, d.outline.rear, d.outline.hw, d.trailer ? radius * 0.55 : 0.0});
        // seen from the side its longer end stays within the picture …
        assert(reach / f.dist <= half(f.fov) * aspect * 1.0001);
        // … and it fills a good part of it (or of the height, for whoever is taller than long)
        const double share = std::max(reach / f.dist / (half(f.fov) * aspect), 1.6 / f.dist / half(f.fov));
        assert(share > 0.3);
        assert(f.dist > reach);
        assert(f.rise > 0 && f.aim < 0);
      }
    }
    // an upright screen: a wider lens
    assert(frameOf(0, "car", 8, 0.46).fov > frameOf(0, "car", 8, 1.78).fov);
    // it circles …
    assert(frameOf(0, "car", 8, 1.5).angle != frameOf(10, "car", 8, 1.5).angle);
    // … and comes in from further away when the vehicle changed
    const StageCam now = frameOf(50, "car", 8, 1.5, 50);
    const StageCam later = frameOf(52, "car", 8, 1.5, 50);
    assert(now.dist > later.dist * 1.25);
    assert(std::abs(later.dist - frameOf(52, "car", 8, 1.5).dist) < 1e-9);
    // (the frame of the menu: the coming in begins anew with another vehicle)
    stageFrame(10, "car", 8, 1.5);
    const StageCam settled = stageFrame(20, "car", 8, 1.5);
    const StageCam changed = stageFrame(20, "bus", 15, 1.5);
    assert(changed.dist > frameOf(20, "bus", 15, 1.5).dist * 1.3);
    assert(settled.dist == frameOf(20, "car", 8, 1.5).dist);
  }

  // the main menu: the stage for new players, a menu chosen stays – the rows, the default of 1.3.0, become the stage once
  {
    const auto store = [](const char* key, const std::string& text) {
      plat::localStorage().removeItem(KEY);
      plat::localStorage().removeItem("fahrsim-baunatal.settings.v1");
      if (key) plat::localStorage().setItem(key, text);
    };
    store(nullptr, "");
    assert(DEFAULT_SETTINGS().menuStyle == "stage");
    assert(loadSettings().menuStyle == "stage");
    for (const char* style : {"carousel", "classic", "stage"}) {
      // (written by 1.4.0 or later: what was chosen stays)
      store(KEY, std::string(R"({"vehicle":"bus","menuStyle":")") + style + R"(","version":2})");
      const Settings s = loadSettings();
      assert(s.menuStyle == style);
      assert(s.vehicle == "bus");
    }
    // written by 1.3.0, which stored its default: the rows become the stage once, a list chosen stays a list
    store(KEY, R"({"vehicle":"bus","menuStyle":"carousel"})");
    assert(loadSettings().menuStyle == "stage");
    store(KEY, R"({"vehicle":"bus","menuStyle":"classic"})");
    assert(loadSettings().menuStyle == "classic");
    // stored before there was a choice of menus (before 1.3.0), or something unknown: the stage
    store(KEY, R"({"vehicle":"truck"})");
    assert(loadSettings().menuStyle == "stage");
    store(KEY, R"({"menuStyle":"cards"})");
    assert(loadSettings().menuStyle == "stage");
    // the settings of the versions before the playtest
    store("fahrsim-baunatal.settings.v1", R"({"menuStyle":"classic"})");
    assert(loadSettings().menuStyle == "classic");
    store(nullptr, "");
  }

  // 3.0.0: cycleCarModel wraps cleanly through "" (driving-school car) + every entry of carModels()
  {
    const std::vector<CarModel>& models = carModels();
    assert(!models.empty());
    const size_t total = 1 + models.size();
    assert(cycleCarModel("", 1) == models.front().id);
    assert(cycleCarModel("", -1) == models.back().id);
    assert(cycleCarModel(models.back().id, 1).empty());
    assert(cycleCarModel(models.front().id, -1).empty());
    assert(cycleCarModel("no-such-car", 0).empty());
    assert(cycleCarModel("no-such-car", 1) == models.front().id);
    assert(cycleCarModel("no-such-car", -1) == models.back().id);
    std::set<std::string> visited;
    std::string cur;
    for (size_t i = 0; i < total; i++) {
      visited.insert(cur);
      cur = cycleCarModel(cur, 1);
    }
    assert(cur.empty());
    assert(visited.size() == total);
    for (const char* expected : {"passat3bg", "golf4", "bora", "e39", "e38", "w210", "w140", "astrag", "a4"})
      assert(visited.count(expected) == 1);
    // reverse full walk
    cur = "";
    for (size_t i = 0; i < total; i++) cur = cycleCarModel(cur, -1);
    assert(cur.empty());
  }

  // 3.0.0: cycleInCategory stays strictly within the active category and wraps cleanly
  {
    const auto findGroup = [&groups](const std::string& id) -> const StageGroup& {
      for (const StageGroup& g : groups)
        if (g.id == id) return g;
      assert(false && "group not found");
      return groups[0];
    };
    const StageGroup& bus = findGroup("bus");
    assert(cycleInCategory(bus, "minibus", 1) == "minibusTrailer");
    assert(cycleInCategory(bus, "busTrailer", 1) == "minibus");
    assert(cycleInCategory(bus, "minibus", -1) == "busTrailer");
    const StageGroup& moto = findGroup("moto");
    assert(cycleInCategory(moto, "motorcycle", 1) == "moped");
    assert(cycleInCategory(moto, "moped", -1) == "motorcycle");
    const StageGroup& truck = findGroup("truck");
    assert(cycleInCategory(truck, "semi", 1) == "lightTruck");
    assert(cycleInCategory(truck, "lightTruck", -1) == "semi");
    const StageGroup& crane = findGroup("crane");
    assert(cycleInCategory(crane, "towerCrane", 1) == "mobileCrane");
    assert(cycleInCategory(crane, "mobileCrane", -1) == "towerCrane");
    const StageGroup& plane = findGroup("plane");
    assert(cycleInCategory(plane, "plane", 1) == "plane");
    const StageGroup empty{.id = "empty", .kinds = {}};
    assert(cycleInCategory(empty, "car", 1) == "car");
  }

  // 3.0.0: cycleTramSet wraps through single / double / trailer
  {
    assert(cycleTramSet("single", 1) == "double");
    assert(cycleTramSet("double", 1) == "trailer");
    assert(cycleTramSet("trailer", 1) == "single");
    assert(cycleTramSet("single", -1) == "trailer");
    assert(cycleTramSet("unknown", 1) == "double");
  }

  // 3.0.0: DOM tests for 1-click menu style switcher (Stage / Carousel / Classic) and separate Stage model arrows + keyboard shortcuts
  {
    dom::native::reset();
    Settings settings = DEFAULT_SETTINGS();
    settings.lang = "en";
    settings.menuStyle = "stage";
    settings.vehicle = "car";
    settings.carModel = "";
    const auto tFn = [](const std::string& key, const TrParams& vars) { return tr(key, "en", vars); };
    int redraws = 0;
    int previews = 0;
    const auto buildStage = [&](dom::El& host) {
      host.replaceChildren();
      StageContext ctx;
      ctx.lang = "en";
      ctx.t = tFn;
      ctx.settings = &settings;
      ctx.spawns = spawns;
      ctx.tramStops = &stops;
      ctx.runways = &runways;
      ctx.hasYard = true;
      ctx.language = dom::el("select");
      ctx.address = [](std::function<void(const AddressHit&)>) { return dom::el("div"); };
      ctx.version = "Version 3.0.0";
      ctx.start = [](const StartRequest&) {};
      ctx.preview = [&previews](const MenuPreview* p) {
        if (p) previews++;
      };
      ctx.redraw = [&redraws] { redraws++; };
      dom::El menu = stageMenu(ctx);
      host.append(menu);
      return menu;
    };

    dom::El host = dom::el("div");
    dom::body().append(host);

    // 1. Top-bar 1-click Menu Style Switcher in Stage menu
    dom::El menu = buildStage(host);
    dom::El picker = menu.querySelector(".st-top .st-tools .st-menupicker");
    assert(static_cast<bool>(picker));
    assert(picker.querySelectorAll(".st-mp-btn").size() == 3);
    assert(picker.querySelector("[data-k=\"menustyle-stage\"]").hasClass("on"));
    dom::El toClassic = picker.querySelector("[data-k=\"menustyle-classic\"]");
    assert(static_cast<bool>(toClassic));
    toClassic.click();
    assert(settings.menuStyle == "classic");
    assert(redraws == 1);

    // 2. Classic switcher switches right back to Stage in 1 click
    int classicRedraws = 0;
    dom::El classicPicker = menuStyleSwitcher(
        tFn, settings.menuStyle,
        [&](const std::string& v) {
          settings.menuStyle = v;
          classicRedraws++;
        },
        "classic-menupicker");
    assert(classicPicker.querySelector("[data-k=\"menustyle-classic\"]").hasClass("on"));
    classicPicker.querySelector("[data-k=\"menustyle-stage\"]").click();
    assert(settings.menuStyle == "stage");
    assert(classicRedraws == 1);

    // 3. Carousel menu top bar has 1-click switcher straight back to Stage
    settings.menuStyle = "carousel";
    int cmRedraws = 0;
    CarouselContext cc;
    cc.lang = "en";
    cc.t = tFn;
    cc.settings = &settings;
    cc.spawns = spawns;
    cc.tramStops = &stops;
    cc.runways = &runways;
    cc.hasYard = true;
    cc.language = dom::el("select");
    cc.address = [](std::function<void(const AddressHit&)>) { return dom::el("div"); };
    cc.version = "Version 3.0.0";
    cc.start = [](const StartRequest&) {};
    cc.preview = [](const MenuPreview&) {};
    cc.redraw = [&cmRedraws] { cmRedraws++; };
    dom::El cm = carouselMenu(cc);
    dom::El cmPicker = cm.querySelector(".cm-top .cm-tools .st-menupicker");
    assert(static_cast<bool>(cmPicker));
    assert(cmPicker.querySelector("[data-k=\"menustyle-carousel\"]").hasClass("on"));
    cmPicker.querySelector("[data-k=\"menustyle-stage\"]").click();
    assert(settings.menuStyle == "stage");
    assert(cmRedraws == 1);

    // 4. Separate in-category Model Switcher bar in Stage for Class B Cars
    settings.menuStyle = "stage";
    settings.vehicle = "car";
    settings.carModel = "";
    redraws = 0;
    previews = 0;
    menu = buildStage(host);
    // outer edge arrows remain intact and separate from modelbar arrows
    assert(static_cast<bool>(menu.querySelector(".st-prev")));
    assert(static_cast<bool>(menu.querySelector(".st-next")));
    assert(menu.querySelector(".st-foot").hasClass("has-model"));
    dom::El modelBar = menu.querySelector(".st-modelbar");
    assert(static_cast<bool>(modelBar));
    assert(modelBar.querySelector(".st-mb-label").textContent() == tr("carModelSchool", "en"));
    assert(modelBar.querySelector(".st-mb-count").textContent() == "1/" + std::to_string(1 + carModels().size()));
    modelBar.querySelector(".st-mb-next").click();
    assert(settings.carModel == carModels().front().id);
    assert(redraws == 1);
    menu = buildStage(host);
    assert(menu.querySelector(".st-mb-label").textContent().find(carModels().front().name) != std::string::npos);
    assert(menu.querySelector(".st-mb-count").textContent() == "2/" + std::to_string(1 + carModels().size()));
    assert(previews >= 2);
    // step backward to "" then wrap to last model (Passat B5 GP)
    menu.querySelector(".st-mb-prev").click();
    assert(settings.carModel.empty());
    menu = buildStage(host);
    menu.querySelector(".st-mb-prev").click();
    assert(settings.carModel == carModels().back().id);

    // 5. Keyboard shortcuts [ and ] step the active category model when no input is focused
    menu = buildStage(host);
    {
      dom::Event ev;
      ev.type = "keydown";
      ev.code = "BracketRight";
      dom::native::dispatch(dom::window(), ev);
      assert(settings.carModel.empty());
      menu = buildStage(host);
      dom::Event ev2;
      ev2.type = "keydown";
      ev2.code = "BracketLeft";
      dom::native::dispatch(dom::window(), ev2);
      assert(settings.carModel == carModels().back().id);
    }
    // when focused on an <input>, BracketRight must be ignored
    {
      menu = buildStage(host);
      dom::El input = dom::el("input");
      host.append(input);
      const std::string before = settings.carModel;
      dom::Event ev;
      ev.type = "keydown";
      ev.code = "BracketRight";
      dom::native::dispatch(input, ev);
      assert(settings.carModel == before);
    }

    // 6. Multi-vehicle category (bus): modelbar cycles strictly inside bus group
    settings.vehicle = "busTrailer";
    menu = buildStage(host);
    assert(static_cast<bool>(menu.querySelector(".st-modelbar")));
    assert(menu.querySelector(".st-mb-count").textContent() == "4/4");
    menu.querySelector(".st-mb-next").click();
    assert(settings.vehicle == "minibus");

    // 7. Tram: modelbar cycles settings.tramSet (single / double / trailer)
    settings.vehicle = "tram";
    settings.tramSet = "single";
    menu = buildStage(host);
    assert(static_cast<bool>(menu.querySelector(".st-modelbar")));
    assert(menu.querySelector(".st-mb-count").textContent() == "1/3");
    menu.querySelector(".st-mb-next").click();
    assert(settings.tramSet == "double");
    menu = buildStage(host);
    assert(menu.querySelector(".st-mb-count").textContent() == "2/3");
    menu.querySelector(".st-mb-next").click();
    assert(settings.tramSet == "trailer");

    // 8. Single-vehicle categories without sub-models omit .st-modelbar cleanly
    for (const char* single : {"plane", "pedestrian", "forklift"}) {
      settings.vehicle = single;
      menu = buildStage(host);
      assert(!menu.querySelector(".st-modelbar"));
      assert(!menu.querySelector(".st-foot").hasClass("has-model"));
    }

    dom::native::reset();
  }

  // Optional visual preview capture when an output directory is passed as argv[1]
  if (argc > 1 && argv[1][0] != '\0') {
    const std::string outDir = argv[1];
    std::filesystem::create_directories(outDir);
    const auto compositeAndSave = [&](const std::string& bgPngPath, const pageview::Picture& uiPic, const std::string& outPath) {
      const int w = uiPic.width;
      const int h = uiPic.height;
      const Canvas c(w, h);
      const Ctx2D g = c.getContext2D();
      bool drewBg = false;
      if (!bgPngPath.empty() && std::filesystem::exists(bgPngPath)) {
        const std::string rel = std::filesystem::path(bgPngPath).filename().string();
        Image bg = plat::native::wait(loadImage(plat::locationBase() + "shot_tmp/" + rel));
        if (bg) {
          g.drawImage(bg, 0, 0, w, h);
          freeImage(bg);
          drewBg = true;
        }
      }
      if (!drewBg) {
        g.fillStyle("#1a2533");
        g.fillRect(0, 0, w, h);
      }
      ImageData dst = g.getImageData(0, 0, w, h);
      const uint8_t* src = uiPic.rgba;
      for (size_t i = 0; i < dst.data.size(); i += 4) {
        const int a = src[i + 3];
        if (a == 0) continue;
        const int inv = 255 - a;
        dst.data[i + 0] = static_cast<uint8_t>(std::min(255, static_cast<int>(src[i + 0]) + (static_cast<int>(dst.data[i + 0]) * inv + 127) / 255));
        dst.data[i + 1] = static_cast<uint8_t>(std::min(255, static_cast<int>(src[i + 1]) + (static_cast<int>(dst.data[i + 1]) * inv + 127) / 255));
        dst.data[i + 2] = static_cast<uint8_t>(std::min(255, static_cast<int>(src[i + 2]) + (static_cast<int>(dst.data[i + 2]) * inv + 127) / 255));
        dst.data[i + 3] = 255;
      }
      g.putImageData(dst, 0, 0);
      assert(canvasNative::savePng(c, outPath));
      std::printf("  saved %s\n", outPath.c_str());
    };

    dom::native::reset();
    plat::localStorage().removeItem(KEY);
    plat::native::mount(plat::locationBase(), "web/");
    plat::native::mount(plat::locationBase() + "lang/", "web/lang/");
    plat::native::mount(plat::locationBase() + "shot_tmp/", outDir + "/");
    const std::string mapDir = "/home/user/driving-simulator/public/map/";
    const bool hasMap = std::filesystem::exists(mapDir + "map.json");
    if (hasMap) plat::native::mount(plat::locationBase() + "map/", mapDir);

    const int W = 1280, H = 720;
    plat::native::setViewport(W, H, 1);
    plat::native::setLanguages({"en"});
    dom::El view = dom::el("canvas");
    view.id("view");
    dom::El ui = dom::el("div");
    ui.id("ui");
    dom::body().append(view, ui);
    pageview::install(view, plat::locationBase());

    const bool hasGl = hasMap && plat::gl::createContext("view", W, H);
    if (hasGl) {
      Game game(view, ui);
      plat::native::wait(game.boot(URLSearchParams("")));
      game.looping = false;
      game.settings.menuStyle = "stage";
      game.settings.vehicle = "car";
      game.settings.carModel = "passat3bg";
      saveSettings(game.settings);
      game.hud->redrawMenu();
      double now = plat::nowMs();
      const auto pumpFrames = [&](int minFrames, bool waitPreview) {
        for (int i = 0; i < (waitPreview ? 3000 : minFrames); i++) {
          plat::native::pump();
          now += 1000.0 / 60.0;
          game.frame(now);
          if (waitPreview && game.previewCentre.has_value() && i >= minFrames) break;
        }
      };
      const auto snap = [&](int w, int h, const std::string& name, bool with3d) {
        plat::native::setViewport(w, h, 1);
        plat::gl::resizeDrawingBuffer(w, h);
        game.app.resize();
        pumpFrames(20, with3d);
        std::string bg;
        if (with3d) {
          bg = outDir + "/_tmp3d_" + name;
          plat::gl::savePng(bg, w, h);
        }
        pageview::layoutNow(w, h);
        const pageview::Picture pic = pageview::paint(w, h, 1);
        compositeAndSave(bg, pic, outDir + "/" + name);
        if (!bg.empty()) std::filesystem::remove(bg);
      };

      // 1. New 3D Stage menu with Passat B5 GP
      snap(W, H, "01_stage_passat.png", true);
      assert(game.previewKey.find("|passat3bg") != std::string::npos);

      // 2. Click separate next model arrow twice: passat3bg -> "" (school) -> golf4 -> ... jump to kastenwagen for unmistakable 3D swap
      ui.querySelector(".st-mb-next").click();
      assert(game.settings.carModel.empty());
      ui.querySelector(".st-mb-next").click();
      assert(game.settings.carModel == "golf4");
      snap(W, H, "02_stage_golf4.png", true);
      assert(game.previewKey.find("|golf4") != std::string::npos);

      // Step to Kastenwagen 3.5t (tall panel van) via the model arrow
      for (int i = 0; i < 6; i++) ui.querySelector(".st-mb-next").click();
      assert(game.settings.carModel == "kastenwagen");
      snap(W, H, "03_stage_kastenwagen.png", true);

      // 3. Multi-vehicle category (Bus): verify separate in-category model bar
      game.settings.vehicle = "bus";
      game.hud->redrawMenu();
      snap(W, H, "04_stage_bus.png", true);

      // 4. 1-Click switch straight to Classic menu from top bar
      ui.querySelector("[data-k=\"menustyle-classic\"]").click();
      assert(game.settings.menuStyle == "classic");
      assert(static_cast<bool>(ui.querySelector(".classic-top .st-menupicker")));
      snap(W, H, "05_classic_menu.png", false);

      // 5. 1-Click switch to Carousel menu from Classic top bar
      ui.querySelector("[data-k=\"menustyle-carousel\"]").click();
      assert(game.settings.menuStyle == "carousel");
      assert(static_cast<bool>(ui.querySelector(".cm-top .st-menupicker")));
      snap(W, H, "06_carousel_menu.png", true);

      // 6. 1-Click switch RIGHT BACK to 3D Stage menu from Carousel top bar
      ui.querySelector("[data-k=\"menustyle-stage\"]").click();
      assert(game.settings.menuStyle == "stage");
      game.settings.vehicle = "car";
      game.settings.carModel = "passat3bg";
      // Russian language Stage menu preview
      assert(plat::native::wait(loadLang("ru")));
      game.settings.lang = "ru";
      game.hud->redrawMenu();
      snap(W, H, "07_stage_ru.png", true);

      // Portrait mobile (390x844) in EN
      game.settings.lang = "en";
      game.hud->redrawMenu();
      snap(390, 844, "08_stage_mobile_portrait.png", true);

      // Arabic RTL (1280x720)
      assert(plat::native::wait(loadLang("ar")));
      game.settings.lang = "ar";
      ui.setAttribute("dir", "rtl");
      game.hud->redrawMenu();
      snap(W, H, "09_stage_rtl_ar.png", true);
      ui.removeAttribute("dir");
    }
    pageview::uninstall();
    dom::native::reset();
  }

  std::printf("ui_stage_test: ok\n");
  return 0;
}
