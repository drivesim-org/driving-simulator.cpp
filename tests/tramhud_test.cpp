// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The tram's HUD and desk (issue #1 of driving-simulator.cpp, items 2, 7, 8 and 9): driving a tram, the HUD shows
 * what a tram has – its controller's notch in the gear's place, no seat belt lamp, no engine speed, none of the car's
 * gears, ignition, lights, hazard lights or "back to the road" among the touch controls, "Turn around" greyed out –
 * in the page (ui/hud, ui/hud_touch) – also as the SDL window lays it out (platform/native/pageview, 2.4); and the desk in the tram's cab shows the
 * controller and the speed instead of a car's rev counter, fuel, mileage and gear 'P' (render/tramdesk, render/fleet
 * TramCab).
 *
 * 1.7.7 shows a car's dashboard there (game.ts: only the steering bar goes – #ui.rail; render/fleet.ts TramCab: the
 * car's InstrumentPanel): these are the port's own rules.
 */
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "i18n/index.h"
#include "input/input.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/native/canvas_native.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/native/pageview.h"
#include "platform/plat.h"
#include "render/car.h"
#include "render/fleet.h"
#include "render/instruments.h"
#include "render/tramdesk.h"
#include "render/trams.h"
#include "ui/hud.h"
#include "world/world.h"

using namespace fs;

namespace {

bool has(const std::vector<std::string>& texts, const std::string& t) { return std::find(texts.begin(), texts.end(), t) != texts.end(); }

/** the button of the ⋯ sheet with this text */
dom::El item(const dom::El& root, const std::string& label) {
  for (const dom::El& b : root.querySelectorAll(".touch .mb"))
    if (dom::native::text(b) == label) return b;
  std::printf("no item '%s'\n", label.c_str());
  assert(false);
  return {};
}

/** the touch controls the page shows (laid out by the page view with the site's sheets) and their boxes */
std::vector<std::pair<std::string, dom::Rect>> shownControls(double W, double H) {
  plat::native::setViewport(static_cast<int>(W), static_cast<int>(H), 1);
  pageview::layoutNow(static_cast<int>(W), static_cast<int>(H));
  std::vector<std::pair<std::string, dom::Rect>> out;
  for (const dom::El& c : dom::root().querySelectorAll(".touch > *")) {
    const dom::Rect r = c.getBoundingClientRect();
    if (r.width > 0 && r.height > 0 && c.className() != "more") out.emplace_back(c.className(), r);
  }
  return out;
}
bool hasControl(const std::vector<std::pair<std::string, dom::Rect>>& cs, const std::string& cls) {
  return std::any_of(cs.begin(), cs.end(), [&cls](const auto& c) { return (" " + c.first + " ").find(" " + cls + " ") != std::string::npos; });
}

HudState carState() {
  HudState s;
  s.speedKmh = 0;
  s.gear = "P";
  s.rpm = 800;
  s.navText = "Kirchbaunaer Straße";
  s.showDash = true;
  s.seatbelt = false;
  s.engineOn = false;
  return s;
}

/** what game_frame.cpp gives the HUD while a tram is driven (game_transit.cpp tramHud: the controller in the gear's place) */
HudState tramState() {
  HudState s = carState();
  s.speedKmh = 23.6;
  s.gear = "+50";
  s.noKeyHints = true;
  s.rail = true;
  s.turnable = false;
  return s;
}

}  // namespace

