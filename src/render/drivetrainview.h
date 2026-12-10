// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.7.0: Live 3D Engine & Gearbox Cutaway PiP Window.
 *
 * Active when `settings.experimentalModels` is enabled. Renders a dedicated cutaway 3D scene
 * into a corner viewport of the main canvas (zero extra GL contexts) showing:
 *  - 4-cylinder engine block with live slider-crank pistons, connecting rods, 1-3-4-2 combustion
 *    flashes, crankshaft and half-speed camshaft;
 *  - Manual / clutch-assist gearbox: flywheel, axially separating clutch disc, pressure plate and
 *    throwout bearing when the clutch disengages, spinning input/lay/output shafts, and sliding
 *    synchronizer sleeves (1-2, 3-4, 5-6, R) highlighting the active torque path;
 *  - Automatic gearbox: torque converter impeller / turbine / stator slip & lockup, planetary
 *    sun / carrier / ring gearset, and clamping friction bands (P / R / N / D1..D6).
 *
 * Three visibility modes (`settings.drivetrainView`):
 *  - "shift": automatically appears during clutch use or gear changes (+ smooth hold)
 *  - "always": continuously shown (toggleable via hotkey F4)
 *  - "never": hidden (cycle modes via Shift+F4 or F6)
 */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "engine/engine.h"
#include "engine/gltf.h"
#include "engine/renderer.h"

namespace fs {

/** Live mechanical state fed from the player's vehicle each frame. */
struct DrivetrainState {
  double rpm = 800;
  double idleRpm = 800;
  double limiterRpm = 6000;
  /** 0 = closed, 1 = full throttle */
  double throttle = 0;
  /** 0 = engaged (pedal up), 1 = fully disengaged (pedal down) */
  double clutch = 0;
  /** manual: -1 R, 0 N, 1..6; automatic: -2 P, -1 R, 0 N, 1..6 (active forward gear) */
  int gear = 0;
  /** automatic selector: -2 P, -1 R, 0 N, 1 D */
  int selector = 0;
  bool automatic = false;
  bool engineRunning = true;
  /** vehicle ground speed (m/s) for output-shaft / turbine speed */
  double speed = 0;
  /** current gear ratio (>0, 0 in N/P) */
  double gearRatio = 0;
  /** true when torque converter lockup clutch is closed */
  bool converterLocked = false;
};

class DrivetrainView {
 public:
  DrivetrainView();
  ~DrivetrainView();
  DrivetrainView(const DrivetrainView&) = delete;
  DrivetrainView& operator=(const DrivetrainView&) = delete;

  /**
   * Step kinematics, visibility fade and optional GLB upgrade.
   * `mode`: "shift" | "always" | "never"
   * `enabled`: true only when experimentalModels is on and the vehicle has an engine/gearbox.
   */
  void update(const DrivetrainState& s, double dt, const std::string& mode, bool enabled);

  /** True when the cutaway viewport should be rendered this frame (opacity > 0.01). */
  bool visible() const { return alpha_ > 0.01; }

  /** Current visibility alpha (0..1) for synchronized HUD frame/caption styling. */
  double alpha() const { return alpha_; }

  /** True while a shift or clutch actuation is actively in progress (for tests & UI badge). */
  bool shifting() const { return shiftTimer_ > 0.0 || lastState_.clutch > 0.12; }

  /** Previous and target gear during an active shift (for HUD caption e.g. "2 -> 3"). */
  int prevGear() const { return prevGear_; }
  int curGear() const { return curGear_; }

  /** True if the sculpted Blender GLB cutaway is loaded (false = built-in 3D procedural cutaway). */
  bool usingGlb() const { return usingGlb_; }

  /** Render the 3D cutaway scene into a corner viewport on the active screen framebuffer. */
  void render(Renderer& renderer, int screenW, int screenH, int x, int y, int w, int h);

  /** Inspect scene root (for unit tests). */
  const std::shared_ptr<Scene>& scene() const { return scene_; }

 private:
  void ensureModel(bool automatic);
  void buildProcedural(bool automatic);
  void bindNodes(const gltf::BuiltHierarchy& h, bool automatic);
  void poseManual(const DrivetrainState& s, double dt);
  void poseAuto(const DrivetrainState& s, double dt);

  std::shared_ptr<Scene> scene_ = make<Scene>();
  std::shared_ptr<Camera> cam_ = perspectiveCamera(34.0, 1.5, 0.1, 20.0);
  std::shared_ptr<Group> modelHolder_ = make<Group>();

  bool builtForAuto_ = false;
  bool hasModel_ = false;
  bool usingGlb_ = false;
  uint64_t streamVer_ = 0;

  // Named articulated pivots (populated from either GLB hierarchy or procedural fallback)
  std::shared_ptr<Group> crankshaft_;
  std::shared_ptr<Group> camshaft_;
  std::array<std::shared_ptr<Group>, 4> pistons_;
  std::array<std::shared_ptr<Group>, 4> rods_;
  std::array<MaterialPtr, 4> glowMats_;

  // Manual gearbox nodes
  std::shared_ptr<Group> flywheel_;
  std::shared_ptr<Group> clutchDisc_;
  std::shared_ptr<Group> pressurePlate_;
  std::shared_ptr<Group> throwoutBearing_;
  std::shared_ptr<Group> inputShaft_;
  std::shared_ptr<Group> layShaft_;
  std::shared_ptr<Group> outputShaft_;
  std::shared_ptr<Group> synchro12_;
  std::shared_ptr<Group> synchro34_;
  std::shared_ptr<Group> synchro56_;
  std::shared_ptr<Group> synchroR_;
  MaterialPtr clutchGlowMat_;
  std::array<MaterialPtr, 4> synchroMats_;
  double clutchDiscBaseZ_ = 0;
  double pressureBaseZ_ = 0;
  double bearingBaseZ_ = 0;
  std::array<double, 4> synchroBaseZ_{0, 0, 0, 0};

  // Automatic gearbox nodes
  std::shared_ptr<Group> impeller_;
  std::shared_ptr<Group> turbine_;
  std::shared_ptr<Group> stator_;
  std::shared_ptr<Group> sunGear_;
  std::shared_ptr<Group> carrier_;
  std::shared_ptr<Group> ringGear_;
  std::array<MaterialPtr, 3> bandMats_;
  MaterialPtr fluidMat_;

  // Kinematic angles & smoothed transitions
  double crankAngle_ = 0;
  double inputAngle_ = 0;
  double layAngle_ = 0;
  double outputAngle_ = 0;
  double turbineAngle_ = 0;
  double sunAngle_ = 0;
  double carrierAngle_ = 0;
  double ringAngle_ = 0;
  double clutchSmooth_ = 0;
  std::array<double, 4> synchroPos_{0, 0, 0, 0};

  // Visibility & shift detection
  int curGear_ = 0;
  int prevGear_ = 0;
  int lastSelector_ = 0;
  double shiftTimer_ = 0;
  double alpha_ = 0;
  double time_ = 0;
  DrivetrainState lastState_;
};

}  // namespace fs
