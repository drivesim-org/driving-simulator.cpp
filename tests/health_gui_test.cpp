// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0: Verification & visual preview generator for the Vehicle Wear & Diagnostics GUI:
 *  - Per-subsystem workshop repairs (`repairTyres`, `repairBrakes`, `repairClutch`,
 *    `repairCoolingAndOil`, `repairBodyAndSuspension`, `repairAll`);
 *  - Every warning-lamp threshold (`evaluateHealthLamps`: coolant, oil, brake, engine MIL,
 *    tyre/TPMS, SRS airbag);
 *  - Live top-down SVG blueprint output (`HealthPanel::buildDiagramSvg`);
 *  - HUD warning lamps (`.dash .hlamp`) clicking -> `onHealth`, while preserving
 *    `.dash .lamp` count == 2 for `tramhud_test` compatibility;
 *  - Pause/main menu "Vehicle Health & Diagnostics" tile, panel toggle, Mini-HUD toggle
 *    (OFF by default), and interactive workshop button clicks;
 *  - Optional native `pageview` PNG visual renders (`--shots <dir>` or `HEALTH_GUI_SHOTS_DIR`).
 */
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "i18n/index.h"
#include "platform/canvas.h"
#include "platform/dom.h"
#include "platform/native/canvas_native.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/native/pageview.h"
#include "platform/plat.h"
#include "physics/vehicle/health.h"
#include "ui/healthpanel.h"
#include "ui/hud.h"
#include "world/world.h"

using namespace fs;

namespace {

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

VehicleHealth makeSeverelyWornCrashedPassat() {
  VehicleHealth h;
  // Tyres: FL blown + hot, FR worn 82%, RL worn 45%, RR wheel detached
  h.tyreWear = {0.98, 0.82, 0.45, 0.90};
  h.tyreTemp = {124.0, 96.0, 68.0, 52.0};
  h.tyreBlown = {true, false, false, true};
  h.wheelDetached = {false, false, false, true};

  // Brakes: FL/FR faded & red-hot (>380 C) with thin pads
  h.brakePad = {0.16, 0.21, 0.64, 0.58};
  h.brakeTemp = {428.0, 396.0, 175.0, 162.0};
  h.brakeFadeWarn = true;

  // Cooling & engine: damaged fan & radiator, leaking coolant, 119 C limp mode
  h.radiatorHealth = 0.34;
  h.fanHealth = 0.22;
  h.coolantLevel = 0.28;
  h.coolantTemp = 119.0;
  h.fluidLeakCoolant = true;
  h.engineHealth = 0.52;
  h.engineOverheatWarn = true;

  // Oil: ruptured oil pan, low level, hot oil
  h.oilPanHealth = 0.38;
  h.oilLevel = 0.18;
  h.oilHealth = 0.44;
  h.oilTemp = 132.0;
  h.fluidLeakOil = true;
  h.oilWarn = true;

  // Clutch: heavy wear + thermal fade (>240 C)
  h.clutchWear = 0.68;
  h.clutchTemp = 268.0;

  // Structural body crush, suspension bend, windscreen crack, lamps, airbag
  h.zoneCrush = {0.82, 0.68, 0.36, 0.48, 0.12, 0.08, 0.04, 0.54, 0.18};
  h.suspBend = {0.64, 0.22, 0.10, 0.85};
  h.wheelDamage = {0.58, 0.18, 0.08, 0.92};
  h.wheelCamberRad = {-0.11, 0.04, 0.0, 0.14};
  h.wheelToeRad = {0.15, -0.04, 0.0, -0.18};
  h.lampKilled = {true, true, false, true};
  h.windscreenCrack = 0.78;
  h.airbagDeployed = true;
  h.peakG = 28.4;
  h.lastImpactKmh = 64.0;
  h.recomputeSummary();
  return h;
}

void savePageviewShot(const std::string& path, int W, int H) {
  plat::native::setViewport(W, H, 1);
  pageview::layoutNow(W, H);
  const pageview::Picture pic = pageview::paint(W, H, 1);
  assert(pic.rgba && pic.width == W && pic.height == H);
  Canvas c(W, H);
  ImageData img;
  img.width = W;
  img.height = H;
  img.data.resize(static_cast<size_t>(W) * static_cast<size_t>(H) * 4);
  for (int y = 0; y < H; y++) {
    // Subtle dark automotive road-sky gradient backdrop behind translucent UI
    const double t = static_cast<double>(y) / std::max(1, H - 1);
    const double bgR = 16.0 + 10.0 * (1.0 - t);
    const double bgG = 24.0 + 16.0 * (1.0 - t);
    const double bgB = 34.0 + 22.0 * (1.0 - t);
    for (int x = 0; x < W; x++) {
      const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(W) + static_cast<size_t>(x)) * 4;
      const double sr = pic.rgba[idx + 0];
      const double sg = pic.rgba[idx + 1];
      const double sb = pic.rgba[idx + 2];
      const double sa = pic.rgba[idx + 3] / 255.0;
      // Premultiplied src over opaque bg
      img.data[idx + 0] = static_cast<uint8_t>(std::clamp(std::lround(sr + bgR * (1.0 - sa)), 0L, 255L));
      img.data[idx + 1] = static_cast<uint8_t>(std::clamp(std::lround(sg + bgG * (1.0 - sa)), 0L, 255L));
      img.data[idx + 2] = static_cast<uint8_t>(std::clamp(std::lround(sb + bgB * (1.0 - sa)), 0L, 255L));
      img.data[idx + 3] = 255;
    }
  }
  c.getContext2D().putImageData(img, 0, 0);
  const bool ok = canvasNative::savePng(c, path);
  assert(ok);
}

