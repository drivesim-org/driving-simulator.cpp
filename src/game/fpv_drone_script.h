// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Baunatal Red-Zone FPV Acrobatic Drone Film Script (3.5-minute one-take, 6-DOF).
 *
 * Pure C++ module (no GL / EGL dependency) shared by the native renderer
 * (tools/dev/baunatal_fpv_drone_tour.cpp), the Movie Maker preset
 * (baunatalFpvDroneMoviePreset) and the unit test (tests/fpv_drone_tour_test.cpp).
 *
 * The flight is a 12-act continuous one-take across all seven sectors of the
 * Baunatal Red-Zone: Theodor-Heuss-Allee canyon launch, thread-the-needle under
 * the ZOB south platform canopy, 720-degree upward corkscrew around the Church
 * of Christ the Redeemer spire with Split-S dive, City-Parkhaus rooftop burst
 * and 360-degree vertical Power Loop over the spiral UFO dish, Marktplatz low
 * swoop, aileron barrel roll past the East Towers, Hotel Scirocco roundabout
 * orbit and crimson VW Scirocco roof skim, Altenbauna NE high-rise slalom and
 * Split-S, Cineplex/Rathaus and straight-under-canopy Aral tankstelle pass,
 * Musikschule/Rundsporthalle/THS ridge, AquaPark dome and Stadtpark bridge,
 * 45 m Parkstadion diving bowl spiral, GenoHotel rotunda, VW Beetle roundabout
 * and FEA top-speed sprint, Rudolph-Diesel tram corridor, and the
 * Theodor-Heuss-Allee finale with Immelmann, victory roll and high reveal.
 */
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "engine/math/linear.h"

namespace fs {

enum class FpvTrickKind {
  Cruise,
  BankedTurn,
  PowerLoop,
  SplitS,
  BarrelRoll,
  TowerCorkscrew,
  Immelmann,
  ThreadNeedle,
  ParkhausRun,
  StadiumDive,
  PullOutReveal
};

const char* fpvTrickName(FpvTrickKind kind);

struct FpvKeyframe {
  double x = 0, y = 0, z = 0;
  /** target speed in km/h at this key */
  double speedKmh = 120;
  FpvTrickKind trick = FpvTrickKind::Cruise;
  int act = 1;
  std::string tag;
};

struct FpvSample {
  Vector3 pos;
  Vector3 vel;
  double speedKmh = 0;
  Vector3 forward;  // unit viewing direction (camera looks along local -Z)
  Vector3 up;       // unit camera up (world +Y in level flight; -Y inverted)
  Vector3 right;    // unit camera right
  Quaternion quat;
  double rollDeg = 0;
  double pitchDeg = 0;
  double yawDeg = 0;
  double fovDeg = 84;
  double gForce = 1.0;
  double agl = 0;
  double timeSec = 0;
  double trackDist = 0;
  int act = 1;
  FpvTrickKind trick = FpvTrickKind::Cruise;
  std::string actName;
  std::string trickName;
  std::string beatName;
};

struct FpvKeyMark {
  double t = 0;
  double x = 0, y = 0, z = 0;
  double speedKmh = 0;
  int act = 1;
  FpvTrickKind trick = FpvTrickKind::Cruise;
  std::string label;
};

struct FpvTelemetry {
  double durationSec = 0;
  double trackLengthM = 0;
  double minSpeedKmh = 1e9;
  double maxSpeedKmh = 0;
  double avgSpeedKmh = 0;
  int actCount = 0;
  std::vector<std::pair<int, std::string>> actNames;
  std::vector<double> actStart;
  std::vector<double> actEnd;
  std::vector<FpvKeyMark> keyframes;
};

class FpvDroneScript {
 public:
  std::vector<FpvKeyframe> keys;

  /** ground elevation estimate from embedded Baunatal samples + waypoint elevations */
  static double groundY(double x, double z);

  /** sample position / velocity / speed / 6-DOF attitude at time t (seconds) */
  FpvSample sample(double t) const;

  /** duration in seconds */
  double duration() const { return duration_; }

  /** total spline arc length in metres */
  double trackLength() const { return trackLength_; }

  /** total number of baked polyline samples */
  size_t sampleCount() const { return pts_.size(); }

  /** keyframe marks and act summary */
  FpvTelemetry telemetry() const;

  /** arc-length-to-time lookup for a given track distance */
  double timeAtDistance(double s) const;

  /** path distance at time t */
  double distanceAtTime(double t) const;

  /** nearest sample at a given track distance */
  FpvSample sampleAtDistance(double s) const;

  /** rebuild baked spline/speed tables after modifying keys */
  void rebuild();

 private:
  std::vector<Vector3> pts_;      // arc-length parameterized positions
  std::vector<double> cumS_;      // cumulative distance at each sample
  std::vector<double> cumT_;      // cumulative time at each sample
  std::vector<double> speed_;     // smoothed speed (m/s) at each sample
  std::vector<int> act_;          // act index at each sample
  std::vector<FpvTrickKind> tr_;  // trick kind at each sample
  std::vector<Vector3> tangent_;  // unit tangent at each sample
  std::vector<double> curv_;      // signed lateral curvature (1/m)
  std::vector<double> agl_;       // above-ground level at each sample
  std::vector<Quaternion> quat_;  // baked continuous 6-DOF orientation
  std::vector<double> g_;         // baked normal load factor
  std::vector<double> keyT_;      // baked time (s) at each waypoint key
  double duration_ = 0;
  double trackLength_ = 0;
  double dt_ = 0.02;

  void build();
};

/** Build the complete 12-act Baunatal Red-Zone FPV drone film script.
 *  parkhausInterior: optional hook (JSON waypoint overrides for the Parkhaus
 *  interior deck fly-through when bz_zob_parkhaus_interior.glb is deployed). */
FpvDroneScript buildBaunatalFpvDroneScript(bool parkhausInterior = false);

/** Sample an external waypoint JSON (the same schema as the embedded data)
 *  and replace the flight path.  Returns false on malformed JSON. */
bool applyFpvWaypointJson(FpvDroneScript& script, const std::string& jsonText);

/** Human-readable 12-act plan table, distances, speeds and trick timestamps. */
std::string fpvScriptPlanText(const FpvDroneScript& script);

}  // namespace fs
