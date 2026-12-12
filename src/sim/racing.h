// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 9): Racing & Drift Mode (Nürburgring GP + Nordschleife circuit,
 * competitive `RaceBot` AI grid, real-time Drift angle/combo/clipping-zone scoring,
 * and Online Multiplayer race/drift leaderboard & countdown synchronization).
 */
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "platform/json.h"
#include "sim/vehicle/types.h"
#include "sim/vehicle/vehicle.h"

namespace fs {

enum class RaceKind { Circuit = 0, Drift = 1 };

struct TrackSample {
  double x = 0, y = 0, z = 0;
  double tx = 0, tz = -1;       // unit forward tangent in XZ
  double rx = 1, rz = 0;        // unit right vector in XZ
  double width = 12.0;          // asphalt width (m)
  double bankRad = 0.0;         // inner banking angle (rad, e.g. Karussell 16 deg!)
  double curvature = 0.0;       // signed 1/R (+ left turn, - right turn)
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
 */
class NuerburgringTrack : public Ground {
 public:
  double originX = 0.0, originY = 0.0, originZ = 0.0;
  double totalLength = 0.0;
  std::vector<TrackSample> samples;

  void build(double ox, double oy, double oz);

  TrackProjection project(double x, double z, size_t hintIdx = 0) const;
  TrackSample atArc(double s) const;

  /** Exact shared track surface height at lateral offset `lat` (matches Karussell inner dish + outer asphalt ring). */
  static double surfaceY(const TrackSample& st, double lat);
  /** Local transverse banking angle at lateral offset `lat` (rad). */
  static double surfaceBankAt(const TrackSample& st, double lat);

  /** Smooth out-in-out ideal racing line lateral offset (m) at arc length `s`. */
  double idealLineLat(double s) const;
  /** Sector index (0..2) at arc length `s`. */
  int sectorAt(double s) const;

  void sample(double x, double z, double yRef, GroundSample& out) override;

  /** Compute starting grid pose for grid slot `slot` (0 = pole position, staggered 2×2). */
  void gridPose(int slot, double& x, double& y, double& z, double& yaw) const;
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
  double skill = 1.0;        // 0.88 .. 1.04
  int lap = 1;
  int currentSector = 0;
  bool finished = false;
  double finishTime = 0.0;
  size_t hintIdx = 0;
  double totalProgress(double lapLen) const { return static_cast<double>(lap - 1) * lapLen + s; }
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
  size_t playerHint = 0;
  DriftTelemetry drift;

  void start(RaceKind mode, int laps, int botCount, double ox, double oy, double oz);
  void stop();

  /** Step countdown, AI race bots, player lap/sector progression, and Drift angle/combo scoring. */
  void step(Vehicle& v, double dt, bool barrierHit = false);

  /** Sorted live race or drift standings (includes player, AI bots, and online remote racers). */
  std::vector<RaceStanding> standings() const;

  /** Online multiplayer sync helpers (for `MultiplayerSession::event("race", ...)` & `Snapshot::more`). */
  Json buildNetEvent(const std::string& type) const;
  void onNetEvent(const std::string& remoteId, const std::string& remoteName, const Json& data);
  void onRemoteSnapshot(const std::string& remoteId, const std::string& remoteName, const Json& more);

  /** Concise HUD status line (countdown / position / lap / best lap / drift combo). */
  std::string hudTitle() const;
  std::string hudSubtitle() const;

 private:
  void stepBots(double dt, double playerX, double playerZ);
  void stepDrift(const Vehicle& v, const TrackProjection& proj, double dt, bool barrierHit);
};

}  // namespace fs
