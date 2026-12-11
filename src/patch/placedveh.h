// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 2): Placeable vehicles with openable doors, trailer tarp state, and
 * cargo items placed inside the trunk, cabin, trailer/van bed, or on the hood/roof.
 *
 * Encoded compactly in `TileObject::p` (with `k == "veh"`) using the exact same
 * TileObject serialization, undo/redo, cross-tile move, pick, and compaction pipeline
 * as garages and placed pedestrians — zero binary schema churn.
 */
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "world/tilefmt.h"

namespace fs::patch {

struct PlacedCargoItem {
  /** 'trunk' | 'cabin' | 'hood' | 'roof' | 'bed' */
  std::string slot = "trunk";
  /** 'box' | 'crate' | 'suitcase' | 'pallet' | 'barrel' | 'luggage' */
  std::string kind = "box";

  bool operator==(const PlacedCargoItem&) const = default;
};

struct PlacedVehSpec {
  /** 'passat_b5_gp' | 'passat_b5' | 'golf4' | 'bora' | 'polo3' | 't4' | 'kastenwagen' | 'compact' | 'trailer' */
  std::string model = "passat_b5_gp";
  /** exterior paint RGB hex (default: Candy White) */
  int paint = 0xf4f4f0;
  /** 6-bit door-open mask: bit 0=FL, 1=FR (sliding on vans), 2=RL, 3=RR, 4=hood, 5=trunk/rear/tailgate */
  uint32_t doors = 0;
  /** trailer tarp mode (0 = full, 1 = partial, 2 = removed open flatbed) */
  int tarp = 0;
  /** cargo items mounted in trunk, cabin, van/trailer bed, or on hood/roof */
  std::vector<PlacedCargoItem> cargo;
};

inline bool isPlacedVeh(const TileObject& o) { return o.k == "veh"; }

PlacedVehSpec placedVehFrom(const std::string& p);
std::string placedVehText(const PlacedVehSpec& s);

const std::vector<std::string>& placedVehModels();
const std::vector<std::string>& placedCargoSlots();
const std::vector<std::string>& placedCargoKinds();

/** Local axis-aligned bounds [minX, minY, minZ, maxX, maxY, maxZ] for editor picking & clearance. */
std::array<double, 6> placedVehBounds(const PlacedVehSpec& s);

/** Local (x, y, z) anchor for placing cargo at `slot` on `model` (stack index `stackIdx` offsets neatly). */
std::array<double, 3> placedVehCargoAnchor(const std::string& model, const std::string& slot, int stackIdx = 0);

/** Local (x, y, z, yaw) anchor for placing a person relative to a vehicle (`seat_fl`, `seat_fr`, `seat_rl`, `van_bay`, `peek_win`, `peek_hood`). */
std::array<double, 4> placedVehPersonAnchor(const std::string& model, const std::string& spot);

}  // namespace fs::patch
