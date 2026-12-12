// SPDX-License-Identifier: AGPL-3.0-only
/**
 * International Border Checkpoints (KPP / Grenzuebergang / Customs) simulation.
 *
 * Covers both Schengen internal crossings (free-flow and active spot-check)
 * and full external Schengen / Customs / TIR transport-control plazas across
 * Europe and Eurasia (10 authentic crossings in exact lcc_eurasia world
 * coordinates matching src/geo/proj.{h,cpp}, plus an optional instant-testable
 * regional training/demo KPP).
 *
 * Local KPP frame (matching Three.js right-handed Y-up with rotation.y = yaw):
 *   - Origin (0, 0, 0): centre of the inspection booth line across all 4 lanes.
 *   - Local -Z: forward travel direction through the checkpoint
 *               (approach from +Z -> booth at z = 0 -> barrier at z = -2.4 m -> exit toward -Z).
 *   - Local +X: right of travel direction (Lane 0 PKW/EU on left .. Lane 3 LKW/TIR on right).
 */
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "geo/proj.h"

namespace fs {

/** Classification of an international border crossing. */
enum class KppKind : int {
  /** Internal Schengen open border (free flow at 40 km/h, barriers raised). */
  SchengenFree = 0,
  /** Internal Schengen border with active spot-check lanes (3.5 s check). */
  SchengenSpotCheck = 1,
  /** External Schengen / EU-Swiss / EU-Belarus / EU-Ukraine full customs & passport KPP. */
  FullCustoms = 2,
  /** Union State / Eurasian passport & TIR heavy transport control KPP (e.g. BY <-> RU). */
  TransportControl = 3,
};

/** Dedicated traffic role of each of the 4 KPP lanes (left to right). */
enum class KppLaneRole : int {
  EuCars = 0,       // Lane 0: PKW / EU
  AllPassports = 1, // Lane 1: ALL PASSPORTS
  Bus = 2,          // Lane 2: BUS / COACH
  TirTrucks = 3,    // Lane 3: LKW / TIR / CUSTOMS
};

/** Dynamic operating status of a single KPP lane. */
enum class KppLaneStatus : int {
  /** Green arrow, barrier raised (85 deg), Schengen free flow at 40 km/h. */
  OpenPass = 0,
  /** Green arrow open into booth, barrier lowered (0 deg) until stopped & cleared. */
  InspectionRequired = 1,
  /** Red X overhead, barrier locked down (0 deg); entry triggers a border breach. */
  Closed = 2,
};

/** High-level player transit state through the active checkpoint. */
enum class KppInspectionState : int {
  Idle = 0,
  Approaching = 1,
  StopPrompt = 2,
  Inspecting = 3,
  Cleared = 4,
  Breached = 5,
};

/** Live state of a single lane inside a 4-lane border checkpoint. */
struct KppLane {
  int index = 0;
  KppLaneRole role = KppLaneRole::EuCars;
  KppLaneStatus status = KppLaneStatus::InspectionRequired;
  /** Lane centreline offset in local KPP +X (m). */
  double localX = 0.0;
  /** Clear drivable lane width between islands (m). */
  double width = 3.4;
  /** Current pivoting Schlagbaum barrier arm angle in degrees (0 = horizontal closed, 85 = open). */
  double barrierAngle = 0.0;
  /** Target barrier arm angle in degrees (0 or 85). */
  double targetBarrierAngle = 0.0;
  /** True once the current vehicle has passed inspection and may proceed. */
  bool barrierCleared = false;
  /** Active inspection timer (s). */
  double inspectElapsed = 0.0;
  /** Total inspection duration for the current vehicle & checkpoint type (s). */
  double inspectDuration = 5.5;
  /** Remaining red alarm beacon flashing duration after an illegal breach (s). */
  double alarmTimer = 0.0;
};

/** One complete 4-lane international border checkpoint installation. */
struct BorderCheckpoint {
  std::string id;
  std::string name;
  std::string highway;
  std::string fromCountry;
  std::string toCountry;
  double lat = 0.0;
  double lon = 0.0;
  /** World coordinates in metres (+X east, +Y up, +Z south). */
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  /** Heading yaw in radians (local -Z forward: fx = -sin(yaw), fz = -cos(yaw)). */
  double yaw = 0.0;
  KppKind kind = KppKind::FullCustoms;
  bool isDemo = false;

