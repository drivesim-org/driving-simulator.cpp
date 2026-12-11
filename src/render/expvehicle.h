// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.7.0: Unified experimental 3D Blender vehicle & machinery rig overlay (`ExpVehicleRig`).
 *
 * When `settings.experimentalModels` is enabled, any vehicle, trailer, crane, tram, bus,
 * forklift, motorcycle, aircraft, or roadworks machine attaches an `ExpVehicleRig` to its
 * scene root. Until its progressive GLB (`LOD2 -> LOD1 -> LOD0`) finishes streaming, the
 * existing procedural vehicle remains visible so startup is instant and zero functionality
 * is ever lost. Once loaded, the rig hides the procedural exterior while preserving mirrors,
 * physics, cameras, seats, boarding, cargo loading, and live satellite minimap textures.
 */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "engine/gltf.h"
#include "render/vehiclestream.h"

namespace fs {

namespace expvehicle {
/** Global runtime switch synchronized with `settings.experimentalModels`. */
void setEnabled(bool on);
bool enabled();
}  // namespace expvehicle

struct ExpCranePose {
  double slew = 0;
  double luff = 0;
  double tele = 0;
  double trolley = 0;
  double inner = 0;
  double outer = 0;
  double ext = 0;
  std::array<double, 4> beams{0, 0, 0, 0};
  std::array<double, 4> jacks{0, 0, 0, 0};
  double anemometer = 0;
};

class ExpVehicleRig {
 public:
  const std::shared_ptr<Group> holder = make<Group>();

  ExpVehicleRig();
  ~ExpVehicleRig();
  ExpVehicleRig(const ExpVehicleRig&) = delete;
  ExpVehicleRig& operator=(const ExpVehicleRig&) = delete;

  /**
   * Ensure `assetId` is loaded/upgraded to `wanted` LOD from `VehicleStream`.
   * Returns true if a 3D GLB is active in `holder` (caller may hide its procedural exterior).
   * If `paintColor >= 0`, applies that hex color to recolorable paint materials.
   * If `targetLWH` is non-null (`{length, width, height}`), scales gently if model scale differs > 15%.
   */
  bool sync(const std::string& assetId, ModelLod wanted, int paintColor = -1, const std::array<double, 3>* targetLWH = nullptr);

  /** Hide and detach any loaded GLB (when experimentalModels is toggled off). */
  void clear();

  bool active() const { return loaded_ && holder->visible; }
  ModelLod activeLod() const { return activeLod_; }
  const std::string& assetId() const { return assetId_; }

  /** Update body paint color on cloned Paint material(s). */
  void setPaint(int hex);

  /** Animate road wheels: `steer` (rad, + right), `spin` (rad), `y` (hub height), `restWheelY` (static wheel radius). */
  void setWheels(const std::vector<double>& steer, const std::vector<double>& spin, const std::vector<double>& y = {}, double restWheelY = 0.0);

  /** Animate cockpit steering wheel (+ clockwise/right). */
  void setSteeringWheel(double angleRad);

  /** Update 3D lamp emissives & visible lenses/glows (headlights, tail/brake, reverse, left/right blinkers). */
  void setLamps(bool low, bool high, bool brake, bool reverse, bool left, bool right);

  /** Update German emergency lightbar alternating flashers & roof STOP POLIZEI sign. */
  void setEmergencyFlash(bool on, double time, bool stopSign = false);

  /** Open/close all 6 car openings: {fl, fr, rl, rr, bonnet, boot} in [0..1]. */
  void setCarOpenings(const std::vector<double>& values);

  /** Open/close truck/trailer 270-degree rear doors or drop tailgate in [0..1]. */
  void setRearDoors(double open);

  /** Extend/retract semi-trailer landing legs (0 = up, 1 = down). */
  void setLandingLegs(double down);

  /** Animate bus doors [0..1] and wheelchair ramp [0..1]. */
  void setBusDoors(double open, double ramp = 0.0);

  /** Animate tram sliding doors [0..1] and pantograph raise [0..1]. */
  void setTramState(double doorsOpen, double pantoUp);

  /** Animate crane joints (mobile, loader, or tower crane). */
  void setCraneState(const std::string& type, const ExpCranePose& p);

  /** Animate forklift duplex mast, tilt, side-shift, and forks. */
  void setForkliftState(double lift, double tilt, double sideShift, double steer, double wheelSpin);