void testSubsystemRepairs() {
  VehicleHealth h = makeSeverelyWornCrashedPassat();
  assert(h.totalDamage > 0.35);

  // 1. Repair Tyres: only tyres & detached wheels restored
  h.repairTyres();
  for (int i = 0; i < 4; i++) {
    assert(h.tyreWear[i] == 0.0 && !h.tyreBlown[i] && !h.wheelDetached[i]);
  }
  assert(h.brakePad[0] < 0.25 && h.brakeFadeWarn);
  assert(h.clutchWear > 0.5 && h.coolantTemp > 110.0 && h.zoneCrush[0] > 0.5);

  // 2. Repair Brakes: only brake pads, temps & fade warning restored
  h.repairBrakes();
  for (int i = 0; i < 4; i++) {
    assert(h.brakePad[i] == 1.0 && h.brakeTemp[i] < 45.0);
  }
  assert(!h.brakeFadeWarn);
  assert(h.clutchWear > 0.5 && h.fluidLeakCoolant && h.airbagDeployed);

  // 3. Repair Clutch: only clutch wear & temp restored
  h.repairClutch();
  assert(h.clutchWear == 0.0 && h.clutchTemp < 50.0);
  assert(h.oilLevel < 0.3 && h.radiatorHealth < 0.5 && h.zoneCrush[0] > 0.5);

  // 4. Repair Cooling & Oil: restores coolant/radiator/fan/oil/oilPan/engineHealth/leaks
  h.repairCoolingAndOil();
  assert(h.radiatorHealth == 1.0 && h.fanHealth == 1.0 && h.coolantLevel == 1.0 && h.coolantTemp < 92.0);
  assert(h.oilLevel == 1.0 && h.oilHealth == 1.0 && h.oilPanHealth == 1.0 && h.oilTemp < 90.0);
  assert(h.engineHealth == 1.0 && !h.fluidLeakCoolant && !h.fluidLeakOil && !h.engineOverheatWarn && !h.oilWarn);
  assert(h.zoneCrush[0] > 0.5 && h.airbagDeployed && h.windscreenCrack > 0.5);

  // 5. Repair Body & Suspension: restores crush zones, suspension, lamps, glass, airbag
  h.repairBodyAndSuspension();
  for (double z : h.zoneCrush) assert(z == 0.0);
  for (int i = 0; i < 4; i++) {
    assert(h.suspBend[i] == 0.0 && h.wheelDamage[i] == 0.0 && h.wheelCamberRad[i] == 0.0 && h.wheelToeRad[i] == 0.0 && !h.lampKilled[i]);
  }
  assert(h.windscreenCrack == 0.0 && !h.airbagDeployed && h.totalDamage == 0.0 && h.maxCrushCm == 0.0);

  // 6. Full Repair All
  VehicleHealth h2 = makeSeverelyWornCrashedPassat();
  h2.repairAll();
  assert(h2.totalDamage == 0.0 && !evaluateHealthLamps(h2).anyWarning());
}

