// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Multi-country traffic rules, speed limits, signal phases, and national road
 * sign styling across Europe, Eurasia, UK, and US.
 *
 * Covers: DE, PL, CZ, SK, AT, CH, FR, NL, BE, DK, LT, LV, EE, BY, UA, RU, GB, US.
 */
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "world/types.h"

namespace fs {

/** National road signage design family. */
enum class CountrySignFamily : int {
  German = 0,         // DE: white warning triangles, yellow Ortsschild 310, blue Autobahn, yellow Bundesstrasse
  Polish = 1,         // PL: vivid yellow warning triangles (A-1..A-34), green E-17a town entry + white D-42 skyline
  GostCis = 2,        // RU, BY, UA: fluorescent yellow-green border on crosswalk 5.19.1 & children 1.22, white 5.23.1 town entry, green 5.1 motorway
  AlpineGreen = 3,    // CH, CZ, SK: green motorway signs, white town entry (CZ IS-12a / CH), white warning triangles
  French = 4,         // FR: "CEDEZ LE PASSAGE" subplate, blue Autoroute + green Route Nationale, RAPPEL speed plates, red-bordered white town sign
  BeneluxNordic = 5,  // NL, BE, DK, AT: NL blue town entry, AT blue-bordered Ortsgebiet, DK green motorway
  British = 6,        // GB: green primary, blue motorway, mph circular limits, "GIVE WAY" inside yield triangle
  American = 7,       // US: yellow diamond warning signs, white rectangular "SPEED LIMIT", green freeway signs
};

/** Visual palette and conventions for procedural national road signage. */
struct CountrySignStyle {
  CountrySignFamily family = CountrySignFamily::German;
  /** Fill colour inside warning signs (#ffffff in DE/FR/CH/RU/GB, #ffd000 vivid yellow in PL, #f6c400 in US). */
  const char* warningFill = "#ffffff";
  /** Border colour of warning signs (#c1121c red in Europe/CIS, #111111 black on yellow diamond in US). */
  const char* warningBorder = "#c1121c";
  /** True for diamond-shaped warnings (US MUTCD); false for equilateral triangle (Vienna Convention). */
  bool warningDiamond = false;
  /** True for fluorescent yellow-green rectangular surround on pedestrian crossings (GOST R 52290: RU, BY, UA). */
  bool neonCrosswalkBorder = false;
  /** True for fluorescent yellow-green rectangular surround on children/pedestrian warnings (RU, BY, UA). */
  bool neonChildrenBorder = false;
  /** Motorway / Autobahn / Autoroute / Autostrada background (#1b5fa8 blue vs #007a3d green in CH/CZ/SK/DK/RU/BY/UA/US). */
  const char* motorwayBg = "#1b5fa8";
  const char* motorwayInk = "#ffffff";
  /** Primary / national / federal highway sign background (#f6d417 yellow DE, #007a3d green PL/FR/GB, #1b5fa8 blue RU/CH/AT/NL). */
  const char* primaryRoadBg = "#f6d417";
  const char* primaryRoadInk = "#111111";
  /** Town-entry sign plate background (#f6d417 DE, #007a3d PL, #ffffff RU/FR/CH/CZ/SK/AT/BE/GB, #1b5fa8 NL). */
  const char* townEntryBg = "#f6d417";
  /** Town-entry sign outer border (#111111 DE/RU/CH/CZ, #ffffff PL/NL, #c1121c FR, #1b5fa8 AT). */
  const char* townEntryBorder = "#111111";
  const char* townEntryInk = "#111111";
  /** Draw built-up skyline strip on town-entry plate (Poland D-42 / Czech / Slovakia / Baltic built-up indicator). */
  bool townHasSkyline = false;
  /** Text rendered beneath or inside yield sign ("CEDEZ LE PASSAGE" FR, "GIVE WAY" GB, "YIELD" US, "" otherwise). */
  const char* yieldText = "";
  /** True if yieldText is printed inside the inverted triangle (GB/US); false if on a subplate below (FR). */
  bool yieldTextInside = false;
  /** True for white rectangular "SPEED LIMIT" plates (US); false for circular red-ring limits. */
  bool speedRectangular = false;
  /** Show "RAPPEL" reminder bar on French speed-limit plates. */
  bool speedShowRappel = false;
  /** Render speed values converted to mph (GB, US). */
  bool speedInMph = false;
  /** Pedestrian crossing sign inner background. */
  const char* crosswalkBg = "#1b5fa8";
  /** Short international oval / EU plate code ("D", "PL", "RUS", "CH", "F", "UK", ...). */
  const char* plateCode = "D";
};

/** Complete national traffic law, speed-limit, signal, and signage specification. */
struct CountryRules {
  /** ISO-3166-1 alpha-2 uppercase code ("DE", "PL", "RU", ...). */
  const char* iso = "DE";
  /** Canonical Latin / English-safe display label (localized via i18n key "country.<ISO>"). */
  const char* name = "Deutschland";
  /** Native traffic code citation tag ("StVO", "PoRD", "PDD RF", "Code de la route", "SVG/VRV", ...). */
  const char* trafficCode = "StVO";

