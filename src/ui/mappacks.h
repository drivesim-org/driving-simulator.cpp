// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/mappacks.ts @ v1.7.7
/**
 * The settings' part for the map: the site's map, or one loaded by hand from
 * files and stored in this device (world/mappack.h) – choosing one, loading
 * one (the files of a release: map.tar or all its parts map.tar.00, .01, …),
 * removing one, and how much room they take.  Another map takes effect when
 * the game is loaded again: a button does that.
 */
#pragma once

#include <functional>
#include <string>

#include "game/settings.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs {

/** where the maps are to be had (2.0: the original's repository is drivesim-org/driving-simulator.ts) */
inline const char* const MAP_RELEASES_URL = "https://github.com/drivesim-org/driving-simulator.ts/releases";

dom::El mapPackSettings(Settings& s, std::function<std::string(const std::string& key, const TrParams& vars)> t, const std::string& locale);

}  // namespace fs
