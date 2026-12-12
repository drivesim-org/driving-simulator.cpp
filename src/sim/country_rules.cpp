// SPDX-License-Identifier: AGPL-3.0-only
#include "sim/country_rules.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_map>

namespace fs {

namespace {

std::string upperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (const char ch : s) {
    out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
  }
  return out;
}

std::vector<CountryRules> buildTable() {
  std::vector<CountryRules> list;
  list.reserve(18);

  // 1. Germany (DE) — StVO
  {
    CountryRules r;
    r.iso = "DE";
    r.name = "Deutschland";
    r.trafficCode = "StVO";
    r.urbanKmh = 50.0;
    r.ruralKmh = 100.0;
    r.expresswayKmh = 100.0;
    r.motorwayKmh = 0.0;  // Unrestricted Autobahn (advisory 130 km/h)
    r.advisoryMotorwayKmh = 130.0;
    r.livingStreetKmh = 7.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = false;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.flashingGreen = false;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::German,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#1b5fa8",
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#f6d417",
        .primaryRoadInk = "#111111",
        .townEntryBg = "#f6d417",
        .townEntryBorder = "#111111",
        .townEntryInk = "#111111",
        .townHasSkyline = false,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "D",
    };
    list.push_back(r);
  }

  // 2. Poland (PL) — Prawo o ruchu drogowym (PoRD)
  {
    CountryRules r;
    r.iso = "PL";
    r.name = "Polska";
    r.trafficCode = "PoRD";
    r.urbanKmh = 50.0;
    r.ruralKmh = 90.0;
    r.expresswayKmh = 120.0;
    r.motorwayKmh = 140.0;
    r.advisoryMotorwayKmh = 140.0;
    r.livingStreetKmh = 20.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = true;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.flashingGreen = false;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::Polish,
        .warningFill = "#ffd000",  // Unmistakably vivid Polish yellow A-1..A-34 triangles
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#1b5fa8",     // Blue Autostrada (A1/A2/A4)
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#007a3d",  // Green Droga ekspresowa (S) / national
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#007a3d",    // Green E-17a town entry + white D-42 skyline strip
        .townEntryBorder = "#ffffff",
        .townEntryInk = "#ffffff",
        .townHasSkyline = true,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",  // Blue D-6 crosswalk
        .plateCode = "PL",
    };
    list.push_back(r);
  }

  // 3. Czechia (CZ) — Zakon o silnicnim provozu (ZSP)
  {
    CountryRules r;
    r.iso = "CZ";
    r.name = "Cesko";
    r.trafficCode = "ZSP";
    r.urbanKmh = 50.0;
    r.ruralKmh = 90.0;
    r.expresswayKmh = 110.0;
    r.motorwayKmh = 130.0;
    r.advisoryMotorwayKmh = 130.0;
    r.livingStreetKmh = 20.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = true;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.flashingGreen = false;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::AlpineGreen,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#007a3d",  // Green Dalnice motorway signs
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#1b5fa8",
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#ffffff",  // White IS 12a town sign
        .townEntryBorder = "#111111",
        .townEntryInk = "#111111",
        .townHasSkyline = true,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "CZ",
    };
    list.push_back(r);
  }

  // 4. Slovakia (SK) — Zakon o cestnej premavke (ZCP)
  {
    CountryRules r;
    r.iso = "SK";
    r.name = "Slovensko";
    r.trafficCode = "ZCP";
    r.urbanKmh = 50.0;
    r.ruralKmh = 90.0;
    r.expresswayKmh = 130.0;
    r.motorwayKmh = 130.0;
    r.advisoryMotorwayKmh = 130.0;
    r.livingStreetKmh = 20.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = true;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.flashingGreen = false;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::AlpineGreen,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#007a3d",  // Green Dialnica
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#1b5fa8",
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#ffffff",
        .townEntryBorder = "#111111",
        .townEntryInk = "#111111",
        .townHasSkyline = true,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "SK",
    };
    list.push_back(r);
  }

  // 5. Austria (AT) — StVO AT (notably uses flashing green 4x / 3.0 s!)
  {
    CountryRules r;
    r.iso = "AT";
    r.name = "Oesterreich";
    r.trafficCode = "StVO AT";
    r.urbanKmh = 50.0;
    r.ruralKmh = 100.0;
    r.expresswayKmh = 100.0;
    r.motorwayKmh = 130.0;
    r.advisoryMotorwayKmh = 130.0;
    r.livingStreetKmh = 10.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = false;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.flashingGreen = true;
    r.flashingGreenSecs = 3.0;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::BeneluxNordic,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#1b5fa8",  // Blue Autobahn
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#1b5fa8",
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#ffffff",      // White Ortsgebiet with distinctive blue border
        .townEntryBorder = "#1b5fa8",
        .townEntryInk = "#111111",
        .townHasSkyline = false,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "A",
    };
    list.push_back(r);
  }

  // 6. Switzerland (CH) — SVG / VRV (strict +3 km/h tolerance, green motorways, 24/7 lights)
  {
    CountryRules r;
    r.iso = "CH";
    r.name = "Schweiz";
    r.trafficCode = "SVG/VRV";
    r.urbanKmh = 50.0;
    r.ruralKmh = 80.0;
    r.expresswayKmh = 100.0;
    r.motorwayKmh = 120.0;
    r.advisoryMotorwayKmh = 120.0;
    r.livingStreetKmh = 20.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = true;
    r.speedToleranceKmh = 3.0;  // Strict Swiss enforcement
    r.speedWarningKmh = 0.0;
    r.flashingGreen = false;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::AlpineGreen,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#007a3d",     // Green Swiss Autobahn / Autoroute
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#1b5fa8",  // Blue Hauptstrasse
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#1b5fa8",    // Blue main-road Swiss Ortstafel (white text)
        .townEntryBorder = "#ffffff",
        .townEntryInk = "#ffffff",
        .townHasSkyline = false,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "CH",
    };
    list.push_back(r);
  }

  // 7. France (FR) — Code de la route (130 dry / 110 rain motorway, no Red+Amber, CEDEZ LE PASSAGE, RAPPEL)
  {
    CountryRules r;
    r.iso = "FR";
    r.name = "France";
    r.trafficCode = "Code de la route";
    r.urbanKmh = 50.0;
    r.ruralKmh = 80.0;
    r.expresswayKmh = 110.0;
    r.motorwayKmh = 130.0;
    r.advisoryMotorwayKmh = 130.0;
    r.motorwayRainKmh = 110.0;    // Rain override on Autoroute!
    r.expresswayRainKmh = 100.0;  // Rain override on dual-carriageway Voie Express!
    r.livingStreetKmh = 20.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = false;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.flashingGreen = false;
    r.hasRedAmber = false;  // Direct Red -> Green!
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::French,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#1b5fa8",     // Blue Autoroute
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#007a3d",  // Green Route Nationale
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#ffffff",    // White town sign with red border (EB10)
        .townEntryBorder = "#c1121c",
        .townEntryInk = "#111111",
        .townHasSkyline = false,
        .yieldText = "C\xC3\x89""DEZ LE PASSAGE",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = true,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "F",
    };
    list.push_back(r);
  }

  // 8. Netherlands (NL) — RVV 1990 (100 day / 130 night 19:00-06:00 motorway, no Red+Amber)
  {
    CountryRules r;
    r.iso = "NL";
    r.name = "Nederland";
    r.trafficCode = "RVV 1990";
    r.urbanKmh = 50.0;
    r.ruralKmh = 80.0;
    r.expresswayKmh = 100.0;
    r.motorwayKmh = 100.0;
    r.advisoryMotorwayKmh = 100.0;
    r.hasNightMotorwayLimit = true;
    r.motorwayNightKmh = 130.0;
    r.nightLimitStartHour = 19.0;
    r.nightLimitEndHour = 6.0;
    r.livingStreetKmh = 15.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = false;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.flashingGreen = false;
    r.hasRedAmber = false;  // Direct Red -> Green!
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::BeneluxNordic,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#1b5fa8",
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#1b5fa8",
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#1b5fa8",  // Blue Bebouwde kom (H1)
        .townEntryBorder = "#ffffff",
        .townEntryInk = "#ffffff",
        .townHasSkyline = false,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "NL",
    };
    list.push_back(r);
  }

  // 9. Belgium (BE) — Code de la route BE (no Red+Amber)
  {
    CountryRules r;
    r.iso = "BE";
    r.name = "Belgique";
    r.trafficCode = "Code de la route BE";
    r.urbanKmh = 50.0;
    r.ruralKmh = 90.0;
    r.expresswayKmh = 120.0;
    r.motorwayKmh = 120.0;
    r.advisoryMotorwayKmh = 120.0;
    r.livingStreetKmh = 20.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = false;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.flashingGreen = false;
    r.hasRedAmber = false;  // Direct Red -> Green!
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::BeneluxNordic,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#007a3d",
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#1b5fa8",
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#ffffff",
        .townEntryBorder = "#111111",
        .townEntryInk = "#111111",
        .townHasSkyline = true,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "B",
    };
    list.push_back(r);
  }

  // 10. Denmark (DK) — Faerdselsloven (24/7 lights, green motorways)
  {
    CountryRules r;
    r.iso = "DK";
    r.name = "Danmark";
    r.trafficCode = "Faerdselsloven";
    r.urbanKmh = 50.0;
    r.ruralKmh = 80.0;
    r.expresswayKmh = 80.0;
    r.motorwayKmh = 130.0;
    r.advisoryMotorwayKmh = 130.0;
    r.livingStreetKmh = 15.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = true;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.flashingGreen = false;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::BeneluxNordic,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#007a3d",
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#f6d417",
        .primaryRoadInk = "#111111",
        .townEntryBg = "#ffffff",
        .townEntryBorder = "#111111",
        .townEntryInk = "#111111",
        .townHasSkyline = true,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "DK",
    };
    list.push_back(r);
  }

  // 11. Lithuania (LT) — KET (24/7 lights, flashing green, green motorways)
  {
    CountryRules r;
    r.iso = "LT";
    r.name = "Lietuva";
    r.trafficCode = "KET";
    r.urbanKmh = 50.0;
    r.ruralKmh = 90.0;
    r.expresswayKmh = 110.0;
    r.motorwayKmh = 130.0;
    r.advisoryMotorwayKmh = 130.0;
    r.livingStreetKmh = 20.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = true;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.flashingGreen = true;
    r.flashingGreenSecs = 3.0;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::AlpineGreen,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#007a3d",
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#1b5fa8",
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#ffffff",
        .townEntryBorder = "#111111",
        .townEntryInk = "#111111",
        .townHasSkyline = true,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "LT",
    };
    list.push_back(r);
  }

  // 12. Latvia (LV) — CSN (24/7 lights, flashing green)
  {
    CountryRules r;
    r.iso = "LV";
    r.name = "Latvija";
    r.trafficCode = "CSN";
    r.urbanKmh = 50.0;
    r.ruralKmh = 90.0;
    r.expresswayKmh = 100.0;
    r.motorwayKmh = 110.0;
    r.advisoryMotorwayKmh = 110.0;
    r.livingStreetKmh = 20.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = true;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.flashingGreen = true;
    r.flashingGreenSecs = 3.0;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::AlpineGreen,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#1b5fa8",
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#1b5fa8",
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#ffffff",
        .townEntryBorder = "#111111",
        .townEntryInk = "#111111",
        .townHasSkyline = true,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "LV",
    };
    list.push_back(r);
  }

  // 13. Estonia (EE) — Liiklusseadus (LS) (24/7 lights, flashing green)
  {
    CountryRules r;
    r.iso = "EE";
    r.name = "Eesti";
    r.trafficCode = "LS";
    r.urbanKmh = 50.0;
    r.ruralKmh = 90.0;
    r.expresswayKmh = 110.0;
    r.motorwayKmh = 110.0;
    r.advisoryMotorwayKmh = 110.0;
    r.livingStreetKmh = 20.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = true;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.flashingGreen = true;
    r.flashingGreenSecs = 3.0;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::AlpineGreen,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#1b5fa8",
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#1b5fa8",
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#ffffff",
        .townEntryBorder = "#111111",
        .townEntryInk = "#111111",
        .townHasSkyline = true,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "EST",
    };
    list.push_back(r);
  }

  // 14. Belarus (BY) — PDD RB (GOST signs, 60 urban, 110 motorway, flashing green, daytime lights)
  {
    CountryRules r;
    r.iso = "BY";
    r.name = "Belarus";
    r.trafficCode = "PDD RB";
    r.urbanKmh = 60.0;
    r.ruralKmh = 90.0;
    r.expresswayKmh = 110.0;
    r.motorwayKmh = 110.0;
    r.advisoryMotorwayKmh = 110.0;
    r.livingStreetKmh = 20.0;
    r.schoolZoneKmh = 40.0;
    r.daytimeLightsMandatory = true;
    r.speedToleranceKmh = 10.0;
    r.speedWarningKmh = 5.0;
    r.flashingGreen = true;
    r.flashingGreenSecs = 3.0;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::GostCis,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = true,
        .neonChildrenBorder = true,
        .motorwayBg = "#007a3d",     // Green 5.1 motorway
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#1b5fa8",  // Blue 6.10 highway
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#ffffff",    // White 5.23.1 town entry (black text = 60 km/h)
        .townEntryBorder = "#111111",
        .townEntryInk = "#111111",
        .townHasSkyline = false,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "BY",
    };
    list.push_back(r);
  }

  // 15. Ukraine (UA) — PDR UA (GOST/DSTU signs, 50 urban, 130 motorway, flashing green, +20 tolerance)
  {
    CountryRules r;
    r.iso = "UA";
    r.name = "Ukraine";
    r.trafficCode = "PDR UA";
    r.urbanKmh = 50.0;
    r.ruralKmh = 90.0;
    r.expresswayKmh = 110.0;
    r.motorwayKmh = 130.0;
    r.advisoryMotorwayKmh = 130.0;
    r.livingStreetKmh = 20.0;
    r.schoolZoneKmh = 30.0;
    r.daytimeLightsMandatory = false;
    r.speedToleranceKmh = 20.0;
    r.speedWarningKmh = 5.0;
    r.flashingGreen = true;
    r.flashingGreenSecs = 3.0;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::GostCis,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = true,
        .neonChildrenBorder = true,
        .motorwayBg = "#007a3d",
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#1b5fa8",
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#ffffff",
        .townEntryBorder = "#111111",
        .townEntryInk = "#111111",
        .townHasSkyline = false,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "UA",
    };
    list.push_back(r);
  }

  // 16. Russia (RU) — PDD RF (GOST R 52290: 60/90/110 + 20 yard, +20 buffer w/ +5..+19 hint, 24/7 lights, flashing green, fluorescent yellow-green crosswalk & children borders!)
  {
    CountryRules r;
    r.iso = "RU";
    r.name = "Russia";
    r.trafficCode = "PDD RF";
    r.urbanKmh = 60.0;
    r.ruralKmh = 90.0;
    r.expresswayKmh = 110.0;
    r.motorwayKmh = 110.0;
    r.advisoryMotorwayKmh = 110.0;
    r.livingStreetKmh = 20.0;  // PDD RF 10.2: 20 km/h residential yard (5.21)
    r.schoolZoneKmh = 40.0;
    r.daytimeLightsMandatory = true;  // PDD RF 19.5: low beams / DRL 24/7
    r.speedToleranceKmh = 20.0;       // Non-fined +20 km/h buffer
    r.speedWarningKmh = 5.0;          // Advisory warning between +5..+19 km/h
    r.flashingGreen = true;           // GOST: 3 blinks / 3.0 s flashing green before amber
    r.flashingGreenSecs = 3.0;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::GostCis,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = true,  // Neon fluorescent yellow-green outer frame around 5.19.1
        .neonChildrenBorder = true,   // Neon fluorescent yellow-green outer frame around 1.22
        .motorwayBg = "#007a3d",      // Green 5.1 motorway (M11/M12)
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#1b5fa8",   // Blue 6.10 federal highway (M1/M7/P254)
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#ffffff",     // White 5.23.1 town entry (black text = 60 km/h built-up)
        .townEntryBorder = "#111111",
        .townEntryInk = "#111111",
        .townHasSkyline = false,
        .yieldText = "",
        .yieldTextInside = false,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = false,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "RUS",
    };
    list.push_back(r);
  }

  // 17. United Kingdom (GB) — Highway Code (mph, left-hand traffic, green primary, blue motorway, GIVE WAY)
  {
    CountryRules r;
    r.iso = "GB";
    r.name = "United Kingdom";
    r.trafficCode = "Highway Code";
    r.urbanKmh = 48.0;       // 30 mph
    r.ruralKmh = 97.0;       // 60 mph
    r.expresswayKmh = 113.0; // 70 mph dual carriageway
    r.motorwayKmh = 113.0;   // 70 mph motorway
    r.advisoryMotorwayKmh = 113.0;
    r.livingStreetKmh = 32.0; // 20 mph zone
    r.schoolZoneKmh = 32.0;   // 20 mph
    r.daytimeLightsMandatory = false;
    r.speedToleranceKmh = 5.0;
    r.speedWarningKmh = 0.0;
    r.useMph = true;
    r.leftHandTraffic = true;
    r.priorityToRight = false;
    r.flashingGreen = false;
    r.hasRedAmber = true;
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::British,
        .warningFill = "#ffffff",
        .warningBorder = "#c1121c",
        .warningDiamond = false,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#1b5fa8",     // UK blue motorway
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#00694b",  // UK green primary route (British Racing / Transport green)
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#ffffff",
        .townEntryBorder = "#111111",
        .townEntryInk = "#111111",
        .townHasSkyline = false,
        .yieldText = "GIVE WAY",
        .yieldTextInside = true,
        .speedRectangular = false,
        .speedShowRappel = false,
        .speedInMph = true,
        .crosswalkBg = "#1b5fa8",
        .plateCode = "UK",
    };
    list.push_back(r);
  }

  // 18. United States (US) — MUTCD (mph, yellow diamond warnings, white rectangular SPEED LIMIT, no Red+Amber)
  {
    CountryRules r;
    r.iso = "US";
    r.name = "United States";
    r.trafficCode = "MUTCD";
    r.urbanKmh = 40.0;        // 25 mph
    r.ruralKmh = 89.0;        // 55 mph
    r.expresswayKmh = 105.0;  // 65 mph
    r.motorwayKmh = 113.0;    // 70 mph Interstate
    r.advisoryMotorwayKmh = 113.0;
    r.livingStreetKmh = 24.0; // 15 mph
    r.schoolZoneKmh = 32.0;   // 20 mph
    r.daytimeLightsMandatory = false;
    r.speedToleranceKmh = 8.0;
    r.speedWarningKmh = 0.0;
    r.useMph = true;
    r.leftHandTraffic = false;
    r.priorityToRight = true;
    r.flashingGreen = false;
    r.hasRedAmber = false;  // Direct Red -> Green!
    r.signStyle = CountrySignStyle{
        .family = CountrySignFamily::American,
        .warningFill = "#f6c400",    // MUTCD yellow diamond warnings
        .warningBorder = "#111111",
        .warningDiamond = true,
        .neonCrosswalkBorder = false,
        .neonChildrenBorder = false,
        .motorwayBg = "#006b42",     // MUTCD Interstate green
        .motorwayInk = "#ffffff",
        .primaryRoadBg = "#006b42",
        .primaryRoadInk = "#ffffff",
        .townEntryBg = "#006b42",
        .townEntryBorder = "#ffffff",
        .townEntryInk = "#ffffff",
        .townHasSkyline = false,
        .yieldText = "YIELD",
        .yieldTextInside = true,
        .speedRectangular = true,    // White rectangular SPEED LIMIT plate
        .speedShowRappel = false,
        .speedInMph = true,
        .crosswalkBg = "#f6c400",
        .plateCode = "USA",
    };
    list.push_back(r);
  }

  return list;
}

