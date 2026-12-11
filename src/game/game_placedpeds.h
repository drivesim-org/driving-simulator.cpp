// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Runtime simulation and rendering of editor-placed pedestrians (2.8.0 – patch/placedped.h):
 * - Tracks `TileObject`s of kind 'ped' per loaded tile (updated live on retile/undo/redo);
 * - Drives fixed-pose, periodic-pose, and strictly zone-bounded autonomous pedestrians;
 * - Renders via a dedicated `PeopleRenderer` attached to the world scene (automatically using
 *   realistic 3D European human models when `experimentalModels` is ON, or procedural fallback).
 */
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "patch/placedped.h"
#include "render/people.h"
#include "render/tiles.h"

namespace fs {

class Game;

struct PlacedPedRuntime {
  double homeX = 0, homeY = 0, homeZ = 0, homeYaw = 0;
  patch::PlacedPedSpec spec;
  // Live state for zone-mode & scripted timeline pedestrians
  double x = 0, y = 0, z = 0, yaw = 0;
  double targetX = 0, targetZ = 0;
  double walked = 0.0;
  double pauseTimer = 0.0;
  bool walking = false;
  size_t tlStep = 0;
  double tlHold = 0.0;
  uint32_t rng = 1;
};

struct PlacedPedState {
  PeopleRenderer people{160};
  std::unordered_map<std::string, std::vector<PlacedPedRuntime>> byTile;
  bool addedToScene = false;
  PlacedPedState();
};

/** Build a single PersonPose from a PlacedPedRuntime at simulation time `now` (exported for deterministic unit tests). */
PersonPose evaluatePlacedPed(PlacedPedRuntime& rt, double dt, double now, const std::function<double(double, double)>& heightAt = nullptr);

PlacedPedState& placedPeds(Game& g);
void placedPedsTile(Game& g, LoadedTile& tile, bool loaded);
void placedPedsFrame(Game& g, double dt, double now);

}  // namespace fs
