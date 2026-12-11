// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 10): 3D visual vehicle tuning kit mounted cleanly onto PlayerCar
 * (works on BOTH procedural CarExterior and experimental 3D Blender GLB models such as
 * VW Passat B5 GP, Golf IV, Bora, Polo III):
 *  - Rear spoiler (sport trunk lip or tall carbon-fiber GT wing)
 *  - Widebody fender flares + aggressive side skirts + front splitter
 *  - Rear venturi diffuser with vertical aero strakes
 *  - Large sport exhaust (big single cannon, twin sport, or authentic Passat W8 quad chrome)
 *  - Low-profile 18" multi-spoke sport alloys + red brake calipers (synced to wheels)
 *  - Visual coilover ride-height drop
 */
#pragma once

#include <array>
#include <memory>
#include <vector>

#include "engine/engine.h"
#include "sim/vehicle/tuning.h"

namespace fs {

class PlayerCar;
struct CarVisualState;

class TuningKitRig {
 public:
  const std::shared_ptr<Group> root = make<Group>();

  TuningKitRig();
  ~TuningKitRig();

  /** Attach & rebuild 3D tuning visual parts for `car` with dimensions (length, width, height, wheelbase, track, wheelRadius). */
  void apply(PlayerCar* car, const TuningSpec& spec);

  /** Sync sport alloy wheels & ride-height visuals per frame. */
  void update(const CarVisualState& s);

  /** Number of visible tuning attachments (for tests). */
  size_t activePartCount() const { return activeParts_; }
  const TuningSpec& current() const { return spec_; }

 private:
  void rebuild();
  void restoreCarState(PlayerCar* target);

  PlayerCar* car_ = nullptr;
  TuningSpec spec_;
  std::vector<std::shared_ptr<Group>> sportWheels_;
  std::vector<std::shared_ptr<Group>> sportWheelSpinners_;
  std::array<double, 4> wheelRestX_{0, 0, 0, 0};
  std::array<double, 4> wheelRestZ_{0, 0, 0, 0};
  std::array<double, 4> wheelRestR_{0.316, 0.316, 0.316, 0.316};
  bool builtForExp_ = false;
  uint64_t builtExpBuildId_ = 0;
  size_t activeParts_ = 0;
};

}  // namespace fs
