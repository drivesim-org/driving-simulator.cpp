// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/cyclist.ts @ v1.7.7
/**
 * A person on a bicycle, from a few simple shapes: the wheels turn, the legs
 * pedal, and after a fall bicycle and rider lie on their side.
 *
 * Local frame as for the cars: −z is forwards, y is up, the origin lies on
 * the ground under the middle of the bicycle.
 *
 * (The class CyclistModel of the original is the interface render/actors.h declares – its tests
 * stand in for it; this is the model itself.  `makeCyclistModel` is what the traffic's drawing
 * makes – unless a test sets `CyclistModel::create`.)
 */
#pragma once

#include <memory>
#include <vector>

#include "engine/engine.h"
#include "render/actors.h"
#include "render/car.h"
#include "render/fleet.h"

namespace fs {

/** `new CyclistModel(colour)` */
std::unique_ptr<CyclistModel> makeCyclistModel(int colour);

/**
 * Playable 3D bicycle / e-bike with rider (`VehicleModel`).
 * Features steerable fork/handlebar, rolling spoked wheels, pedaling cranks and IK legs,
 * arms tracking the steered grips, banking lean, white LED headlight + red brake lamp,
 * and an e-bike down-tube battery pack + handlebar display when `electric` is true.
 */
class PlayerBicycle final : public VehicleModel {
 public:
  const double gaze = 0.24;
  const bool electric;

  explicit PlayerBicycle(bool electric = false);
  ~PlayerBicycle() override = default;

  void setCabinOpacity(double opacity) override;
  void setLean(double angle);
  void setRider(bool on);
  double leaning() const;
  void update(const CarVisualState& s, double dt, double now) override;

 private:
  const std::shared_ptr<Group> body_ = make<Group>();
  const std::shared_ptr<Group> front_ = make<Group>();
  const std::shared_ptr<Group> frontWheel_ = make<Group>();
  const std::shared_ptr<Group> rearWheel_ = make<Group>();
  const std::shared_ptr<Group> cranks_ = make<Group>();
  const std::shared_ptr<Group> riderGroup_ = make<Group>();
  const std::shared_ptr<Group> headGroup_ = make<Group>();
  std::shared_ptr<Mesh> arms_[2];
  std::shared_ptr<Mesh> thighs_[2];
  std::shared_ptr<Mesh> shins_[2];
  std::shared_ptr<Mesh> shoes_[2];
  MaterialPtr tailMat_;
  MaterialPtr headLampMat_;
  Vector3 steerAxis_{0, 1, 0};
  double rake_ = 0.24;
  double lean_ = 0;
  double leanDrawn_ = 0;
  double pedalPhase_ = 0;
  double wheelRoll_ = 0;
  double still_ = 1.0;
  bool riderOn_ = true;
  double cabinOpacity_ = 1.0;
};

}  // namespace fs