void testWarningLampThresholds() {
  // Factory new -> all off
  {
    VehicleHealth h;
    const HealthLampStates st = evaluateHealthLamps(h);
    assert(!st.anyWarning() && st.activeCount() == 0);
  }
  // Coolant lamp: temp > 105 C (Red), temp > 115 C (Critical), rad < 0.55 (Amber), fan < 0.45 (Amber)
  {
    VehicleHealth h;
    h.coolantTemp = 104.0;
    assert(evaluateHealthLamps(h).coolant == LampLevel::Off);
    h.coolantTemp = 106.0;
    assert(evaluateHealthLamps(h).coolant == LampLevel::Red);
    h.coolantTemp = 117.0;
    assert(evaluateHealthLamps(h).coolant == LampLevel::Critical);
    assert(evaluateHealthLamps(h).engine == LampLevel::Amber);  // limp mode triggers MIL
    h.repairAll();
    h.radiatorHealth = 0.50;
    assert(evaluateHealthLamps(h).coolant == LampLevel::Amber);
    h.repairAll();
    h.fanHealth = 0.40;
    assert(evaluateHealthLamps(h).coolant == LampLevel::Amber);
  }
  // Oil lamp: oilWarn or oilLevel < 0.35
  {
    VehicleHealth h;
    h.oilLevel = 0.34;
    assert(evaluateHealthLamps(h).oil == LampLevel::Red);
    h.oilLevel = 0.15;
    assert(evaluateHealthLamps(h).oil == LampLevel::Critical);
    h.repairAll();
    h.oilWarn = true;
    assert(evaluateHealthLamps(h).oil == LampLevel::Red);
  }
  // Brake lamp: brakeFadeWarn or any brakePad < 0.25
  {
    VehicleHealth h;
    h.brakePad[2] = 0.22;
    assert(evaluateHealthLamps(h).brake == LampLevel::Amber);
    h.brakePad[2] = 0.08;
    assert(evaluateHealthLamps(h).brake == LampLevel::Critical);
    h.repairAll();
    h.brakeFadeWarn = true;
    assert(evaluateHealthLamps(h).brake == LampLevel::Critical);
    h.repairAll();
    h.brakeTemp[0] = 390.0;
    assert(evaluateHealthLamps(h).brake == LampLevel::Critical);
  }
  // Engine MIL lamp: engineHealth < 0.70 or coolantTemp > 115 C
  {
    VehicleHealth h;
    h.engineHealth = 0.65;
    assert(evaluateHealthLamps(h).engine == LampLevel::Amber);
    h.engineHealth = 0.20;
    assert(evaluateHealthLamps(h).engine == LampLevel::Critical);
  }
  // Tyre / TPMS lamp: any tyreBlown or tyreWear > 0.75 or wheelDetached
  {
    VehicleHealth h;
    h.tyreWear[1] = 0.78;
    assert(evaluateHealthLamps(h).tyre == LampLevel::Amber);
    h.repairAll();
    h.tyreBlown[0] = true;
    assert(evaluateHealthLamps(h).tyre == LampLevel::Critical);
    h.repairAll();
    h.wheelDetached[3] = true;
    assert(evaluateHealthLamps(h).tyre == LampLevel::Critical);
  }
  // SRS Airbag lamp
  {
    VehicleHealth h;
    h.airbagDeployed = true;
    assert(evaluateHealthLamps(h).airbag == LampLevel::Red);
  }
  // All 6 active simultaneously on severely crashed Passat
  {
    const VehicleHealth h = makeSeverelyWornCrashedPassat();
    const HealthLampStates st = evaluateHealthLamps(h);
    assert(st.activeCount() == 6);
    assert(st.coolant == LampLevel::Critical && st.oil == LampLevel::Critical && st.brake == LampLevel::Critical);
    assert(st.engine == LampLevel::Amber && st.tyre == LampLevel::Critical && st.airbag == LampLevel::Red);
  }
}

