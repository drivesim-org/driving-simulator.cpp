// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2 (not in 1.7.7; the world editor, docs/EDITOR.md 5.8 "Petrol prices"): a station's price of a
 * fuel as a patch sets it.  Whoever knows the patches sets `fixedPriceHook`; svc::priceAt asks it
 * before today's prices and the typical ones – so the price sign, the pump and the map all say it.
 *
 * (In a header of its own: world/services.h is read by nearly everything of the game.)
 */
#pragma once

#include <functional>
#include <optional>
#include <string>

namespace fs::svc {

/** The price set for a fuel at the station `osm` at (x, z) – NaN where the place is not known –, none: nobody set one.  Null: nobody says. */
std::function<std::optional<double>(const std::string& osm, double x, double z, const std::string& fuel)>& fixedPriceHook();

}  // namespace fs::svc
