// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 2): Editor operations for placeable vehicles (k = "veh") with openable doors,
 * trailer tarp states, cargo placement (trunk/cabin/hood/roof/bed), and one-click placement of
 * seated / crouched / peeking pedestrians inside or beside a vehicle.
 */
#pragma once

#include <optional>
#include <string>

#include "editor/editor.h"
#include "patch/placedped.h"
#include "patch/placedveh.h"

namespace fs::ed {

std::optional<patch::PlacedVehSpec> placedVehOf(const Thing& thing);

bool placeVeh(Editor& ed, double x, double z, double yaw, const patch::PlacedVehSpec& spec);

bool setPlacedVeh(Editor& ed, const Thing& thing, const patch::PlacedVehSpec& spec);

/** Place a pedestrian anchored relative to `vehThing` (`spot`: "seat_fl", "seat_fr", "van_bay", "peek_win", "peek_hood"). */
bool placePedAtVeh(Editor& ed, const Thing& vehThing, const std::string& spot, const std::string& pose);

}  // namespace fs::ed
