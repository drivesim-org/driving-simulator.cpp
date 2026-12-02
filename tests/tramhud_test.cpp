// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The tram's HUD and desk (issue #1 of driving-simulator.cpp, items 2, 7, 8 and 9): driving a tram, the HUD shows
 * what a tram has – its controller's notch in the gear's place, no seat belt lamp, no engine speed, none of the car's
 * gears, ignition, lights, hazard lights or "back to the road" among the touch controls, "Turn around" greyed out –
 * in the page (ui/hud, ui/hud_touch) and in the SDL window (ui/sdlhud); and the desk in the tram's cab shows the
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
#include "render/car.h"
#include "render/fleet.h"
#include "render/instruments.h"
#include "render/tramdesk.h"
#include "ui/hud.h"
#include "ui/sdlhud.h"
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

bool hasControl(const std::vector<SdlHud::Control>& cs, const std::string& code) {
  return std::any_of(cs.begin(), cs.end(), [&code](const SdlHud::Control& c) { return c.code == code; });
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
  dom::body().append(root);
  Hud hud(root, settings, world);
  const dom::El canvas = dom::el("canvas");
  root.append(canvas);
  Input input(canvas, settings);
  input.mode = "touch";
  hud.attachInput(input);
  hud.setInputMode("touch");
  hud.setHudVisible(true);
  SdlHud sdl(hud);
  const auto t = [&settings](const std::string& key) { return tr(key, settings.lang); };

  const dom::El belt = item(root, t("tbBelt")), starter = item(root, t("tbStarter")), engineOff = item(root, t("tbEngineOff")), ignition = item(root, t("tbIgnition"));
  const dom::El lights = item(root, t("tbLights")), highBeam = item(root, t("tbHighBeam")), flasher = item(root, t("beam.flasher")), hazard = item(root, t("tbHazard"));
  const dom::El reset = item(root, t("tbReset")), turn = item(root, t("turnAround"));
  const dom::El horn = item(root, t("tbHorn")), wipers = item(root, t("tbWipers")), camera = item(root, t("tbCamera")), map = item(root, t("mapTitle"));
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
  assert(!gearUp.hidden() && !gearDn.hidden() && !clutch.hidden() && !handbrake.hidden());
  std::vector<SdlHud::Control> cs = sdl.controls(1280, 720);
  for (const char* code : {"steer", "gas", "brk", "KeyZ", "KeyC", "Enter", "KeyE", "KeyQ", "Space", "Digit1", "KeyR", "KeyV"}) assert(hasControl(cs, code));
  const SdlHud::Picture carPic = sdl.paint(1280, 720);
  assert(carPic.rgba);
  const uint64_t carVersion = carPic.version;

  // ---- the tram (items 2, 7, 8): the controller's notch where the gear was; no belt lamp, engine speed, gears, clutch …
  hud.update(tramState(), 1.2);
  assert(gearText.textContent() == "+50");
  assert(lampBelt.hidden() && rpm.hidden() && !lampBrake.hidden());
  assert(belt.hidden() && starter.hidden() && engineOff.hidden() && ignition.hidden() && lights.hidden() && highBeam.hidden() && flasher.hidden() && hazard.hidden() && reset.hidden());
  assert(gearUp.hidden() && gearDn.hidden() && clutch.hidden());
  // … what a tram has stays: its controller on the pedals, the emergency brake, the bell, the wipers, the views, the map
  assert(!gas.hidden() && !handbrake.hidden() && !horn.hidden() && !wipers.hidden() && !camera.hidden() && !map.hidden());
  // "Turn around": greyed out while the tram moves (2.1.2: standing, it changes ends – game_map.cpp canTurnAround)
  assert(!turn.hidden() && turn.disabled());
  {
    HudState standing = tramState();
    standing.speedKmh = 0;
    standing.gear = "0";
    standing.turnable = true;
    hud.update(standing, 1.3);
    assert(!turn.hidden() && !turn.disabled());
    hud.update(tramState(), 1.35);
    assert(turn.disabled());
  }
  // (the engine "running" in the tram does not bring the starter or its switch back)
  HudState running = tramState();
  running.engineOn = true;
  hud.update(running, 1.4);
  assert(starter.hidden() && engineOff.hidden());
  // the SDL window's controls: no steering bar, gears, D/R, starter or clutch – the pedals, indicators, P and the camera stay
  hud.gearbox(Transmission("manual"));   // (even with a manual gearbox named: no clutch in the tram)
  assert(clutch.hidden());
  cs = sdl.controls(1280, 720);
  hud.gearbox(std::nullopt);
  for (const char* code : {"steer", "clutch", "Enter", "KeyE", "KeyQ", "Digit1", "KeyR"}) assert(!hasControl(cs, code));
  for (const char* code : {"gas", "brk", "KeyZ", "KeyC", "Space", "KeyV"}) assert(hasControl(cs, code));
  assert(sdl.paint(1280, 720).version != carVersion);
  // (2.1.2: without the steering bar and the gears the arrows go down into the bottom-left corner, P (the emergency
  //  brake) and the camera right above the gas pedal – nothing in the middle of the screen; a tablet and a phone)
  for (const auto& [W, H] : std::vector<std::pair<double, double>>{{1280, 800}, {900, 420}}) {
    const std::vector<SdlHud::Control> c = sdl.controls(W, H);
    const auto find = [&c](const std::string& code) {
      const auto it = std::find_if(c.begin(), c.end(), [&code](const SdlHud::Control& x) { return x.code == code; });
      assert(it != c.end());
      return *it;
    };
    const SdlHud::Control l = find("KeyZ"), r = find("KeyC"), p = find("Space"), cam = find("KeyV"), gas = find("gas");
    assert(std::abs(l.y + l.h - H * 0.95) < 1 && std::abs(r.y - l.y) < 0.01 && l.x < W * 0.05 && r.x > l.x + l.w);
    assert(std::abs((p.x + p.w / 2) - (gas.x + gas.w / 2)) < 0.5 && p.y + p.h < gas.y && gas.y - (p.y + p.h) <= 12);
    assert(std::abs(cam.x - p.x) < 0.01 && cam.y + cam.h < p.y);
    for (const SdlHud::Control& x : c) assert(x.x + x.w < W * 0.3 || x.x > W * 0.7);
  }

  // ---- out of the tram into a car again: everything back (the starter by the engine)
  hud.update(carState(), 1.6);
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
  hud.update(lesson, 1.8);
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
