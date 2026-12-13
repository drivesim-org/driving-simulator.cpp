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
#include "render/emblem.h"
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

  /** Sync sport alloy wheels, brake thermal glow & ride-height visuals per frame. */
  void update(const CarVisualState& s);

  /** Optional direct thermal glow override (0..1, e.g. synced from RacingSession hot brake telemetry or showcase). */
  void setBrakeHeat(double heat01);
  double brakeHeat() const { return brakeHeat_; }

  /** Number of visible tuning attachments (for tests). */
  size_t activePartCount() const { return activeParts_; }
  const TuningSpec& current() const { return spec_; }
  const EmblemRig& emblemRig() const { return emblemRig_; }

 private:
  void rebuild();
  void restoreCarState(PlayerCar* target);
  void applyBrakeGlow();
  /** take the parts hung on the model's own pivots (the trunk lid) off them again, give the model its stock exhaust back */
  void detachPivotParts();
  /** hide a stock part of the model for a swapped one (shown again by detachPivotParts) */
  void hideStock(const ObjectPtr& o);

  PlayerCar* car_ = nullptr;
  TuningSpec spec_;
  std::vector<std::shared_ptr<Group>> sportWheels_;
  std::vector<std::shared_ptr<Group>> sportWheelSpinners_;
  std::vector<MaterialPtr> rotorGlowMats_;
  std::array<double, 4> wheelRestX_{0, 0, 0, 0};
  std::array<double, 4> wheelRestZ_{0, 0, 0, 0};
  std::array<double, 4> wheelRestR_{0.316, 0.316, 0.316, 0.316};
  double brakeHeat_ = 0.0;
  bool builtForExp_ = false;
  uint64_t builtExpBuildId_ = 0;
  size_t activeParts_ = 0;
  EmblemRig emblemRig_;
  /** parts hung on the model's pivots (not under `root`: root->clear() does not reach them) */
  std::vector<ObjectPtr> onPivots_;
  /** the model's exhaust meshes trimmed for a tuned exhaust, with the geometry they had */
  std::vector<std::pair<std::weak_ptr<Mesh>, GeometryPtr>> stockExhaust_;
  /** the model's stock parts hidden for swapped ones (steering wheel, bumpers), with whether they were visible */
  std::vector<std::pair<std::weak_ptr<Object3D>, bool>> hiddenStock_;
  /** partmodel::version() when last built: a part model that came since makes update() rebuild */
  uint64_t builtPartVer_ = 0;
  /** a part's model was asked for at the last build and had not come yet */
  bool partPending_ = false;
  /** a swapped steering wheel hangs on the model's pivot */
  bool wheelMounted_ = false;
};

}  // namespace fs