int main() {
  WorldJson json;
  json.version = 1;
  json.meta.name = "Baunatal";
  json.meta.minX = -500;
  json.meta.minZ = -500;
  json.meta.maxX = 500;
  json.meta.maxZ = 500;
  json.meta.tileSize = 500;
  World world(std::move(json));
  Settings settings;
  settings.lang = "en";
  // (a manual gearbox chosen for the car: its clutch pedal is shown – not in the tram)
  settings.transmission = "manual";
  const dom::El root = dom::el("div");
  root.id("ui");
  dom::body().append(root);
  // (the page as the SDL window lays it out: the site's own sheets – 2.4, platform/native/pageview)
  plat::native::mount(plat::locationBase(), "web");
  const dom::El view = dom::el("canvas");
  pageview::install(view, plat::locationBase());
  Hud hud(root, settings, world);
  const dom::El canvas = dom::el("canvas");
  root.append(canvas);
  Input input(canvas, settings);
  input.mode = "touch";
  hud.attachInput(input);
  hud.setInputMode("touch");
  hud.setHudVisible(true);
  const auto t = [&settings](const std::string& key) { return tr(key, settings.lang); };

  const dom::El belt = item(root, t("tbBelt")), starter = item(root, t("tbStarter")), engineOff = item(root, t("tbEngineOff")), ignition = item(root, t("tbIgnition"));
  const dom::El lights = item(root, t("tbLights")), highBeam = item(root, t("tbHighBeam")), flasher = item(root, t("beam.flasher")), hazard = item(root, t("tbHazard"));
  const dom::El reset = item(root, t("tbReset")), turn = item(root, t("turnAround"));
  const dom::El horn = item(root, t("tbHorn")), wipers = item(root, t("tbWipers")), camera = item(root, t("tbCamera")), map = item(root, t("mapTitle"));
  const dom::El tramDoors = item(root, t("tbTramDoors")), tramDoorsL = item(root, t("tbTramDoorsL")), tramDoorsR = item(root, t("tbTramDoorsR"));
  const dom::El tramRev = item(root, t("tbTramReverse")), tramPanto = item(root, t("tbTramPanto"));
  const dom::El gearUp = root.querySelector(".touch .gear-up"), gearDn = root.querySelector(".touch .gear-dn"), handbrake = root.querySelector(".touch .hb");
  const dom::El clutch = root.querySelector(".touch .clutch"), gas = root.querySelector(".touch .gas");
  const dom::El gearText = root.querySelector(".dash .g"), rpm = root.querySelector(".dash .rpm");
  const std::vector<dom::El> lamps = root.querySelectorAll(".dash .lamp");
  assert(gearUp && gearDn && handbrake && clutch && gas && gearText && rpm && lamps.size() == 2);
  const dom::El lampBrake = lamps[0], lampBelt = lamps[1];

  // ---- a car: its belt lamp, engine speed, gears, clutch and buttons
  hud.update(carState(), 1.0);
  assert(!lampBelt.hidden() && lampBelt.hasClass("on") && !rpm.hidden() && gearText.textContent() == "P");
  assert(!belt.hidden() && !starter.hidden() && engineOff.hidden() && !ignition.hidden() && !lights.hidden() && !highBeam.hidden() && !flasher.hidden() && !hazard.hidden());
  assert(!reset.hidden() && !turn.hidden() && !turn.disabled());
  assert(tramDoors.hidden() && tramDoorsL.hidden() && tramDoorsR.hidden() && tramRev.hidden() && tramPanto.hidden());
  const dom::El tramRevTouch = root.querySelector(".touch .tram-rev");
  const dom::El tramDoorsTouch = root.querySelector(".touch .tram-doors");
  assert(tramRevTouch && tramDoorsTouch && tramRevTouch.hidden() && tramDoorsTouch.hidden());
  assert(!gearUp.hidden() && !gearDn.hidden() && !clutch.hidden() && !handbrake.hidden());
  auto cs = shownControls(1280, 720);
  for (const char* cls : {"steer", "gas", "brk", "ind-l", "ind-r", "gear-up", "gear-dn", "hb", "more-btn"}) assert(hasControl(cs, cls));
  assert(!hasControl(cs, "tram-rev") && !hasControl(cs, "tram-doors"));
  const pageview::Picture carPic = pageview::paint(1280, 720, 1);
  assert(carPic.rgba);
  const uint64_t carVersion = carPic.version;

  // ---- the tram (items 2, 7, 8): the controller's notch where the gear was; no belt lamp, engine speed, gears, clutch …
  hud.update(tramState(), 1.2);
  assert(gearText.textContent() == "+50");
  assert(lampBelt.hidden() && rpm.hidden() && !lampBrake.hidden());
  assert(belt.hidden() && starter.hidden() && engineOff.hidden() && ignition.hidden() && lights.hidden() && highBeam.hidden() && flasher.hidden() && hazard.hidden() && reset.hidden());
  assert(gearUp.hidden() && gearDn.hidden() && clutch.hidden());
  // … what a tram has stays: its controller on the pedals, the emergency brake, the bell, the wipers, the views, the map, and rail controls
  assert(!gas.hidden() && !handbrake.hidden() && !horn.hidden() && !wipers.hidden() && !camera.hidden() && !map.hidden());
  assert(!tramDoors.hidden() && !tramDoorsL.hidden() && !tramDoorsR.hidden() && !tramRev.hidden() && !tramPanto.hidden());
  // 3.1.6: Smartphone tram reverse (R) & doors buttons are immediately visible on the main touch screen (not buried in ⋯)
  assert(!tramRevTouch.hidden() && !tramDoorsTouch.hidden());
  assert(!tramRevTouch.hasClass("on") && tramRevTouch.textContent() == "R");
  {
    HudState revTram = tramState();
    revTram.gear = "R+25";
    revTram.tramReverse = true;
    revTram.tramDoorsOpen = true;
    hud.update(revTram, 1.32);
    assert(tramRevTouch.hasClass("on") && tramRevTouch.textContent() == "R ◀");
    assert(tramDoorsTouch.hasClass("on"));
    assert(gearText.hasClass("rev") && gearText.hasClass("rail-rev-tap"));
    // Tapping the dashboard gear badge while driving a tram also fires the "reverse" action (KeyR)!
    bool revFired = false;
    input.onAction([&](const Action& a) {
      if (a == "reverse") revFired = true;
    });
    gearText.click();
    assert(revFired);
    hud.update(tramState(), 1.45);
    assert(!tramRevTouch.hasClass("on") && tramRevTouch.textContent() == "R");
    assert(!tramDoorsTouch.hasClass("on"));
  }
  // "Turn around": greyed out while the tram moves (2.1.2: standing, it changes ends – game_map.cpp canTurnAround)
  assert(!turn.hidden() && turn.disabled());
  {
    HudState standing = tramState();
    standing.speedKmh = 0;
    standing.gear = "0";
    standing.turnable = true;
    hud.update(standing, 1.6);
    assert(!turn.hidden() && !turn.disabled());
    hud.update(tramState(), 1.75);
    assert(turn.disabled());
  }
  // (the engine "running" in the tram does not bring the starter or its switch back)
  HudState running = tramState();
  running.engineOn = true;
  hud.update(running, 1.9);
  assert(starter.hidden() && engineOff.hidden());
  // the controls as laid out: no steering bar, gears or clutch – the pedals, the indicators and P stay
  hud.gearbox(Transmission("manual"));   // (even with a manual gearbox named: no clutch in the tram)
  assert(clutch.hidden());
  // (the game marks the page while a tram is driven – game_frame.cpp: #ui.rail – and the sheet takes the steering bar away)
  root.toggleClass("rail", true);
  cs = shownControls(1280, 720);
  hud.gearbox(std::nullopt);
  for (const char* cls : {"steer", "clutch", "gear-up", "gear-dn"}) assert(!hasControl(cs, cls));
  for (const char* cls : {"gas", "brk", "ind-l", "ind-r", "hb", "tram-rev", "tram-doors"}) assert(hasControl(cs, cls));
  assert(pageview::paint(1280, 720, 1).version != carVersion);
  // (2.1.2: nothing in the middle of the screen – a tablet and a phone held sideways)
  for (const auto& [W, H] : std::vector<std::pair<double, double>>{{1280, 800}, {900, 420}}) {
    for (const auto& [cls, r] : shownControls(W, H)) {
      std::fprintf(stderr, "  %gx%g %s: %.0f %.0f %.0f×%.0f\n", W, H, cls.c_str(), r.left, r.top, r.width, r.height);
      assert(r.right() < W * 0.3 || r.left > W * 0.7 || r.top < H * 0.12);
      assert(r.left >= 0 && r.right() <= W && r.bottom() <= H);
      // (tap targets: 44 px at least where a finger goes)
      assert(r.width >= 40 && r.height >= 40);
    }
  }
  plat::native::setViewport(1280, 720, 1);
  root.toggleClass("rail", false);

  // ---- out of the tram into a car again: everything back (the starter by the engine)
  hud.update(carState(), 2.05);
  assert(!lampBelt.hidden() && !rpm.hidden() && !belt.hidden() && !starter.hidden() && engineOff.hidden() && !ignition.hidden() && !hazard.hidden() && !reset.hidden());
  assert(!gearUp.hidden() && !gearDn.hidden() && !clutch.hidden() && !turn.disabled());
  // (an automatic: still no clutch)
  hud.gearbox(Transmission("automatic"));
  assert(clutch.hidden());
  hud.gearbox(std::nullopt);
  assert(!clutch.hidden());
  // a lesson: "Turn around" greyed out too
  HudState lesson = carState();
  lesson.turnable = false;
  hud.update(lesson, 2.2);
  assert(turn.disabled() && !turn.hidden());

  // ---- "Change vehicle" in the pause menu (2.1.2): also where the teleport is not offered – the tram, the crane, the
  //      forklift, a lesson (1.7.7 shows it only beside the teleport)
  for (const bool teleport : {true, false}) {
    hud.canTeleport = teleport;
    hud.showPause();
    int found = 0;
    for (const dom::El& b : root.querySelectorAll(".pause-tile"))
      if (dom::native::text(b).find(t("changeVehicle")) != std::string::npos) found++;
    assert(found == 1);
  }

  // ---- the desk in the tram's cab (item 9): the controller and the speed – no rev counter, fuel, mileage or 'P'
  {
    TramDesk desk;
    assert(desk.canvas.width() == 768 && desk.canvas.height() == 256 && desk.texture->canvas == desk.canvas);
    const std::vector<std::string> face = canvasNative::texts(desk.face.getContext2D());
    assert(has(face, "km/h") && has(face, "80") && has(face, "%") && has(face, "+100") && has(face, "−100") && has(face, "0"));
    assert(!has(face, "×1000/min") && !has(face, "240"));
    const Ctx2D g = desk.canvas.getContext2D();
    TramDeskState s;
    s.speedKmh = 32.4;
    s.lever = 0.5;
    canvasNative::forget(g);
    desk.update(s, 1);
    std::vector<std::string> texts = canvasNative::texts(g);
    assert(has(texts, "32") && has(texts, "km/h") && has(texts, "+50"));
    for (const std::string& x : texts) assert(x != "P" && x != "N" && x.find(" km") == std::string::npos);
    canvasNative::forget(g);
    s.lever = -0.3;
    desk.update(s, 2);
    texts = canvasNative::texts(g);
    assert(has(texts, "−30"));
    canvasNative::forget(g);
    s.emergency = true;
    desk.update(s, 3);
    assert(has(canvasNative::texts(g), "!"));
    canvasNative::forget(g);
    s = TramDeskState{};
    desk.update(s, 4);
    assert(has(canvasNative::texts(g), "0"));
    assert(tramNotch(0.004, false) == "0" && tramNotch(1, false) == "+100" && tramNotch(-1, false) == "−100" && tramNotch(0.5, true) == "!");
    assert(tramNotch(0.0, false, true) == "R" && tramNotch(0.5, false, true) == "R+50" && tramNotch(-0.4, false, true) == "R−40" && tramNotch(0.5, true, true) == "!");
    // 3.1.5: Reverse gear + door side badge + interlock lamp render cleanly on the cab desk.
    canvasNative::forget(g);
    TramDeskState revS;
    revS.speedKmh = 14.0;
    revS.lever = 0.5;
    revS.reverseGear = true;
    revS.doorsOpen = true;
    revS.doorInterlock = true;
    revS.doorSide = -1;
    revS.doorPhase = 2;
    desk.update(revS, 5);
    const std::vector<std::string> revTexts = canvasNative::texts(g);
    assert(has(revTexts, "R+50") && has(revTexts, "L"));
  }
  // ---- 3.1.5: curved articulated tram Section A cab pose helper tracks the curve cleanly
  {
    std::vector<double> arc;
    const double R = 40.0;
    for (int i = 0; i <= 40; i++) {
      const double th = (static_cast<double>(i) / 40.0) * (M_PI * 0.75);
      arc.insert(arc.end(), {R * std::sin(th), 100.0, R * (1.0 - std::cos(th))});
    }
    RailJson r;
    r.k = RAIL_TRAM;
    r.p = std::move(arc);
    RailTraffic rt({r}, [] { return 0.5; });
    RailVehicle* v = rt.spawnAt(0, 60.0, 1, 0.0);
    assert(v);
    double px = 0, py = 0, pz = 0, pyaw = 0, ppitch = 0;
    assert(tramFrontSectionPose(*v, false, px, py, pz, pyaw, ppitch));
    assert(std::hypot(px - v->cars[0].x, pz - v->cars[0].z) < 0.8);
    assert(tramFrontSectionPose(*v, true, px, py, pz, pyaw, ppitch));
    assert(std::hypot(px - v->cars[0].x, pz - v->cars[0].z) < 0.8);
  }
  {
    // the cab draws its desk from what the game set (setDesk), whatever the car's state under it says
    TramCab cab;
    CarVisualState v;
    v.automatic = true;
    v.gear = -2;   // (the car under the tram stands parked: 1.7.7's cluster showed 'P')
    v.ignition = true;
    v.fuel = 0.82;
    v.odometerKm = 12.3;
    v.rpm = 800;
    TramDeskState d;
    d.speedKmh = 18;
    d.lever = 0.25;
    cab.setDesk(d);
    const Ctx2D g = cab.desk().canvas.getContext2D();
    canvasNative::forget(g);
    cab.update(v, 0.016, 5);
    const std::vector<std::string> texts = canvasNative::texts(g);
    assert(has(texts, "18") && has(texts, "+25"));
    assert(!has(texts, "P") && !has(texts, "12.3 km"));
    // (what 1.7.7 drew from that state: the car's cluster with 'P' and the mileage)
    InstrumentPanel old;
    const Ctx2D og = old.canvas.getContext2D();
    old.update(v, 5);
    assert(has(canvasNative::texts(og), "P") && has(canvasNative::texts(og), "12.3 km"));
  }
  std::printf("tramhud_test: ok\n");
  return 0;
}