  // --- Statutory default speed limits (km/h; 0 = unrestricted, e.g. DE Autobahn) ---
  double urbanKmh = 50.0;
  double ruralKmh = 100.0;
  double expresswayKmh = 100.0;
  /** Dry daytime motorway limit (0 = no general limit; advisoryMotorwayKmh holds Richtgeschwindigkeit). */
  double motorwayKmh = 0.0;
  double advisoryMotorwayKmh = 130.0;
  /** Wet/rain motorway limit override (0 = unchanged; FR = 110 km/h). */
  double motorwayRainKmh = 0.0;
  /** Wet/rain expressway/dual-carriageway limit override (0 = unchanged; FR = 100 km/h). */
  double expresswayRainKmh = 0.0;
  /** Nighttime motorway limit override (NL: 100 km/h 06:00-19:00, 130 km/h 19:00-06:00). */
  bool hasNightMotorwayLimit = false;
  double motorwayNightKmh = 0.0;
  double nightLimitStartHour = 19.0;
  double nightLimitEndHour = 6.0;
  /** Residential yard / living street / Spielstrasse limit (DE 7, AT 10, NL/DK 15, PL/RU/CH/FR 20). */
  double livingStreetKmh = 7.0;
  /** School / calmed zone default limit. */
  double schoolZoneKmh = 30.0;

  // --- Legal obligations & enforcement ---
  /** 24/7 daytime low-beam headlights mandatory (PL, CZ, SK, CH, DK, LT, LV, EE, RU, BY). */
  bool daytimeLightsMandatory = false;
  /** Speed enforcement tolerance before a fineable violation (km/h): CH +3, DE/PL/FR/NL +5, RU +20. */
  double speedToleranceKmh = 5.0;
  /** Advisory warning threshold below speedToleranceKmh (0 = disabled; RU/BY/UA = 5 km/h for +5..+19 hint). */
  double speedWarningKmh = 0.0;
  /** True for imperial mph units (GB, US); false for metric km/h. */
  bool useMph = false;
  /** True for left-hand traffic (GB); false for right-hand traffic. */
  bool leftHandTraffic = false;
  /** True for continental priority-to-the-right at unsigned equal junctions. */
  bool priorityToRight = true;

  // --- National traffic-light phase conventions ---
  /** Flashing green phase before amber (3 blinks / ~3.0 s: RU, BY, UA, AT, LT, LV, EE). */
  bool flashingGreen = false;
  double flashingGreenSecs = 3.0;
  /** Red + Amber pre-green preparation phase (true in DE/PL/CZ/SK/AT/CH/RU/BY/GB; false in FR/NL/BE/US). */
  bool hasRedAmber = true;

  // --- Road sign visual styling ---
  CountrySignStyle signStyle{};

  /** Statutory default speed limit (km/h) for a road class without explicit posted sign. */
  double defaultSpeedLimitKmh(RoadClass cls, bool urban, bool isWet = false, double localHour = 12.0) const;

  /**
   * Effective legal speed limit (km/h) combining road class, signed edge limit (0 = unlimited/unspecified),
   * zone (7 = living street), wet/rain state, and local hour (0..24).
   * Returns -1 for unsigned service/track roads, 0 for unrestricted Autobahn.
   */
  double effectiveSpeedLimitKmh(RoadClass cls, bool urban, double signedKmh, int zone, bool isWet = false, double localHour = 12.0,
                                bool* outWetApplied = nullptr, bool* outNightApplied = nullptr) const;

  /** True when the given local hour falls in the country's nighttime motorway window (e.g. NL 19:00-06:00). */
  bool isNightMotorwayWindow(double localHour) const;

  /** Format a concise summary of limits and mandatory rules (e.g. "50 / 90 / 120 / 140 km/h · Low beams 24/7"). */
  std::string summaryLine() const;
};

/** Normalize any country string ("pl", "PL", "ru-RU", "poland") to canonical uppercase ISO-2 ("PL", "RU", ...; fallback "DE"). */
std::string normalizeCountryIso(std::string_view raw);

/** Lookup national rules by ISO-2 code (case-insensitive; unknown codes cleanly fall back to "DE"). */
const CountryRules& countryRulesFor(std::string_view iso);

/** True if the ISO-2 code is explicitly registered in the multi-country rules table. */
bool isSupportedCountry(std::string_view iso);

/** All supported countries in deterministic order. */
const std::vector<CountryRules>& allCountryRules();

/** Convert km/h to nearest standard posted mph sign value (for GB / US signage). */
int kmhToPostedMph(double kmh);

/** Best-effort ISO-2 country inference from map/region metadata (region id, region country field, world meta name). */
std::string inferCountryFromMeta(std::string_view regionCountry, std::string_view regionId, std::string_view metaName);

}  // namespace fs
