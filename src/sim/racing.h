// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 9): Racing & Drift Mode (Nürburgring GP + Nordschleife circuit,
 * competitive `RaceBot` AI grid, real-time Drift angle/combo/clipping-zone scoring,
 * 1:1 visual/physics barriers, and Online Multiplayer countdown synchronization).
 */
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "platform/json.h"
#include "physics/vehicle/types.h"
#include "physics/vehicle/vehicle.h"

namespace fs {

enum class RaceKind { Circuit = 0, Drift = 1 };

struct TrackSample {
  double x = 0, y = 0, z = 0;
  double tx = 0, tz = -1;       // unit forward tangent in XZ
  double rx = 1, rz = 0;        // unit right vector in XZ
  double width = 12.0;          // asphalt width (m)
  double bankRad = 0.0;         // inner banking angle (rad, e.g. Karussell 16.5 deg!)
  double concreteBlend = 0.0;   // smooth 0..1 Karussell banked concrete dish blend
  double curvature = 0.0;       // signed 1/R (+ left turn, - right turn)
  double corridorCurvature = 0.0;  // local max |curvature| over adjacent corner envelope
  double tirePresenceL = 0.0;   // smooth 0..1 outer-left tire barrier funnel presence
  double tirePresenceR = 0.0;   // smooth 0..1 outer-right tire barrier funnel presence
  double s = 0.0;               // arc length from start/finish (m)
  double racingLineLat = 0.0;   // smoothed out-in-out apex racing line offset (m)
  bool concreteInner = false;   // Karussell banked concrete inner dish
  bool curbLeft = false;
  bool curbRight = false;
  bool clipZone = false;        // Drift clipping zone apex
  bool brakeZone = false;       // Heavy braking zone approaching sharp corner
  int sector = 0;               // 0, 1, 2 (Nürburgring S1/S2/S3)
};

struct TrackProjection {
  size_t idx = 0;
  double s = 0.0;
  double lat = 0.0;      // signed distance right of centerline (m)
  double y = 0.0;
  double yaw = 0.0;
  double bank = 0.0;
  double curvature = 0.0;
  bool onAsphalt = false;
  bool onConcrete = false;
  bool onCurb = false;
  bool onGravel = false;
  double apexDist = 99.0;  // lateral distance to nearest active apex kerb (m)
};

/**
 * Procedural Nürburgring GP + Nordschleife scaled playable circuit implementing `Ground`.
 * Features iconic sections: Start/Finish Straight, Hatzenbach, Flugplatz crest,
 * Schwedenkreuz, Adenauer Forst, banked concrete Karussell, Pflanzgarten, and Döttinger Höhe.
 *
 * Shared geometric constants (`*_OFFSET`, grid helpers, `barrierLatAt()`) are consumed
 * by both the physics simulation (`racing.cpp`) and 3D renderer (`racetrack.cpp`) so
 * rendered barriers, tire walls, curbs, and grid boxes stay 1:1 synchronized with collisions.
 */
class NuerburgringTrack : public Ground {
 public:
  // Shared Karussell cross-section parameters
  static constexpr double KARUSSELL_SPLIT_LAT = 0.4;   // concrete trough -> outer ring split (m)
  static constexpr double KARUSSELL_REF_LAT = -1.6;    // bank height reference lateral offset (m)
  static constexpr double KARUSSELL_TRANS_W = 1.2;     // smooth C1 lateral blend width (m)

  // Shared barrier & runoff offsets beyond asphalt half-width `hw` (m)
  static constexpr double TIRE_BARRIER_INNER = 6.0;      // tire wall inner face beyond hw
  static constexpr double TIRE_BARRIER_ROW0 = 6.45;      // row-0 torus centre beyond hw (radius 0.455 -> face 6.0)
  static constexpr double TIRE_BARRIER_ROW_STEP = 0.88;  // lateral step between tire rows
  static constexpr double ARMCO_OFFSET = 8.05;           // steel Armco guardrail face beyond hw
  static constexpr double PIT_WALL_INNER = 1.81;         // concrete pit wall inner face beyond hw
  static constexpr double GRAVEL_OUTER = 8.40;           // gravel runoff outer edge beyond hw
  static constexpr double PIT_OPENING_FORWARD = 20.0;    // pit opening arc after start/finish (m)
  static constexpr double PIT_OPENING_BACK = 60.0;       // pit opening arc before start/finish (m)
  static constexpr double PIT_FUNNEL_LEN = 24.0;         // smooth Armco <-> pit-wall funnel just outside opening (m)

