// SPDX-License-Identifier: AGPL-3.0-only
// LINK: sim render engine world game i18n core platform geo
/**
 * Comprehensive verification of multi-country traffic rules, national traffic-light
 * sequences, country-specific road signage, and live border crossings:
 *   - 18-country registry (DE, PL, CZ, SK, AT, CH, FR, NL, BE, DK, LT, LV, EE, BY, UA, RU, GB, US)
 *   - Live RuleMonitor checks: daytime headlights (PL/RU/CZ/CH vs DE), FR rain 110 km/h override,
 *     NL 100 day / 130 night motorway override, CH strict +3 tolerance, RU 60/90/110 + 20 yard +
 *     +20 km/h buffer with +5..+19 informational warning, PL 140 km/h motorway vs DE Autobahn
 *   - Live SignalSystem sequences: RU/BY/UA/AT/LT/LV/EE 3.0 s flashing green (3 blinks) before amber
 *     vs FR/NL/BE/US direct Red -> Green (no Red+Amber) vs DE/PL/CH/GB Red+Amber
 *   - SignArt pixel & text assertions across DE, PL, RU, CH, FR, GB, US + live SignRenderer border switch
 *   - Optional `--export-signs <png>` renders a side-by-side comparison strip of all national sign styles.
 */
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "i18n/index.h"
#include "i18n/violations.h"
#include "platform/canvas.h"
#include "platform/native/canvas_native.h"
#include "render/signart.h"
#include "render/signs.h"
#include "sim/country_rules.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "tests/sim_roads.h"
#include "tests/vehicle_harness.h"

using namespace fs;
using fs::harness::ok;
using fs::harness::test;
using fs::roads::Net;
using fs::roads::Road3;

