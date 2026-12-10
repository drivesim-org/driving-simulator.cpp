// SPDX-License-Identifier: AGPL-3.0-only
#include "render/carshapes.h"

#include <memory>
#include <vector>

#include "sim/vehicle/carmodels.h"

namespace fs {

namespace {

using Lamp = BodyShape::Lamp;

/**
 * The shapes, by the model's id.  Read off the real cars' proportions (side view, front and rear view) – heights in
 * metres, lengths along the car from its axles; the lamps sit on the flat nose and tail faces of the shell, each
 * within the face's outline at its height (tests/carmodels_test.cpp checks that), the lettering strips below them.
 */
std::vector<BodyShape> build() {
  std::vector<BodyShape> out;
  // ---- part F: Volkswagen and Audi --------------------------------------------------------------------------
  // Golf IV: a low belt, a thick C pillar ending over the rear axle, a fairly upright tailgate; wide headlamps with
  // the slim grille between them, horizontal tail lamps on the corners
  out.push_back({.id = "golf4", .belt = 0.635, .cowl = 0.30, .screen = 0.80, .roofRear = 0.10, .tailTop = 0.52, .bootRise = 0.02, .nose0 = 0.68, .nose1 = 0.74,
                 .nose2 = 0.80, .bonnet = 0.86, .noseW = 0.88, .tailW = 0.86, .tailDrop = 0.1, .crease = 0.62, .roofW = 1.0, .faceLamps = true,
                 .head = {0.34, 0.11, 0.56, 0.615}, .blink = {0.05, 0.09, 0.80, 0.615}, .tail = {0.30, 0.13, 0.64, 0.76}, .tailBlink = {0.08, 0.06, 0.36, 0.76},
                 .reverse = {0.08, 0.05, 0.36, 0.68}, .grille = {0.56, 0.08, 0, 0.625}, .letterFront = {0.36, 0.5}, .letterRear = {0.40, 0.56}});
  // Golf IV Variant: the Golf's front, the roof running on to an almost upright tailgate
  out.push_back({.id = "golf4v", .belt = 0.635, .cowl = 0.30, .screen = 0.80, .roofRear = 0.68, .tailTop = 0.90, .bootRise = 0.02, .nose0 = 0.68, .nose1 = 0.74,
                 .nose2 = 0.80, .bonnet = 0.86, .noseW = 0.88, .tailW = 0.86, .tailDrop = 0.1, .crease = 0.62, .roofW = 1.0, .faceLamps = true,
                 .head = {0.34, 0.11, 0.56, 0.615}, .blink = {0.05, 0.09, 0.80, 0.615}, .tail = {0.26, 0.14, 0.68, 0.78}, .tailBlink = {0.08, 0.06, 0.40, 0.78},
                 .reverse = {0.08, 0.05, 0.40, 0.70}, .grille = {0.56, 0.08, 0, 0.625}, .letterFront = {0.36, 0.5}, .letterRear = {0.40, 0.58}});
  // Bora: the Golf's cabin with a high boot of its own, its own nose with a wider grille
  out.push_back({.id = "bora", .belt = 0.64, .cowl = 0.30, .screen = 0.82, .roofRear = -0.02, .tailTop = 0.40, .bootRise = 0.07, .nose0 = 0.68, .nose1 = 0.74,
                 .nose2 = 0.80, .bonnet = 0.855, .noseW = 0.88, .tailW = 0.86, .tailDrop = 0.1, .crease = 0.62, .roofW = 1.0, .faceLamps = true,
                 .head = {0.34, 0.10, 0.57, 0.62}, .blink = {0.05, 0.08, 0.80, 0.62}, .tail = {0.34, 0.12, 0.64, 0.80}, .tailBlink = {0.08, 0.06, 0.36, 0.80},
                 .reverse = {0.08, 0.05, 0.36, 0.72}, .grille = {0.62, 0.09, 0, 0.615}, .letterFront = {0.36, 0.5}, .letterRear = {0.42, 0.6}});
  // Polo III: short and upright, the tailgate nearly vertical with tall tail lamps beside it, square headlamps
  out.push_back({.id = "polo3", .belt = 0.63, .cowl = 0.28, .screen = 0.74, .roofRear = 0.27, .tailTop = 0.44, .bootRise = 0.02, .nose0 = 0.70, .nose1 = 0.75,
                 .nose2 = 0.81, .bonnet = 0.85, .noseW = 0.9, .tailW = 0.9, .tailDrop = 0.06, .crease = 0.6, .roofW = 1.04, .faceLamps = true,
                 .head = {0.30, 0.13, 0.60, 0.62}, .blink = {0.06, 0.10, 0.84, 0.61}, .tail = {0.15, 0.24, 0.78, 0.71}, .tailBlink = {0.12, 0.05, 0.78, 0.555},
                 .reverse = {0.08, 0.05, 0.55, 0.70}, .grille = {0.44, 0.10, 0, 0.62}, .letterFront = {0.36, 0.5}, .letterRear = {0.38, 0.52}});
  // Lupo: small and round, a long raked windscreen, the round twin headlamps, round tail lamps
  out.push_back({.id = "lupo", .belt = 0.615, .cowl = 0.24, .screen = 0.84, .roofRear = 0.20, .tailTop = 0.35, .bootRise = 0.02, .nose0 = 0.67, .nose1 = 0.74,
                 .nose2 = 0.81, .bonnet = 0.85, .noseW = 0.88, .tailW = 0.84, .tailDrop = 0.08, .crease = 0.6, .roofW = 0.98, .faceLamps = true,
                 .head = {0.22, 0.17, 0.60, 0.58}, .blink = {0.05, 0.05, 0.82, 0.50}, .tail = {0.18, 0.16, 0.70, 0.74}, .tailBlink = {0.06, 0.05, 0.70, 0.63},
                 .reverse = {0.06, 0.05, 0.45, 0.74}, .grille = {0.30, 0.07, 0, 0.60}, .letterFront = {0.34, 0.46}, .letterRear = {0.38, 0.54}});
  // T4 (long nose of 1996): a van – the short bonnet, the windscreen just behind the front axle, upright flanks, a
  // vertical tailgate; big square headlamps with the grille across, tall tail lamps in the lower corners
  out.push_back({.id = "t4", .belt = 0.545, .cowl = 0.10, .screen = 0.62, .roofRear = 0.64, .tailTop = 0.78, .bootRise = 0.0, .nose0 = 0.93, .nose1 = 0.98,
                 .nose2 = 1.01, .bonnet = 1.02, .noseW = 0.93, .tailW = 0.95, .tailDrop = 0.04, .crease = 0.78, .roofW = 1.22, .faceLamps = true,
                 .head = {0.34, 0.17, 0.60, 0.82}, .blink = {0.07, 0.15, 0.86, 0.82}, .tail = {0.17, 0.26, 0.84, 0.76}, .tailBlink = {0.17, 0.08, 0.84, 0.94},
                 .reverse = {0.15, 0.05, 0.84, 0.59}, .grille = {0.70, 0.14, 0, 0.82}, .letterFront = {0.40, 0.60}, .letterRear = {0.38, 0.54}});
  // Sharan: a one-box people carrier – the bonnet running into a long windscreen, high flanks, an upright tailgate
  out.push_back({.id = "sharan", .belt = 0.56, .cowl = 0.16, .screen = 0.98, .roofRear = 0.62, .tailTop = 0.74, .bootRise = 0.0, .nose0 = 0.72, .nose1 = 0.79,
                 .nose2 = 0.85, .bonnet = 0.91, .noseW = 0.9, .tailW = 0.92, .tailDrop = 0.06, .crease = 0.70, .roofW = 1.12, .faceLamps = true,
                 .head = {0.38, 0.13, 0.58, 0.63}, .blink = {0.06, 0.10, 0.83, 0.62}, .tail = {0.20, 0.26, 0.78, 0.74}, .tailBlink = {0.20, 0.05, 0.78, 0.565},
                 .reverse = {0.08, 0.05, 0.50, 0.74}, .grille = {0.56, 0.09, 0, 0.64}, .letterFront = {0.36, 0.5}, .letterRear = {0.36, 0.52}});
  // A3: the Golf's platform, a more raked windscreen and rear window; the Audi grille of the time standing low and
  // tall between angular headlamps (no rings: no badges), wide tail lamps
  out.push_back({.id = "a3", .belt = 0.64, .cowl = 0.30, .screen = 0.86, .roofRear = 0.04, .tailTop = 0.50, .bootRise = 0.02, .nose0 = 0.67, .nose1 = 0.73,
                 .nose2 = 0.79, .bonnet = 0.85, .noseW = 0.86, .tailW = 0.86, .tailDrop = 0.1, .crease = 0.61, .roofW = 0.98, .faceLamps = true,
                 .head = {0.36, 0.09, 0.58, 0.61}, .blink = {0.05, 0.07, 0.80, 0.60}, .tail = {0.34, 0.12, 0.62, 0.76}, .tailBlink = {0.08, 0.05, 0.34, 0.78},
                 .reverse = {0.08, 0.05, 0.34, 0.71}, .grille = {0.46, 0.15, 0, 0.545}, .letterFront = {0.33, 0.45}, .letterRear = {0.40, 0.56}});
  // A4 (B5) saloon: long front overhang, a low flat roof, a short high boot; narrow headlamps, the tall grille, wide
  // tail lamps across the boot's corners
  out.push_back({.id = "a4", .belt = 0.64, .cowl = 0.36, .screen = 0.88, .roofRear = -0.10, .tailTop = 0.42, .bootRise = 0.07, .nose0 = 0.66, .nose1 = 0.72,
                 .nose2 = 0.78, .bonnet = 0.84, .noseW = 0.86, .tailW = 0.88, .tailDrop = 0.1, .crease = 0.61, .roofW = 0.98, .faceLamps = true,
                 .head = {0.38, 0.085, 0.57, 0.60}, .blink = {0.05, 0.07, 0.81, 0.60}, .tail = {0.40, 0.12, 0.62, 0.80}, .tailBlink = {0.08, 0.05, 0.30, 0.80},
                 .reverse = {0.08, 0.05, 0.30, 0.73}, .grille = {0.44, 0.15, 0, 0.54}, .letterFront = {0.33, 0.45}, .letterRear = {0.42, 0.62}});
  // A4 Avant: the saloon's front, the roof falling a little to a raked tailgate
  out.push_back({.id = "a4avant", .belt = 0.64, .cowl = 0.36, .screen = 0.88, .roofRear = 0.58, .tailTop = 0.82, .bootRise = 0.02, .nose0 = 0.66, .nose1 = 0.72,
                 .nose2 = 0.78, .bonnet = 0.84, .noseW = 0.86, .tailW = 0.86, .tailDrop = 0.08, .crease = 0.61, .roofW = 0.98, .faceLamps = true,
                 .head = {0.38, 0.085, 0.57, 0.60}, .blink = {0.05, 0.07, 0.81, 0.60}, .tail = {0.30, 0.12, 0.66, 0.76}, .tailBlink = {0.08, 0.05, 0.36, 0.76},
                 .reverse = {0.08, 0.05, 0.36, 0.69}, .grille = {0.44, 0.15, 0, 0.54}, .letterFront = {0.33, 0.45}, .letterRear = {0.40, 0.58}});
  // --- part G: lane cars, part 2 (BMW, Mercedes, Opel) ---
  return out;
}

const std::vector<BodyShape>& shapes() {
  static const std::vector<BodyShape>* all = new std::vector<BodyShape>(build());
  return *all;
}

}  // namespace

const BodyShape* carShape(std::string_view id) {
  for (const BodyShape& s : shapes())
    if (id == s.id) return &s;
  return nullptr;
}

const CarDims* carModelDims(int index) {
  static const std::vector<std::unique_ptr<CarDims>>* all = [] {
    auto* v = new std::vector<std::unique_ptr<CarDims>>();
    for (const CarModel& m : carModels()) {
      v->push_back(std::make_unique<CarDims>(CarDims{.length = m.length,
                                                     .width = m.width,
                                                     .height = m.height,
                                                     .wheelbase = m.wheelbase,
                                                     .track = m.track,
                                                     .wheelRadius = m.wheelRadius,
                                                     .tyreWidth = m.tyreWidth,
                                                     .frontOverhang = m.frontOverhang,
                                                     .tail = m.tail,
                                                     .shape = carShape(m.id)}));
    }
    return v;
  }();
  return index >= 0 && static_cast<size_t>(index) < all->size() ? (*all)[static_cast<size_t>(index)].get() : nullptr;
}

const CarDims* carModelDims(std::string_view id) { return carModelDims(carModelIndex(id)); }

}  // namespace fs