  // Shared starting grid parameters (staggered 2x2 grid)
  static constexpr double GRID_START_BACK = 18.0;  // pole slot offset behind start line (m)
  static constexpr double GRID_SPACING = 8.5;      // longitudinal spacing between slots (m)
  static constexpr double GRID_LAT = 2.4;          // lateral offset of left/right grid columns (m)

  double originX = 0.0, originY = 0.0, originZ = 0.0;
  double totalLength = 0.0;
  std::vector<TrackSample> samples;

  void build(double ox, double oy, double oz);

  /** Continuous point-to-segment track projection with hint-window tracking and full-track fallback. */
  TrackProjection project(double x, double z, size_t hintIdx = 0) const;
  /** Smoothly interpolated track station at arc length `s`. */
  TrackSample atArc(double s) const;

  /** Exact shared C1 track surface height at lateral offset `lat` (smooth Karussell dish + outer ring). */
  static double surfaceY(const TrackSample& st, double lat);
  /** Local transverse banking angle at lateral offset `lat` (rad, C1 continuous). */
  static double surfaceBankAt(const TrackSample& st, double lat);

  /** True inside the start/finish pit-lane opening where the right barrier is the concrete pit wall. */
  static bool isPitOpening(double s, double totalLength);
  /**
   * Shared 1:1 physical & visual barrier lateral distance from centerline for `side`
   * (+1 right, -1 left). Smoothly tapers between Armco steel barrier and energy-absorbing
   * red/white tire walls via `tirePresenceL/R` (zero discontinuity / teleport steps).
   */
  static double barrierLatAt(const TrackSample& st, double side, double totalLength,
                             bool* outTire = nullptr, bool* outPit = nullptr);
  /** Arc length position `s` for staggered 2x2 starting grid slot `slot` (0 = pole). */
  static double gridArc(int slot, double totalLength);
  /** Lateral offset from centerline for starting grid slot `slot`. */
  static double gridLat(int slot);

  /** Smooth out-in-out ideal racing line lateral offset (m) at arc length `s`. */
  double idealLineLat(double s) const;
  /** Sector index (0..2) at arc length `s`. */
  int sectorAt(double s) const;

  void sample(double x, double z, double yRef, GroundSample& out) override;

  /** Compute starting grid pose for grid slot `slot` (0 = pole position, staggered 2x2). */
  void gridPose(int slot, double& x, double& y, double& z, double& yaw) const;

 private:
  mutable size_t sampleHint_ = 0;
};

struct RaceBot {
  std::string name;
  int paintHex = 0xcc2222;
  std::string modelId = "passat_b5_gp";
  double x = 0, y = 0, z = 0, yaw = 0;
  double speed = 0, steer = 0, wheelSpin = 0;
  bool braking = false;
  bool drafting = false;
  double draftFactor = 0.0;       // 0..1 aerodynamic slipstream strength
  double overtakeOffset = 0.0;    // smooth passing lane offset (m)
  double overtakeTimer = 0.0;
  double brakeTempC = 65.0;       // brake rotor temperature (C)
  double brakeGlow = 0.0;         // 0..1 cherry-red thermal glow
  double s = 0.0;
  double targetLat = 0.0;
  double skill = 1.0;             // 0.86 .. 1.04 relative pace multiplier
  int lap = 1;
  int currentSector = 0;
  bool finished = false;
  bool crossedStartLine = false;
  double finishTime = 0.0;
  size_t hintIdx = 0;

  // Model-specific realistic street/track-day performance anchors (set in RacingSession::start).
  double modelTopSpeed = 54.0;    // m/s top speed before skill scaling
  double modelLatGrip = 9.4;      // m/s^2 sustainable lateral acceleration
  double modelLaunchAccel = 5.8;  // m/s^2 low-speed traction acceleration
  double modelPowerAccel = 128.0; // W/kg power-to-mass anchor
  double modelBrakeDecel = 10.4;  // m/s^2 peak planned braking deceleration

