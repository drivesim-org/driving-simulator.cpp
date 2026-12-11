// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 9): 3D Nürburgring GP + Nordschleife circuit renderer,
 * 5-light start gantry, red/white apex curbs, Karussell concrete dish,
 * grandstands, tire barriers, AI RaceBot 3D cars, and billowing Drift tire smoke!
 */
#pragma once

#include <memory>
#include <vector>

#include "engine/engine.h"
#include "render/car.h"
#include "sim/racing.h"

namespace fs {

class RaceTrackRenderer {
 public:
  const std::shared_ptr<Group> root = make<Group>();

  RaceTrackRenderer();
  ~RaceTrackRenderer();

  /** Build the 3D banked asphalt track, curbs, barriers, grandstands, start gantry & AI bot vehicles. */
  void build(const RacingSession& session);

  /** Update gantry start lights, AI bot transforms/wheels/brakelights, and billowing drift tire smoke. */
  void update(const RacingSession& session, const Vehicle& v, double dt, double now);

  void clear();

 private:
  struct SmokePuff {
    std::shared_ptr<Mesh> mesh;
    Vector3 vel;
    double life = 1.0;
    double maxLife = 1.0;
  };

  std::vector<std::shared_ptr<Mesh>> startLights_;
  std::vector<std::unique_ptr<CarExterior>> botCars_;
  std::vector<SmokePuff> smoke_;
  double smokeAccum_ = 0.0;
  uint32_t rng_ = 0x99b32026u;
};

}  // namespace fs
