// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Baunatal Red-Zone FPV Acrobatic Drone Film Script (3.5-minute one-take, 6-DOF).
 *
 * Implements arc-length parameterized Catmull-Rom/Hermite flight spline,
 * smoothed analytical speed profile, parallel-transport 6-DOF quaternion
 * attitude with physical lift-vector banking, acrobatic trick windows
 * (Power Loop, Split-S, Barrel Roll, 720-degree Tower Corkscrew, Immelmann),
 * dynamic airspeed-coupled FOV (78..96 deg) and the Movie Maker scene preset.
 */
#include "game/fpv_drone_script.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

#include "editor/tools/campath.h"
#include "editor/tools/scene.h"
#include "platform/json.h"

namespace fs {

namespace {

struct RawWp {
  double x, y, z, speedKmh;
  FpvTrickKind trick;
  int act;
  const char* tag;
};

#include "game/fpv_drone_data.inc"

constexpr double kGravity = 9.81;
constexpr double kRad2Deg = 180.0 / 3.14159265358979323846;

double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

double smoothstep(double t) {
  t = clampd(t, 0.0, 1.0);
  return t * t * (3.0 - 2.0 * t);
}

Vector3 v3Add(const Vector3& a, const Vector3& b) { return Vector3(a.x + b.x, a.y + b.y, a.z + b.z); }
Vector3 v3Sub(const Vector3& a, const Vector3& b) { return Vector3(a.x - b.x, a.y - b.y, a.z - b.z); }
Vector3 v3Scale(const Vector3& a, double s) { return Vector3(a.x * s, a.y * s, a.z * s); }
double v3Dot(const Vector3& a, const Vector3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vector3 v3Cross(const Vector3& a, const Vector3& b) {
  return Vector3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
double v3Len(const Vector3& a) { return std::sqrt(v3Dot(a, a)); }
Vector3 v3Norm(const Vector3& a) {
  const double l = v3Len(a);
  return l > 1e-12 ? v3Scale(a, 1.0 / l) : Vector3(1, 0, 0);
}

Quaternion quatFromBasis(const Vector3& xAxis, const Vector3& yAxis, const Vector3& zAxis) {
  Matrix4 m;
  m.makeBasis(xAxis, yAxis, zAxis);
  Quaternion q;
  q.setFromRotationMatrix(m);
  q.normalize();
  return q;
}

// 12 main acts mapped from the 22 raw waypoint act bands.
int mainActOf(int rawAct) {
  switch (rawAct) {
    case 1: return 1;
    case 2: return 2;
    case 3: return 3;
    case 4: return 4;
    case 5: return 5;
    case 6:
    case 7:
    case 8: return 6;
    case 9: return 7;
    case 10:
    case 11: return 8;
    case 12: return 9;
    case 13:
    case 14:
    case 15: return 10;
    case 16:
    case 17:
    case 18:
    case 19: return 11;
    default: return 12;
  }
}

const char* mainActName(int act) {
  static const char* const names[13] = {
      "Intro",
      "Act 1: Theodor-Heuss-Allee Launch -> ZOB North Entry",
      "Act 2: ZOB South Canopy Thread-the-Needle",
      "Act 3: Kirche 720-deg Tower Corkscrew & Split-S",
      "Act 4: City-Parkhaus Rooftop Burst & UFO Skim",
      "Act 5: Parkhaus 360-deg Vertical Power Loop",
      "Act 6: Marktplatz Swoop & East Towers Barrel Roll",
      "Act 7: UF1 Roundabout & Crimson VW Scirocco Skim",
      "Act 8: Altenbauna NE Slalom, Split-S & Cineplex",
      "Act 9: Aral Tankstelle Under-Canopy Pass",
      "Act 10: Musikschule/THS Ridge, Stadtpark & AquaPark",
      "Act 11: Parkstadion Bowl, GenoHotel, Beetle RB & FEA Sprint",
      "Act 12: Tram Corridor, THA Finale Immelmann & High Reveal",
  };
  return names[act < 1 ? 1 : (act > 12 ? 12 : act)];
}

const char* trickDisplayName(FpvTrickKind k) {
  switch (k) {
    case FpvTrickKind::Cruise: return "Cruise";
    case FpvTrickKind::BankedTurn: return "Banked Turn";
    case FpvTrickKind::PowerLoop: return "Power Loop";
    case FpvTrickKind::SplitS: return "Split-S";
    case FpvTrickKind::BarrelRoll: return "Barrel Roll";
    case FpvTrickKind::TowerCorkscrew: return "Tower Corkscrew";
    case FpvTrickKind::Immelmann: return "Immelmann";
    case FpvTrickKind::ThreadNeedle: return "Thread-the-Needle";
    case FpvTrickKind::ParkhausRun: return "Parkhaus Run";
    case FpvTrickKind::StadiumDive: return "Stadium Bowl Dive";
    case FpvTrickKind::PullOutReveal: return "Pull-Out Reveal";
  }
  return "Cruise";
}

bool trickFromName(const std::string& s, FpvTrickKind& out) {
  static const std::pair<const char*, FpvTrickKind> kMap[] = {
      {"Cruise", FpvTrickKind::Cruise},         {"BankedTurn", FpvTrickKind::BankedTurn},
      {"PowerLoop", FpvTrickKind::PowerLoop},   {"SplitS", FpvTrickKind::SplitS},
      {"BarrelRoll", FpvTrickKind::BarrelRoll}, {"TowerCorkscrew", FpvTrickKind::TowerCorkscrew},
      {"Immelmann", FpvTrickKind::Immelmann},   {"ThreadNeedle", FpvTrickKind::ThreadNeedle},
      {"ParkhausRun", FpvTrickKind::ParkhausRun}, {"StadiumDive", FpvTrickKind::StadiumDive},
      {"PullOutReveal", FpvTrickKind::PullOutReveal},
  };
  for (const auto& kv : kMap) {
    if (s == kv.first) {
      out = kv.second;
      return true;
    }
  }
  return false;
}

double groundEstimate(double x, double z) {
  const size_t n = sizeof(kGroundSamples) / sizeof(kGroundSamples[0]);
  double bestD[6] = {1e18, 1e18, 1e18, 1e18, 1e18, 1e18};
  double bestY[6] = {0, 0, 0, 0, 0, 0};
  for (size_t i = 0; i < n; i++) {
    const double dx = x - kGroundSamples[i][0];
    const double dz = z - kGroundSamples[i][1];
    const double d2 = dx * dx + dz * dz;
    int worst = 0;
    for (int j = 1; j < 6; j++)
      if (bestD[j] > bestD[worst]) worst = j;
    if (d2 < bestD[worst]) {
      bestD[worst] = d2;
      bestY[worst] = kGroundSamples[i][2];
    }
  }
  double sw = 0, sy = 0;
  for (int j = 0; j < 6; j++) {
    const double w = 1.0 / (bestD[j] + 36.0);
    sw += w;
    sy += w * bestY[j];
  }
  return sw > 0 ? sy / sw : 208.0;
}

}  // namespace

const char* fpvTrickName(FpvTrickKind kind) { return trickDisplayName(kind); }

double FpvDroneScript::groundY(double x, double z) { return groundEstimate(x, z); }

void FpvDroneScript::rebuild() { build(); }

void FpvDroneScript::build() {
  pts_.clear();
  cumS_.clear();
  cumT_.clear();
  speed_.clear();
  act_.clear();
  tr_.clear();
  tangent_.clear();
  curv_.clear();
  agl_.clear();
  duration_ = 0;
  trackLength_ = 0;
  if (keys.size() < 2) return;

  const size_t n = keys.size();
  std::vector<Vector3> P(n);
  for (size_t i = 0; i < n; i++) P[i].set(keys[i].x, keys[i].y, keys[i].z);

  // Cardinal Hermite tangents (0.45 * (P[i+1] - P[i-1])) with a Monotone-style
  // length limiter against the adjacent chords so that a short loop segment next
  // to a long straight segment can never overshoot backwards into a cusp.
  std::vector<double> chord(n > 1 ? n - 1 : 0, 0.0);
  for (size_t i = 0; i + 1 < n; i++) chord[i] = std::max(1e-3, v3Len(v3Sub(P[i + 1], P[i])));
  std::vector<Vector3> M(n);
  for (size_t i = 0; i < n; i++) {
    Vector3 d;
    if (i == 0) {
      d = v3Sub(P[1], P[0]);
      M[i] = d;
      continue;
    } else if (i == n - 1) {
      d = v3Sub(P[n - 1], P[n - 2]);
      M[i] = d;
      continue;
    }
    d = v3Sub(P[i + 1], P[i - 1]);
    M[i] = v3Scale(d, 0.45);
    const double cap = 1.15 * std::min(chord[i - 1], chord[i]);
    const double ml = v3Len(M[i]);
    if (ml > cap && ml > 1e-9) M[i] = v3Scale(M[i], cap / ml);
    // Guard against cusps/backward loops when consecutive chords reverse
    // (e.g. a vertical loop or hairpin next to a long straight): the end
    // tangent must never point against either adjacent chord.
    const Vector3 cIn = v3Sub(P[i], P[i - 1]);
    const Vector3 cOut = v3Sub(P[i + 1], P[i]);
    if (v3Dot(M[i], cIn) < 0.0 || v3Dot(M[i], cOut) < 0.0) {
      const Vector3 uIn = v3Norm(cIn);
      const Vector3 uOut = v3Norm(cOut);
      const Vector3 bis = v3Add(uIn, uOut);
      const double bl = v3Len(bis);
      M[i] = bl > 0.25 ? v3Scale(bis, 0.30 * std::min(chord[i - 1], chord[i]) / bl) : Vector3(0, 0, 0);
    }
  }

  constexpr int kSub = 24;
  std::vector<Vector3> geo;
  std::vector<double> geoU;
  double sAcc = 0;
  Vector3 prev;
  bool havePrev = false;
  for (size_t i = 0; i + 1 < n; i++) {
    const int subSteps = (i + 2 == n) ? (kSub + 1) : kSub;
    for (int k = 0; k < subSteps; k++) {
      const double u = static_cast<double>(k) / kSub;
      const double u2 = u * u, u3 = u2 * u;
      const double h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u;
      const double h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;
      Vector3 p(
          h00 * P[i].x + h10 * M[i].x + h01 * P[i + 1].x + h11 * M[i + 1].x,
          h00 * P[i].y + h10 * M[i].y + h01 * P[i + 1].y + h11 * M[i + 1].y,
          h00 * P[i].z + h10 * M[i].z + h01 * P[i + 1].z + h11 * M[i + 1].z);
      if (havePrev) sAcc += v3Len(v3Sub(p, prev));
      prev = p;
      havePrev = true;
      geo.push_back(p);
      geoU.push_back(static_cast<double>(i) + u);
    }
  }

  const size_t gn = geo.size();
  std::vector<double> keyS(n, 0.0);
  // Recompute cumulative arc length (also stored in geo along with key stations).
  std::vector<double> sArr(gn, 0.0);
  for (size_t k = 1; k < gn; k++) sArr[k] = sArr[k - 1] + v3Len(v3Sub(geo[k], geo[k - 1]));
  trackLength_ = sArr.empty() ? 0 : sArr.back();
  for (size_t k = 0; k < gn; k++) {
    const double u = geoU[k];
    const long ri = std::lround(u);
    if (std::fabs(u - static_cast<double>(ri)) < 1e-6 && ri >= 0 && ri < static_cast<long>(n))
      keyS[static_cast<size_t>(ri)] = sArr[k];
  }
  keyS[0] = 0;
  keyS[n - 1] = trackLength_;

  // Raw key speeds: precision corridors (canopy / Parkhaus / Aral) capped to 62..78 km/h,
  // open-air cruise boosted slightly to hit 120..145 km/h.
  auto rawSpeed = [](const FpvKeyframe& w) {
    if (w.trick == FpvTrickKind::ThreadNeedle)
      return clampd(w.speedKmh, 62.0, 86.0) / 3.6;
    if (w.trick == FpvTrickKind::ParkhausRun)
      return clampd(w.speedKmh, 44.0, 86.0) / 3.6;
    return clampd(w.speedKmh * 1.09, 66.0, 158.0) / 3.6;
  };
  std::vector<double> spd(gn, 0.0);
  for (size_t k = 0; k < gn; k++) {
    size_t j = 0;
    while (j + 2 < n && keyS[j + 1] < sArr[k]) j++;
    const double den = keyS[j + 1] - keyS[j];
    double a = 0;
    if (den > 1e-9) a = clampd((sArr[k] - keyS[j]) / den, 0.0, 1.0);
    spd[k] = rawSpeed(keys[j]) * (1 - a) + rawSpeed(keys[j + 1]) * a;
  }
  auto smoothAlong = [](const std::vector<double>& arr, const std::vector<double>& s, double window) {
    const size_t count = arr.size();
    std::vector<double> out(count, 0.0);
    std::vector<double> pre(count + 1, 0.0);
    for (size_t i = 0; i < count; i++) pre[i + 1] = pre[i] + arr[i];
    size_t l = 0, r = 0;
    for (size_t i = 0; i < count; i++) {
      while (l < i && s[i] - s[l] > window * 0.5) l++;
      if (r < i) r = i;
      while (r + 1 < count && s[r + 1] - s[i] <= window * 0.5) r++;
      const double cnt = static_cast<double>(r - l + 1);
      out[i] = cnt > 0 ? (pre[r + 1] - pre[l]) / cnt : arr[i];
    }
    return out;
  };
  spd = smoothAlong(spd, sArr, 16.0);
  spd = smoothAlong(spd, sArr, 10.0);

  std::vector<double> tArr(gn, 0.0);
  for (size_t k = 1; k < gn; k++) {
    const double ds = sArr[k] - sArr[k - 1];
    const double v = std::max(10.0, 0.5 * (spd[k] + spd[k - 1]));
    tArr[k] = tArr[k - 1] + ds / v;
  }
  duration_ = tArr.empty() ? 0 : tArr.back();

  // Key times for trick window lookup.
  std::vector<double> keyT(n, 0.0);
  keyT_.assign(n, 0.0);
  for (size_t i = 0; i < n; i++) {
    size_t best = 0;
    double bd = 1e18;
    for (size_t k = 0; k < gn; k++) {
      const double d = std::fabs(sArr[k] - keyS[i]);
      if (d < bd) {
        bd = d;
        best = k;
      }
    }
    keyT[i] = tArr[best];
    keyT_[i] = keyT[i];
  }

  // Tangents and velocities.
  std::vector<Vector3> tang(gn), vel(gn);
  for (size_t k = 0; k < gn; k++) {
    Vector3 dp;
    if (k == 0)
      dp = v3Sub(geo[1], geo[0]);
    else if (k + 1 == gn)
      dp = v3Sub(geo[gn - 1], geo[gn - 2]);
    else
      dp = v3Sub(geo[k + 1], geo[k - 1]);
    tang[k] = v3Norm(dp);
    vel[k] = v3Scale(tang[k], spd[k]);
  }

  // Smoothed acceleration vectors.
  std::vector<Vector3> acc(gn);
  for (size_t k = 0; k < gn; k++) {
    const size_t a = k > 0 ? k - 1 : 0;
    const size_t b = k + 1 < gn ? k + 1 : gn - 1;
    const double dt = std::max(1e-4, tArr[b] - tArr[a]);
    acc[k] = v3Scale(v3Sub(vel[b], vel[a]), 1.0 / dt);
  }
  auto smoothVec = [](const std::vector<Vector3>& arr, const std::vector<double>& t, double window) {
    const size_t count = arr.size();
    std::vector<Vector3> out(count);
    std::vector<Vector3> pre(count + 1);
    for (size_t i = 0; i < count; i++) pre[i + 1] = v3Add(pre[i], arr[i]);
    size_t l = 0, r = 0;
    for (size_t i = 0; i < count; i++) {
      while (l < i && t[i] - t[l] > window * 0.5) l++;
      if (r < i) r = i;
      while (r + 1 < count && t[r + 1] - t[i] <= window * 0.5) r++;
      const double inv = 1.0 / static_cast<double>(r - l + 1);
      out[i] = v3Scale(v3Sub(pre[r + 1], pre[l]), inv);
    }
    return out;
  };
  acc = smoothVec(acc, tArr, 0.42);
  acc = smoothVec(acc, tArr, 0.28);

  // Assign raw act/trick per sample from key stations.
  std::vector<int> rawActOfSample(gn, 1);
  std::vector<FpvTrickKind> trOfSample(gn, FpvTrickKind::Cruise);
  {
    size_t ki = 0;
    for (size_t k = 0; k < gn; k++) {
      while (ki + 2 < n && keyS[ki + 1] < sArr[k]) ki++;
      rawActOfSample[k] = keys[ki].act;
      trOfSample[k] = keys[ki].trick;
    }
  }
  // Find trick windows by key indices.
  auto keyIndexRange = [&](FpvTrickKind kind, int occurrence, size_t& i0, size_t& i1) {
    int seen = 0;
    bool in = false;
    size_t start = 0;
    for (size_t i = 0; i < n; i++) {
      const bool is = keys[i].trick == kind;
      if (is && !in) {
        start = i;
        in = true;
      }
      if (in && (!is || i + 1 == n)) {
        const size_t end = is ? i : i - 1;
        if (seen == occurrence) {
          i0 = start;
          i1 = end;
          return true;
        }
        seen++;
        in = false;
      }
    }
    i0 = i1 = 0;
    return false;
  };
  size_t r1s = 0, r1e = 0, r2s = 0, r2e = 0;
  keyIndexRange(FpvTrickKind::BarrelRoll, 0, r1s, r1e);
  keyIndexRange(FpvTrickKind::BarrelRoll, 1, r2s, r2e);
  size_t corkS = 0, corkE = 0, ss1S = 0, ss1E = 0, loopS = 0, loopE = 0, ss2S = 0, ss2E = 0, immS = 0, immE = 0;
  keyIndexRange(FpvTrickKind::TowerCorkscrew, 0, corkS, corkE);
  keyIndexRange(FpvTrickKind::SplitS, 0, ss1S, ss1E);
  keyIndexRange(FpvTrickKind::PowerLoop, 0, loopS, loopE);
  keyIndexRange(FpvTrickKind::SplitS, 1, ss2S, ss2E);
  keyIndexRange(FpvTrickKind::Immelmann, 0, immS, immE);
  const double tBarrel1A = keyT[r1s], tBarrel1B = keyT[r1e];
  const double tBarrel2A = keyT[r2s], tBarrel2B = keyT[r2e];
  const double tCorkA = keyT[corkS], tCorkB = keyT[corkE];
  const double tSS1A = keyT[ss1S], tSS1B = keyT[ss1E];
  const double tSS2A = keyT[ss2S], tSS2B = keyT[ss2E];
  const double tImmA = keyT[immS], tImmB = keyT[immE];
  (void)tBarrel1A; (void)tBarrel2A; (void)tSS1A; (void)tSS2A; (void)tImmA;
  const double tLoopA = keyT[loopS], tLoopB = keyT[loopE];

  // Parallel transport right vector along the path, then slowly align the
  // horizon back to world-up on non-acrobatic level flight so curved turns do
  // not accumulate holonomy roll drift (like a 3-axis gimbal on an FPV quad).
  std::vector<Vector3> rightPT(gn);
  {
    Vector3 r0 = v3Norm(v3Cross(tang[0], Vector3(0, 1, 0)));
    if (v3Len(r0) < 0.5) r0 = Vector3(1, 0, 0);
    rightPT[0] = r0;
    for (size_t k = 1; k < gn; k++) {
      Vector3 r = v3Sub(rightPT[k - 1], v3Scale(tang[k], v3Dot(rightPT[k - 1], tang[k])));
      const double len = v3Len(r);
      if (len < 1e-5) {
        r = v3Cross(tang[k], Vector3(0, 1, 0));
        if (v3Len(r) < 1e-4) r = rightPT[k - 1];
      }
      rightPT[k] = v3Norm(r);
    }
    auto inTrickWindow = [&](double t) {
      const double pad = 0.45;
      if (t >= tBarrel1A - pad && t <= tBarrel1B + pad) return true;
      if (t >= tBarrel2A - pad && t <= tBarrel2B + pad) return true;
      if (t >= tCorkA - 0.3 && t <= tCorkB + 0.35) return true;
      if (t >= tSS1A - 0.25 && t <= tSS1B + 1.0) return true;
      if (t >= tSS2A - 0.25 && t <= tSS2B + 0.95) return true;
      if (t >= tLoopA - 0.6 && t <= tLoopB + 0.5) return true;
      if (t >= tImmB - 0.35 && t <= tImmB + 1.45) return true;
      return false;
    };
    const double alignRate = 110.0 / kRad2Deg;
    Vector3 carrier = rightPT[0];
    for (size_t k = 1; k < gn; k++) {
      const double dt = std::max(1e-4, tArr[k] - tArr[k - 1]);
      const double maxStep = alignRate * dt;
      const Vector3 f = tang[k];
      // Parallel transport the previous carrier onto the current tangent plane.
      Vector3 r = v3Sub(carrier, v3Scale(f, v3Dot(carrier, f)));
      if (v3Len(r) < 1e-5) {
        r = v3Cross(f, Vector3(0, 1, 0));
        if (v3Len(r) < 1e-4) r = carrier;
      }
      r = v3Norm(r);
      const Vector3 rRaw = v3Cross(f, Vector3(0, 1, 0));
      const double rl = v3Len(rRaw);
      if (!inTrickWindow(tArr[k]) && rl > 0.35) {
        const Vector3 target = v3Scale(rRaw, 1.0 / rl);
        const double cosA = clampd(v3Dot(r, target), -1.0, 1.0);
        const double sinA = v3Dot(v3Cross(r, target), f);
        const double a = clampd(std::atan2(sinA, cosA), -maxStep, maxStep);
        // True rotation of the carrier around the forward tangent axis
        // (a chord blend r*cos + target*sin only moves at second order).
        Vector3 rNew = v3Add(v3Scale(r, std::cos(a)), v3Scale(v3Cross(f, r), std::sin(a)));
        const double nl = v3Len(rNew);
        if (nl > 1e-5) r = v3Norm(rNew);
      }
      carrier = r;
      rightPT[k] = carrier;
    }
  }

  pts_ = geo;
  cumS_ = sArr;
  cumT_ = tArr;
  speed_ = spd;
  tangent_ = tang;
  act_.resize(gn);
  tr_.resize(gn);
  curv_.assign(gn, 0.0);
  agl_.resize(gn);

  // Precompute smooth lift load factor and physically coordinated bank angle.
  // Parallel transport handles pitch/roll through loops and split-S; here we
  // only add a smooth lateral bank from lateral acceleration atan2(a_lat, g),
  // clamped to +-68 deg and slew-limited so vertical loops and roll tricks
  // never flip the bank sign across a zero denominator.
  std::vector<double> bankArr(gn, 0.0);
  std::vector<double> gPre(gn, 1.0);
  for (size_t k = 0; k < gn; k++) {
    const Vector3& fPath = tang[k];
    const Vector3& r0 = rightPT[k];
    const Vector3 u0 = v3Norm(v3Cross(r0, fPath));
    const Vector3 lift = v3Add(acc[k], Vector3(0, kGravity, 0));
    gPre[k] = clampd(v3Len(lift) / kGravity, 0.2, 12.0);
    const double aLat = v3Dot(acc[k], r0);
    const double rawBank = std::atan2(aLat, kGravity) * 1.15;
    bankArr[k] = clampd(rawBank, -68.0 / kRad2Deg, 68.0 / kRad2Deg);
    (void)u0;
  }
  {
    auto smoothScalar = [](const std::vector<double>& arr, const std::vector<double>& t, double window) {
      const size_t count = arr.size();
      std::vector<double> out(count, 0.0);
      std::vector<double> pre(count + 1, 0.0);
      for (size_t i = 0; i < count; i++) pre[i + 1] = pre[i] + arr[i];
      size_t l = 0, r = 0;
      for (size_t i = 0; i < count; i++) {
        while (l < i && t[i] - t[l] > window * 0.5) l++;
        if (r < i) r = i;
        while (r + 1 < count && t[r + 1] - t[i] <= window * 0.5) r++;
        const double cnt = static_cast<double>(r - l + 1);
        out[i] = cnt > 0 ? (pre[r + 1] - pre[l]) / cnt : arr[i];
      }
      return out;
    };
    bankArr = smoothScalar(bankArr, tArr, 0.55);
    bankArr = smoothScalar(bankArr, tArr, 0.34);
    // Slew-rate limit at 200 deg/s for silky FPV banking.
    for (size_t k = 1; k < gn; k++) {
      const double maxStep = 110.0 / kRad2Deg * std::max(1e-4, tArr[k] - tArr[k - 1]);
      bankArr[k] = clampd(bankArr[k], bankArr[k - 1] - maxStep, bankArr[k - 1] + maxStep);
    }
  }

  // Bake quaternions & samples once for keyframes/telemetry & smooth evaluation.
  std::vector<Quaternion> qArr(gn);
  std::vector<double> rollUnwrapped(gn, 0.0);
  std::vector<double> gArr = gPre;
  Quaternion prevQ;
  bool havePrevQ = false;
  for (size_t k = 0; k < gn; k++) {
    const double t = tArr[k];
    const Vector3 fPath = tang[k];
    Vector3 r0 = rightPT[k];
    Vector3 u0 = v3Norm(v3Cross(r0, fPath));

    // Explicit trick roll additions (direct function of time, continuous).
    double rollExtra = 0.0;
    // Barrel Roll #1 (THA canyon) and #2 (East Towers): full 360 deg each.
    if (t > tBarrel1A) {
      const double u = clampd((std::min(t, tBarrel1B) - tBarrel1A) / std::max(0.1, tBarrel1B - tBarrel1A), 0.0, 1.0);
      rollExtra += 2.0 * 3.14159265358979323846 * smoothstep(u);
    }
    if (t > tBarrel2A) {
      const double u = clampd((std::min(t, tBarrel2B) - tBarrel2A) / std::max(0.1, tBarrel2B - tBarrel2A), 0.0, 1.0);
      rollExtra += 2.0 * 3.14159265358979323846 * smoothstep(u);
    }

    // Apply bank + rollExtra around forward axis in parallel-transport frame.
    const double phi = bankArr[k] + rollExtra;
    Vector3 uBody = v3Add(v3Scale(r0, -std::sin(phi)), v3Scale(u0, std::cos(phi)));

    // FPV camera uptilt (18..24 deg) + slight nose-down under acceleration.
    const double accelLong = v3Dot(acc[k], fPath);
    const double uptiltDeg = 20.0 - clampd(accelLong * 0.35, -5.0, 5.0);
    const double uptilt = uptiltDeg / kRad2Deg;
    Vector3 fCam = v3Norm(v3Add(v3Scale(fPath, std::cos(uptilt)), v3Scale(uBody, std::sin(uptilt))));
    auto basisQuat = [](const Vector3& fwd, const Vector3& upHint) {
      const Vector3 zAx = v3Scale(fwd, -1.0);
      Vector3 xUse = v3Cross(upHint, zAx);
      if (v3Len(xUse) < 1e-4) {
        xUse = v3Cross(Vector3(0, 1, 0), zAx);
        if (v3Len(xUse) < 1e-4) xUse = Vector3(1, 0, 0);
      }
      const Vector3 xAx = v3Norm(xUse);
      const Vector3 yAx = v3Norm(v3Cross(zAx, xAx));
      return quatFromBasis(xAx, yAx, zAx);
    };
    Quaternion q = basisQuat(fCam, uBody);

    // Look-at blend for the Church Tower Corkscrew: lock the bell tower /
    // spire in frame while stabilising the horizon like a 3-axis gimbal.
    // Blend the final quaternions (slerp) rather than the raw up vectors so
    // the basis never collapses when the two up hints oppose each other.
    if (t >= tCorkA - 0.3 && t <= tCorkB + 0.35) {
      double w = 1.0;
      if (t < tCorkA + 0.55) w = smoothstep((t - (tCorkA - 0.3)) / 0.85);
      else if (t > tCorkB - 0.45) w = 1.0 - smoothstep((t - (tCorkB - 0.45)) / 0.8);
      w = clampd(w, 0.0, 1.0);
      const Vector3 tower(758.4, clampd(geo[k].y + 2.5, 232.0, 254.0), -55.5);
      const Vector3 fLook = v3Norm(v3Sub(tower, geo[k]));
      Vector3 uHint = v3Sub(Vector3(0, 1, 0), v3Scale(fLook, fLook.y));
      if (v3Len(uHint) < 0.15) uHint = u0;
      const Quaternion qLook = basisQuat(fLook, v3Norm(uHint));
      Quaternion qL = qLook;
      if (qL.dot(q) < 0) {
        qL.x = -qL.x;
        qL.y = -qL.y;
        qL.z = -qL.z;
        qL.w = -qL.w;
      }
      q.slerp(qL, w);
      q.normalize();
    }

    // Explicit Split-S / Immelmann inverted roll windows (add after base quat, applied along camera forward).
    auto applyLocalRoll = [&](Quaternion& qq, double angleRad) {
      Quaternion qr;
      qr.setFromAxisAngle(Vector3(0, 0, 1), angleRad);
      qq.multiply(qr);
      qq.normalize();
    };
    double trickRoll = 0.0;
    // Split-S #1: roll inverted at start, roll back upright at end.
    if (t >= tSS1A && t <= tSS1B + 0.9) {
      const double rIn = smoothstep((t - tSS1A) / std::max(0.2, 0.75));
      const double rOut = t > tSS1B - 0.2 ? smoothstep((t - (tSS1B - 0.2)) / 0.85) : 0.0;
      trickRoll = 3.14159265358979323846 * (rIn + rOut);
    }
    // Split-S #2 (Altenbauna NE).
    if (t >= tSS2A && t <= tSS2B + 0.85) {
      const double rIn = smoothstep((t - tSS2A) / std::max(0.2, 0.65));
      const double rOut = t > tSS2B - 0.2 ? smoothstep((t - (tSS2B - 0.2)) / 0.8) : 0.0;
      trickRoll = 3.14159265358979323846 * (rIn + rOut);
    }
    // Immelmann: transport frame ends half-loop inverted; half-roll upright (180) then victory barrel roll (360).
    if (t >= tImmB - 0.25) {
      const double halfRoll = smoothstep((t - (tImmB - 0.25)) / 0.55) * 3.14159265358979323846;
      const double victory = smoothstep((t - (tImmB + 0.15)) / 1.15) * 2.0 * 3.14159265358979323846;
      trickRoll = halfRoll + victory;
    }
    if (trickRoll != 0.0) applyLocalRoll(q, trickRoll);

    // Final hero Pull-Out Reveal: once the Immelmann victory roll completes,
    // the gimbal glides smoothly onto the Baunatal Red-Zone core so the 95 m
    // high finale frames the whole city beneath the sky instead of empty zenith.
    if (t >= tImmB + 1.25) {
      const double w = smoothstep((t - (tImmB + 1.25)) / 0.85);
      if (w > 0.0) {
        const Vector3 cityCore(765.0, 212.0, -150.0);
        Vector3 fLook = v3Sub(cityCore, geo[k]);
        if (v3Len(fLook) > 1.0) {
          fLook = v3Norm(fLook);
          Vector3 uHint = v3Sub(Vector3(0, 1, 0), v3Scale(fLook, fLook.y));
          if (v3Len(uHint) < 0.15) uHint = Vector3(0, 1, 0);
          const Quaternion qLook = basisQuat(fLook, v3Norm(uHint));
          Quaternion qL = qLook;
          if (qL.dot(q) < 0) {
            qL.x = -qL.x;
            qL.y = -qL.y;
            qL.z = -qL.z;
            qL.w = -qL.w;
          }
          q.slerp(qL, w);
          q.normalize();
        }
      }
    }

    if (havePrevQ && q.dot(prevQ) < 0) {
      q.x = -q.x;
      q.y = -q.y;
      q.z = -q.z;
      q.w = -q.w;
    }
    prevQ = q;
    havePrevQ = true;
    qArr[k] = q;

    // Store roll (unwrapped relative to upright) and curvature.
    Euler eu;
    eu.setFromQuaternion(q, Euler::YXZ);
    rollUnwrapped[k] = eu.z * kRad2Deg;
    const double aLat = v3Dot(acc[k], r0);
    curv_[k] = aLat;
    act_[k] = mainActOf(rawActOfSample[k]);
    tr_[k] = trOfSample[k];
    agl_[k] = geo[k].y - groundEstimate(geo[k].x, geo[k].z);
  }

  // Cache baked quaternions/g-force into members via static thread-local? Store in mutable? Simpler: add members not in header? We'll use file-static? Better: sample() re-evaluates from these arrays; store in class members. Since header fixed, we can add private members: let's add via a PIMPL-like map? We'll instead add fields to header now? We can keep qArr/gArr in private members by appending to header.
  // (see header update below)
  quat_.resize(gn);
  g_.resize(gn);
  for (size_t k = 0; k < gn; k++) {
    quat_[k] = qArr[k];
    g_[k] = gArr[k];
  }
}

bool applyFpvWaypointJson(FpvDroneScript& script, const std::string& jsonText) {
  Json doc;
  if (!Json::parse(jsonText, doc)) return false;
  const Json* arr = nullptr;
  if (doc.isArray())
    arr = &doc;
  else if (doc.isObject() && doc.at("waypoints").isArray())
    arr = &doc.at("waypoints");
  else
    return false;
  std::vector<FpvKeyframe> keys;
  for (size_t i = 0; i < arr->array.size(); i++) {
    const Json& j = arr->array[i];
    if (!j.isObject()) continue;
    FpvKeyframe k;
    k.x = j.at("x").asNum();
    k.y = j.at("y").asNum();
    k.z = j.at("z").asNum();
    k.speedKmh = j.at("speed_kmh").isNumber() ? j.at("speed_kmh").number : 120.0;
    if (j.at("trick").isString()) trickFromName(j.at("trick").str, k.trick);
    k.act = j.at("act").isNumber() ? static_cast<int>(std::lround(j.at("act").number)) : 1;
    if (j.at("tag").isString()) k.tag = j.at("tag").str;
    if (!std::isfinite(k.x) || !std::isfinite(k.y) || !std::isfinite(k.z)) return false;
    keys.push_back(std::move(k));
  }
  if (keys.size() < 2) return false;
  script.keys = std::move(keys);
  script.rebuild();
  return true;
}

FpvDroneScript buildBaunatalFpvDroneScript(bool parkhausInterior) {
  FpvDroneScript s;
  const size_t n = sizeof(kRawWaypoints) / sizeof(kRawWaypoints[0]);
  s.keys.reserve(n);
  for (size_t i = 0; i < n; i++) {
    FpvKeyframe k;
    k.x = kRawWaypoints[i].x;
    k.y = kRawWaypoints[i].y;
    k.z = kRawWaypoints[i].z;
    k.speedKmh = kRawWaypoints[i].speedKmh;
    k.trick = kRawWaypoints[i].trick;
    k.act = kRawWaypoints[i].act;
    k.tag = kRawWaypoints[i].tag;
    s.keys.push_back(std::move(k));
  }
  // Optional Parkhaus interior deck hook: splice the verified collision-free
  // multi-level interior fly-through from fpv_parkhaus_waypoints.json
  // (south portal -> EG 210.15 -> West ramp -> SW EG -> SE ramp 1 -> OG1 212.6
  // -> West ramp OG1 -> SW OG1 -> SE ramp 2 -> Roof 215.05 -> roof deck west)
  // between the split-S exit and the existing rooftop corridor. Keeps the
  // "burst onto rooftop deck" tag so telemetry and keyframe selection stay valid.
  if (parkhausInterior) {
    auto findByTag = [&](const std::string& tag) -> size_t {
      for (size_t i = 0; i < s.keys.size(); i++)
        if (s.keys[i].tag == tag) return i;
      return s.keys.size();
    };
    const size_t iRamp = findByTag("south ramp approach");
    const size_t iRoof = findByTag("roof deck west");
    if (iRamp < s.keys.size() && iRoof > iRamp + 3) {
      std::vector<FpvKeyframe> inside = {
          {659.5, 215.50, -40.50, 74, FpvTrickKind::ParkhausRun, 4, "south portal dive"},
          {652.0, 211.00, -41.50, 66, FpvTrickKind::ParkhausRun, 4, "street approach"},
          {650.9, 210.20, -52.20, 62, FpvTrickKind::ParkhausRun, 4, "south portal entry"},
          {650.9, 210.15, -62.00, 62, FpvTrickKind::ParkhausRun, 4, "EG central lane"},
          {650.4, 210.15, -72.00, 62, FpvTrickKind::ParkhausRun, 4, "EG north approach"},
          {646.5, 210.15, -77.50, 62, FpvTrickKind::ParkhausRun, 4, "EG north turn"},
          {636.0, 210.15, -78.50, 62, FpvTrickKind::ParkhausRun, 4, "EG north aisle"},
          {623.5, 210.15, -78.20, 62, FpvTrickKind::ParkhausRun, 4, "EG west entry"},
          {618.2, 210.25, -76.00, 62, FpvTrickKind::ParkhausRun, 4, "EG west corner"},
          {617.5, 210.65, -71.20, 50, FpvTrickKind::ParkhausRun, 4, "west ramp EG"},
          {618.8, 211.35, -65.50, 48, FpvTrickKind::ParkhausRun, 4, "west landing EG"},
          {625.5, 211.35, -64.80, 54, FpvTrickKind::ParkhausRun, 4, "SW EG turn"},
          {637.5, 211.35, -65.60, 62, FpvTrickKind::ParkhausRun, 4, "SW EG run"},
          {650.0, 211.40, -68.20, 60, FpvTrickKind::ParkhausRun, 4, "SE ramp 1 approach"},
          {660.3, 211.80, -71.25, 56, FpvTrickKind::ParkhausRun, 4, "SE ramp 1 mid"},
          {671.5, 212.55, -71.20, 46, FpvTrickKind::ParkhausRun, 4, "north OG1 landing"},
          {674.5, 212.60, -72.40, 44, FpvTrickKind::ParkhausRun, 4, "OG1 east sweep in"},
          {675.7, 212.60, -75.40, 44, FpvTrickKind::ParkhausRun, 4, "OG1 east sweep apex"},
          {674.5, 212.60, -78.40, 44, FpvTrickKind::ParkhausRun, 4, "OG1 east sweep out"},
          {671.5, 212.60, -79.60, 48, FpvTrickKind::ParkhausRun, 4, "OG1 east exit"},
          {656.0, 212.60, -79.20, 60, FpvTrickKind::ParkhausRun, 4, "OG1 north aisle"},
          {639.0, 212.60, -78.60, 60, FpvTrickKind::ParkhausRun, 4, "OG1 north west"},
          {623.5, 212.60, -78.10, 50, FpvTrickKind::ParkhausRun, 4, "OG1 west entry"},
          {618.2, 212.75, -75.80, 48, FpvTrickKind::ParkhausRun, 4, "OG1 west corner"},
          {617.5, 213.05, -71.20, 50, FpvTrickKind::ParkhausRun, 4, "west ramp OG1"},
          {618.8, 213.80, -65.50, 48, FpvTrickKind::ParkhausRun, 4, "west landing OG1"},
          {625.5, 213.80, -64.80, 54, FpvTrickKind::ParkhausRun, 4, "SW OG1 turn"},
          {638.5, 213.80, -65.80, 62, FpvTrickKind::ParkhausRun, 4, "SW OG1 run"},
          {650.5, 213.90, -68.40, 60, FpvTrickKind::ParkhausRun, 4, "SE ramp 2 approach"},
          {660.3, 214.25, -71.25, 54, FpvTrickKind::ParkhausRun, 4, "SE ramp 2 mid"},
          {671.5, 215.05, -71.20, 46, FpvTrickKind::ParkhausRun, 4, "burst onto rooftop deck"},
          {674.5, 215.10, -72.40, 44, FpvTrickKind::ParkhausRun, 4, "roof east sweep in"},
          {675.7, 215.10, -75.40, 44, FpvTrickKind::ParkhausRun, 4, "roof east sweep apex"},
          {674.5, 215.10, -78.40, 44, FpvTrickKind::ParkhausRun, 4, "roof east sweep out"},
          {671.5, 215.10, -79.60, 50, FpvTrickKind::ParkhausRun, 4, "roof north entry"},
          {655.0, 215.20, -79.00, 76, FpvTrickKind::ParkhausRun, 4, "roof north aisle"},
          {639.0, 216.80, -78.00, 82, FpvTrickKind::ParkhausRun, 4, "roof climb west"},
      };
      s.keys.erase(s.keys.begin() + static_cast<long>(iRamp), s.keys.begin() + static_cast<long>(iRoof));
      s.keys.insert(s.keys.begin() + static_cast<long>(iRamp), inside.begin(), inside.end());
    }
  }
  s.rebuild();
  return s;
}

double FpvDroneScript::timeAtDistance(double s) const {
  if (cumS_.empty()) return 0;
  if (s <= 0) return 0;
  if (s >= cumS_.back()) return cumT_.back();
  const auto it = std::lower_bound(cumS_.begin(), cumS_.end(), s);
  const size_t hi = static_cast<size_t>(it - cumS_.begin());
  if (hi == 0) return cumT_[0];
  const size_t lo = hi - 1;
  const double den = cumS_[hi] - cumS_[lo];
  const double a = den > 1e-9 ? (s - cumS_[lo]) / den : 0.0;
  return cumT_[lo] + (cumT_[hi] - cumT_[lo]) * a;
}

double FpvDroneScript::distanceAtTime(double t) const {
  if (cumT_.empty()) return 0;
  if (t <= 0) return 0;
  if (t >= cumT_.back()) return cumS_.back();
  const auto it = std::lower_bound(cumT_.begin(), cumT_.end(), t);
  const size_t hi = static_cast<size_t>(it - cumT_.begin());
  if (hi == 0) return cumS_[0];
  const size_t lo = hi - 1;
  const double den = cumT_[hi] - cumT_[lo];
  const double a = den > 1e-9 ? (t - cumT_[lo]) / den : 0.0;
  return cumS_[lo] + (cumS_[hi] - cumS_[lo]) * a;
}

FpvSample FpvDroneScript::sampleAtDistance(double s) const {
  FpvSample out;
  if (pts_.empty()) return out;
  s = clampd(s, 0.0, cumS_.back());
  const auto it = std::lower_bound(cumS_.begin(), cumS_.end(), s);
  size_t hi = static_cast<size_t>(it - cumS_.begin());
  if (hi >= pts_.size()) hi = pts_.size() - 1;
  const size_t lo = hi > 0 ? hi - 1 : 0;
  const double den = cumS_[hi] - cumS_[lo];
  const double a = den > 1e-9 ? (s - cumS_[lo]) / den : 0.0;

  const Vector3 p = v3Add(v3Scale(pts_[lo], 1 - a), v3Scale(pts_[hi], a));
  const Vector3 v = v3Add(v3Scale(v3Scale(tangent_[lo], speed_[lo]), 1 - a),
                          v3Scale(v3Scale(tangent_[hi], speed_[hi]), a));
  const double sp = speed_[lo] + (speed_[hi] - speed_[lo]) * a;
  Quaternion q = quat_[lo];
  q.slerp(quat_[hi], a);
  q.normalize();
  out.pos = p;
  out.vel = v;
  out.speedKmh = sp * 3.6;
  out.quat = q;
  out.forward = v3Norm(Vector3(0, 0, -1).applyQuaternion(q));
  out.up = v3Norm(Vector3(0, 1, 0).applyQuaternion(q));
  out.right = v3Norm(Vector3(1, 0, 0).applyQuaternion(q));
  Euler eu;
  eu.setFromQuaternion(q, Euler::YXZ);
  out.rollDeg = eu.z * kRad2Deg;
  out.pitchDeg = eu.x * kRad2Deg;
  out.yawDeg = eu.y * kRad2Deg;
  out.fovDeg = clampd(78.0 + (out.speedKmh - 60.0) * 18.0 / 80.0, 78.0, 96.0);
  out.gForce = g_[lo] + (g_[hi] - g_[lo]) * a;
  out.agl = p.y - groundEstimate(p.x, p.z);
  out.timeSec = cumT_[lo] + (cumT_[hi] - cumT_[lo]) * a;
  out.trackDist = s;
  out.act = act_[lo];
  out.trick = tr_[lo];
  out.actName = mainActName(out.act);
  out.trickName = trickDisplayName(out.trick);
  return out;
}

FpvSample FpvDroneScript::sample(double t) const {
  if (cumT_.empty()) return FpvSample{};
  t = clampd(t, 0.0, duration_);
  return sampleAtDistance(distanceAtTime(t));
}

FpvTelemetry FpvDroneScript::telemetry() const {
  FpvTelemetry tel;
  tel.durationSec = duration_;
  tel.trackLengthM = trackLength_;
  tel.actCount = 12;
  for (int a = 1; a <= 12; a++) {
    tel.actNames.push_back({a, mainActName(a)});
    tel.actStart.push_back(-1.0);
    tel.actEnd.push_back(-1.0);
  }
  if (pts_.empty()) return tel;
  for (size_t k = 0; k < pts_.size(); k++) {
    const double kmh = speed_[k] * 3.6;
    tel.minSpeedKmh = std::min(tel.minSpeedKmh, kmh);
    tel.maxSpeedKmh = std::max(tel.maxSpeedKmh, kmh);
    const int a = act_[k];
    if (a >= 1 && a <= 12) {
      if (tel.actStart[a - 1] < 0) tel.actStart[a - 1] = cumT_[k];
      tel.actEnd[a - 1] = cumT_[k];
    }
  }
  tel.avgSpeedKmh = duration_ > 1e-6 ? (trackLength_ / duration_) * 3.6 : 0;
  tel.actCount = 12;

  // Curated signature beats: the 16-shot storyboard moments and trick timestamps.
  auto addBeat = [&](double t, int act, FpvTrickKind tr, const std::string& label) {
    FpvSample sp = sample(t);
    FpvKeyMark m;
    m.t = t;
    m.x = sp.pos.x;
    m.y = sp.pos.y;
    m.z = sp.pos.z;
    m.speedKmh = sp.speedKmh;
    m.act = act;
    m.trick = tr;
    m.label = label;
    tel.keyframes.push_back(std::move(m));
  };
  const size_t n = keys.size();
  auto keyTime = [&](size_t idx) {
    if (idx >= n) return duration_;
    if (idx < keyT_.size()) return keyT_[idx];
    return duration_;
  };
  size_t r1s, r1e, r2s, r2e, corkS, corkE, ss1S, ss1E, loopS, loopE, ss2S, ss2E, immS, immE;
  auto findRange = [&](FpvTrickKind kind, int occ, size_t& i0, size_t& i1) {
    int seen = 0;
    bool in = false;
    size_t start = 0;
    for (size_t i = 0; i < n; i++) {
      const bool is = keys[i].trick == kind;
      if (is && !in) {
        start = i;
        in = true;
      }
      if (in && (!is || i + 1 == n)) {
        const size_t end = is ? i : i - 1;
        if (seen == occ) {
          i0 = start;
          i1 = end;
          return true;
        }
        seen++;
        in = false;
      }
    }
    i0 = i1 = 0;
    return false;
  };
  findRange(FpvTrickKind::BarrelRoll, 0, r1s, r1e);
  findRange(FpvTrickKind::BarrelRoll, 1, r2s, r2e);
  findRange(FpvTrickKind::TowerCorkscrew, 0, corkS, corkE);
  findRange(FpvTrickKind::SplitS, 0, ss1S, ss1E);
  findRange(FpvTrickKind::PowerLoop, 0, loopS, loopE);
  findRange(FpvTrickKind::SplitS, 1, ss2S, ss2E);
  findRange(FpvTrickKind::Immelmann, 0, immS, immE);

  // Find sample times by coordinate proximity for known landmarks.
  auto timeNear = [&](double x, double y, double z) {
    size_t best = 0;
    double bd = 1e18;
    for (size_t k = 0; k < pts_.size(); k++) {
      const double dx = pts_[k].x - x, dy = pts_[k].y - y, dz = pts_[k].z - z;
      const double d = dx * dx + dy * dy + dz * dz;
      if (d < bd) {
        bd = d;
        best = k;
      }
    }
    return cumT_[best];
  };
  const double tCanopyMid = timeNear(675.0, 211.0, -8.3);
  const double tAralMid = timeNear(829.7, 210.9, -414.8);
  const double tStadtpark = timeNear(351.0, 216.7, -642.0);
  const double tAquaDome = timeNear(300.0, 226.2, -675.0);
  const double tParkstadion = timeNear(-59.8, 241.8, -444.8);
  const double tGeno = timeNear(-375.9, 236.5, -490.0);
  const double tBeetle = timeNear(-359.0, 235.2, -731.0);
  const double tFEA = timeNear(200.0, 219.2, -322.0);
  const double tTram = timeNear(562.0, 213.5, -10.0);

  const double tCorkA = keyTime(corkS), tCorkB = keyTime(corkE);
  addBeat(tCanopyMid - 0.5, 2, FpvTrickKind::ThreadNeedle, "ZOB South Canopy Thread-the-Needle");
  addBeat((tCorkA + tCorkB) * 0.5, 3, FpvTrickKind::TowerCorkscrew, "Kirche 720 Tower Corkscrew");
  addBeat(keyTime(corkE) + 0.2, 3, FpvTrickKind::TowerCorkscrew, "Over the Church Cross");
  addBeat((keyTime(ss1S) + keyTime(ss1E)) * 0.5, 3, FpvTrickKind::SplitS, "Split-S Inverted Dive");
  double tRoofBurst = 0.0;
  for (size_t i = 0; i < n; i++)
    if (keys[i].tag == "burst onto rooftop deck") { tRoofBurst = keyTime(i); break; }
  addBeat(tRoofBurst + 0.5, 4, FpvTrickKind::ParkhausRun, "City-Parkhaus Rooftop Burst");
  addBeat(timeNear(618.0, 223.8, -56.5), 4, FpvTrickKind::BankedTurn, "Spiral UFO Dish Orbit");
  double tLoopApex = (keyTime(loopS) + keyTime(loopE)) * 0.5;
  {
    const double tA = loopS < n ? keyTime(loopS) : 0.0;
    const double tB = loopE < n ? keyTime(loopE) : duration_;
    double bestY = -1e18;
    for (int q = 0; q <= 60; q++) {
      const double tq = tA + (tB - tA) * static_cast<double>(q) / 60.0;
      const FpvSample sp = sample(tq);
      if (sp.pos.y > bestY) {
        bestY = sp.pos.y;
        tLoopApex = tq;
      }
    }
  }
  addBeat(tLoopApex, 5, FpvTrickKind::PowerLoop, "360 Vertical Power Loop Apex");
  addBeat(timeNear(778.0, 209.4, -139.0), 6, FpvTrickKind::ThreadNeedle, "Marktplatz Plaza Low Swoop");
  addBeat((keyTime(r2s) + keyTime(r2e)) * 0.5, 6, FpvTrickKind::BarrelRoll, "East Towers Aileron Barrel Roll");
  addBeat(tAralMid, 9, FpvTrickKind::ThreadNeedle, "Aral Fuel Canopy Thread-the-Needle");
  addBeat(timeNear(1092.0, 214.0, -328.5), 7, FpvTrickKind::ThreadNeedle, "Crimson VW Scirocco Skim");
  addBeat((keyTime(ss2S) + keyTime(ss2E)) * 0.5, 8, FpvTrickKind::SplitS, "Altenbauna NE Split-S Dive");
  addBeat(timeNear(950.0, 216.0, -370.0), 8, FpvTrickKind::BankedTurn, "Cineplex Glass Facade Skim");
  addBeat(timeNear(652.0, 230.2, -482.0), 10, FpvTrickKind::BankedTurn, "Musikschule & THS Ridge");
  addBeat(tStadtpark, 10, FpvTrickKind::ThreadNeedle, "Stadtpark Bridge Ultra-Low Skim");
  addBeat(tAquaDome, 10, FpvTrickKind::BankedTurn, "AquaPark Dome Knife-Edge Arc");
  addBeat(tParkstadion, 11, FpvTrickKind::StadiumDive, "Parkstadion 45m Diving Bowl");
  addBeat(tGeno, 11, FpvTrickKind::BankedTurn, "GenoHotel Rotunda Orbit");
  addBeat(tBeetle, 11, FpvTrickKind::BankedTurn, "VW Beetle Roundabout 360 Orbit");
  addBeat(tFEA, 11, FpvTrickKind::Cruise, "Friedrich-Ebert-Allee Top-Speed Sprint");
  addBeat(tTram, 12, FpvTrickKind::Cruise, "Rudolf-Diesel Tram Line 5 Corridor");
  addBeat(keyTime(immS) + 0.9, 12, FpvTrickKind::Immelmann, "THA 5-7 Canyon Pass & Immelmann");
  addBeat((keyTime(immE) + duration_) * 0.5, 12, FpvTrickKind::PullOutReveal, "High Reveal Pull-Out over Baunatal");

  // Sort by time.
  std::sort(tel.keyframes.begin(), tel.keyframes.end(),
            [](const FpvKeyMark& a, const FpvKeyMark& b) { return a.t < b.t; });
  (void)clampd;
  return tel;
}

std::string fpvScriptPlanText(const FpvDroneScript& script) {
  const FpvTelemetry tel = script.telemetry();
  std::ostringstream os;
  os.setf(std::ios::fixed);
  os.precision(1);
  os << "Baunatal Red-Zone FPV Acrobatic Drone Film\n";
  os << "Duration: " << tel.durationSec << " s | Track: " << tel.trackLengthM << " m | Avg: "
     << tel.avgSpeedKmh << " km/h | Speed range: " << tel.minSpeedKmh << ".." << tel.maxSpeedKmh << " km/h\n\n";
  os << "12-Act Breakdown:\n";
  for (int a = 1; a <= 12; a++) {
    const double t0 = tel.actStart[a - 1];
    const double t1 = tel.actEnd[a - 1];
    if (t0 < 0) continue;
    os << "  Act " << (a < 10 ? " " : "") << a << " [" << t0 << "s .. " << t1 << "s] (" << (t1 - t0)
       << "s) " << mainActName(a) << "\n";
  }
  os << "\nTrick & Beat Timestamps:\n";
  for (const FpvKeyMark& m : tel.keyframes) {
    os << "  t=" << m.t << "s  act=" << m.act << "  " << trickDisplayName(m.trick) << "  "
       << m.speedKmh << " km/h  pos=(" << m.x << ", " << m.y << ", " << m.z << ")  " << m.label << "\n";
  }
  return os.str();
}

std::string baunatalFpvDroneMoviePreset(int width, int height, double fps) {
  const FpvDroneScript script = buildBaunatalFpvDroneScript();
  ed::CamPath path;
  path.id = "c-baunatal-fpv";
  path.name = "6-DOF FPV One-Take";
  path.ease = "linear";
  const double dur = script.duration();
  const double step = 0.5;
  for (double t = 0; t < dur - 1e-4; t += step) {
    const FpvSample sp = script.sample(t);
    ed::CamKey k;
    k.t = t;
    k.pose.x = sp.pos.x;
    k.pose.y = sp.pos.y;
    k.pose.z = sp.pos.z;
    k.pose.yaw = std::atan2(-sp.forward.x, -sp.forward.z);
    k.pose.pitch = std::asin(clampd(sp.forward.y, -1.0, 1.0));
    k.pose.fov = sp.fovDeg;
    path.keys.push_back(std::move(k));
  }
  {
    const FpvSample sp = script.sample(dur);
    ed::CamKey k;
    k.t = dur;
    k.pose.x = sp.pos.x;
    k.pose.y = sp.pos.y;
    k.pose.z = sp.pos.z;
    k.pose.yaw = std::atan2(-sp.forward.x, -sp.forward.z);
    k.pose.pitch = std::asin(clampd(sp.forward.y, -1.0, 1.0));
    k.pose.fov = sp.fovDeg;
    path.keys.push_back(std::move(k));
  }
  ed::tidyPath(path);

  ed::Scene scene;
  scene.id = "s-baunatal-fpv-drone";
  scene.name = "Baunatal Red-Zone FPV Drone Film";
  scene.placed = true;
  scene.x = 812.0;
  scene.z = 168.5;
  scene.yaw = -1.5707963267948966;
  scene.hour = 14.5;
  scene.weather = "clear";
  scene.width = width;
  scene.height = height;
  scene.fps = fps;

  ed::SceneStep title;
  title.k = "title";
  title.text = "Baunatal Red-Zone FPV";
  title.sub = "6-DOF Acrobatic Drone | DriveSim 3.0.0";
  title.t = 0;
  title.d = 4.0;
  ed::SceneStep fly;
  fly.k = "path";
  fly.ref = path.id;
  fly.t = 0;
  fly.d = dur;
  scene.steps = {title, fly};
  ed::tidyScene(scene);
  return ed::sceneDocument(scene, {}, {path}).stringify();
}

}  // namespace fs