void testSvgBlueprintTelemetry() {
  HealthDiagramLabels lbl;
  VehicleHealth fresh;
  const std::string svgFresh = HealthPanel::buildDiagramSvg(fresh, lbl);
  assert(has(svgFresh, "<svg ") && has(svgFresh, "FRONT") && has(svgFresh, "REAR"));
  assert(has(svgFresh, "100%") && has(svgFresh, "OK"));
  assert(!has(svgFresh, "BLOWN") && !has(svgFresh, "DETACHED") && !has(svgFresh, ">SRS<"));
  assert(!has(svgFresh, "Steer pull"));

  VehicleHealth bad = makeSeverelyWornCrashedPassat();
  const std::string svgBad = HealthPanel::buildDiagramSvg(bad, lbl);
  assert(has(svgBad, "BLOWN") && has(svgBad, "DETACHED") && has(svgBad, "FADE"));
  assert(has(svgBad, ">SRS<") && has(svgBad, "428") && has(svgBad, "124"));
  assert(has(svgBad, "82%") && has(svgBad, "Steer pull"));
}

void testDamageModePolicies() {
  Settings s;
  assert(s.damageMode == "wear");
  assert(sanitizeDamageMode("off") == "off");
  assert(sanitizeDamageMode("wear") == "wear");
  assert(sanitizeDamageMode("realistic") == "realistic");
  assert(sanitizeDamageMode("unknown") == "wear");

  s.damageMode = "off";
  assert(effectiveDamageMode(s, false) == "off");
  assert(effectiveDamageMode(s, true) == "realistic");  // Crash-Test always uses realistic JBeam

  s.damageMode = "wear";
  assert(effectiveDamageMode(s, false) == "wear");
  assert(effectiveDamageMode(s, true) == "realistic");

  s.damageMode = "realistic";
  assert(effectiveDamageMode(s, false) == "realistic");
  assert(effectiveDamageMode(s, true) == "realistic");

  // VehicleHealth::reset() restores full factory-new health cleanly
  VehicleHealth h = makeSeverelyWornCrashedPassat();
  assert(h.totalDamage > 0.35);
  h.reset();
  assert(h.totalDamage == 0.0 && !evaluateHealthLamps(h).anyWarning());
}

}  // namespace