const std::unordered_map<std::string, size_t>& indexTable() {
  static const std::unordered_map<std::string, size_t> idx = [] {
    std::unordered_map<std::string, size_t> m;
    const auto& all = allCountryRules();
    for (size_t i = 0; i < all.size(); ++i) m[all[i].iso] = i;
    return m;
  }();
  return idx;
}

}  // namespace

const std::vector<CountryRules>& allCountryRules() {
  static const std::vector<CountryRules> table = buildTable();
  return table;
}

std::string normalizeCountryIso(std::string_view raw) {
  if (raw.empty()) return "DE";
  // Trim whitespace.
  while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) raw.remove_prefix(1);
  while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) raw.remove_suffix(1);
  if (raw.empty()) return "DE";

  const std::string up = upperAscii(raw);
  // Direct 2-letter match (including common aliases like UK -> GB).
  if (up == "UK") return "GB";
  if (up == "RUS") return "RU";
  if (up == "USA") return "US";
  if (up == "DEU" || up == "GER") return "DE";
  if (up == "POL") return "PL";
  if (up == "CZE") return "CZ";
  if (up == "SVK") return "SK";
  if (up == "AUT") return "AT";
  if (up == "CHE") return "CH";
  if (up == "FRA") return "FR";
  if (up == "NLD") return "NL";
  if (up == "BEL") return "BE";
  if (up == "DNK") return "DK";
  if (up == "LTU") return "LT";
  if (up == "LVA") return "LV";
  if (up == "EST") return "EE";
  if (up == "BLR") return "BY";
  if (up == "UKR") return "UA";
  if (up == "GBR") return "GB";

  if (indexTable().count(up) > 0) return up;

  // Handle locale-style tags such as "pl-PL" or "ru_RU": take segment after '-'/'_' if 2 letters.
  const size_t sep = up.find_first_of("-_");
  if (sep != std::string::npos && sep + 3 == up.size()) {
    const std::string tail = up.substr(sep + 1);
    if (tail == "UK") return "GB";
    if (indexTable().count(tail) > 0) return tail;
  }

  return "DE";
}

