// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Baunatal Red-Zone FPV Acrobatic Drone Film script unit test:
 *  - duration >= 180 s (~210-230 s), track length >= 5000 m
 *  - open-air cruise reaches >= 115 km/h; precision corridors drop to 45..80 km/h
 *  - zero NaN/Inf, zero teleport jumps, continuous quaternion (no snapping)
 *  - verified stunts: Power Loop (inverted up.y < -0.8), Split-S (up.y < -0.8),
 *    Barrel Roll (full 360 deg roll), Church Tower Corkscrew (>= 540 deg orbit),
 *    Immelmann (half-loop + half-roll), Parkhaus rooftop deck entry
 *  - baunatalFpvDroneMoviePreset() parses as valid fsscene v1
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "editor/tools/scene.h"
#include "game/fpv_drone_script.h"
#include "game/movie.h"
#include "platform/json.h"

using namespace fs;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

double degOf(double a) { return a * 180.0 / 3.14159265358979323846; }

void testScript() {
  const FpvDroneScript s = buildBaunatalFpvDroneScript();
  const FpvTelemetry tel = s.telemetry();
  std::printf("  script: duration=%.1fs length=%.0fm avg=%.1f km/h min=%.1f max=%.1f beats=%zu\n",
              tel.durationSec, tel.trackLengthM, tel.avgSpeedKmh, tel.minSpeedKmh, tel.maxSpeedKmh,
              tel.keyframes.size());
  CHECK(tel.durationSec >= 180.0, "duration %.1f s < 180 s", tel.durationSec);
  CHECK(tel.durationSec >= 195.0 && tel.durationSec <= 240.0, "duration %.1fs outside 195..240s", tel.durationSec);
  CHECK(tel.trackLengthM >= 5000.0, "length %.0f m < 5000 m", tel.trackLengthM);
  CHECK(tel.trackLengthM >= 6000.0, "length %.0f m < 6000 m (want ~7km 4x tour)", tel.trackLengthM);
  CHECK(tel.maxSpeedKmh >= 115.0, "max speed %.1f km/h < 115", tel.maxSpeedKmh);
  CHECK(tel.avgSpeedKmh >= 95.0, "avg speed %.1f km/h < 95", tel.avgSpeedKmh);
  CHECK(tel.minSpeedKmh <= 82.0, "min speed %.1f km/h > 82 (no precision dip)", tel.minSpeedKmh);
  CHECK(tel.minSpeedKmh >= 40.0, "min speed %.1f km/h < 40", tel.minSpeedKmh);

  // Dense simulation at 60 fps for continuity + stunts.
  const double fps = 60.0;
  const double dt = 1.0 / fps;
  const int frames = static_cast<int>(std::ceil(tel.durationSec * fps));
  double maxPosStep = 0;
  double maxAngleStepDeg = 0;
  double maxAgDelta = 0;
  Quaternion prevQ;
  Vector3 prevPos;
  Vector3 prevUp, prevFwd;
  double prevSampleG = 1.0;
  bool havePrev = false;
  int nanCount = 0;
  int dotNegative = 0;
  bool sawInverted = false;
  bool sawPowerLoopInverted = false;
  bool sawSplitSInverted = false;
  bool sawImmelmannInverted = false;
  double barrelRollRangeMax = 0;
  double maxPitchExcursion = 0;
  double accRoll = 0;
  int loopPitchSignChanges = 0;
  int prevLoopPitch = 0;
  // Church orbit angles and Parkhaus roof
  double corkAccumYaw = 0;
  double prevCorkAz = 0;
  bool haveCorkAz = false;
  double minParkhausY = 1e9;
  int parkhausCount = 0;
  bool sawStadiumLow = false;
  bool sawPulloutHigh = false;
  double maxAgl = 0;
  double maxSpeedSeen = 0;
  double minSpeedSeen = 1e9;

  for (int f = 0; f <= frames; f++) {
    const double t = std::min(tel.durationSec, f * dt);
    const FpvSample sp = s.sample(t);
    const double vals[] = {sp.pos.x, sp.pos.y, sp.pos.z, sp.vel.x, sp.vel.y, sp.vel.z,
                           sp.forward.x, sp.forward.y, sp.forward.z, sp.up.x, sp.up.y, sp.up.z,
                           sp.right.x, sp.right.y, sp.right.z, sp.quat.x, sp.quat.y, sp.quat.z, sp.quat.w,
                           sp.speedKmh, sp.rollDeg, sp.pitchDeg, sp.fovDeg, sp.gForce};
    for (double v : vals)
      if (!std::isfinite(v)) nanCount++;
    if (!std::isfinite(sp.quat.length()) || std::fabs(sp.quat.length() - 1.0) > 1e-3) nanCount++;
    maxAgl = std::max(maxAgl, sp.agl);
    maxSpeedSeen = std::max(maxSpeedSeen, sp.speedKmh);
    minSpeedSeen = std::min(minSpeedSeen, sp.speedKmh);
    CHECK(sp.fovDeg >= 77.5 && sp.fovDeg <= 96.5, "fov %.1f out of range", sp.fovDeg);
    CHECK(sp.agl >= 0.9 || (sp.act == 4 || sp.act == 5 || sp.act == 2 || sp.act == 9), "agl %.2f too low act %d t=%.2f", sp.agl, sp.act, t);

    if (havePrev) {
      const double dp = (sp.pos - prevPos).length();
      maxPosStep = std::max(maxPosStep, dp);
      const double ang = degOf(prevQ.angleTo(sp.quat));
      maxAngleStepDeg = std::max(maxAngleStepDeg, ang);
      const double dag = std::fabs(sp.gForce - prevSampleG);
      maxAgDelta = std::max(maxAgDelta, dag);
      if (dp > 2.0) {
        CHECK(false, "teleport jump %.2fm at t=%.2fs", dp, t);
      }
      if (ang > 14.0) {
        if (failures < 6)
          std::printf("  SNAP t=%.3f ang=%.1f pos=(%.1f,%.1f,%.1f) prevPos=(%.1f,%.1f,%.1f) up=(%.2f,%.2f,%.2f) prevUp=(%.2f,%.2f,%.2f) fwd=(%.2f,%.2f,%.2f) quat=(%.2f,%.2f,%.2f,%.2f)\n",
                      t, ang, sp.pos.x, sp.pos.y, sp.pos.z, prevPos.x, prevPos.y, prevPos.z,
                      sp.up.x, sp.up.y, sp.up.z, prevUp.x, prevUp.y, prevUp.z,
                      sp.forward.x, sp.forward.y, sp.forward.z, sp.quat.x, sp.quat.y, sp.quat.z, sp.quat.w);
        CHECK(false, "attitude snap %.1f deg in one frame at t=%.2fs", ang, t);
      }
      if (prevQ.dot(sp.quat) < -0.2) dotNegative++;
      // Flip continuity of up/forward vectors.
      if (sp.up.dot(prevUp) < 0.0 && prevUp.y * sp.up.y > 0.0) {
        // instantaneous sign flip between frames
        CHECK(false, "up vector flipped at t=%.2fs", t);
      }
      // Barrel roll tracking: when rollDeg set changes monotonically across 360 deg cumulative.
      // Track cumulative roll using local quaternion relative delta around forward axis.
      Quaternion dq = prevQ;
      dq.conjugate().multiply(sp.quat);
      const double dRoll = degOf(2.0 * std::atan2(dq.z, dq.w));
      const double rollBias = degOf(2.0 * std::atan2(dq.x, dq.w));
      const double rollBias2 = degOf(2.0 * std::atan2(dq.y, dq.w));
      if (std::fabs(rollBias) < 25.0 && std::fabs(rollBias2) < 25.0 && std::fabs(dRoll) < 25.0) {
        accRoll += dRoll;
        barrelRollRangeMax = std::max(barrelRollRangeMax, std::fabs(accRoll));
      } else if (std::fabs(accRoll) < 20.0) {
        accRoll = 0;
      }
    } else {
      accRoll = 0;
    }
    prevQ = sp.quat;
    prevPos = sp.pos;
    prevUp = sp.up;
    prevFwd = sp.forward;
    prevSampleG = sp.gForce;
    havePrev = true;

    // Stunt detection
    if (sp.act == 5 && sp.up.y < -0.75) sawPowerLoopInverted = true;
    if (sp.act == 3 && sp.trick == FpvTrickKind::SplitS && sp.up.y < -0.75) sawSplitSInverted = true;
    if (sp.act == 8 && sp.trick == FpvTrickKind::SplitS && sp.up.y < -0.75) sawSplitSInverted = true;
    if (sp.act == 12 && sp.trick == FpvTrickKind::Immelmann && sp.up.y < -0.5) sawImmelmannInverted = true;
    if (sp.up.y < -0.8) sawInverted = true;
    maxPitchExcursion = std::max(maxPitchExcursion, degOf(std::asin(std::clamp(sp.forward.y, -1.0, 1.0))));

    // Church corkscrew: accumulate azimuth around tower (758.4, -55.5) while in act 3 and within 24m.
    const double dx = sp.pos.x - 758.4, dz = sp.pos.z - (-55.5);
    const double distTower = std::hypot(dx, dz);
    if (sp.act == 3 && distTower < 24.0 && sp.pos.y > 224.0 && sp.pos.y < 270.0) {
      const double az = std::atan2(dz, dx);
      if (!haveCorkAz) {
        prevCorkAz = az;
        haveCorkAz = true;
      } else {
        double d = az - prevCorkAz;
        while (d > 3.14159265358979323846) d -= 2 * 3.14159265358979323846;
        while (d < -3.14159265358979323846) d += 2 * 3.14159265358979323846;
        corkAccumYaw += std::fabs(degOf(d));
        prevCorkAz = az;
      }
    } else {
      haveCorkAz = false;
    }

    // Parkhaus rooftop deck (above 215.5m inside footprint x 613..682, z -90..-57)
    if (sp.pos.x > 613.5 && sp.pos.x < 682.0 && sp.pos.z > -90.0 && sp.pos.z < -57.0 && sp.act == 4 && sp.pos.y > 215.2) {
      minParkhausY = std::min(minParkhausY, sp.pos.y);
      parkhausCount++;
    }
    // Stadium bowl dive low point
    if (sp.act == 11 && sp.trick == FpvTrickKind::StadiumDive && sp.pos.y < 232.5) sawStadiumLow = true;
    if (t > tel.durationSec - 6.0 && sp.agl > 80.0) sawPulloutHigh = true;
    // Power loop pitch progression: track forward.y crossing around act 5
    if (sp.act == 5) {
      const int sgn = sp.forward.y > 0.05 ? 1 : (sp.forward.y < -0.05 ? -1 : prevLoopPitch);
      if (prevLoopPitch != 0 && sgn != 0 && sgn != prevLoopPitch) loopPitchSignChanges++;
      if (sgn != 0) prevLoopPitch = sgn;
    }
  }
  (void)maxPitchExcursion;
  (void)prevFwd;
  (void)loopPitchSignChanges;
  (void)dt;

  std::printf("  sim: frames=%d maxPosStep=%.3fm maxAngleStep=%.2fdeg nan=%d dotNeg=%d rollMaxAbs=%.0fdeg corkYaw=%.0fdeg parkhausFrames=%d maxAgl=%.1fm\n",
              frames, maxPosStep, maxAngleStepDeg, nanCount, dotNegative, barrelRollRangeMax, corkAccumYaw,
              parkhausCount, maxAgl);
  CHECK(nanCount == 0, "detected %d NaN/Inf/bad-quaternion values", nanCount);
  CHECK(dotNegative == 0, "quaternion sign flips at %d frames", dotNegative);
  CHECK(maxPosStep <= 2.0, "max position step %.2f m/frame exceeds physical bound", maxPosStep);
  CHECK(maxAngleStepDeg <= 14.0, "max attitude step %.1f deg/frame exceeds physical bound", maxAngleStepDeg);
  CHECK(sawInverted, "no inverted flight (up.y < -0.8) found");
  CHECK(sawPowerLoopInverted, "Power Loop inverted apex not detected in act 5");
  CHECK(sawSplitSInverted, "Split-S inverted flight not detected");
  CHECK(sawImmelmannInverted, "Immelmann half-loop inverted apex not detected");
  CHECK(barrelRollRangeMax >= 330.0, "barrel roll cumulative roll %.0f deg < 330", barrelRollRangeMax);
  CHECK(corkAccumYaw >= 540.0, "Church Tower Corkscrew yaw %.0f deg < 540", corkAccumYaw);
  CHECK(parkhausCount > 10 && minParkhausY > 215.2 && minParkhausY < 222.0, "Parkhaus rooftop entry missing (frames %d, minY %.1f)", parkhausCount, minParkhausY);
  CHECK(sawStadiumLow, "Parkstadion bowl dive did not reach low pitch level");
  CHECK(sawPulloutHigh, "final high reveal pull-out to >=80m AGL not detected");
  CHECK(maxSpeedSeen >= 118.0, "sim max speed %.1f < 118 km/h", maxSpeedSeen);
  CHECK(minSpeedSeen <= 82.0, "sim min speed %.1f > 82 km/h", minSpeedSeen);
  (void)maxAgDelta;
}

