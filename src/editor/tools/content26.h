// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The game's content, 2.6.0 (lane x – docs/EDITOR.md 5.8 "Petrol prices", as built 2.6.0): a station's price as an
 * offset from the one it would have ("always 3 ct above" today's or the typical price), and what it sells – both in
 * the station's `price` record (patch/content.h FuelPriceRule::off, ::sells), one step each.
 */
#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"

namespace fs::ed {

/** What is added to the price of a fuel at a station (euros, −2 … 2 to the tenth of a cent; 0: nothing) – one step.  False: it is that already. */
bool setFuelOffset(Editor& ed, const std::string& osm, double x, double z, const std::string& fuel, double euros);
/** What a station sells (the game's fuels; empty: what the map says) – one step.  False: it is that already. */
bool setStationSells(Editor& ed, const std::string& osm, double x, double z, const std::vector<std::string>& fuels);

// --- 2.6.x lane editor ---
/** Where a station's price sign stands (x, z, yaw – within 150 m of the station; none: where the map has it) – one step.  False: it is there already / too far. */
bool setStationSign(Editor& ed, const std::string& osm, double x, double z, std::optional<std::array<double, 3>> sign);
// --- 2.6.x lane editor: end ---

}  // namespace fs::ed