bool isSupportedCountry(std::string_view iso) {
  if (iso.empty()) return false;
  const std::string up = upperAscii(iso);
  if (up == "UK") return true;
  return indexTable().count(up) > 0;
}

const CountryRules& countryRulesFor(std::string_view iso) {
  const std::string norm = normalizeCountryIso(iso);
  const auto& idx = indexTable();
  const auto it = idx.find(norm);
  return allCountryRules()[it != idx.end() ? it->second : 0];
}

bool CountryRules::isNightMotorwayWindow(double localHour) const {
  if (!hasNightMotorwayLimit || !std::isfinite(localHour)) return false;
  double h = std::fmod(localHour, 24.0);
  if (h < 0.0) h += 24.0;
  if (nightLimitStartHour > nightLimitEndHour) {
    // Crosses midnight (e.g. NL 19:00 -> 06:00).
    return h >= nightLimitStartHour || h < nightLimitEndHour;
  }
  return h >= nightLimitStartHour && h < nightLimitEndHour;
}

double CountryRules::defaultSpeedLimitKmh(RoadClass cls, bool urban, bool isWet, double localHour) const {
  if (cls == LIVING_STREET) return livingStreetKmh;
  if (cls >= SERVICE) return -1.0;
  if (cls == MOTORWAY || cls == MOTORWAY_LINK) {
    double lim = motorwayKmh;
    if (hasNightMotorwayLimit && isNightMotorwayWindow(localHour) && motorwayNightKmh > 0.0) {
      lim = motorwayNightKmh;
    }
    if (isWet && motorwayRainKmh > 0.0) {
      lim = (lim <= 0.0) ? motorwayRainKmh : std::min(lim, motorwayRainKmh);
    }
    return lim;
  }
  if ((cls == TRUNK || cls == TRUNK_LINK) && !urban) {
    double lim = expresswayKmh;
    if (isWet && expresswayRainKmh > 0.0) {
      lim = (lim <= 0.0) ? expresswayRainKmh : std::min(lim, expresswayRainKmh);
    }
    return lim;
  }
  return urban ? urbanKmh : ruralKmh;
}

