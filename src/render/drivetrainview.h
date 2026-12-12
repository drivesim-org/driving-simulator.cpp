// SPDX-License-Identifier: AGPL-3.0-only
/**
 * @file drivetrainview.h
 * Live 3D engine and gearbox cutaway Picture-in-Picture (PiP) renderer
 * (`DrivetrainView` and `DrivetrainState`).
 *
 * Architectural role and caller integration:
 *  - Owned by `Game::drivetrainView` (`src/game/game.h`, constructed in `game.cpp`)
 *    and stepped/rendered in `src/game/game_frame.cpp` immediately AFTER the main
 *    scene pass and windscreen pass whenever `effectiveExperimentalModels(settings)`
 *    is active on drivable engine-equipped vehicles (excluding walkers, aircraft,
 *    trams, and tower cranes).
 *  - Hotkeys in `src/game/game_drive.cpp` toggle/cycle `settings.drivetrainView`
 *    between `"shift"` (auto-reveal on clutch/gear/selector activity with smooth
 *    hold), `"always"`, and `"never"`.
 *  - Shares the main OpenGL context with zero extra render targets: `render()`
 *    draws a private self-lit `Scene` into a scissor-clipped corner viewport
 *    (`200..340 px` wide, `0.62` aspect) on the default framebuffer while setting
 *    `renderer.info.autoReset = false` so the main frame's draw/triangle telemetry
 *    counters are preserved.
 *
 * Hybrid asset loading & mechanical synchronization:
 *  - Asynchronously upgrades from a built-in procedural 3D cutaway to sculpted
 *    Blender GLB cutaways (`"cutaway_manual"` / `"cutaway_auto"`) streamed via
 *    `VehicleStream::get()` (`render/vehiclestream.h`); both share the exact same
 *    named pivot nodes so mechanical animation is seamless.
 *  - Engine block: stroboscopically capped crankshaft rotation (avoiding 60 Hz
 *    aliasing at high RPM), exact inline-4 slider-crank piston/con-rod geometry
 *    (`180 deg` flat-plane throws), half-speed camshaft, and `1-3-4-2` four-stroke
 *    throttle-modulated combustion chamber flashes.
 *  - Manual gearbox: flywheel, axially separating clutch disc / pressure plate /
 *    throwout bearing, blended input/lay/output shaft speeds, and four axially
 *    sliding colour-coded synchronizer collars (`1-2`, `3-4`, `5-6`, `R`).
 *  - Automatic gearbox: torque converter impeller / turbine / stator slip &
 *    lockup glow, planetary sun / 3-planet carrier / ring gearset kinematics
 *    across P / R / N / underdrive / direct / overdrive, and 3 clamping bands.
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

/**
 * Live vehicle mechanical telemetry snapshot passed from `Game` (`game_frame.cpp`)
 * into `DrivetrainView::update()` each frame.
 */
struct DrivetrainState {
  /** Live engine rotational speed (RPM) and spec idle/limiter bounds. */
  double rpm = 800;
  double idleRpm = 800;
  double limiterRpm = 6000;
  /** Accelerator pedal position: `0` = closed, `1` = wide-open throttle (boosts combustion flash). */
  double throttle = 0;
  /** Clutch pedal disengagement: `0` = fully engaged (pedal up), `1` = fully open (pedal down). */
  double clutch = 0;
  /** Active gear: manual `-1` R, `0` N, `1..6`; automatic `-2` P, `-1` R, `0` N, `1..6` (D1..D6). */
  int gear = 0;
  /** Automatic transmission PRND selector (`-2` P, `-1` R, `0` N, `1` D); triggers shift hold on change. */
  int selector = 0;
  /** True for automatic torque-converter/planetary model; false for manual clutch/synchro model. */
  bool automatic = false;
  /** False stops crankshaft rotation and combustion chamber flashes (engine stalled/off). */
  bool engineRunning = true;
  /** Signed vehicle ground speed (m/s) driving output-shaft and torque-converter turbine angular velocity. */
  double speed = 0;
  /** Active gear ratio (`> 0`, or `0` in N/P; falls back to heuristic ratios when omitted). */
  double gearRatio = 0;
  /** True when automatic torque-converter lockup clutch is closed (`speed > 9 m/s && gear >= 3`). */
  bool converterLocked = false;
};

/**
 * Self-contained cutaway 3D scene controller and corner PiP viewport renderer.
 */
class DrivetrainView {
 public:
  DrivetrainView();
  ~DrivetrainView();
  DrivetrainView(const DrivetrainView&) = delete;
  DrivetrainView& operator=(const DrivetrainView&) = delete;

  /**
   * Advance visibility fading, async GLB streaming upgrades, engine slider-crank
   * kinematics, transmission animations, and subtle camera breathing sway.
   *
   * @param s        Current vehicle mechanical telemetry snapshot.
   * @param dt       Frame time step in seconds (clamped to `[0, 0.1]`).
   * @param mode     Visibility mode: `"shift"`, `"always"`, or `"never"`.
   * @param enabled  False on unsupported vehicles or when `experimentalModels` is off.
   */
  void update(const DrivetrainState& s, double dt, const std::string& mode, bool enabled);

