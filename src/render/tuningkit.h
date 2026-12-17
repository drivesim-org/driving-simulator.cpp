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
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "platform/canvas.h"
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
  /** Incremented on every rebuild(): VehicleDamageRig uses the tagged root name (`tuning:kit:<rev>`) to re-capture kit meshes. */
  uint64_t rebuildRev() const { return rebuildRev_; }
  /** 3.0.x: 3D instrument cluster & bumper state queries (useful for Cockpit/Garage/Tests). */
  bool cluster3dMounted() const { return cluster3dMounted_; }
  const std::string& mountedClusterId() const { return mountedClusterId_; }
  size_t clusterShiftLedCount() const { return clusterShiftLeds_.size(); }
  bool bumperMounted(bool front) const { return front ? bumperFrontMounted_ : bumperRearMounted_; }
  const std::string& mountedBumperId(bool front) const { return front ? mountedBumperFrontId_ : mountedBumperRearId_; }
  /** 3.0.x: PDC sensor centers (car-root local space) extracted from the mounted front/rear bumper GLB (`pdc_ring_rubber`). */
  const std::vector<Vector3>& bumperPdcSensors(bool front) const { return front ? frontPdcSensors_ : rearPdcSensors_; }
  size_t bumperPdcSensorCount(bool front) const { return bumperPdcSensors(front).size(); }
  ObjectPtr clusterNeedle(const std::string& name) const;
  TexturePtr clusterMfdTexture() const { return mfdTex_; }

 private:
  void rebuild();
  void restoreCarState(PlayerCar* target);
  void restoreWheelWidening();
  void applyBrakeGlow();
  /** Animate 3D cluster needles, live MFD telemetry canvas, and RPM ShiftLEDs. */
  void updateCluster3d(const CarVisualState& s);
  void drawClusterMfd(const CarVisualState& s);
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
  /** GLB wheel hub pivots visually widened for a widebody kit (stock wheels, no low-profile swap). */
  std::array<std::weak_ptr<Group>, 4> wheelPivotNodes_{};
  std::array<double, 4> wheelPivotRestX_{0, 0, 0, 0};
  bool wheelPivotsShifted_ = false;
  /** Procedural wheels pushed outward for a widebody kit. */
  bool procWheelsShifted_ = false;
  uint64_t rebuildRev_ = 0;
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
  /** 3.0.x: 3D GLB instrument cluster live telemetry rig */
  bool cluster3dMounted_ = false;
  std::string mountedClusterId_;
  ObjectPtr cluster3dRoot_;
  ObjectPtr needleRpm_;
  ObjectPtr needleSpeed_;
  ObjectPtr needleTemp_;
  ObjectPtr needleFuel_;
  std::vector<MaterialPtr> clusterShiftLeds_;
  std::unique_ptr<Canvas> mfdCanvas_;
  TexturePtr mfdTex_;
  int mfdW_ = 0;
  int mfdH_ = 0;
  int lastMfdSpeed_ = -999;
  int lastMfdRpm100_ = -999;
  int lastMfdGear_ = -999;
  int lastMfdFlags_ = -999;
  /** 3.0.x: 3D GLB front/rear bumpers & dynamic paint sync */
  bool bumperFrontMounted_ = false;
  bool bumperRearMounted_ = false;
  std::string mountedBumperFrontId_;
  std::string mountedBumperRearId_;
  std::vector<MaterialPtr> bumperPaintMats_;
  std::vector<Vector3> frontPdcSensors_;
  std::vector<Vector3> rearPdcSensors_;
};

}  // namespace fs
