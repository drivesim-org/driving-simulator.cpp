// SPDX-License-Identifier: AGPL-3.0-only
/**
 * DriveSim 3.0.0 — Frame-by-Frame & Per-Component Crash-Test Destruction Inspector.
 *
 * `CrashInspectorSession` records a rolling high-frequency ring buffer (up to 360
 * frames = 6 s @ 60 Hz, auto-freezing 2.5 s after peak impact or manually
 * toggled) capturing:
 *   - vehicle pose/velocity & instantaneous impact G;
 *   - complete 44-node, ~141-beam JBeamChassis state & JBeamCascade;
 *   - complete VehicleHealth snapshot (cooling, engine, oil pan, 9 crush zones,
 *     4-corner suspension/tyres, windscreen, SRS airbag, fluid leaks);
 *   - all 10 PanelSlot lifecycle states (stage, damage, angle, twistRoll);
 *   - millisecond-stamped impact/rupture/detachment event markers.
 *
 * For any scrubbed frame and any selectable component (`CrashComponentId`),
 * `analyzeComponent()` computes live integrity %, deformation mm, broken/buckled
 * JBeam beam counts, status label, and exact 3D local focus coordinates for the
 * inspector camera.
 *
 * `CrashInspectorSession` can drive a `VehicleDamageRig` directly during
 * scrubbing (`scrubToFrame`, `selectComponent`, `stepPlayback`, `enterInspectMode`,
 * `exitInspectMode`) so the 3D vehicle body, hinges, internals, X-ray ghost
 * shell, highlighted component, and JBeam stress cage re-render live at exact ms.
 */
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "engine/math.h"
#include "render/damage.h"
#include "physics/vehicle/health.h"

namespace fs {

class VehicleDamageRig;

/** Severity level for timeline event markers & damage log entries. */
enum class CrashEventSeverity : uint8_t {
  Info = 0,
  Warning = 1,
  Critical = 2,
};

/** One millisecond-stamped damage/impact event recorded on the timeline. */
struct CrashEvent {
  double timeSec = 0.0;
  CrashComponentId component = CrashComponentId::WholeCar;
  CrashEventSeverity severity = CrashEventSeverity::Info;
  std::string componentLabel;
  std::string description;
};

/** Single point-in-time snapshot stored in the rolling crash timeline. */
struct CrashFrameSnapshot {
  double timeSec = 0.0;
  double speedKmh = 0.0;
  double impactG = 0.0;

  // Vehicle world pose & velocity
  std::array<double, 3> pos{0.0, 0.0, 0.0};
  std::array<double, 4> quat{0.0, 0.0, 0.0, 1.0};
  double yawRad = 0.0;
  double pitchRad = 0.0;
  double rollRad = 0.0;
  std::array<double, 3> vel{0.0, 0.0, 0.0};

  // Complete JBeam + panels + airbag/glass rig state
  DamageRigSnapshot damage;

  // Complete VehicleHealth snapshot
  VehicleHealth health;
};

/** Fault/crush-phase classification for a vehicle component at one frame. */
enum class CrashComponentStatus : uint8_t {
  Intact = 0,
  Deformed = 1,
  Critical = 2,
  RupturedDetached = 3,
};

/** Detailed per-component analysis at a given scrubbed frame. */
struct CrashComponentAnalysis {
  CrashComponentId component = CrashComponentId::WholeCar;
  std::string componentName;
  double integrity01 = 1.0;
  double integrityPct = 100.0;
  double deformationMm = 0.0;
  int brokenBeams = 0;
  int buckledBeams = 0;
  CrashComponentStatus status = CrashComponentStatus::Intact;
  std::string statusLabel = "Intact";

  /** Exact vehicle-local 3D point on the car for the inspector camera to orbit. */
  Vector3 focusLocalPos{0.0, 0.5, 0.0};

  /** Short key/value rows for the live component telemetry card. */
  std::vector<std::pair<std::string, std::string>> metrics;
};

/** Metadata descriptor for each inspectable component. */
struct CrashComponentInfo {
  CrashComponentId id = CrashComponentId::WholeCar;
  const char* key = "whole_car";
  const char* label = "Whole Car";
  bool internal = false;
};

/** Explicit frame-input payload accepted by `CrashInspectorSession::record()`. */
struct CrashInspectorRecordInput {
  const VehicleDamageRig* rig = nullptr;
  const VehicleHealth* health = nullptr;
  Vector3 carPos{0.0, 0.0, 0.0};
  Quaternion carQuat;
  Vector3 carVel{0.0, 0.0, 0.0};
  double dtSec = 1.0 / 60.0;
  /** Explicit impact deceleration in G for this tick (< 0: derive from kinematics / peakG jump). */
  double impactG = -1.0;
  /** Explicit simulation timestamp in seconds (< 0: accumulate internally from `dtSec`). */
  double explicitTimeSec = -1.0;
  /** Optional LocalImpact hint for richer impact event classification. */
  const LocalImpact* localImpact = nullptr;
};

/**
 * High-frequency rolling crash timeline recorder, per-component analyzer, and
 * live 3D scrubbing/playback controller.
 */
class CrashInspectorSession {
 public:
  static constexpr size_t kDefaultMaxFrames = 360;  // 6.0 seconds @ 60 Hz
  static constexpr double kDefaultAutoFreezeDelaySec = 2.5;