double CountryRules::effectiveSpeedLimitKmh(RoadClass cls, bool urban, double signedKmh, int zone, bool isWet, double localHour,
                                            bool* outWetApplied, bool* outNightApplied) const {
  if (outWetApplied) *outWetApplied = false;
  if (outNightApplied) *outNightApplied = false;

  if (zone == 7 || cls == LIVING_STREET) return livingStreetKmh;
  if (cls >= SERVICE && zone == 0) return -1.0;

  const bool isMotorway = (cls == MOTORWAY || cls == MOTORWAY_LINK);
  const bool isExpressway = (!urban && (cls == TRUNK || cls == TRUNK_LINK));

  double eff = signedKmh;
  if (eff <= 0.0) {
    eff = defaultSpeedLimitKmh(cls, urban, isWet, localHour);
    if (isMotorway && hasNightMotorwayLimit && isNightMotorwayWindow(localHour) && motorwayNightKmh > motorwayKmh) {
      if (outNightApplied) *outNightApplied = true;
    }
    if (isWet && ((isMotorway && motorwayRainKmh > 0.0) || (isExpressway && expresswayRainKmh > 0.0))) {
      if (outWetApplied) *outWetApplied = true;
    }
    return eff;
  }

  // Night / daytime motorway regime (e.g. NL 100 day / 130 night 19:00-06:00).
  if (isMotorway && hasNightMotorwayLimit) {
    const bool night = isNightMotorwayWindow(localHour);
    if (night) {
      if (motorwayNightKmh > 0.0 && std::abs(eff - motorwayKmh) < 1.0) {
        eff = motorwayNightKmh;
        if (outNightApplied) *outNightApplied = true;
      }
    } else if (motorwayKmh > 0.0 && eff > motorwayKmh) {
      eff = motorwayKmh;
    }
  }

  // Wet / rain statutory motorway & expressway cap (e.g. FR 130 -> 110 motorway, 110 -> 100 expressway).
  if (isWet) {
    if (isMotorway && motorwayRainKmh > 0.0 && eff > motorwayRainKmh) {
      eff = motorwayRainKmh;
      if (outWetApplied) *outWetApplied = true;
    } else if (isExpressway && expresswayRainKmh > 0.0 && eff > expresswayRainKmh) {
      eff = expresswayRainKmh;
      if (outWetApplied) *outWetApplied = true;
    }
  }

  return eff;
}

