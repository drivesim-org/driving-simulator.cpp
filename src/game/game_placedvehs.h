// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 2): Runtime 3D rendering of editor-placed vehicles (`TileObject::k == "veh"`)
 * with openable doors (FL/FR/RL/RR/hood/trunk including Kastenwagen sliding door), removable
 * trailer tarps, and 3D cargo items placed in the trunk, cabin, van/trailer bed, or on hood/roof.
 */
#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/engine.h"
#include "patch/placedveh.h"
#include "render/car.h"
#include "render/fleet.h"
#include "render/tiles.h"

namespace fs {

class Game;

struct PlacedVehInstance {
  double x = 0, y = 0, z = 0, yaw = 0;
  patch::PlacedVehSpec spec;
  std::shared_ptr<Group> holder = make<Group>();
  std::unique_ptr<PlayerCar> car;
  std::unique_ptr<CarTrailerModel> trailer;
  std::shared_ptr<Group> cargoGroup = make<Group>();
  std::vector<double> doorState{0, 0, 0, 0, 0, 0};
};

struct PlacedVehState {
  std::shared_ptr<Group> root = make<Group>();
  std::unordered_map<std::string, std::vector<std::unique_ptr<PlacedVehInstance>>> byTile;
  bool addedToScene = false;
  PlacedVehState();
};

/** Build a 3D cargo prop group (box, crate, suitcase, pallet, barrel, luggage) for tests and placed vehicles. */
std::shared_ptr<Group> makePlacedCargoMesh(const std::string& kind);

PlacedVehState& placedVehs(Game& g);
void placedVehsTile(Game& g, LoadedTile& tile, bool loaded);
void placedVehsFrame(Game& g, double dt, double now);

}  // namespace fs