int main(int argc, char** argv) {
  std::string shotsDir;
  if (const char* env = std::getenv("HEALTH_GUI_SHOTS_DIR"); env && env[0]) shotsDir = env;
  for (int i = 1; i + 1 < argc; i++) {
    if (std::string(argv[i]) == "--shots") shotsDir = argv[i + 1];
  }

  testSubsystemRepairs();
  testWarningLampThresholds();
  testSvgBlueprintTelemetry();
  testDamageModePolicies();

  // ---- Full HUD + HealthPanel DOM & native pageview integration test ----
  plat::native::manualClock(true);
  WorldJson json;
  json.version = 1;
  json.meta.name = "Baunatal";
  json.meta.minX = -500;
  json.meta.minZ = -500;
  json.meta.maxX = 500;
  json.meta.maxZ = 500;
  json.meta.tileSize = 500;
  SpawnJson sp;
  sp.name = "Baunatal";
  sp.kind = "street";
  json.spawns.push_back(sp);
  World world(std::move(json));

  Settings settings;
  settings.lang = "en";
  settings.menuStyle = "classic";
  settings.transmission = "manual";
  settings.hudRules = true;

  const dom::El root = dom::el("div");
  root.id("ui");
  dom::body().append(root);
  plat::native::mount(plat::locationBase(), "web");
  const dom::El viewCanvas = dom::el("canvas");
  pageview::install(viewCanvas, plat::locationBase());

  Hud hud(root, settings, world);
  hud.setHudVisible(true);

  HealthPanel panel(root, hud.hudRoot(), [&settings] { return settings.lang; });
  assert(!panel.isOpen());
  assert(!panel.miniHudEnabled());  // Mini-HUD MUST be OFF by default
  assert(panel.miniEl().hidden());

  VehicleHealth vh;
  double dirt = 0.06;
  std::string activeDamageMode = "wear";
  auto makeTel = [&]() {
    HealthTelemetry t;
    t.health = vh;
    t.dirt = dirt;
    t.manualTransmission = true;
    t.vehicleName = "VW Passat B5 1.9 TDI (Manual)";
    t.drivingVehicle = true;
    t.damageMode = activeDamageMode;
    return t;
  };

  int openedFromHud = 0;
  hud.onHealth = [&]() {
    openedFromHud++;
    panel.forceRefresh(makeTel());
    panel.setOpen(true);
  };

  int repairedTyres = 0, repairedBrakes = 0, repairedClutch = 0, repairedCoolOil = 0, repairedBody = 0, repairedAll = 0;
  panel.actions.repairTyres = [&]() { repairedTyres++; vh.repairTyres(); panel.forceRefresh(makeTel()); };
  panel.actions.repairBrakes = [&]() { repairedBrakes++; vh.repairBrakes(); panel.forceRefresh(makeTel()); };
  panel.actions.repairClutch = [&]() { repairedClutch++; vh.repairClutch(); panel.forceRefresh(makeTel()); };
  panel.actions.repairCoolingAndOil = [&]() { repairedCoolOil++; vh.repairCoolingAndOil(); panel.forceRefresh(makeTel()); };
  panel.actions.repairBodyAndSuspension = [&]() { repairedBody++; vh.repairBodyAndSuspension(); panel.forceRefresh(makeTel()); };
  panel.actions.repairAll = [&]() { repairedAll++; vh.repairAll(); panel.forceRefresh(makeTel()); };

  // Verify backwards compatibility: .dash .lamp stays strictly 2, while .dash .hlamp has 6 new warning lamps
  assert(root.querySelectorAll(".dash .lamp").size() == 2);
  const auto hlamps = root.querySelectorAll(".dash .hlamp");
  assert(hlamps.size() == 6);

  // Feed undamaged state into HUD
  HudState hs;
  hs.speedKmh = 62;
  hs.rpm = 2150;
  hs.rpmMax = 5400;
  hs.gear = "4";
  hs.limit = 70;
  hs.navText = "Altenritter Strasse";
  hs.showDash = true;
  hs.seatbelt = true;
  hs.engineOn = true;
  hs.fuel = 0.76;
  hs.fuelSim = true;
  hs.health = &vh;
  hud.update(hs, 1.0);
  for (const dom::El& l : hlamps) {
    assert(!l.hasClass("amber") && !l.hasClass("red"));
  }

  // Click a warning lamp -> opens HealthPanel!
  hlamps[0].click();
  assert(openedFromHud == 1 && panel.isOpen());

  // Render Shot 1: Undamaged VW Passat B5 HealthPanel
  if (!shotsDir.empty()) {
    std::filesystem::create_directories(shotsDir);
    savePageviewShot(shotsDir + "/01_passat_undamaged_panel.png", 1280, 800);
  }

  // Switch to severely worn, overheated, crashed Passat state (Realistic JBeam mode)
  vh = makeSeverelyWornCrashedPassat();
  dirt = 0.64;
  activeDamageMode = "realistic";
  hud.update(hs, 1.5);
  panel.forceRefresh(makeTel());
  assert(panel.backdropEl().querySelector(".hp-pill.mode-realistic"));

  // Also verify mode badge updates cleanly for 'off' and 'wear' modes
  activeDamageMode = "off";
  panel.forceRefresh(makeTel());
  assert(panel.backdropEl().querySelector(".hp-pill.mode-off"));
  activeDamageMode = "realistic";
  panel.forceRefresh(makeTel());
  assert(panel.backdropEl().querySelector(".hp-pill.mode-realistic"));

  // All 6 HUD warning lamps must now be lit!
  assert(hlamps[0].hasClass("red") && hlamps[0].hasClass("urgent"));  // coolant
  assert(hlamps[1].hasClass("red") && hlamps[1].hasClass("urgent"));  // oil
  assert(hlamps[2].hasClass("red") && hlamps[2].hasClass("urgent"));  // brake
  assert(hlamps[3].hasClass("amber"));                                 // engine MIL
  assert(hlamps[4].hasClass("red") && hlamps[4].hasClass("urgent"));  // tyre
  assert(hlamps[5].hasClass("red"));                                   // SRS airbag

  // Render Shot 2: Heavily worn/overheated/crashed VW Passat B5 HealthPanel
  if (!shotsDir.empty()) {
    savePageviewShot(shotsDir + "/02_passat_worn_crashed_panel.png", 1280, 800);
  }

  // Toggle Mini-HUD ON and close full panel -> verify Mini-HUD visible + HUD lamps visible!
  const dom::El miniBtn = panel.backdropEl().querySelector(".hp-mini-btn");
  assert(miniBtn);
  miniBtn.click();
  assert(panel.miniHudEnabled() && !panel.miniEl().hidden());
  panel.setOpen(false);
  assert(!panel.isOpen());
  panel.forceRefresh(makeTel());

  // Render Shot 3: Driving HUD with 6 glowing warning lamps + Mini-HUD telemetry widget ON
  if (!shotsDir.empty()) {
    savePageviewShot(shotsDir + "/03_hud_lamps_and_minihud.png", 1280, 800);
  }

  // Clicking Mini-HUD opens full HealthPanel again
  panel.miniEl().click();
  assert(panel.isOpen());

  // Click each workshop repair button and verify immediate state repair
  const auto wbtns = panel.backdropEl().querySelectorAll(".hp-workshop-btns button");
  assert(wbtns.size() == 6);
  wbtns[0].click();
  assert(repairedTyres == 1 && !vh.tyreBlown[0] && !vh.wheelDetached[3]);
  wbtns[1].click();
  assert(repairedBrakes == 1 && !vh.brakeFadeWarn && vh.brakePad[0] == 1.0);
  wbtns[2].click();
  assert(repairedClutch == 1 && vh.clutchWear == 0.0);
  wbtns[3].click();
  assert(repairedCoolOil == 1 && vh.coolantTemp < 92.0 && vh.oilLevel == 1.0 && vh.engineHealth == 1.0);
  wbtns[4].click();
  assert(repairedBody == 1 && vh.totalDamage == 0.0 && !vh.airbagDeployed);

  // Re-damage and click "Repair All (T)"
  vh = makeSeverelyWornCrashedPassat();
  panel.forceRefresh(makeTel());
  wbtns[5].click();
  assert(repairedAll == 1 && vh.totalDamage == 0.0 && !evaluateHealthLamps(vh).anyWarning());

  // Verify Pause Menu displays the new "Vehicle Health & Diagnostics" tile and clicking it triggers onHealth
  panel.setOpen(false);
  hud.showPause();
  dom::El healthTile;
  for (const dom::El& tl : root.querySelectorAll(".pause-tile")) {
    if (has(dom::native::text(tl), tr("health.title", "en"))) {
      healthTile = tl;
      break;
    }
  }
  assert(healthTile);
  healthTile.click();
  assert(openedFromHud == 2 && panel.isOpen());
  hud.hideOverlay();

  // Verify Settings -> Driving displays the 3-mode damageMode selector and updates settings.damageMode
  hud.showSettings([] {});
  dom::El dmgSelect;
  for (const dom::El& sel : root.querySelectorAll(".overlay select")) {
    bool hasOff = false, hasWear = false, hasReal = false;
    for (const dom::El& op : sel.querySelectorAll("option")) {
      if (op.value() == "off") hasOff = true;
      if (op.value() == "wear") hasWear = true;
      if (op.value() == "realistic") hasReal = true;
    }
    if (hasOff && hasWear && hasReal) {
      dmgSelect = sel;
      break;
    }
  }
  assert(dmgSelect && dmgSelect.value() == "wear");
  dmgSelect.value("realistic");
  dom::native::dispatch(dmgSelect, "change");
  assert(settings.damageMode == "realistic");
  dmgSelect.value("off");
  dom::native::dispatch(dmgSelect, "change");
  assert(settings.damageMode == "off");
  hud.hideOverlay();

  // Verify toggle works cleanly
  panel.toggle();
  assert(!panel.isOpen());
  panel.toggle();
  assert(panel.isOpen());

  std::printf("health_gui_test: ok\n");
  return 0;
}
