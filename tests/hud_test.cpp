// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The HUD in the page (ui/hud.h): its parts, the loading screen, the main menu (the classic one: its
 * start and lesson cards, the lessons of the vehicle chosen), the strip while driving (speed and gear,
 * written about 11 times a second, the corner map about 8 times), the speed limit's roundel, a fault
 * or hint in the street-name block, the pause menu, the result, and the on-screen controls of a touch
 * screen standing in for keys.
 *
 * The first draft's tests/hud_test.cpp, ported onto today's Hud (plain DOM instead of the draft's widget
 * tree).  (The SDL window lays out and paints the same page: pageview_test.cpp, tramhud_test.cpp; which notice of several shows is
 * notices_test.cpp's; the tram's HUD tramhud_test.cpp's; the signs that take a tap hudsigntap_test.cpp's;
 * the score and the pause panel's score playtest6b_test.cpp's; the menu as a stage ui_stage_test.cpp's.)
 */
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "game/nav.h"
#include "i18n/index.h"
#include "i18n/lessonwords.h"
#include "i18n/violations.h"
#include "input/input.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "sim/vehicle/carmodels.h"
#include "ui/hud.h"
#include "ui/stage.h"
#include "world/world.h"

using namespace fs;

namespace {

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

/** the buttons below `root` */
std::vector<dom::El> buttons(const dom::El& root) { return root.querySelectorAll("button"); }

/** the button below `root` whose text holds `label` (an empty El: none) */
dom::El buttonWith(const dom::El& root, const std::string& label) {
  for (const dom::El& b : buttons(root))
    if (has(dom::native::text(b), label)) return b;
  return {};
}

/** a card of the menu whose title (its <b>) is exactly this – "Prüfungsfahrt" is part of "Prüfungsfahrt Klasse CE" */
dom::El cardTitled(const dom::El& root, const std::string& title) {
  for (const dom::El& b : buttons(root))
    for (const dom::El& head : b.querySelectorAll("b"))
      if (dom::native::text(head) == title) return b;
  return {};
}

dom::Event pointer(const std::string& type) {
  dom::Event e;
  e.type = type;
  e.pointerType = "touch";
  e.pointerId = 1;
  return e;
}

}  // namespace

int main() {
  plat::native::manualClock(true);
  WorldJson json;
  json.version = 1;
  json.meta.name = "Baunatal";
  json.meta.minX = -500;
  json.meta.minZ = -500;
  json.meta.maxX = 500;
  json.meta.maxZ = 500;
  json.meta.tileSize = 500;
  SpawnJson spawn;
  spawn.name = "Baunatal";
  spawn.kind = "street";
  json.spawns.push_back(spawn);
  const std::vector<SpawnJson> spawns = json.spawns;
  World world(std::move(json));
  Settings settings;
  settings.lang = "de";   // (the original's language without a browser)
  settings.menuStyle = "classic";
  settings.transmission = "manual";
  settings.hudRules = true;
  const dom::El root = dom::el("div");
  dom::body().append(root);
  Hud hud(root, settings, world);
  const auto t = [&settings](const std::string& key) { return tr(key, settings.lang); };

  // ---- the HUD's parts: the street-name block with its arrow, the dashboard strip with speed and gear, the corner map
  const dom::El nav = root.querySelector(".hud .nav");
  const dom::El navText = root.querySelector(".hud .nav b");
  const dom::El dashV = root.querySelector(".hud .dash .v");
  const dom::El dashG = root.querySelector(".hud .dash .g");
  const dom::El roundel = root.querySelector(".hud .roundel");
  assert(nav && root.querySelector(".hud .nav .arrow") && navText && dashV && dashG && roundel);
  assert(root.querySelector(".hud .map canvas"));

  // ---- the loading screen is an overlay
  hud.showLoading("Karte wird geladen …");
  assert(hud.menuOpen());
  assert(root.querySelector(".overlay"));

  // ---- the main menu: the subtitle (translated), the start cards and the car's lessons
  hud.showMenu(spawns);
  assert(hud.menuOpen());
  {
    const std::string all = dom::native::text(root.querySelector(".overlay"));
    assert(!has(all, "subtitle") && has(all, t("subtitle")));   // the text was translated
    assert(buttons(root.querySelector(".overlay")).size() >= 10);
    // free drive, the demonstration, the tour, and the car's lessons on the road with its test – not the truck's test
    for (const char* key : {"free", "demo", "tourTitle"}) assert(buttonWith(root, t(key)));
    for (const char* id : {"rbl", "priority", "signals", "roundabout", "rural", "motorway", "exam"}) assert(buttonWith(root, lessonTitle(id, "de")));
    assert(!buttonWith(root, lessonTitle("ceExam", "de")));
  }
  // starting a lesson fires onStart with its mode
  {
    StartRequest got;
    hud.onStart = [&got](const StartRequest& r) { got = r; };
    const dom::El card = buttonWith(root, lessonTitle("rbl", "de"));
    assert(card);
    card.click();
    assert(got.mode == "rbl" && got.spawn == 0 && !got.address);
  }
  // the vehicle row: choosing the truck offers the class-CE test instead of the car's
  {
    dom::El vehicles;
    for (const dom::El& s : root.querySelectorAll(".overlay select"))
      for (const dom::El& op : s.querySelectorAll("option"))
        if (op.value() == "truck") vehicles = s;
    assert(vehicles);
    vehicles.value("truck");
    dom::native::dispatch(vehicles, "change");
    assert(settings.vehicle == "truck");
    assert(cardTitled(root, lessonTitle("ceExam", "de")));
    assert(!cardTitled(root, lessonTitle("exam", "de")));
    // (the lessons on the road are for every vehicle that drives there)
    assert(buttonWith(root, lessonTitle("rbl", "de")));
    settings.vehicle = "car";
  }
  hud.hideOverlay();
  assert(!hud.menuOpen());

  // ---- the strip while driving: the page is written at most every 90 ms, the corner map drawn every 120 ms
  int painted = 0;
  hud.screen = Hud::Screen{.canvas = Canvas(256, 256), .drawn = [&painted] { painted++; }};
  HudState s;
  s.speedKmh = 47;
  s.limit = 50;
  s.showDash = true;
  s.gear = "3";
  s.rpm = 2100;
  s.navText = "Bahnhofstraße";
  hud.update(s, 1.0);
  assert(dashV.textContent() == "47" && dashG.textContent() == "3");
  assert(navText.textContent() == "Bahnhofstraße");
  assert(painted == 1);
  // 10 ms on: nothing is written or drawn
  s.speedKmh = 48;
  hud.update(s, 1.01);
  assert(dashV.textContent() == "47" && painted == 1);
  // 150 ms on: both
  hud.update(s, 1.15);
  assert(dashV.textContent() == "48" && painted == 2);
  hud.screen = std::nullopt;

  // ---- the speed limit: the roundel is marked when the car is more than 6 km/h too fast
  // (the draft marked any speed over the limit; 1.7.7 – and so today – allows the tolerance of a speedometer)
  s.speedKmh = 55;
  hud.update(s, 1.3);
  assert(roundel.textContent() == "50" && !roundel.hasClass("over") && roundel.style("display") != "none");
  s.speedKmh = 62;
  hud.update(s, 1.45);
  assert(roundel.hasClass("over"));
  // no roundel when the rules help is off
  settings.hudRules = false;
  hud.update(s, 1.6);
  assert(roundel.style("display") == "none");
  settings.hudRules = true;

  // ---- a fault or hint takes the place of the street name (yellow: minor, red: serious)
  double now = 2;
  {
    Violation v;
    v.id = "speed";
    v.severity = "minor";
    v.data = {{"limit", 50.0}, {"speed", 62.0}};
    hud.toast(v);
    hud.update(s, now += 0.2);
    assert(nav.hasClass("alert") && nav.hasClass("yellow"));
    assert(has(navText.textContent(), "62") && has(navText.textContent(), "50"));
    // a message is a hint: it does not push a fault aside
    hud.message("Hallo", "sub");
    hud.update(s, now += 0.2);
    assert(nav.hasClass("alert") && has(navText.textContent(), "62"));
    // a serious fault takes over, red
    Violation red;
    red.id = "redLight";
    red.severity = "major";
    hud.toast(red);
    hud.update(s, now += 0.2);
    assert(nav.hasClass("alert") && nav.hasClass("red") && navText.textContent() == violationTitle("redLight", "de", {}));
    // the notices run out (8 s for a fault): the street name shows again
    plat::native::advance(8100);
    hud.update(s, now += 0.2);
    assert(!nav.hasClass("alert") && !nav.hasClass("yellow") && !nav.hasClass("red") && navText.textContent() == "Bahnhofstraße");
    // … as it does when they are cleared
    hud.toast(v);
    hud.update(s, now += 0.2);
    assert(nav.hasClass("alert"));
    hud.clearNotices();
    hud.update(s, now += 0.2);
    assert(!nav.hasClass("alert") && !nav.hasClass("yellow") && !nav.hasClass("red") && navText.textContent() == "Bahnhofstraße");
  }

  // ---- the pause menu: resume and its tiles; in a free drive also the jump to an address
  {
    hud.canTeleport = true;
    hud.showPause();
    assert(hud.menuOpen());
    const dom::El panel = root.querySelector(".overlay");
    assert(buttons(panel).size() >= 5);
    assert(buttonWith(panel, t("resume")) && has(t("resume"), "Weiterfahren"));
    assert(buttonWith(panel, t("teleport")));
    int resumed = 0;
    hud.onResume = [&resumed] { resumed++; };
    buttonWith(panel, t("resume")).click();
    assert(resumed == 1);
    hud.hideOverlay();
    assert(!hud.menuOpen());
  }

  // ---- "Change vehicle" in the pause menu: category tabs + per-model selection (cars, trucks, buses, tram, single-model)
  {
    settings.vehicle = "car";
    settings.carModel = "";
    std::vector<VehicleKind> switched;
    hud.onChangeVehicle = [&switched](const VehicleKind& k) { switched.push_back(k); };
    hud.showPause();
    buttonWith(root.querySelector(".overlay"), t("changeVehicle")).click();
    assert(root.querySelector(".veh-panel"));
    const std::vector<StageGroup> groups = stageGroups();
    const auto cats = root.querySelectorAll(".veh-cat");
    assert(cats.size() == groups.size());
    // Cars category is active and shows driving-school car + every real car model + car with trailer
    const dom::El carCat = root.querySelector("[data-k=\"veh-cat-car\"]");
    assert(carCat && carCat.hasClass("on"));
    const auto carCards = root.querySelectorAll(".veh-mcard");
    assert(carCards.size() == 2 + carModels().size());
    const dom::El schoolCard = root.querySelector("[data-k=\"veh-opt-car\"]");
    assert(schoolCard && schoolCard.hasClass("on"));
    // Pick a specific model inside the same category (e.g. VW Golf IV)
    const dom::El golfCard = root.querySelector("[data-k=\"veh-opt-car-golf4\"]");
    assert(golfCard && has(dom::native::text(golfCard), "VW Golf IV"));
    golfCard.click();
    assert(settings.vehicle == "car" && settings.carModel == "golf4");
    assert(switched.size() == 1 && switched[0] == "car");
    // Reopen and pick another specific model (BMW E39 M5) + verify active highlight on reopen
    hud.showPause();
    buttonWith(root.querySelector(".overlay"), t("changeVehicle")).click();
    assert(root.querySelector("[data-k=\"veh-opt-car-golf4\"]").hasClass("on"));
    const dom::El m5Card = root.querySelector("[data-k=\"veh-opt-car-e39m5\"]");
    assert(m5Card && has(dom::native::text(m5Card), "BMW E39 M5"));
    m5Card.click();
    assert(settings.vehicle == "car" && settings.carModel == "e39m5");
    assert(switched.size() == 2 && switched[1] == "car");
    // Back to driving-school car
    hud.showPause();
    buttonWith(root.querySelector(".overlay"), t("changeVehicle")).click();
    root.querySelector("[data-k=\"veh-opt-car\"]").click();
    assert(settings.vehicle == "car" && settings.carModel.empty());
    assert(switched.size() == 3 && switched[2] == "car");
    // Clicking the already active model returns to pause without redundant onChangeVehicle
    hud.showPause();
    buttonWith(root.querySelector(".overlay"), t("changeVehicle")).click();
    root.querySelector("[data-k=\"veh-opt-car\"]").click();
    assert(switched.size() == 3 && root.querySelector(".panel.pause"));
    // Switch to Trucks category tab: shows all 5 truck models
    buttonWith(root.querySelector(".overlay"), t("changeVehicle")).click();
    root.querySelector("[data-k=\"veh-cat-truck\"]").click();
    const auto truckCards = root.querySelectorAll(".veh-mcard");
    assert(truckCards.size() == 5);
    root.querySelector("[data-k=\"veh-opt-semi\"]").click();
    assert(settings.vehicle == "semi" && switched.size() == 4 && switched[3] == "semi");
    // Reopen on Trucks: highlight active semi and switch to truckSolo inside same category
    hud.showPause();
    buttonWith(root.querySelector(".overlay"), t("changeVehicle")).click();
    assert(root.querySelector("[data-k=\"veh-cat-truck\"]").hasClass("on"));
    assert(root.querySelector("[data-k=\"veh-opt-semi\"]").hasClass("on"));
    root.querySelector("[data-k=\"veh-opt-truckSolo\"]").click();
    assert(settings.vehicle == "truckSolo" && switched.size() == 5 && switched[4] == "truckSolo");
    // Tram category: single / double / trailer variants
    hud.showPause();
    buttonWith(root.querySelector(".overlay"), t("changeVehicle")).click();
    root.querySelector("[data-k=\"veh-cat-tram\"]").click();
    assert(root.querySelectorAll(".veh-mcard").size() == 3);
    root.querySelector("[data-k=\"veh-opt-tram-double\"]").click();
    assert(settings.vehicle == "tram" && settings.tramSet == "double");
    assert(switched.size() == 6 && switched[5] == "tram");
    // Single-model category (plane): clicking the category switches immediately
    hud.showPause();
    buttonWith(root.querySelector(".overlay"), t("changeVehicle")).click();
    root.querySelector("[data-k=\"veh-cat-plane\"]").click();
    assert(settings.vehicle == "plane" && switched.size() == 7 && switched[6] == "plane");
    // Restore defaults
    settings.vehicle = "car";
    settings.carModel = "";
    hud.onChangeVehicle = [](const VehicleKind&) {};
  }

  // ---- the result screen shows the title and the points
  {
    ResultSummary r;
    r.exam = true;
    r.passed = true;
    r.points = 3;
    r.title = lessonTitle("exam", "de");
    hud.showResult(r);
    const std::string all = dom::native::text(root.querySelector(".overlay"));
    assert(has(all, lessonTitle("exam", "de")) && has(all, t("points") + ": 3") && has(all, t("passed")));
    hud.hideOverlay();
  }

  // ---- the on-screen controls: built with the HUD, shown in touch mode; their buttons stand in for keys
  {
    const dom::El canvas = dom::el("canvas");
    root.append(canvas);
    Input input(canvas, settings);
    hud.attachInput(input);
    const dom::El hudBox = root.querySelector(".hud");
    const dom::El gearUp = root.querySelector(".hud .touch .gear-up");
    assert(hudBox && gearUp);
    hud.setInputMode("touch");
    assert(hudBox.hasClass("touchmode"));
    hud.setInputMode("keys");
    assert(!hudBox.hasClass("touchmode"));
    hud.setInputMode("touch");
    const int before = input.c.gear;
    dom::Event down = pointer("pointerdown");
    dom::native::dispatch(gearUp, down);
    dom::Event up = pointer("pointerup");
    dom::native::dispatch(gearUp, up);
    assert(input.c.gear == before + 1);   // ▲ shifts up
    assert(input.mode == "touch");
  }

  std::printf("hud_test: ok\n");
  return 0;
}