int kmhToPostedMph(double kmh) {
  if (kmh <= 0.0) return 0;
  // Standard posted mph increments (15, 20, 25, 30, 40, 50, 60, 65, 70).
  const double raw = kmh / 1.609344;
  return std::max(5, static_cast<int>(std::lround(raw / 5.0)) * 5);
}

std::string CountryRules::summaryLine() const {
  auto fmtVal = [&](double kmh) -> std::string {
    if (kmh <= 0.0) return "unlim";
    if (useMph) return std::to_string(kmhToPostedMph(kmh));
    return std::to_string(static_cast<int>(std::lround(kmh)));
  };
  std::string s = fmtVal(urbanKmh) + " / " + fmtVal(ruralKmh) + " / ";
  if (std::abs(expresswayKmh - ruralKmh) > 1.0 && std::abs(expresswayKmh - motorwayKmh) > 1.0) {
    s += fmtVal(expresswayKmh) + " / ";
  }
  s += fmtVal(motorwayKmh) + (useMph ? " mph" : " km/h");
  if (hasNightMotorwayLimit && motorwayNightKmh > motorwayKmh) {
    s += " (19-06h " + fmtVal(motorwayNightKmh) + ")";
  }
  if (motorwayRainKmh > 0.0 && motorwayRainKmh < motorwayKmh) {
    s += " (rain " + fmtVal(motorwayRainKmh) + ")";
  }
  if (flashingGreen) s += " · Flashing green";
  if (daytimeLightsMandatory) s += " · Low beams 24/7";
  if (leftHandTraffic) s += " · Keep left";
  return s;
}