namespace {

const double EAST = jsAtan2(-1, 0);  // travel +x

struct Rgb {
  int r = 0, g = 0, b = 0, a = 0;
};

[[maybe_unused]] Rgb samplePixel(const Canvas& c, int px, int py) {
  std::vector<uint8_t> rgba;
  int w = 0, h = 0;
  const bool got = canvasNative::pixels(c.el().handle(), rgba, w, h, false, false);
  assert(got && px >= 0 && px < w && py >= 0 && py < h);
  const size_t idx = static_cast<size_t>((py * w + px) * 4);
  return Rgb{rgba[idx], rgba[idx + 1], rgba[idx + 2], rgba[idx + 3]};
}

Rgb sampleBoxAvg(const Canvas& c, int x0, int y0, int x1, int y1) {
  std::vector<uint8_t> rgba;
  int w = 0, h = 0;
  const bool got = canvasNative::pixels(c.el().handle(), rgba, w, h, false, false);
  assert(got);
  long sr = 0, sg = 0, sb = 0, sa = 0, n = 0;
  for (int y = std::max(0, y0); y < std::min(h, y1); y++) {
    for (int x = std::max(0, x0); x < std::min(w, x1); x++) {
      const size_t idx = static_cast<size_t>((y * w + x) * 4);
      sr += rgba[idx];
      sg += rgba[idx + 1];
      sb += rgba[idx + 2];
      sa += rgba[idx + 3];
      n++;
    }
  }
  if (n == 0) return {};
  return Rgb{static_cast<int>(sr / n), static_cast<int>(sg / n), static_cast<int>(sb / n), static_cast<int>(sa / n)};
}

bool hasViolation(const RuleMonitor& rm, const std::string& id, const std::string& sev = "") {
  for (const Violation& v : rm.log) {
    if (v.id == id && (sev.empty() || v.severity == sev)) return true;
  }
  return false;
}

Net buildMultiRoadNet() {
  // Four clean parallel straight roads along +x so we can test motorway, urban, rural, and living street independently:
  //   z =   0: unsigned motorway (max = 0)
  //   z =  40: unsigned urban residential street (EF_URBAN, max = 0)
  //   z =  80: signed 50 km/h urban residential street (EF_URBAN, max = 50)
  //   z = 120: living street / residential yard (cls = LIVING_STREET, zone = 7)
  //   z = 160: signed 130 km/h motorway (for FR rain / NL daytime cap checks)
  return roads::makeNet3(
      {
          {0, 0, 0},     {400, 0, 0},
          {0, 0, 40},    {400, 0, 40},
          {0, 0, 80},    {400, 0, 80},
          {0, 0, 120},   {400, 0, 120},
          {0, 0, 160},   {400, 0, 160},
      },
      {
          Road3{.a = 0, .b = 1, .cls = MOTORWAY, .lf = 2, .lb = 2, .lw = 3.75, .max = 0, .name = "Highway"},
          Road3{.a = 2, .b = 3, .cls = RESIDENTIAL, .lf = 1, .lb = 1, .lw = 3.25, .max = 0, .name = "City Ave", .flags = EF_URBAN},
          Road3{.a = 4, .b = 5, .cls = RESIDENTIAL, .lf = 1, .lb = 1, .lw = 3.25, .max = 50, .name = "Main St", .flags = EF_URBAN},
          Road3{.a = 6, .b = 7, .cls = LIVING_STREET, .lf = 1, .lb = 1, .lw = 3.0, .max = 0, .name = "Yard Way", .flags = EF_URBAN},
          Road3{.a = 8, .b = 9, .cls = MOTORWAY, .lf = 2, .lb = 2, .lw = 3.75, .max = 130, .name = "Autoroute"},
      });
}

void driveSteps(RuleMonitor& rules, double zRoad, double kmh, double seconds, bool lowBeam, bool isWet = false, double localHour = 12.0) {
  const double dt = 0.1;
  const int steps = static_cast<int>(std::round(seconds / dt));
  double x = 40.0;
  for (int i = 0; i < steps; i++) {
    PlayerSnapshot p;
    p.x = x;
    p.y = 0.0;
    p.z = zRoad + 1.5;  // right lane
    p.yaw = EAST;
    p.speed = kmh / 3.6;
    p.seatbelt = true;
    p.lowBeam = lowBeam;
    p.isWet = isWet;
    p.localHour = localHour;
    p.length = 4.3;
    p.front = 2.15;
    rules.update(dt, p, {});
    x += (kmh / 3.6) * dt;
    if (x > 340.0) x = 40.0;
  }
}

void testRegistry() {
  test("18-country rules registry covers Europe, CIS, UK, and US accurately");
  const auto& all = allCountryRules();
  ok(all.size() == 18, "all 18 countries registered");

  for (const char* iso : {"DE", "PL", "CZ", "SK", "AT", "CH", "FR", "NL", "BE", "DK", "LT", "LV", "EE", "BY", "UA", "RU", "GB", "US"}) {
    ok(isSupportedCountry(iso), std::string("supported: ") + iso);
    ok(std::string(countryRulesFor(iso).iso) == iso, std::string("round-trip lookup: ") + iso);
  }
  ok(normalizeCountryIso("pl") == "PL", "lowercase iso normalized");
  ok(normalizeCountryIso("uk") == "GB", "UK alias maps to GB");
  ok(normalizeCountryIso("ru-RU") == "RU", "locale tag normalized");
  ok(normalizeCountryIso("ZZ") == "DE", "unknown iso falls back to DE");

  // Key national speeds & obligations
  const CountryRules& de = countryRulesFor("DE");
  const CountryRules& pl = countryRulesFor("PL");
  const CountryRules& ru = countryRulesFor("RU");
  const CountryRules& fr = countryRulesFor("FR");
  const CountryRules& nl = countryRulesFor("NL");
  const CountryRules& ch = countryRulesFor("CH");
  const CountryRules& gb = countryRulesFor("GB");
  const CountryRules& us = countryRulesFor("US");
  const CountryRules& at = countryRulesFor("AT");

  ok(de.motorwayKmh == 0.0 && de.advisoryMotorwayKmh == 130.0 && de.livingStreetKmh == 7.0 && !de.daytimeLightsMandatory, "DE Autobahn + 7 km/h walk + optional DRL");
  ok(pl.urbanKmh == 50.0 && pl.ruralKmh == 90.0 && pl.expresswayKmh == 120.0 && pl.motorwayKmh == 140.0 && pl.daytimeLightsMandatory, "PL 50/90/120/140 + 24/7 lights");
  ok(ru.urbanKmh == 60.0 && ru.ruralKmh == 90.0 && ru.motorwayKmh == 110.0 && ru.livingStreetKmh == 20.0 && ru.speedToleranceKmh == 20.0 && ru.speedWarningKmh == 5.0 && ru.daytimeLightsMandatory && ru.flashingGreen,
     "RU 60/90/110 + 20 yard + +20 buffer + 24/7 lights + flashing green");
  ok(fr.motorwayKmh == 130.0 && fr.motorwayRainKmh == 110.0 && !fr.hasRedAmber, "FR 130/110 rain + direct Red->Green");
  ok(nl.motorwayKmh == 100.0 && nl.hasNightMotorwayLimit && nl.motorwayNightKmh == 130.0 && !nl.hasRedAmber, "NL 100 day / 130 night + direct Red->Green");
  ok(ch.speedToleranceKmh == 3.0 && ch.daytimeLightsMandatory && std::string(ch.trafficCode) == "SVG/VRV", "CH +3 km/h strict + 24/7 lights");
  ok(gb.useMph && gb.leftHandTraffic && !gb.priorityToRight && std::string(gb.trafficCode) == "Highway Code", "GB mph + left-hand traffic");
  ok(us.useMph && !us.leftHandTraffic && !us.hasRedAmber && us.signStyle.warningDiamond && us.signStyle.speedRectangular, "US mph + diamond warnings + rect speed");
  ok(at.flashingGreen && at.hasRedAmber, "AT flashing green + red-amber");

  ok(inferCountryFromMeta("", "warsaw", "Warszawa") == "PL", "infer PL from metadata");
  ok(inferCountryFromMeta("", "moscow", "Moscow") == "RU", "infer RU from metadata");
  ok(inferCountryFromMeta("CH", "zurich", "Zuerich") == "CH", "prefer explicit region country");
}

void testRuleMonitorCountries() {
  Net net = buildMultiRoadNet();

  // 1. Daytime low-beam headlights enforcement: PL / RU / CZ / CH vs DE
  {
    test("24/7 daytime headlights enforced in PL/RU/CZ/CH and NOT in DE");
    SignalSystem signals(net.world->signals);
    Traffic traffic(*net.world, *net.lanes, signals);
    traffic.targetCount = 0;
    RuleMonitor rm(*net.world, *net.lanes, signals, traffic);

    // DE: driving 50 km/h with lights OFF is clean
    rm.setCountry("DE");
    driveSteps(rm, 80.0, 48.0, 6.0, false);
    ok(!hasViolation(rm, "daytimeLights"), "DE allows lights off in daylight");

    // PL: lights OFF triggers daytimeLights violation citing PoRD
    rm.reset();
    rm.setCountry("PL");
    driveSteps(rm, 80.0, 48.0, 6.0, false);
    ok(hasViolation(rm, "daytimeLights", "minor"), "PL flags missing daytime headlights");
    ok(!rm.log.empty() && rm.log.back().codeRef == "PoRD", "PL violation cites PoRD");

    // PL with lights ON -> clean
    rm.reset();
    driveSteps(rm, 80.0, 48.0, 6.0, true);
    ok(!hasViolation(rm, "daytimeLights"), "PL with low beams ON is clean");

    // RU & CZ & CH also enforce 24/7 lights
    for (const char* iso : {"RU", "CZ", "CH", "BY", "DK", "LT", "LV", "EE"}) {
      rm.reset();
      rm.setCountry(iso);
      driveSteps(rm, 80.0, 45.0, 6.0, false);
      ok(hasViolation(rm, "daytimeLights"), std::string(iso) + " flags missing daytime headlights");
    }
  }

  // 2. France rain motorway limit override (130 dry -> 110 rain)
  {
    test("FR motorway speed limit drops from 130 km/h dry to 110 km/h in rain");
    SignalSystem signals(net.world->signals);
    Traffic traffic(*net.world, *net.lanes, signals);
    traffic.targetCount = 0;
    RuleMonitor rm(*net.world, *net.lanes, signals, traffic);
    rm.setCountry("FR");

    driveSteps(rm, 160.0, 124.0, 3.0, true, false, 14.0);
    ok(rm.context.limit == 130.0 && !rm.context.wetLimitActive, "FR dry motorway is 130 km/h");
    ok(!hasViolation(rm, "speed"), "124 km/h dry on FR motorway is clean");

    rm.reset();
    driveSteps(rm, 160.0, 124.0, 3.0, true, true, 14.0);
    ok(rm.context.limit == 110.0 && rm.context.wetLimitActive, "FR wet motorway drops to 110 km/h");
    ok(hasViolation(rm, "speed"), "124 km/h in rain on FR motorway triggers speed violation");
  }

  // 3. Netherlands day/night motorway limit (100 km/h 06-19 vs 130 km/h 19-06)
  {
    test("NL motorway switches between 100 km/h daytime and 130 km/h nighttime (19:00-06:00)");
    SignalSystem signals(net.world->signals);
    Traffic traffic(*net.world, *net.lanes, signals);
    traffic.targetCount = 0;
    RuleMonitor rm(*net.world, *net.lanes, signals, traffic);
    rm.setCountry("NL");

    driveSteps(rm, 0.0, 118.0, 3.0, true, false, 14.0);
    ok(rm.context.limit == 100.0 && !rm.context.nightLimitActive, "NL daytime motorway is 100 km/h");
    ok(hasViolation(rm, "speed"), "118 km/h daytime on NL motorway triggers violation");

    rm.reset();
    driveSteps(rm, 0.0, 118.0, 3.0, true, false, 21.5);
    ok(rm.context.limit == 130.0 && rm.context.nightLimitActive, "NL nighttime motorway rises to 130 km/h");
    ok(!hasViolation(rm, "speed"), "118 km/h at 21:30 on NL motorway is clean");
  }

  // 4. Switzerland strict +3 km/h tolerance vs DE +5 km/h
  {
    test("CH enforces strict +3 km/h speed tolerance vs DE +5 km/h");
    SignalSystem signals(net.world->signals);
    Traffic traffic(*net.world, *net.lanes, signals);
    traffic.targetCount = 0;
    RuleMonitor rm(*net.world, *net.lanes, signals, traffic);

    rm.setCountry("DE");
    driveSteps(rm, 80.0, 54.0, 3.0, true);
    ok(!hasViolation(rm, "speed"), "DE tolerates 54 km/h in 50 zone");

    rm.reset();
    rm.setCountry("CH");
    driveSteps(rm, 80.0, 54.0, 3.0, true);
    ok(hasViolation(rm, "speed", "minor"), "CH flags 54 km/h in 50 zone (+4 > +3 tolerance)");
  }

  // 5. Russia 60 urban / 20 living yard / +20 km/h buffer (+5..+19 hint, >+20 major)
  {
    test("RU enforces 60 urban, 20 residential yard, +5..+19 advisory buffer, and >+20 major violation");
    SignalSystem signals(net.world->signals);
    Traffic traffic(*net.world, *net.lanes, signals);
    traffic.targetCount = 0;
    RuleMonitor rm(*net.world, *net.lanes, signals, traffic);
    rm.setCountry("RU");

    // Unsigned urban street defaults to 60 km/h in RU
    driveSteps(rm, 40.0, 58.0, 2.5, true);
    ok(rm.context.limit == 60.0, "RU unsigned urban defaults to 60 km/h");
    ok(!hasViolation(rm, "speed") && !hasViolation(rm, "speedBuffer"), "58 in 60 is clean");

    // 72 km/h in 60 zone (+12 km/h: inside +5..+19 buffer) -> hint only (0 points!)
    rm.reset();
    driveSteps(rm, 40.0, 72.0, 3.0, true);
    ok(hasViolation(rm, "speedBuffer", "hint"), "RU +12 km/h triggers informational speedBuffer hint");
    ok(!hasViolation(rm, "speed"), "RU +12 km/h does not trigger fined speed violation");
    ok(rm.points() == 0, "RU +12 km/h incurs 0 penalty points");

    // 85 km/h in 60 zone (+25 km/h > +20 buffer) -> major violation!
    rm.reset();
    driveSteps(rm, 40.0, 85.0, 3.0, true);
    ok(hasViolation(rm, "speed", "major"), "RU +25 km/h triggers major speed violation");
    ok(rm.points() >= 3, "RU +25 km/h incurs major penalty points");

    // Living street / residential yard (zone 7): 20 km/h in RU vs 7 km/h in DE
    rm.reset();
    driveSteps(rm, 120.0, 18.0, 2.5, true);
    ok(rm.context.limit == 20.0, "RU residential yard limit is 20 km/h");
    ok(!hasViolation(rm, "speedWalk"), "18 km/h in RU yard is clean");

    rm.reset();
    rm.setCountry("DE");
    driveSteps(rm, 120.0, 18.0, 2.5, true);
    ok(rm.context.limit == 7.0, "DE Spielstrasse limit is 7 km/h");
    ok(hasViolation(rm, "speedWalk"), "18 km/h in DE Spielstrasse triggers speedWalk");
  }

  // 6. Live border crossing DE Autobahn (unrestricted) -> PL Autostrada (140 km/h)
  {
    test("Live border crossing DE -> PL transitions unsigned motorway from unrestricted to 140 km/h");
    SignalSystem signals(net.world->signals);
    Traffic traffic(*net.world, *net.lanes, signals);
    traffic.targetCount = 0;
    RuleMonitor rm(*net.world, *net.lanes, signals, traffic);

    rm.setCountry("DE");
    driveSteps(rm, 0.0, 165.0, 3.0, true);
    ok(rm.context.limit == 0.0, "DE Autobahn unrestricted");
    ok(!hasViolation(rm, "speed"), "165 km/h on DE Autobahn is legal");

    const bool crossed = rm.setCountry("PL");
    ok(crossed && rm.countryIso() == "PL", "crossed border DE -> PL");
    driveSteps(rm, 0.0, 165.0, 3.0, true);
    ok(rm.context.limit == 140.0, "PL Autostrada enforces 140 km/h");
    ok(hasViolation(rm, "speed"), "165 km/h after crossing into PL triggers speed violation");
  }
}

void testSignalSequences() {
  test("National traffic light sequences: RU/AT flashing green vs FR/NL direct Red->Green vs DE Red+Amber");
  Sparse<SignalControllerJson> list;
  SignalControllerJson c;
  c.groups = 2;
  c.phases = {
      {.d = 12.0, .s = "GR"},  // 0..12: group 0 green
      {.d = 3.0, .s = "AR"},   // 12..15: group 0 amber
      {.d = 10.0, .s = "RG"},  // 15..25: group 0 red, group 1 green
      {.d = 2.0, .s = "YA"},   // 25..27: group 0 red+amber, group 1 amber
  };
  list.set(0, std::make_unique<SignalControllerJson>(c));

  // Germany (DE): solid green -> amber -> red -> red+amber -> green
  {
    SignalSystem s(list);
    s.setCountry("DE");
    s.update(10.5);  // 1.5 s before amber
    ok(s.get(0, 0) == SIG_GREEN, "DE stays solid green 1.5 s before amber");
    s.update(2.0);   // t = 12.5
    ok(s.get(0, 0) == SIG_AMBER, "DE amber at 12.5 s");
    s.update(13.0);  // t = 25.5
    ok(s.get(0, 0) == SIG_RED_AMBER, "DE shows Red+Amber at 25.5 s");
  }

  // Russia & Austria (RU, AT, BY, UA, LT, LV, EE): 3.0 s flashing green (3 blinks) before amber + Red+Amber
  for (const char* iso : {"RU", "BY", "UA", "AT", "LT", "LV", "EE"}) {
    SignalSystem s(list);
    s.setCountry(iso);
    s.update(5.0);
    ok(s.get(0, 0) == SIG_GREEN, std::string(iso) + " solid green at 5.0 s");

    s.update(4.1);  // t = 9.1 (inside last 3.0 s before amber at t = 12.0)
    ok(s.get(0, 0) == SIG_GREEN_FLASH, std::string(iso) + " enters SIG_GREEN_FLASH at 9.1 s");

    // Step across the 3.0 s flashing green window and count ON/OFF blinks (must see 3 distinct pulses!)
    int risingEdges = 0;
    bool prevLit = s.greenFlashLit(0, 0);
    for (int k = 0; k < 28; k++) {
      s.update(0.1);
      if (s.get(0, 0) != SIG_GREEN_FLASH) break;
      const bool lit = s.greenFlashLit(0, 0);
      if (lit && !prevLit) risingEdges++;
      prevLit = lit;
    }
    ok(risingEdges == 3, std::string(iso) + " produces 3 distinct green blinks before amber (got " + std::to_string(risingEdges) + ")");

    // Advance into amber and red+amber
    s.update(1.0);  // t ~ 12.9 -> amber
    ok(s.get(0, 0) == SIG_AMBER, std::string(iso) + " transitions from flashing green to amber");
    s.update(13.0);  // t ~ 25.9 -> red+amber
    ok(s.get(0, 0) == SIG_RED_AMBER, std::string(iso) + " shows Red+Amber pre-green");
  }

  // France, Netherlands, Belgium, US: direct Red -> Green (NO Red+Amber!)
  for (const char* iso : {"FR", "NL", "BE", "US"}) {
    SignalSystem s(list);
    s.setCountry(iso);
    s.update(10.5);
    ok(s.get(0, 0) == SIG_GREEN, std::string(iso) + " solid green (no flashing green)");
    s.update(15.0);  // t = 25.5 (German 'Y' phase!)
    ok(s.get(0, 0) == SIG_RED, std::string(iso) + " suppresses Red+Amber (stays SIG_RED)");
    const auto ch = s.change(0, 0);
    ok(ch && ch->next == SIG_GREEN, std::string(iso) + " transitions directly from SIG_RED to SIG_GREEN");
    s.update(2.0);  // t = 27.5
    ok(s.get(0, 0) == SIG_GREEN, std::string(iso) + " goes straight to SIG_GREEN");
  }
}

void testSignArtStylesAndLiveSwitch() {
  test("SignArt renders distinct authentic national styles across DE, PL, RU, CH, FR, GB, US");

  auto renderOne = [](const std::string& code, const std::string& iso, int w = 160, int h = 160) {
    Canvas c(w, h);
    Ctx2D g = c.getContext2D();
    g.clearRect(0, 0, w, h);
    const bool okDraw = drawSignArtForCountry(g, code, 4, 4, w - 8, h - 8, iso);
    assert(okDraw);
    return c;
  };

  // 1. Poland vivid yellow warning triangle (A-1) vs Germany white triangle (101)
  {
    Canvas cDe = renderOne("101", "DE");
    Canvas cPl = renderOne("101", "PL");
    // Sample inner triangle space left of exclamation mark
    const Rgb deIn = sampleBoxAvg(cDe, 52, 102, 68, 122);
    const Rgb plIn = sampleBoxAvg(cPl, 52, 102, 68, 122);
    ok(deIn.r > 230 && deIn.g > 230 && deIn.b > 230, "DE warning triangle interior is white");
    ok(plIn.r > 220 && plIn.g > 180 && plIn.b < 45, "PL warning triangle interior is vivid Polish yellow");
  }

  // 2. Russia GOST 5.19.1 crosswalk & 1.22 children warning neon fluorescent yellow-green border
  {
    Canvas cRuXing = renderOne("350", "RU");
    Canvas cDeXing = renderOne("350", "DE");
    // Sample top-left straight band (avoiding DE rounded white corner rim while inside RU neon plate)
    const Rgb ruCorner = sampleBoxAvg(cRuXing, 22, 15, 36, 22);
    const Rgb deCorner = sampleBoxAvg(cDeXing, 22, 15, 36, 22);
    ok(ruCorner.r > 180 && ruCorner.g > 220 && ruCorner.b < 40, "RU crosswalk outer frame is neon fluorescent yellow-green");
    ok(deCorner.b > 120 && deCorner.r < 120, "DE crosswalk outer plate is blue (not neon yellow-green)");

    Canvas cRuKids = renderOne("136-10", "RU");
    const Rgb ruKidsCorner = sampleBoxAvg(cRuKids, 10, 10, 22, 22);
    ok(ruKidsCorner.r > 180 && ruKidsCorner.g > 220 && ruKidsCorner.b < 40, "RU children warning has neon yellow-green border");
  }

  // 3. Motorway sign 330.1: GREEN in CH/CZ/RU vs BLUE in DE/PL/FR/GB
  {
    for (const char* iso : {"CH", "CZ", "RU"}) {
      Canvas c = renderOne("330.1", iso);
      const Rgb bg = sampleBoxAvg(c, 16, 18, 34, 42);
      ok(bg.g > bg.r + 45 && bg.g > bg.b + 15, std::string(iso) + " motorway sign is green");
    }
    for (const char* iso : {"DE", "PL", "FR", "GB"}) {
      Canvas c = renderOne("330.1", iso);
      const Rgb bg = sampleBoxAvg(c, 16, 18, 34, 42);
      ok(bg.b > bg.r + 50, std::string(iso) + " motorway sign is blue");
    }
  }

  // 4. Town entry 310: DE yellow, PL green+skyline, RU white, CH blue, FR red-bordered white
  {
    Canvas cDe = renderOne("310:Kassel", "DE", 220, 140);
    Canvas cPl = renderOne("310:Krakow", "PL", 220, 140);
    Canvas cRu = renderOne("310:Smolensk", "RU", 220, 140);
    Canvas cCh = renderOne("310:Bern", "CH", 220, 140);
    Canvas cFr = renderOne("310:Lyon", "FR", 220, 140);

    const Rgb deBg = sampleBoxAvg(cDe, 18, 18, 36, 36);
    const Rgb plTop = sampleBoxAvg(cPl, 18, 18, 36, 36);
    const Rgb ruBg = sampleBoxAvg(cRu, 22, 22, 38, 38);
    const Rgb chBg = sampleBoxAvg(cCh, 18, 18, 36, 36);
    const Rgb frEdge = sampleBoxAvg(cFr, 8, 60, 13, 80);

    ok(deBg.r > 210 && deBg.g > 180 && deBg.b < 60, "DE town entry is yellow");
    ok(plTop.g > plTop.r + 45 && plTop.g > plTop.b + 15, "PL town entry upper plate is green");
    ok(ruBg.r > 230 && ruBg.g > 230 && ruBg.b > 230, "RU town entry is white");
    ok(chBg.b > chBg.r + 50, "CH town entry is blue");
    ok(frEdge.r > 150 && frEdge.g < 50 && frEdge.b < 50, "FR town entry has red border");
  }

  // 5. Yield text & Speed conversions (FR CEDEZ LE PASSAGE + RAPPEL, GB GIVE WAY + mph, US YIELD + SPEED LIMIT)
  {
    Canvas c(180, 200);
    Ctx2D g = c.getContext2D();

    canvasNative::forget(g);
    drawSignArtForCountry(g, "205", 4, 4, 172, 192, "FR");
    auto frYieldTexts = canvasNative::texts(g);
    ok(std::find(frYieldTexts.begin(), frYieldTexts.end(), "C\xC3\x89""DEZ LE PASSAGE") != frYieldTexts.end(), "FR yield shows CEDEZ LE PASSAGE");

    canvasNative::forget(g);
    drawSignArtForCountry(g, "274-110", 4, 4, 150, 192, "FR");
    auto frSpeedTexts = canvasNative::texts(g);
    ok(std::find(frSpeedTexts.begin(), frSpeedTexts.end(), "RAPPEL") != frSpeedTexts.end(), "FR highway speed includes RAPPEL plate");

    canvasNative::forget(g);
    drawSignArtForCountry(g, "205", 4, 4, 172, 160, "GB");
    auto gbYieldTexts = canvasNative::texts(g);
    ok(std::find(gbYieldTexts.begin(), gbYieldTexts.end(), "GIVE") != gbYieldTexts.end(), "GB yield shows GIVE WAY");

    canvasNative::forget(g);
    drawSignArtForCountry(g, "274-50", 4, 4, 160, 160, "GB");
    auto gbSpeedTexts = canvasNative::texts(g);
    ok(std::find(gbSpeedTexts.begin(), gbSpeedTexts.end(), "30") != gbSpeedTexts.end(), "GB 50 km/h sign converts to 30 mph");

    canvasNative::forget(g);
    drawSignArtForCountry(g, "274-113", 4, 4, 140, 180, "US");
    auto usSpeedTexts = canvasNative::texts(g);
    ok(std::find(usSpeedTexts.begin(), usSpeedTexts.end(), "SPEED") != usSpeedTexts.end() &&
           std::find(usSpeedTexts.begin(), usSpeedTexts.end(), "70") != usSpeedTexts.end(),
       "US speed plate shows SPEED LIMIT 70 mph");
  }

  // 6. Live SignRenderer border crossing atlas re-rasterization
  {
    SignRenderer sr("signs/", 4);
    SignPost post;
    post.x = 0;
    post.y = 0;
    post.z = 0;
    post.yaw = 0;
    post.h = 2.2;
    post.s = {"101", "350", "330.1", "310:Border"};
    auto group = sr.build({post}, 0, 0, 0);
    ok(sr.countryIso() == "DE", "SignRenderer defaults to DE");
    ok(sr.setCountry("PL") && sr.countryIso() == "PL", "SignRenderer switches live DE -> PL");
    ok(!sr.setCountry("PL"), "SignRenderer ignores redundant same-country switch");
    ok(sr.setCountry("RU") && sr.countryIso() == "RU", "SignRenderer switches live PL -> RU");
    ok(sr.setCountry("CH") && sr.countryIso() == "CH", "SignRenderer switches live RU -> CH");
    ok(sr.setCountry("FR") && sr.countryIso() == "FR", "SignRenderer switches live CH -> FR");
    ok(sr.setCountry("GB") && sr.countryIso() == "GB", "SignRenderer switches live FR -> GB");
    sr.release(*group);
  }
}

void testI18nBorderKeys() {
  test("Border crossing and national violation i18n keys resolve cleanly in EN and DE");
  ok(tr("border.welcome", "en", {{"country", "Poland"}, {"iso", "PL"}}) == "Border Crossing: Poland (PL)", "EN border welcome");
  ok(tr("border.welcome", "de", {{"country", "Polen"}, {"iso", "PL"}}) == "Grenzübergang: Polen (PL)", "DE border welcome");
  ok(tr("border.lights247", "en") == "Low beams 24/7", "EN lights247");
  ok(tr("border.flashingGreen", "en") == "Flashing green", "EN flashingGreen");
  ok(violationTitle("daytimeLights", "en", {{"country", "Polska"}}).find("Daytime headlights") != std::string::npos, "EN daytimeLights title");
  ok(violationTitle("speedBuffer", "en", {{"limit", 60}, {"speed", 72}, {"buffer", 20}}).find("+20") != std::string::npos, "EN speedBuffer title");
  ok(!violationRef("daytimeLights", "en").empty(), "daytimeLights ref present");
  ok(!violationRef("speedBuffer", "en").empty(), "speedBuffer ref present");
}

void exportComparisonSheet(const std::string& outPath) {
  struct Col {
    const char* iso;
    const char* header;
    const char* town;
    const char* mwayNum;
    const char* primNum;
    const char* speedCode;
  };
  const std::vector<Col> cols = {
      {"DE", "DE · Germany (StVO)", "310:Kassel|Hessen", "405:7", "401:83", "274-100"},
      {"PL", "PL · Poland (PoRD)", "310:Warszawa", "405:A2", "401:S8", "274-140"},
      {"RU", "RU · Russia (GOST/PDD)", "310:Smolensk", "405:M-11", "401:M-1", "274-110"},
      {"CH", "CH · Switzerland (SVG)", "310:Bern", "405:A1", "401:6", "274-120"},
      {"FR", "FR · France (Code)", "310:Strasbourg", "405:A4", "401:N4", "274-110"},
      {"GB", "GB · UK (Highway Code)", "310:Dover", "405:M20", "401:A2", "274-113"},
      {"US", "US · USA (MUTCD)", "310:Springfield", "405:95", "401:US 66", "274-113"},
  };

  struct Row {
    const char* label;
    std::string (*codeFor)(const Col& c);
  };
  const std::vector<Row> rows = {
      {"Border Welcome", [](const Col& c) { return std::string("border:") + c.iso; }},
      {"Warning (101)", [](const Col&) { return std::string("101"); }},
      {"Children (136-10)", [](const Col&) { return std::string("136-10"); }},
      {"Crosswalk (350)", [](const Col&) { return std::string("350"); }},
      {"Town Entry (310)", [](const Col& c) { return std::string(c.town); }},
      {"Motorway (330.1)", [](const Col&) { return std::string("330.1"); }},
      {"Yield (205)", [](const Col&) { return std::string("205"); }},
      {"Speed Limit", [](const Col& c) { return std::string(c.speedCode); }},
      {"Motorway Shield", [](const Col& c) { return std::string(c.mwayNum); }},
      {"Primary Shield", [](const Col& c) { return std::string(c.primNum); }},
  };

  const int leftW = 190;
  const int colW = 215;
  const int headerH = 92;
  const int rowH = 148;
  const int pad = 16;
  const int W = leftW + static_cast<int>(cols.size()) * colW + pad;
  const int H = headerH + static_cast<int>(rows.size()) * rowH + pad;

  Canvas canvas(W, H);
  Ctx2D g = canvas.getContext2D();

  // Dark neutral studio backdrop so white, yellow, neon yellow-green, green, blue, and red plates all pop cleanly
  g.fillStyle("#181c22");
  g.fillRect(0, 0, W, H);

  // Title banner
  g.fillStyle("#232933");
  g.fillRect(0, 0, W, headerH);
  g.textAlign("left");
  g.textBaseline("middle");
  g.fillStyle("#f2f5fa");
  g.font("bold 22px \"Roboto Condensed\", Arial, sans-serif");
  g.fillText("DriveSim 3.0.0 — Multi-Country Road SignArt Comparison", 18, 28);
  g.fillStyle("#9fb0c7");
  g.font("normal 13px \"Roboto Condensed\", Arial, sans-serif");
  g.fillText("DE vs PL vs RU (GOST) vs CH vs FR vs GB vs US  |  Live procedural Canvas2D atlas textures", 18, 52);

  // Column headers with national rules sub-caption
  g.textAlign("center");
  for (size_t ci = 0; ci < cols.size(); ci++) {
    const int cx = leftW + static_cast<int>(ci) * colW + colW / 2;
    g.fillStyle("#ffffff");
    g.font("bold 15px \"Roboto Condensed\", Arial, sans-serif");
    g.fillText(cols[ci].header, cx, 74);
  }

  // Grid & signs
  for (size_t ri = 0; ri < rows.size(); ri++) {
    const int ry = headerH + static_cast<int>(ri) * rowH;
    g.fillStyle((ri % 2 == 0) ? "#1f242c" : "#1a1f26");
    g.fillRect(0, ry, W, rowH);
    g.fillStyle("#2f3744");
    g.fillRect(0, ry, W, 1);

    // Row label
    g.textAlign("left");
    g.textBaseline("middle");
    g.fillStyle("#d9e3f0");
    g.font("bold 15px \"Roboto Condensed\", Arial, sans-serif");
    g.fillText(rows[ri].label, 18, ry + rowH / 2);

    for (size_t ci = 0; ci < cols.size(); ci++) {
      const int cellX = leftW + static_cast<int>(ci) * colW;
      g.fillStyle("#2c3440");
      g.fillRect(cellX, ry, 1, rowH);

      const std::string code = rows[ri].codeFor(cols[ci]);
      const CountrySignStyle& st = countryRulesFor(cols[ci].iso).signStyle;
      const double aspect = artAspectForCountry(code, st).value_or(1.0);
      const double maxW = colW - 34.0;
      const double maxH = rowH - 26.0;
      double sw = maxW;
      double sh = sw / aspect;
      if (sh > maxH) {
        sh = maxH;
        sw = sh * aspect;
      }
      const double sx = cellX + (colW - sw) / 2.0;
      const double sy = ry + (rowH - sh) / 2.0;
      drawSignArtForCountry(g, code, sx, sy, sw, sh, st);
    }
  }

  std::filesystem::create_directories(std::filesystem::path(outPath).parent_path());
  const bool saved = canvasNative::savePng(canvas, outPath);
  assert(saved);
  std::printf("Saved comparison sheet (%dx%d) to %s\n", W, H, outPath.c_str());
}

}  // namespace

int main(int argc, char** argv) {
  std::printf("country_rules_test (Multi-Country Traffic Rules, Signals & Signage)\n");
  testRegistry();
  testRuleMonitorCountries();
  testSignalSequences();
  testSignArtStylesAndLiveSwitch();
  testI18nBorderKeys();
  for (int i = 1; i + 1 < argc; i++) {
    if (std::string(argv[i]) == "--export-signs") {
      exportComparisonSheet(argv[i + 1]);
    }
  }
  std::printf("country_rules_test: ALL PASSED\n");
  return 0;
}
