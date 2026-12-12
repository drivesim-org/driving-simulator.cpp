// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Decoupled editor/patch hook accessors (`fixedPriceHook`, `priceOffsetHook`,
 * `stationSellsHook`, `stationSignHook`) allowing world-editor patches to override fuel
 * station prices, cent offsets, available fuel lists, and price-sign poses without making
 * `world/services.h` depend on `patch/`.
 *
 * Pipeline role & callers (5 source files + 4 tests):
 * - Hooks are bound by `game/game.cpp`, `game/game_editor.cpp`, and `game/serviceworld.cpp`,
 *   and consulted by `world/services.cpp::priceAt()` and `render/services.cpp` so price totems,
 *   pump displays, and map tooltips always reflect identical editor overrides.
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