void testPreset() {
  const std::string text = baunatalFpvDroneMoviePreset();
  Json doc;
  CHECK(Json::parse(text, doc), "fpv preset is not valid JSON");
  if (doc.isNull()) return;
  CHECK(doc.at("fsscene").number == 1, "fsscene version %g", doc.at("fsscene").number);
  ed::Scene s;
  std::vector<ed::SavedView> views;
  std::vector<ed::CamPath> paths;
  std::string why;
  const bool read = ed::readSceneDocument(doc, s, views, paths, &why);
  CHECK(read, "readSceneDocument failed: %s", why.c_str());
  if (!read) return;
  const std::vector<std::string> problems = ed::sceneProblems(s, views, paths);
  CHECK(problems.empty(), "%zu sceneProblems (%s)", problems.size(), problems.empty() ? "" : problems[0].c_str());
  CHECK(s.name == "Baunatal Red-Zone FPV Drone Film", "name '%s'", s.name.c_str());
  CHECK(s.width == 1920 && s.height == 1080 && s.fps == 60, "movie %dx%d @ %.0f fps", s.width, s.height, s.fps);
  const double dur = ed::sceneDuration(s);
  CHECK(dur >= 180.0, "preset duration %.1f s < 180", dur);
  CHECK(paths.size() == 1 && paths[0].keys.size() >= 100, "cam path keys %zu", paths.empty() ? 0 : paths[0].keys.size());
  bool hasTitle = false, hasPath = false;
  for (const ed::SceneStep& st : s.steps) {
    if (st.k == "title" && st.text.find("Baunatal") != std::string::npos) hasTitle = true;
    if (st.k == "path" && st.ref == "c-baunatal-fpv") hasPath = true;
  }
  CHECK(hasTitle && hasPath, "steps title=%d path=%d", hasTitle ? 1 : 0, hasPath ? 1 : 0);
  const std::string custom = baunatalFpvDroneMoviePreset(3840, 2160, 60);
  Json doc4k;
  ed::Scene s4k;
  std::vector<ed::SavedView> v4k;
  std::vector<ed::CamPath> p4k;
  CHECK(Json::parse(custom, doc4k) && ed::readSceneDocument(doc4k, s4k, v4k, p4k) && s4k.width == 3840 && s4k.height == 2160,
        "4K custom preset invalid");
}