  /** Local Z of the inspection booth window (m). */
  double boothZ = 0.0;
  /** Local Z of the pivoting barrier arm ahead of the booth (m). */
  double barrierLineZ = -4.6;
  /** Local Z beyond which the barrier smoothly lowers again (18 m past booth). */
  double clearExitZ = -18.0;

  std::array<KppLane, 4> lanes{};

  // Per-checkpoint player transit tracking.
  bool playerInCorridor = false;
  bool breachedThisTransit = false;
  bool countryCrossedThisTransit = false;
  int clearedLaneIdx = -1;
  double prevLocalZ = 999.0;
  double prevFrontZ = 999.0;
};

/** Player vehicle telemetry passed each simulation step. */
struct KppVehicleInput {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
  double yaw = 0.0;
  /** Forward speed in m/s (signed). */
  double speed = 0.0;
  double length = 4.65;
  double width = 1.78;
  /** Distance from (x, z) to front bumper along forward axis (m). */
  double frontOffset = 2.3;
  bool engineRunning = true;
  bool lowBeam = false;
  /** Heavy truck / semi / TIR (> 3.5 t). */
  bool isTruck = false;
  /** Bus / coach. */
  bool isBus = false;
  /** Passenger car / van / motorcycle. */
  bool isCar = true;
};

/** Output of BorderKppSystem::update() consumed by Game, HUD, Audio, and Rules. */
struct KppStepResult {
  bool nearCheckpoint = false;
  int checkpointIndex = -1;
  int laneIndex = -1;
  KppInspectionState state = KppInspectionState::Idle;
  /** Distance along approach to booth window (m; positive approaching, negative past booth). */
  double distanceToBooth = 9999.0;
  /** Approach funnel advisory speed (80 / 60 / 40 / 20 / 0 km/h STOP). */
  double advisorySpeedKmh = 0.0;
  /** Inspection progress in [0, 1]. */
  double inspectProgress = 0.0;
  /** Remaining inspection time in seconds. */
  double inspectRemainingS = 0.0;
  /** True if vehicle class does not match the entered lane (e.g. TIR truck in PKW car lane). */
  bool wrongLane = false;
  /** True if destination country requires 24/7 daytime low-beam headlights and they are off. */
  bool lightsWarning = false;
  /** True if vehicle engine is shut off during compliance check. */
  bool engineWarning = false;

  // One-shot frame events:
  bool justCleared = false;
  bool justBreached = false;
  /** True on physical collision with a lowered barrier arm (barrierAngle < 45 deg). */
  bool barrierHit = false;
  double barrierHitSpeed = 0.0;
  /** World-space pushback normal away from the barrier toward the approach side. */
  double hitNormalX = 0.0;
  double hitNormalZ = 0.0;
  /** True once on crossing past the checkpoint into toCountry. */
  bool enteredNewCountry = false;
  std::string newCountryIso;

