// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6 lane cars: the bodies of the real cars of issue #9 (sim/vehicle/carmodels.h) – each the lofted shell of
 * render/carBody.h in the car's own measures and with its own shape (BodyShape): where its windscreen and roof
 * begin and end, its belt line, its bonnet and boot, how upright its flanks are, and its lamps and grille.  Our own
 * procedural geometry; no badges, no logos.  Built of the same parts as every car (docs/VEHICLE-PARTS.md): merged by
 * material, drawn with fewer parts far off.
 */
#pragma once

#include <string_view>

#include "render/carBody.h"

namespace fs {

/** the shape of the model with this id (null: none) */
const BodyShape* carShape(std::string_view id);

/** the measures and shape of the model at this index of carModels() (null: none) – they live as long as the program */
const CarDims* carModelDims(int index);

/** … of the model with this id (null: none) */
const CarDims* carModelDims(std::string_view id);

}  // namespace fs