  double totalProgress(double lapLen) const {
    if (!crossedStartLine && lap <= 1) return s - lapLen;
    return static_cast<double>(lap - 1) * lapLen + s;
  }
};

struct DriftTelemetry {
  double angleDeg = 0.0;
  bool drifting = false;
  double chainPoints = 0.0;
  double multiplier = 1.0;
  double totalScore = 0.0;
  double bestChain = 0.0;
  double smokeIntensity = 0.0;  // 0..1 for 3D tire smoke plumes
  double skidIntensity = 0.0;   // 0..1 for dynamic dark asphalt rubber skid streaks
  bool inClipZone = false;
  double apexProximity = 0.0;   // 0..1 closeness to active apex kerb
  bool apexKiss = false;        // ultra-close apex drift bonus
  double transitionTimer = 0.0; // grace window chaining left<->right drift transitions
  int driftDir = 0;             // -1 left slide, +1 right slide, 0 straight
  int transitionCount = 0;      // chained transitions in current combo
  std::array<double, 4> wheelSmoke{0, 0, 0, 0};
  std::array<double, 4> brakeTempC{55, 55, 55, 55};
  std::array<double, 4> brakeGlow{0, 0, 0, 0};
};

struct RemoteRacer {
  std::string id;
  std::string name;
  int lap = 1;
  double s = 0.0;
  double driftScore = 0.0;
  double bestLap = 0.0;
  bool finished = false;
};

struct RaceStanding {
  std::string name;
  bool isPlayer = false;
  bool isRemote = false;
  int lap = 1;
  double metric = 0.0;  // totalProgress (Circuit) or driftScore (Drift)
};

class RacingSession {
 public:
  bool active = false;
  RaceKind kind = RaceKind::Circuit;
  int totalLaps = 3;
  NuerburgringTrack track;
  std::vector<RaceBot> bots;
  std::unordered_map<std::string, RemoteRacer> remotes;

  // Countdown & timing state
  double countdown = 3.5;    // >0: start gantry lights staging; <=0: racing!
  int startLightsLit = 0;    // 0..5 red lights on gantry; -1 = GREEN GO!
  double goDisplayTimer = 0.0;  // >0: "GO!" flash active after lights out
  double raceTime = 0.0;
  int playerLap = 1;
  int currentSector = 0;
  double playerS = 0.0;
  double lapStartTime = 0.0;
  double sectorStartTime = 0.0;
  double bestLapTime = 0.0;
  double lastLapTime = 0.0;
  std::array<double, 3> sectorTimes{0.0, 0.0, 0.0};
  std::array<double, 3> bestSectorTimes{0.0, 0.0, 0.0};
  double gapToLeaderSec = 0.0;
  int playerPosition = 1;
  bool playerFinished = false;
  bool playerCrossedLine = false;
  bool playerDrafting = false;
  double playerDraftFactor = 0.0;  // 0..1 aerodynamic slipstream behind a rival bot
  double playerPrevS = 0.0;
  int lastBarrierHits = 0;         // barrier collision count on the most recent step
  size_t playerHint = 0;
  DriftTelemetry drift;

  void start(RaceKind mode, int laps, int botCount, double ox, double oy, double oz);
  void stop();

  /** Step countdown, AI race bots, player-bot contact, solid barriers, slipstream, laps, and Drift scoring. */
  void step(Vehicle& v, double dt, bool barrierHit = false);

  /** Sorted live race or drift standings (includes player, AI bots, and online remote racers). */
  std::vector<RaceStanding> standings() const;

  /** Online multiplayer sync helpers (for `MultiplayerSession::event("race", ...)` & `Snapshot::more`). */
  Json buildNetEvent(const std::string& type) const;
  void onNetEvent(const std::string& remoteId, const std::string& remoteName, const Json& data);
  void onRemoteSnapshot(const std::string& remoteId, const std::string& remoteName, const Json& more);

  /** Concise HUD status line (countdown / position / lap / best lap / slipstream / drift combo). */
  std::string hudTitle() const;
  std::string hudSubtitle() const;

 private:
  void stepBots(double dt, double playerX, double playerZ, double playerSpeedAlong);
  void resolveBotContacts(Vehicle& v, const TrackProjection& proj, double playerSpeedAlong);
  int resolveBarriers(Vehicle& v, TrackProjection& proj, double dt);
  void updatePlayerDraft(Vehicle& v, const TrackProjection& proj, double dt);
  void stepDrift(const Vehicle& v, const TrackProjection& proj, double dt, bool barrierHit);
};

}  // namespace fs