  /** Animate light aircraft propeller & control surfaces. */
  void setPlaneState(double propAngle, double flapsDeg, double aileron, double elevator, double rudder);

  /** Map live satellite minimap texture onto the GLB dashboard `NavScreen` / `mfd_screen` mesh (if present). */
  void bindNavScreen(const TexturePtr& liveTex, bool live);

  /** Map live animated instrument cluster (`DashboardPanel`) onto the GLB `gauge_cluster` (if present). */
  void bindCluster(const TexturePtr& clusterTex);

  /** Clickable mesh for `ScreenTap` raycasting on the GLB's built-in dashboard display (null if GLB has none). */
  Object3D* navScreenMesh() const { return navOverlayMesh_ ? navOverlayMesh_.get() : nullptr; }

  /** True if the GLB has its own live-bound instrument cluster overlay. */
  bool hasClusterOverlay() const { return clusterOverlayMesh_ != nullptr; }

  /** Apply cockpit see-through opacity (0.2..1.0) to non-instrument interior/body materials. */
  void setOpacity(double opacity);

  /** Lookup an arbitrary named node in the instantiated GLB (for tests & specialized hooks). */
  std::shared_ptr<Group> node(const std::string& name) const;

 private:
  void bindPivots();
  void applyPaint();

  std::string assetId_;
  ModelLod activeLod_ = ModelLod::Far;
  bool loaded_ = false;
  uint64_t seenVer_ = 0;
  int paintHex_ = -1;
  bool hasNavBound_ = false;
  double rootScale_ = 1.0;
  double rootOffsetY_ = 0.0;
  std::array<double, 6> localBox_{0, 0, 0, 0, 0, 0};

  gltf::BuiltHierarchy inst_;
  std::vector<MaterialPtr> paintMats_;
  std::vector<MaterialPtr> headMats_;
  std::vector<MaterialPtr> tailMats_;
  std::vector<MaterialPtr> reverseMats_;
  std::vector<MaterialPtr> blinkLMats_;
  std::vector<MaterialPtr> blinkRMats_;
  std::vector<MaterialPtr> blueLMats_;
  std::vector<MaterialPtr> blueRMats_;
  MaterialPtr navScreenMat_;
  std::shared_ptr<Mesh> navOverlayMesh_;
  std::shared_ptr<Mesh> clusterOverlayMesh_;
  std::shared_ptr<Mesh> hazardBtnMesh_;
  MaterialPtr hazardBtnMat_;

  // Flush 3D exterior lamp overlays (visible in daylight & night across LOD0/LOD1/LOD2)
  std::shared_ptr<Group> lampOverlayGroup_;
  std::vector<ObjectPtr> blinkLObjs_;
  std::vector<ObjectPtr> blinkRObjs_;
  std::vector<ObjectPtr> reverseObjs_;
  std::vector<ObjectPtr> tailObjs_;
  std::vector<ObjectPtr> brakeObjs_;
  MaterialPtr tailOverlayMat_;
  MaterialPtr tailHaloMat_;
  MaterialPtr brakeOverlayMat_;
  MaterialPtr brakeHaloMat_;

  // Cached pivot groups and their rest transforms
  struct Pivot {
    std::shared_ptr<Group> g;
    Vector3 basePos;
    Quaternion baseQuat;
    bool ok() const { return g != nullptr; }
  };
  Pivot grab(const std::string& name) const;
  Pivot grabAny(std::initializer_list<const char*> names) const;

  Pivot doorFL_, doorFR_, doorRL_, doorRR_, hood_, trunk_;
  Pivot rearDoorL_, rearDoorR_, tailgate_, landingLegs_;
  Pivot steerFL_, steerFR_;
  std::vector<Pivot> hubWheels_;
  std::vector<Pivot> spinWheels_;
  Pivot steeringWheel_, navScreen_;
  Pivot stopSign_;
  std::vector<Pivot> busDoors_;
  Pivot busRamp_;
  std::vector<Pivot> tramDoorsL_, tramDoorsR_;
  Pivot pantograph_;
  Pivot turret_, boom_, innerBoom_, outerBoom_, trolley_, hook_, anemometer_;
  std::vector<Pivot> boomExts_;
  std::vector<Pivot> outriggers_, jacks_;
  Pivot mast_, innerMast_, forks_;
  Pivot propeller_, flapL_, flapR_, aileronL_, aileronR_, elevator_, rudder_;
};

}  // namespace fs