  /** True when the cutaway viewport should be rendered this frame (`alpha_ > 0.01`). */
  bool visible() const { return alpha_ > 0.01; }

  /** Current smooth visibility alpha in `[0, 1]` for synchronized HUD border/caption styling. */
  double alpha() const { return alpha_; }

  /** True while a shift hold timer is active or the manual clutch is pressed (`> 0.12`). */
  bool shifting() const { return shiftTimer_ > 0.0 || lastState_.clutch > 0.12; }

  /** Previous and current gear numbers during a shift (used for HUD `"2 -> 3"` transitions). */
  int prevGear() const { return prevGear_; }
  int curGear() const { return curGear_; }

  /** True once the sculpted Blender GLB cutaway has replaced the procedural 3D fallback. */
  bool usingGlb() const { return usingGlb_; }

  /**
   * Render `scene_` into a scissor-clipped sub-rectangle `(x, y, w, h)` of the
   * active default backbuffer (`screenW x screenH`), clearing only that PiP box
   * and preserving `renderer.autoClear`, viewport, scissor, and `renderer.info` stats.
   */
  void render(Renderer& renderer, int screenW, int screenH, int x, int y, int w, int h);

  /** Read-only access to the internal cutaway scene graph (used by `drivetrain_view_test`). */
  const std::shared_ptr<Scene>& scene() const { return scene_; }

 private:
  /** Ensure the manual or automatic cutaway model is built, upgrading seamlessly to GLB when streamed. */
  void ensureModel(bool automatic);
  /** Construct the built-in procedural 3D engine + manual/automatic gearbox cutaway fallback. */
  void buildProcedural(bool automatic);
  /** Bind named pivot groups and highlight materials from a streamed GLB `BuiltHierarchy`. */
  void bindNodes(const gltf::BuiltHierarchy& h, bool automatic);
  /** Animate manual flywheel, axially separating clutch stack, input/lay/output shafts, and 4 synchro sleeves. */
  void poseManual(const DrivetrainState& s, double dt);
  /** Animate automatic torque converter slip/lockup, planetary sun/carrier/ring gearset, and 3 clutch bands. */
  void poseAuto(const DrivetrainState& s, double dt);

  /** Dedicated isolated cutaway scene (dark `#0e141e` studio backdrop + 3-point lighting). */
  std::shared_ptr<Scene> scene_ = make<Scene>();
  /** 34-degree telephoto-ish PiP camera reducing perspective distortion across the cutaway length. */
  std::shared_ptr<Camera> cam_ = perspectiveCamera(34.0, 1.5, 0.1, 20.0);
  std::shared_ptr<Group> modelHolder_ = make<Group>();

  bool builtForAuto_ = false;
  bool hasModel_ = false;
  bool usingGlb_ = false;
  /** Last observed `VehicleStream::version()` to avoid redundant GLB lookup polls. */
  uint64_t streamVer_ = 0;

  // Named articulated pivots (populated identically from either GLB hierarchy or procedural fallback)
  std::shared_ptr<Group> crankshaft_;
  std::shared_ptr<Group> camshaft_;
  std::array<std::shared_ptr<Group>, 4> pistons_;
  std::array<std::shared_ptr<Group>, 4> rods_;
  std::array<MaterialPtr, 4> glowMats_;

  // Manual gearbox pivots, highlight materials, and rest axial Z baselines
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

  // Automatic gearbox pivots and emissive highlight materials
  std::shared_ptr<Group> impeller_;
  std::shared_ptr<Group> turbine_;
  std::shared_ptr<Group> stator_;
  std::shared_ptr<Group> sunGear_;
  std::shared_ptr<Group> carrier_;
  std::shared_ptr<Group> ringGear_;
  std::array<MaterialPtr, 3> bandMats_;
  MaterialPtr fluidMat_;

  // Integrated rotational phases (rad) and smoothed linear actuator states
  double crankAngle_ = 0;
  double inputAngle_ = 0;
  double layAngle_ = 0;
  double outputAngle_ = 0;
  double turbineAngle_ = 0;
  double sunAngle_ = 0;
  double carrierAngle_ = 0;
  double ringAngle_ = 0;
  double clutchSmooth_ = 0;
  /** Smoothed axial collar positions in `[-1, +1]` for `(1-2, 3-4, 5-6, R)` synchronizers. */
  std::array<double, 4> synchroPos_{0, 0, 0, 0};

  // Visibility state machine & shift-event hold tracking
  int curGear_ = 0;
  int prevGear_ = 0;
  int lastSelector_ = 0;
  double shiftTimer_ = 0;
  double alpha_ = 0;
  double time_ = 0;
  DrivetrainState lastState_;
};

}  // namespace fs