  CrashInspectorSession();

  // --- Catalog helpers ---
  static const std::vector<CrashComponentInfo>& componentCatalog();
  static const CrashComponentInfo& componentInfo(CrashComponentId id);
  static const char* componentLabel(CrashComponentId id);
  static const char* componentKey(CrashComponentId id);
  static bool isInternalComponent(CrashComponentId id);
  static const char* statusLabel(CrashComponentStatus st);
  static const char* severityKey(CrashEventSeverity sev);

  // --- Configuration ---
  void setMaxFrames(size_t maxFrames);
  size_t maxFrames() const { return maxFrames_; }
  void setAutoFreezeDelay(double seconds) { autoFreezeDelaySec_ = std::max(0.0, seconds); }
  double autoFreezeDelay() const { return autoFreezeDelaySec_; }
  void setAutoFreezeEnabled(bool enabled) { autoFreezeEnabled_ = enabled; }
  bool autoFreezeEnabled() const { return autoFreezeEnabled_; }

  // --- Session / ring buffer lifecycle ---
  /** Clear all recorded frames/events and reset recording & inspection state. */
  void clear();
  /** Begin/resume recording a new timeline (discards previous frames if requested). */
  void startRecording(bool clearExisting = true);
  /** Manually freeze recording at the current head frame. */
  void freeze();
  void setAutoFrozen(bool frozen) { autoFrozen_ = frozen; }

  bool isRecording() const { return recording_; }
  bool isFrozen() const { return !recording_; }
  bool isAutoFrozen() const { return autoFrozen_; }
  bool isInspecting() const { return inspecting_; }
  bool isPlaying() const { return playing_; }
  void setPlaying(bool playing);

  // --- Recording ---
  /** Record one high-frequency frame snapshot. Returns false when frozen/inspecting. */
  bool record(const CrashInspectorRecordInput& in);
  /** Convenience overload recording the current rig + health state. */
  bool record(const VehicleDamageRig& rig, const VehicleHealth& health, const Vector3& carPos,
              const Quaternion& carQuat, const Vector3& carVel, double dtSec,
              double impactG = -1.0, double explicitTimeSec = -1.0);

  /** Explicitly notify an impact event with LocalImpact & estimated G at current timestamp. */
  void notifyImpact(const LocalImpact& imp, double impactG = -1.0);

  // --- Timeline inspection accessors ---
  size_t frameCount() const { return frames_.size(); }
  bool empty() const { return frames_.empty(); }
  int playhead() const { return playhead_; }
  const CrashFrameSnapshot* currentFrame() const;
  const CrashFrameSnapshot& frameAt(size_t idx) const;
  const std::deque<CrashFrameSnapshot>& frames() const { return frames_; }
  const std::vector<CrashEvent>& events() const { return events_; }
  double durationSec() const;
  double currentTimeSec() const;
  double peakImpactG() const { return peakImpactG_; }
  bool hasRecordedImpact() const { return recordedImpact_; }
  int impactFrameIndex() const;
  int frameIndexForTime(double timeSec) const;
  const VehicleHealth& scrubbedHealth() const;

  // --- 3D playback & scrubbing (with attached VehicleDamageRig) ---
  void attachRig(VehicleDamageRig* rig) { rig_ = rig; }
  VehicleDamageRig* rig() const { return rig_; }

  /** Enter inspector mode: freezes timeline and applies playhead frame + X-Ray view to rig. */
  void enterInspectMode(VehicleDamageRig* rig = nullptr);
  /** Exit inspector mode & restore normal opaque materials/overlays cleanly. */
  void exitInspectMode(VehicleDamageRig* rig = nullptr);

  /** Scrub to exact frame index (pauses playback) and update live 3D rig + highlight. */
  void scrubToFrame(int index, VehicleDamageRig* rigOverride = nullptr);
  /** Scrub to exact timestamp in seconds (nearest frame). */
  void scrubToTime(double timeSec, VehicleDamageRig* rigOverride = nullptr);
  void stepFrame(int delta, VehicleDamageRig* rigOverride = nullptr);
  void goToStart(VehicleDamageRig* rigOverride = nullptr);
  void goToEnd(VehicleDamageRig* rigOverride = nullptr);