  /** Localized i18n HUD tip key ("kpp.approach" | "kpp.stop" | "kpp.checking" | "kpp.cleared" | "kpp.wrongLane" | "kpp.breach" | ""). */
  std::string hudKey;
  std::string checkpointName;
  std::string fromCountry;
  std::string toCountry;
};

/** Canonical KPP geometry constants shared between simulation and 3D renderer. */
struct KppLayout {
  static constexpr int LANE_COUNT = 4;
  static constexpr std::array<double, 4> LANE_X{-8.25, -3.05, 2.35, 8.15};
  static constexpr std::array<double, 4> LANE_WIDTH{3.4, 3.4, 3.8, 4.2};
  /** Centres of the 5 raised concrete islands flanking the 4 lanes. */
  static constexpr std::array<double, 5> ISLAND_X{-10.75, -5.65, -0.45, 5.15, 11.05};
  static constexpr double ISLAND_WIDTH = 1.70;
  static constexpr double ISLAND_LENGTH = 13.5;
  static constexpr double BOOTH_Z = 0.0;
  static constexpr double BARRIER_Z = -4.6;
  static constexpr double STOP_LINE_Z = -2.5;
  static constexpr double CLEAR_EXIT_Z = -18.0;
  static constexpr double STOP_WINDOW_TOL = 3.5;
  static constexpr double STOP_SPEED_MAX = 0.35;
  static constexpr double BARRIER_OPEN_DEG = 85.0;
  static constexpr double BARRIER_BREACH_DEG = 45.0;
  static constexpr double BARRIER_ANIM_DEG_PER_S = 55.0;
  static constexpr double APPROACH_RANGE_M = 260.0;
  static constexpr double STREAM_RADIUS_M = 650.0;
};

/** Canonical ASCII/Latin signage label for a lane role. */
const char* kppLaneLabel(KppLaneRole role);

/** Canonical ASCII/Latin signage header for a checkpoint type. */
std::string kppCanopyBanner(const BorderCheckpoint& cp);

/** Convert compass bearing (degrees clockwise from North) to DriveSim yaw (radians). */
double kppCompassToYaw(double bearingDeg);

/** Transform world (wx, wz) into checkpoint local (localX right, localZ approach+). */
std::pair<double, double> kppWorldToLocal(const BorderCheckpoint& cp, double wx, double wz);

/** Transform checkpoint local (localX right, localZ approach+) into world (wx, wz). */
std::pair<double, double> kppLocalToWorld(const BorderCheckpoint& cp, double localX, double localZ);

/**
 * Manages all 10 real-world European/Eurasian border checkpoints plus any
 * optional interactive training/demo KPP, stepping barrier kinematics,
 * multi-lane inspection flows, wrong-lane checks, and illegal breach detection.
 */
class BorderKppSystem {
 public:
  /** Construct with all 10 authentic European & Eurasian checkpoints in lcc_eurasia coordinates. */
  BorderKppSystem();

  /** Reproject all non-demo checkpoints using the active map projection (lcc_eurasia or utm32n). */
  void reproject(const WorldProjection& proj);

  /** Read-only access to all registered checkpoints (real + demo). */
  const std::vector<BorderCheckpoint>& checkpoints() const { return checkpoints_; }
  std::vector<BorderCheckpoint>& checkpoints() { return checkpoints_; }

  /** Lookup a checkpoint by id (returns nullptr if not found). */
  const BorderCheckpoint* findById(std::string_view id) const;
  BorderCheckpoint* findById(std::string_view id);

  /**
   * Place (or replace) an interactive training/demo 4-lane KPP at world pose (x, y, z, yaw).
   * Optional `templateId` copies country pair & signage style from a real crossing (default: DE <-> PL full customs).
   * Returns the index of the demo checkpoint in checkpoints().
   */
  int placeDemoCheckpoint(double x, double y, double z, double yaw, std::string_view templateId = "",
                          KppKind kindOverride = KppKind::FullCustoms);

  /** Remove any active demo/training checkpoints. */
  void removeDemoCheckpoints();

  /** Override a single lane's dynamic operating status (OpenPass / InspectionRequired / Closed). */
  bool setLaneStatus(size_t checkpointIndex, int laneIndex, KppLaneStatus status);

  /** Step all nearby checkpoints, animate barriers smoothly, and evaluate player interaction. */
  KppStepResult update(double dt, const KppVehicleInput& vehicle);

  /** Reset transient transit/inspection state on all checkpoints (e.g. on teleport / new drive). */
  void resetTransientState();

  /** Most recent step result (for HUD / debug inspection). */
  const KppStepResult& lastResult() const { return lastResult_; }

 private:
  std::vector<BorderCheckpoint> checkpoints_;
  KppStepResult lastResult_{};

  static void initDefaultLanes(BorderCheckpoint& cp);
  static double inspectionDurationFor(const BorderCheckpoint& cp, const KppVehicleInput& v);
  static bool isWrongLaneForVehicle(KppLaneRole role, const KppVehicleInput& v);
  static double approachAdvisoryKmh(double distToBooth, bool openPass);
};

}  // namespace fs
