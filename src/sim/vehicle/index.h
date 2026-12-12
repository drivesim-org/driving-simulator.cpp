// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/sim/vehicle/index.ts @ v1.7.7
/**
 * @file src/sim/vehicle/index.h
 * @brief Umbrella convenience header for the core rigid-body vehicle physics API.
 *
 * Re-exports the public value types (`types.h`), baseline vehicle specs (`spec.h`),
 * and 6-DOF vehicle integrator (`vehicle.h`). Included by gameplay loops
 * (`src/game/game.cpp`, `game_drive.cpp`, `game_watch.cpp`, `game_transit.cpp`,
 * `vehicles.cpp`) and coupled simulation modules (`src/sim/trailer.h`,
 * `semitrailer.h`, `semiauto.h`, `autodriver.h`).
 */
#pragma once

#include "sim/vehicle/spec.h"
#include "sim/vehicle/types.h"
#include "sim/vehicle/vehicle.h"