  /** Advance playback by real `dtSec` scaled by `playbackSpeed_` (60 Hz timeline). */
  void stepPlayback(double dtSec, VehicleDamageRig* rigOverride = nullptr);
  void setPlaybackSpeed(double speed) { playbackSpeed_ = std::clamp(speed, 0.01, 4.0); }
  double playbackSpeed() const { return playbackSpeed_; }
  static const std::vector<double>& playbackSpeedPills();

  // --- Component selection, X-Ray & Stress Cage state ---
  CrashComponentId selectedComponent() const { return selectedComponent_; }
  void selectComponent(CrashComponentId id, VehicleDamageRig* rigOverride = nullptr);

  bool xrayShell() const { return xrayShell_; }
  void setXrayShell(bool on, VehicleDamageRig* rigOverride = nullptr);
  void toggleXrayShell(VehicleDamageRig* rigOverride = nullptr);

  bool showJBeamCage() const { return showJBeamCage_; }
  void setShowJBeamCage(bool on, VehicleDamageRig* rigOverride = nullptr);
  void toggleShowJBeamCage(VehicleDamageRig* rigOverride = nullptr);

  bool focusCamera() const { return focusCamera_; }
  void setFocusCamera(bool on) { focusCamera_ = on; }
  void toggleFocusCamera() { focusCamera_ = !focusCamera_; }

  /** Current camera orbit target in vehicle-local space for the selected component. */
  Vector3 cameraTargetLocal() const { return cameraTargetLocal_; }
  double cameraTargetDistance() const { return cameraTargetDistance_; }

  // --- Per-component analysis ---
  CrashComponentAnalysis analyzeComponent(const CrashFrameSnapshot& frame, CrashComponentId id) const;
  CrashComponentAnalysis analyzeCurrent(CrashComponentId id) const;
  CrashComponentAnalysis analyzeCurrentSelected() const { return analyzeCurrent(selectedComponent_); }

  /** Re-apply current playhead frame, inspector view & highlight to the attached rig. */
  void applyPlayheadToRig(VehicleDamageRig* rigOverride = nullptr);

 private:
  struct FrameDiffState {
    bool initialized = false;
    std::array<PanelStage, static_cast<size_t>(PanelSlot::Count)> panelStage{};
    std::array<bool, 4> wheelSheared{false, false, false, false};
    std::array<LampDamageState, 4> lampState{LampDamageState::Intact, LampDamageState::Intact,
                                             LampDamageState::Intact, LampDamageState::Intact};
    bool radiatorRuptured = false;
    bool coolantLeakLogged = false;
    double radiatorPeakDamage = 0.0;
    bool oilPanRuptured = false;
    bool airbagDeployed = false;
    bool windscreenCracked = false;
    bool windscreenShattered = false;
    bool hoodTentLogged = false;
    bool frameBuckledLogged = false;
    int brokenBeamsSeen = 0;
    int buckledBeamsSeen = 0;
    bool cabinCrushed = false;
    bool engineCriticalLogged = false;
    bool impactLogged = false;
  };

  void pushEvent(double timeSec, CrashComponentId comp, CrashEventSeverity sev, const std::string& desc);
  void detectEvents(const CrashFrameSnapshot& frame, const CrashInspectorRecordInput& in);
  void updateAutoFreeze();

  size_t maxFrames_ = kDefaultMaxFrames;
  double autoFreezeDelaySec_ = kDefaultAutoFreezeDelaySec;
  bool autoFreezeEnabled_ = true;
  bool autoFrozen_ = false;
  double autoFreezeDeadlineSec_ = -1.0;
  bool recording_ = true;
  bool inspecting_ = false;
  bool playing_ = false;

  std::deque<CrashFrameSnapshot> frames_;
  std::vector<CrashEvent> events_;
  int playhead_ = -1;
  double clockSec_ = 0.0;
  double peakImpactG_ = 0.0;
  double prevSpeedMs_ = 0.0;
  bool hasPrevSpeed_ = false;
  bool recordedImpact_ = false;
  double lastImpactSec_ = -1.0;

  FrameDiffState diff_;
  VehicleDamageRig* rig_ = nullptr;

  CrashComponentId selectedComponent_ = CrashComponentId::WholeCar;
  bool xrayShell_ = true;
  bool showJBeamCage_ = true;
  bool focusCamera_ = true;
  double playbackSpeed_ = 0.1;
  double playbackAccumSec_ = 0.0;
  Vector3 cameraTargetLocal_{0.0, 0.5, -0.6};
  double cameraTargetDistance_ = 5.0;
};

}  // namespace fs