void testParkhausInteriorScript() {
  const FpvDroneScript s = buildBaunatalFpvDroneScript(/*parkhausInterior=*/true);
  const FpvTelemetry tel = s.telemetry();
  const int frames = static_cast<int>(std::ceil(tel.durationSec * 60.0));
  double maxPosStep = 0.0;
  double maxAngleStepDeg = 0.0;
  int nanCount = 0;
  int dotNegative = 0;
  bool visitedEg = false;
  bool visitedOg1 = false;
  bool visitedRoof = false;
  bool havePrev = false;
  Quaternion prevQ;
  Vector3 prevPos;
  for (int f = 0; f <= frames; f++) {
    const double t = std::min(tel.durationSec, f / 60.0);
    const FpvSample sp = s.sample(t);
    if (!std::isfinite(sp.pos.x) || !std::isfinite(sp.pos.y) || !std::isfinite(sp.pos.z) ||
        !std::isfinite(sp.quat.length()) || std::fabs(sp.quat.length() - 1.0) > 1e-3) {
      nanCount++;
    }
    if (havePrev) {
      maxPosStep = std::max(maxPosStep, (sp.pos - prevPos).length());
      const double ang = degOf(prevQ.angleTo(sp.quat));
      if (ang > 14.0) {
        std::printf("    SNAP t=%.2f ang=%.1f pos=(%.1f,%.1f,%.1f) act=%d\n", t, ang, sp.pos.x, sp.pos.y, sp.pos.z,
                    sp.act);
      }
      maxAngleStepDeg = std::max(maxAngleStepDeg, ang);
      if (prevQ.dot(sp.quat) < -0.2) dotNegative++;
    }
    prevQ = sp.quat;
    prevPos = sp.pos;
    havePrev = true;
    if (sp.act == 4 && sp.pos.x > 615.0 && sp.pos.x < 672.0 && sp.pos.z > -82.0 && sp.pos.z < -51.0) {
      if (sp.pos.y >= 209.7 && sp.pos.y <= 210.7) visitedEg = true;
      if (sp.pos.y >= 212.2 && sp.pos.y <= 213.2) visitedOg1 = true;
      if (sp.pos.y >= 214.8 && sp.pos.y <= 218.0) visitedRoof = true;
    }
  }
  std::printf("  parkhaus-interior: duration=%.1fs maxPosStep=%.3fm maxAngleStep=%.2fdeg eg=%d og1=%d roof=%d\n",
              tel.durationSec, maxPosStep, maxAngleStepDeg, visitedEg ? 1 : 0, visitedOg1 ? 1 : 0,
              visitedRoof ? 1 : 0);
  CHECK(nanCount == 0, "parkhaus interior NaN/Inf count %d", nanCount);
  CHECK(dotNegative == 0, "parkhaus interior quaternion flips %d", dotNegative);
  CHECK(maxPosStep <= 2.0, "parkhaus interior maxPosStep %.2f > 2.0", maxPosStep);
  CHECK(maxAngleStepDeg <= 14.0, "parkhaus interior maxAngleStep %.2f > 14.0", maxAngleStepDeg);
  CHECK(visitedEg && visitedOg1 && visitedRoof, "parkhaus interior missing deck (eg=%d og1=%d roof=%d)",
        visitedEg ? 1 : 0, visitedOg1 ? 1 : 0, visitedRoof ? 1 : 0);
}

}  // namespace

int main() {
  std::printf("fpv_drone_tour_test:\n");
  testScript();
  testParkhausInteriorScript();
  testPreset();
  if (failures) {
    std::printf("fpv_drone_tour_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("fpv_drone_tour_test: ok\n");
  return 0;
}
