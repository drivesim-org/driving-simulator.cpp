// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2 (not in 1.7.7; the world editor, docs/EDITOR.md 5.8 "Petrol prices"): a station's price of a
 * fuel as a patch sets it.  Whoever knows the patches sets `fixedPriceHook`; svc::priceAt asks it
 * before today's prices and the typical ones – so the price sign, the pump and the map all say it.
 *
 * (In a header of its own: world/services.h is read by nearly everything of the game.)
 */
#pragma once

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace fs::svc {

/** The price set for a fuel at the station `osm` at (x, z) – NaN where the place is not known –, none: nobody set one.  Null: nobody says. */
std::function<std::optional<double>(const std::string& osm, double x, double z, const std::string& fuel)>& fixedPriceHook();

// --- 2.6 lane x: an offset from the price a station would have ("always 3 ct above"); what a station sells ---
/** What a patch adds to the price a fuel would have at the station without it (today's real one, else the typical one): euros, 0 nothing.  Null: nobody says. */
std::function<double(const std::string& osm, double x, double z, const std::string& fuel)>& priceOffsetHook();
/** What a patch says the station sells (none: what the map says).  Null: nobody says. */
std::function<std::optional<std::vector<std::string>>(const std::string& osm, double x, double z)>& stationSellsHook();
/** What the station sells: what a patch says, else `ownList` (the map's). */
inline std::vector<std::string> sellsAt(const std::string& osm, double x, double z, const std::vector<std::string>& ownList) {
  if (const auto& hook = stationSellsHook())
    if (std::optional<std::vector<std::string>> set = hook(osm, x, z)) return *set;
  return ownList;
}
// --- 2.6 lane x: end ---

// --- 2.6.x lane editor: the price sign moved ---
/** Where a patch puts the station's price sign (x, z, yaw; none: where the map has it).  Null: nobody says. */
std::function<std::optional<std::array<double, 3>>(const std::string& osm, double x, double z)>& stationSignHook();
/** Where the price sign stands: where a patch put it, else `own` (the map's). */
inline std::optional<std::array<double, 3>> signAt(const std::string& osm, double x, double z, const std::optional<std::array<double, 3>>& own) {
  if (const auto& hook = stationSignHook())
    if (std::optional<std::array<double, 3>> moved = hook(osm, x, z)) return moved;
  return own;
}
// --- 2.6.x lane editor: end ---

}  // namespace fs::svc
