// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The cars of the late 1990s (issue #9, Tier 1): their measures and their physics, from the public data of the real
 * cars (dimensions, mass, power, torque, gearing, turning circle).  The bodies are drawn by render/carshapes.h –
 * our own procedural geometry, no meshes or textures from anywhere else, no badges.  A model's name is used only
 * to say which real car is the Vorbild (§ 23 MarkenG; NOTICE.md "Vehicle models").
 *
 * They drive in the traffic (sim/traffic.h: a style of their own each, CAR_MODEL_STYLE + index) and the player can
 * choose one for class B (settings.carModel; game/vehicles.h carModelDef).
 *
 * 2.6.x lane cars (part F: VW and Audi; part G: BMW, Mercedes, Opel).  The VW Passat B5 is not among them: the
 * user models it.
 */
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "sim/vehicle/types.h"

namespace fs {

struct CarModel {
  /** what settings, styles and tests call it (ASCII, stable) */
  std::string id;
  /** the real car it is a replica of, as the game names it – the same in every language (a name) */
  std::string name;
  /** the years it was built in the shape drawn */
  std::string years;
  /** the shape of its tail: 0 hatchback, 1 estate / van, 2 saloon (render/carBody.h CarDims::tail) */
  int tail = 0;
  /** outer measures (m), as the real car's data sheet gives them */
  double length = 0;
  double width = 0;
  double height = 0;
  double wheelbase = 0;
  /** mean of the front and the rear track */
  double track = 0;
  double wheelRadius = 0;
  double tyreWidth = 0;
  /** front bumper to front axle */
  double frontOverhang = 0;
  /** the physics with the engine it comes with, manual gearbox */
  VehicleSpec spec;
  /** the engine powers it was sold with (PS) that one may choose, and the one it comes with */
  std::vector<double> powers;
  double power = 0;
  /** its share of the traffic (relative to the others; 0: never in the traffic) */
  double traffic = 0;
};

/** all of them, in a fixed order (a traffic car's style is CAR_MODEL_STYLE + the index here) */
const std::vector<CarModel>& carModels();

/** the model with this id (null: none) */
const CarModel* findCarModel(std::string_view id);

/** its index in carModels() (−1: none) */
int carModelIndex(std::string_view id);

/** Its physics for a gearbox ('manual' | 'assist' | 'automatic') and an engine power (PS). */
VehicleSpec carModelSpec(const CarModel& m, const std::string& transmission, double power);

/** The power to use: `asked` if the model was sold with it, else the one it comes with. */
double carModelPower(const CarModel& m, double asked);

}  // namespace fs
