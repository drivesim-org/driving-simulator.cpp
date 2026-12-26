// SPDX-License-Identifier: AGPL-3.0-only
/**
 * @file src/sim/vehicle/carmodels.h
 * @brief Catalog of late-1990s/early-2000s European passenger cars and panel vans
 *        with datasheet dimensions, traffic weights, and synthesized `VehicleSpec`s.
 *
 * Role in the simulator call graph:
 *  - `src/game/vehicles.cpp` (`carModelDef`) wraps each catalog entry as a
 *    selectable class-B player vehicle, building runtime specs via `carModelSpec()`.
 *  - `src/sim/traffic.cpp` assigns AI traffic vehicles a `style = CAR_MODEL_STYLE + idx`,
 *    weighted by `CarModel::traffic`.
 *  - `src/render/carshapes.cpp` and `src/render/actors.cpp` consume exact exterior
 *    measures (`length`, `width`, `height`, `wheelbase`, `track`, `wheelRadius`,
 *    `tyreWidth`, `frontOverhang`, `tail`) to generate procedural 3D meshes.
 *  - `src/ui/stage.cpp`, `src/ui/carousel.cpp`, and `src/ui/hud_menu.cpp` expose
 *    model and engine-power selection to the player.
 */
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "physics/vehicle/types.h"

namespace fs {

/**
 * Static geometric, visual-class, traffic-distribution, and baseline physics
 * descriptor for one real-world inspired passenger car or light van.
 */
struct CarModel {
  /** Stable ASCII identifier persisted in settings, traffic styles, and tests (e.g. `"golf4"`, `"e39"`). */
  std::string id;
  /** Language-independent display name (e.g. `"VW Golf IV"`). */
  std::string name;
  /** Production era represented by the procedural body shape (e.g. `"1997–2003"`). */
  std::string years;
  /** Rear body silhouette code consumed by `render/carBody.h` (`0` = hatchback, `1` = estate/van, `2` = saloon). */
  int tail = 0;
  /** Overall exterior dimensions from manufacturer datasheets (m). */
  double length = 0;
  double width = 0;
  double height = 0;
  /** Axle-to-axle wheelbase (m). */
  double wheelbase = 0;
  /** Mean of front and rear track widths (m). */
  double track = 0;
  /** Loaded/nominal tyre rolling radius (m). */
  double wheelRadius = 0;
  /** Nominal tyre section width (m; used for wheel inertia scaling and mesh extrusion). */
  double tyreWidth = 0;
  /** Longitudinal distance from front bumper tip to front axle centreline (m). */
  double frontOverhang = 0;
  /** Synthesized baseline manual-gearbox `VehicleSpec` for the default engine (`power`). */
  VehicleSpec spec;
  /** Selectable factory engine ratings in metric horsepower (PS). */
  std::vector<double> powers;
  /** Default engine power rating in PS corresponding to `spec`. */
  double power = 0;
  /** Relative spawn weight in AI road traffic (`0` excludes the model from traffic). */
  double traffic = 0;
};

/**
 * Returns the immutable, fixed-order catalog of all passenger car models.
 *
 * Ordering is ABI-stable within a build because `sim/traffic.h` encodes traffic
 * styles as `CAR_MODEL_STYLE + index` and `render/carshapes.cpp` caches procedural
 * geometry by index.
 */
const std::vector<CarModel>& carModels();

/** Looks up a model by exact ASCII `id`, returning `nullptr` if not found. */
const CarModel* findCarModel(std::string_view id);

/** Returns the zero-based index of `id` in `carModels()`, or `-1` if absent. */
int carModelIndex(std::string_view id);

/**
 * Produces a runnable `VehicleSpec` for model `m` configured with the requested
 * transmission (`"manual"`, `"assist"` auto-clutch, or `"automatic"` torque
 * converter at `0.87` driveline efficiency) and engine rating (`power` in PS,
 * validated via `carModelPower()` and scaled via `atPower()`).
 */
VehicleSpec carModelSpec(const CarModel& m, const std::string& transmission, double power);

/**
 * Resolves the effective engine power (PS) for model `m`: returns `asked` if it
 * matches one of `m.powers`, otherwise falls back to `m.power`.
 */
double carModelPower(const CarModel& m, double asked);

}  // namespace fs