std::string inferCountryFromMeta(std::string_view regionCountry, std::string_view regionId, std::string_view metaName) {
  if (!regionCountry.empty() && isSupportedCountry(regionCountry)) {
    return normalizeCountryIso(regionCountry);
  }
  const std::string idLow = upperAscii(regionId);
  const std::string metaUp = upperAscii(metaName);
  const auto hasAny = [&](std::initializer_list<const char*> needles) {
    for (const char* n : needles) {
      if (idLow.find(n) != std::string::npos || metaUp.find(n) != std::string::npos) return true;
    }
    return false;
  };
  if (hasAny({"POLAND", "POLSKA", "WARSAW", "WARSZAWA", "KRAKOW", "GDANSK", "WROCLAW", "POZNAN", "LODZ", "SZCZECIN"})) return "PL";
  if (hasAny({"RUSSIA", "MOSCOW", "MOSKVA", "PETERSBURG", "NOVOSIBIRSK", "YEKATERINBURG", "KAZAN", "OMSK", "VLADIVOSTOK", "IRKUTSK", "SOCHI", "KALININGRAD", "SMOLENSK"})) return "RU";
  if (hasAny({"BELARUS", "MINSK", "BREST", "GRODNO", "GOMEL", "VITEBSK"})) return "BY";
  if (hasAny({"UKRAINE", "KYIV", "KIEV", "LVIV", "ODESA", "KHARKIV", "DNIPRO"})) return "UA";
  if (hasAny({"CZECH", "PRAGUE", "PRAHA", "BRNO", "OSTRAVA", "PLZEN"})) return "CZ";
  if (hasAny({"SLOVAK", "BRATISLAVA", "KOSICE"})) return "SK";
  if (hasAny({"AUSTRIA", "VIENNA", "WIEN", "SALZBURG", "INNSBRUCK", "GRAZ", "LINZ"})) return "AT";
  if (hasAny({"SWITZERLAND", "SCHWEIZ", "SUISSE", "ZURICH", "ZUERICH", "BASEL", "BERN", "GENEVA", "GENEVE", "LAUSANNE"})) return "CH";
  if (hasAny({"FRANCE", "PARIS", "LYON", "MARSEILLE", "STRASBOURG", "LILLE", "BORDEAUX", "TOULOUSE", "NICE"})) return "FR";
  if (hasAny({"NETHERLANDS", "NEDERLAND", "AMSTERDAM", "ROTTERDAM", "UTRECHT", "EINDHOVEN", "HAGUE"})) return "NL";
  if (hasAny({"BELGIUM", "BELGIQUE", "BRUSSELS", "BRUXELLES", "ANTWERP", "GHENT", "LIEGE"})) return "BE";
  if (hasAny({"DENMARK", "DANMARK", "COPENHAGEN", "KOBENHAVN", "AARHUS", "ODENSE"})) return "DK";
  if (hasAny({"LITHUANIA", "VILNIUS", "KAUNAS", "KLAIPEDA"})) return "LT";
  if (hasAny({"LATVIA", "RIGA", "DAUGAVPILS"})) return "LV";
  if (hasAny({"ESTONIA", "TALLINN", "TARTU"})) return "EE";
  if (hasAny({"LONDON", "MANCHESTER", "EDINBURGH", "BIRMINGHAM", "LIVERPOOL", "UNITED KINGDOM", "BRITAIN"})) return "GB";
  if (hasAny({"NEW YORK", "LOS ANGELES", "CHICAGO", "SAN FRANCISCO", "UNITED STATES", "AMERICA"})) return "US";
  return "DE";
}

}  // namespace fs
