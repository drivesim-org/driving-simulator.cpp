// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.x: models of parts to swap in on the player's car (tuning) – each a GLB of its own under game_assets/:
 *
 *  - steering wheels, `steering_wheels/<id>.glb` (`tuningSteeringWheels()`): the wheels modelled for the game's cars
 *    (driving-simulator.blend, models/steering_wheels/…/<car>_wheel_assembly.blend), each exported as its
 *    `SteeringWheel_Pivot` subtree alone – rim, spokes, airbag pad, badge – in the pivot's own frame.  A car model's own
 *    wheel hangs on its node `SteeringWheel_Pivot` (built the same way), so a swapped wheel goes under that node as it
 *    is and turns with it;
 *  - bumpers, `bumpers/<car>_<id>_front.glb` / `…_rear.glb` (`tuningBumpers()`; none modelled yet), in the space of
 *    the car model's holder.
 *
 * render/tuningkit.cpp hides the stock part and mounts the copy.  Loaded on first use – from the local game_assets
 * folders on a computer, fetched beside the page in the browser – and kept; `version()` goes up when one has come
 * (or failed), so the tuning kit can rebuild.
 */
#pragma once

#include <cstdint>
#include <string>

#include "engine/engine.h"

namespace fs::partmodel {

/** Goes up each time a part's model has come (or failed for good). */
uint64_t version();

/**
 * A new copy of the model at `file` (relative to game_assets/: meshes sharing the loaded model's geometry and
 * textures), or null while it is still coming (the load is started) or when there is none.
 * When `cloneMaterials` is true, each mesh gets its own cloned Material so callers may tint `body_paint`,
 * bind a live MFD canvas texture, or animate ShiftLED emissives without mutating the cached prototype.
 */
ObjectPtr instance(const std::string& file, bool cloneMaterials = false);

/** Whether the model at `file` was asked for and could not be had. */
bool failed(const std::string& file);

}  // namespace fs::partmodel
