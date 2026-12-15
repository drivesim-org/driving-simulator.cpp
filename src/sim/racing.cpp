// SPDX-License-Identifier: AGPL-3.0-only
#include "sim/racing.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace fs {

namespace {

constexpr double PI_V = 3.14159265358979323846;

double wrapAngle(double a) {
  a = std::fmod(a + PI_V, 2.0 * PI_V);
  return a < 0 ? a + PI_V : a - PI_V;
}

inline size_t wrapIndex(int64_t idx, size_t M) {
  const int64_t m = static_cast<int64_t>(M);
  int64_t r = idx % m;
  if (r < 0) r += m;
  return static_cast<size_t>(r);
}

double signedDiffArc(double fromS, double toS, double totalLength) {
  double d = std::fmod(toS - fromS, totalLength);
  if (d < -totalLength * 0.5) d += totalLength;
  if (d > totalLength * 0.5) d -= totalLength;
  return d;
}

struct CtrlPt {
  double x, y, z;
  double bankDeg;
  bool concrete;
  bool clip;
};

// Iconic scaled Nürburgring GP + Nordschleife control points (~3.07 km thrilling full-speed circuit).
// Origin (0,0,0) = Start/Finish gantry on a dead-straight main straight heading North (-Z).
// Features: T1, Hatzenbach, Flugplatz, Schwedenkreuz, Aremberg, Fuchsröhre, Adenauer Forst,
// banked 16.5-degree concrete Caracciola-Karussell, Pflanzgarten, and Döttinger Höhe straight
// into a clean wide Hohenrain / final hairpin (minimum corner radius ~16.5 m, zero ribbon overlap).
const std::vector<CtrlPt>& nuerburgringControlPoints() {
  static const auto* pts = new std::vector<CtrlPt>{
      {0, 0.0, 0, 0, false, false},              // CP0: Start/Finish Gantry (s = 0, dead-straight heading -Z)
      {0, 0.0, -145, 0, false, false},           // CP1: Main straight -> 150/100/50m T1 braking zone
      {24, -2.5, -260, 0, false, true},          // CP2: T1 right-hander
      {98, -5.0, -298, 0, false, false},         // CP3: Hatzenbach approach
      {158, -7.5, -240, 0, false, true},         // CP4: Hatzenbach S-bend
      {228, -4.0, -285, 0, false, true},         // CP5: Hatzenbach exit
      {318, 6.5, -320, 0, false, false},         // CP6: Quiddelbacher Höhe climb
      {408, 14.0, -282, 0, false, true},         // CP7: Flugplatz crest & blind right
      {486, 10.0, -172, 0, false, false},        // CP8: Kottenborn fast run
      {540, 3.0, -45, 0, false, true},           // CP9: Schwedenkreuz high-speed sweeper
      {520, -4.0, 95, 0, false, false},          // CP10: Aremberg braking zone
      {445, -9.0, 175, 0, false, true},          // CP11: Fuchsröhre compression dip
      {368, -3.5, 248, 0, false, true},          // CP12: Adenauer Forst chicane
      {332, 4.0, 338, 0, false, false},          // CP13: Metzgesfeld climb
      {246, 10.5, 372, 0, false, true},          // CP14: Kallenhard / Klostertal approach
      {195, 14.5, 410, 7.5, false, false},       // CP15: Steilstrecke / Karussell entry dip
      {195, 16.0, 464, 15.8, true, true},        // CP16: CARACCIOLA-KARUSSELL entry (16° concrete LEFT banking)
      {248, 16.8, 498, 16.5, true, true},        // CP17: CARACCIOLA-KARUSSELL apex bowl (16.5° concrete banking)
      {304, 17.5, 490, 15.0, true, true},        // CP18: CARACCIOLA-KARUSSELL banked exit
      {346, 16.0, 532, 0, false, false},         // CP19: Hohe Acht exit turn
      {266, 13.5, 592, 0, false, true},          // CP20: Wippermann right-hander
      {136, 11.5, 544, 0, false, true},          // CP21: Brünnchen spectator corner
      {35, 7.5, 458, 0, false, true},            // CP22: Pflanzgarten crest & jump
      {-58, 4.0, 378, 0, false, false},          // CP23: Schwalbenschwanz fast left-right
      {-142, 2.0, 294, 0, false, false},         // CP24: Galgenkopf entry
      {-162, 0.5, 198, 0, false, false},         // CP25: Döttinger Höhe long straight start
      {-184, 0.0, 118, 0, false, false},         // CP26: Döttinger Höhe wind-out / braking approach
      {-148, 0.0, 88, 0, false, true},           // CP27: Hohenrain sweeping left-right
      {-36, 0.0, 191.5, 0, false, true},         // CP28: Hohenrain exit corner
      {0, 0.0, 142, 0, false, false},            // CP29: Straight grid approach behind gantry
  };
  return *pts;
}

double catmull(double p0, double p1, double p2, double p3, double t) {
  const double t2 = t * t, t3 = t2 * t;
  return 0.5 * ((2.0 * p1) + (-p0 + p2) * t + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2 +
                (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3);
}

std::string fmtLapTime(double sec) {
  if (!(sec > 0.0)) return "--:--.--";
  const int mins = static_cast<int>(sec) / 60;
  const double rem = sec - mins * 60.0;
  char buf[32];
  std::snprintf(buf, sizeof buf, "%d:%05.2f", mins, rem);
  return buf;
}

// Point-to-segment projection helper (in XZ plane); returns distance^2 and writes clamped param `tOut`.
double projectSegment(double x, double z, double ax, double az, double bx, double bz,
                      double& tOut, double& px, double& pz) {
  const double dx = bx - ax;
  const double dz = bz - az;
  const double l2 = dx * dx + dz * dz;
  double t = l2 > 1e-8 ? ((x - ax) * dx + (z - az) * dz) / l2 : 0.0;
  t = std::clamp(t, 0.0, 1.0);
  px = ax + dx * t;
  pz = az + dz * t;
  const double ex = x - px;
  const double ez = z - pz;
  tOut = t;
  return ex * ex + ez * ez;
}

}  // namespace

// ----------------------------------------------------------------------------- NuerburgringTrack

double NuerburgringTrack::surfaceY(const TrackSample& st, double lat) {
  const double hw = st.width * 0.5;
  const double bLat = std::clamp(lat, -hw, hw);
  const double sb = std::sin(st.bankRad);
  if (std::abs(st.bankRad) < 1e-6) return st.y;
  if (bLat <= KARUSSELL_SPLIT_LAT) {
    return st.y + sb * (bLat - KARUSSELL_REF_LAT);
  }
  const double ySplit = st.y + sb * (KARUSSELL_SPLIT_LAT - KARUSSELL_REF_LAT);
  const double sOuter = std::sin(st.bankRad * 0.24);
  const double cB = std::clamp(st.concreteBlend, 0.0, 1.0);
  const double d = bLat - KARUSSELL_SPLIT_LAT;
  // C1-continuous lateral transition from inner banking slope `sb` to outer ring slope `sOuter`.
  // S(k) = k^3*(1 - 0.5*k) satisfies S(0)=0, S'(0)=0, S(1)=0.5, S'(1)=1.
  // As cB -> 0, this smoothly reduces to `ySplit + sb * d` (zero discontinuity at Karussell limits!).
  const double W = KARUSSELL_TRANS_W;
  if (d <= W) {
    const double k = d / W;
    const double S = k * k * k * (1.0 - 0.5 * k);
    return ySplit + sb * d + cB * (sOuter - sb) * W * S;
  }
  const double S = 0.5;
  const double yTrans = ySplit + sb * W + cB * (sOuter - sb) * W * S;
  const double slopeEnd = sb + cB * (sOuter - sb);
  return yTrans + slopeEnd * (d - W);
}

double NuerburgringTrack::surfaceBankAt(const TrackSample& st, double lat) {
  if (std::abs(st.bankRad) < 1e-6) return 0.0;
  const double hw = st.width * 0.5;
  const double bLat = std::clamp(lat, -hw, hw);
  if (bLat <= KARUSSELL_SPLIT_LAT) return st.bankRad;
  const double sb = std::sin(st.bankRad);
  const double sOuter = std::sin(st.bankRad * 0.24);
  const double cB = std::clamp(st.concreteBlend, 0.0, 1.0);
  const double d = bLat - KARUSSELL_SPLIT_LAT;
  const double W = KARUSSELL_TRANS_W;
  double slope = sb;
  if (d < W) {
    const double k = d / W;
    slope = sb + cB * (sOuter - sb) * (4.0 * k - 3.0 * k * k);
  } else {
    slope = sb + cB * (sOuter - sb);
  }
  return std::asin(std::clamp(slope, -0.95, 0.95));
}

int NuerburgringTrack::sectorAt(double s) const {
  if (totalLength <= 1e-3) return 0;
  double w = std::fmod(s, totalLength);
  if (w < 0.0) w += totalLength;
  const double f = w / totalLength;
  if (f < 0.34) return 0;
  if (f < 0.68) return 1;
  return 2;
}

bool NuerburgringTrack::isPitOpening(double s, double totalLength) {
  if (totalLength <= 1e-3) return false;
  double w = std::fmod(s, totalLength);
  if (w < 0.0) w += totalLength;
  return w < PIT_OPENING_FORWARD || w > totalLength - PIT_OPENING_BACK;
}

double NuerburgringTrack::barrierLatAt(const TrackSample& st, double side, double totalLength,
                                       bool* outTire, bool* outPit) {
  const double hw = st.width * 0.5;
  const double pres = std::clamp(side > 0.0 ? st.tirePresenceR : st.tirePresenceL, 0.0, 1.0);
  // Smooth continuous funnel between Armco steel guardrail (8.05 m beyond hw) and
  // energy-absorbing red/white tire barrier face (6.0 m beyond hw).
  const double armcoLat = hw + ARMCO_OFFSET;
  const double tireLat = hw + TIRE_BARRIER_INNER;
  const double outerBar = armcoLat + (tireLat - armcoLat) * pres;
  if (side > 0.0 && totalLength > 1e-3) {
    double w = std::fmod(st.s, totalLength);
    if (w < 0.0) w += totalLength;
    const double pitLat = hw + PIT_WALL_INNER;
    const bool inPit = (w < PIT_OPENING_FORWARD) || (w > totalLength - PIT_OPENING_BACK);
    if (inPit) {
      if (outTire) *outTire = false;
      if (outPit) *outPit = true;
      return pitLat;
    }
    if (outPit) *outPit = false;
    // Smooth C1 funnel just outside the concrete pit wall ends so crossing the pit-opening
    // boundary (e.g. at s = L - 60 or s = 20) never snaps the car across a 6 m barrier step.
    if (w >= PIT_OPENING_FORWARD && w < PIT_OPENING_FORWARD + PIT_FUNNEL_LEN) {
      const double t = (w - PIT_OPENING_FORWARD) / PIT_FUNNEL_LEN;
      const double sm = t * t * (3.0 - 2.0 * t);
      if (outTire) *outTire = false;
      return pitLat + (outerBar - pitLat) * sm;
    }
    const double enterW = totalLength - PIT_OPENING_BACK;
    if (w > enterW - PIT_FUNNEL_LEN && w <= enterW) {
      const double t = (enterW - w) / PIT_FUNNEL_LEN;  // 0 at pit-wall start, 1 at outer end
      const double sm = t * t * (3.0 - 2.0 * t);
      if (outTire) *outTire = false;
      return pitLat + (outerBar - pitLat) * sm;
    }
  }
  if (outPit) *outPit = false;
  if (outTire) *outTire = pres > 0.30;
  return outerBar;
}

double NuerburgringTrack::gridArc(int slot, double totalLength) {
  double s = totalLength - GRID_START_BACK - static_cast<double>(slot) * GRID_SPACING;
  if (totalLength > 1e-3) {
    s = std::fmod(s, totalLength);
    if (s < 0.0) s += totalLength;
  }
  return s;
}

double NuerburgringTrack::gridLat(int slot) {
  return (slot % 2 == 0) ? -GRID_LAT : GRID_LAT;
}

void NuerburgringTrack::build(double ox, double oy, double oz) {
  originX = ox;
  originY = oy;
  originZ = oz;
  samples.clear();
  sampleHint_ = 0;

  const auto& cp = nuerburgringControlPoints();
  const size_t N = cp.size();
  constexpr int SUB = 14;  // 30 x 14 = 420 smooth track stations (~7.3 m avg spacing)
  samples.reserve(N * SUB);

  for (size_t i = 0; i < N; i++) {
    const CtrlPt& p0 = cp[(i + N - 1) % N];
    const CtrlPt& p1 = cp[i];
    const CtrlPt& p2 = cp[(i + 1) % N];
    const CtrlPt& p3 = cp[(i + 2) % N];
    for (int k = 0; k < SUB; k++) {
      const double t = static_cast<double>(k) / SUB;
      const double stEase = t * t * (3.0 - 2.0 * t);
      TrackSample s;
      s.x = ox + catmull(p0.x, p1.x, p2.x, p3.x, t);
      s.y = oy + catmull(p0.y, p1.y, p2.y, p3.y, t);
      s.z = oz + catmull(p0.z, p1.z, p2.z, p3.z, t);
      const double bankDeg = p1.bankDeg * (1.0 - stEase) + p2.bankDeg * stEase;
      s.bankRad = bankDeg * (PI_V / 180.0);
      // Smooth longitudinal blend: 0 -> 1 across full entry segment, 1 -> 0 across exit segment.
      double cBlend = 0.0;
      if (p1.concrete && p2.concrete) cBlend = 1.0;
      else if (p1.concrete) cBlend = 1.0 - stEase;
      else if (p2.concrete) cBlend = stEase;
      s.concreteBlend = std::clamp(cBlend, 0.0, 1.0);
      s.concreteInner = s.concreteBlend > 0.5;
      s.clipZone = (p1.clip && t < 0.45) || (p2.clip && t > 0.55);
      s.width = 12.0;
      samples.push_back(s);
    }
  }

  // Compute tangents, right vectors, arc length, curvature, sectors, curbs & tier barriers.
  const size_t M = samples.size();
  double accum = 0.0;
  for (size_t i = 0; i < M; i++) {
    TrackSample& cur = samples[i];
    const TrackSample& prev = samples[(i + M - 1) % M];
    const TrackSample& next = samples[(i + 1) % M];
    if (i > 0) accum += std::hypot(cur.x - prev.x, cur.z - prev.z);
    cur.s = accum;
    const double dx = next.x - prev.x;
    const double dz = next.z - prev.z;
    const double len = std::max(1e-6, std::hypot(dx, dz));
    cur.tx = dx / len;
    cur.tz = dz / len;
    // Right-hand side of tangent (tx, tz) in XZ (+X right when heading -Z): (-tz, tx)
    cur.rx = -cur.tz;
    cur.rz = cur.tx;
  }
  totalLength = accum + std::hypot(samples[0].x - samples.back().x, samples[0].z - samples.back().z);

  for (size_t i = 0; i < M; i++) {
    const TrackSample& prev = samples[(i + M - 2) % M];
    const TrackSample& next = samples[(i + 2) % M];
    const double h0 = std::atan2(-prev.tx, -prev.tz);
    const double h1 = std::atan2(-next.tx, -next.tz);
    const double ds = std::max(1.0, std::hypot(next.x - prev.x, next.z - prev.z));
    samples[i].curvature = wrapAngle(h1 - h0) / ds;
    samples[i].curbLeft = samples[i].curvature > 0.0042 || samples[i].concreteInner;
    samples[i].curbRight = samples[i].curvature < -0.0042;
    samples[i].sector = sectorAt(samples[i].s);
  }

  // Smooth local corner envelope & outer tire-barrier funnel presence (zero discontinuity!).
  // Each station gets `corridorCurvature` = local max |curvature| across +/- 3 stations (~22 m),
  // and `tirePresenceL/R` ramps smoothly to 1.0 on the outer side of corners before tapering back to Armco.
  std::vector<double> rawTireL(M, 0.0), rawTireR(M, 0.0);
  for (size_t i = 0; i < M; i++) {
    double cmax = std::abs(samples[i].curvature);
    for (int off = -3; off <= 3; off++) {
      const size_t j = wrapIndex(static_cast<int64_t>(i) + off, M);
      cmax = std::max(cmax, std::abs(samples[j].curvature));
    }
    samples[i].corridorCurvature = cmax;
    const bool corner = cmax >= 0.0050 || samples[i].concreteInner;
    if (corner) {
      if (samples[i].curvature >= 0.0) rawTireR[i] = 1.0;
      else rawTireL[i] = 1.0;
    }
  }
  // Forward & backward smooth tapering over 8 stations (~55 m) so Armco funnels smoothly
  // into the red/white tire barrier before each corner and flares back out on exit.
  const auto taperSide = [&](const std::vector<double>& raw, std::vector<double>& out) {
    constexpr int TAPER = 8;
    out.assign(M, 0.0);
    // Propagate maximum presence outward by TAPER stations using linear decay.
    for (int pass = 0; pass < 2; pass++) {
      std::vector<double> src = (pass == 0) ? raw : out;
      for (size_t i = 0; i < M; i++) {
        const double v = src[i];
        if (v <= 0.0) continue;
        for (int off = -TAPER; off <= TAPER; off++) {
          const size_t j = wrapIndex(static_cast<int64_t>(i) + off, M);
          const double fall = std::clamp(1.0 - std::abs(off) / static_cast<double>(TAPER + 1), 0.0, 1.0);
          out[j] = std::max(out[j], v * std::min(1.0, 1.35 * fall));
        }
      }
    }
    // One light smoothing pass for C1 transitions.
    const std::vector<double> cpY = out;
    for (size_t i = 0; i < M; i++) {
      out[i] = 0.25 * cpY[(i + M - 1) % M] + 0.50 * cpY[i] + 0.25 * cpY[(i + 1) % M];
    }
  };
  std::vector<double> smoothL, smoothR;
  taperSide(rawTireL, smoothL);
  taperSide(rawTireR, smoothR);
  for (size_t i = 0; i < M; i++) {
    samples[i].tirePresenceL = std::clamp(smoothL[i], 0.0, 1.0);
    samples[i].tirePresenceR = std::clamp(smoothR[i], 0.0, 1.0);
  }

  // Compute true out-in-out apex racing line & braking zones via forward/backward curvature kernel!
  std::vector<double> rawLine(M, 0.0);
  for (size_t i = 0; i < M; i++) {
    const double hw = samples[i].width * 0.5;
    if (samples[i].concreteInner) {
      // Dive cleanly into the banked Caracciola-Karussell inner concrete dish!
      rawLine[i] = -hw * 0.54;
    } else {
      const double cHere = samples[i].curvature;
      const double cAhead = samples[(i + 7) % M].curvature;
      const double cBack = samples[(i + M - 6) % M].curvature;
      double target = -cHere * 270.0;
      if (std::abs(cHere) < 0.0045 && std::abs(cAhead) >= 0.0060) {
        target += cAhead * 200.0;  // setup wide on braking approach
      }
      if (std::abs(cHere) < 0.0045 && std::abs(cBack) >= 0.0060) {
        target += cBack * 165.0;   // natural exit track-out
      }
      rawLine[i] = std::clamp(target, -hw * 0.62, hw * 0.62);
    }
    const double cJump = std::abs(samples[(i + 5) % M].corridorCurvature) - std::abs(samples[i].corridorCurvature);
    samples[i].brakeZone = (cJump > 0.0042) ||
                           (std::abs(samples[(i + 4) % M].corridorCurvature) > 0.011 &&
                            std::abs(samples[i].corridorCurvature) < 0.0075);
  }
  // 2-pass Gaussian smoothing for silky-smooth racing line
  for (int pass = 0; pass < 2; pass++) {
    std::vector<double> sm(M, 0.0);
    for (size_t i = 0; i < M; i++) {
      sm[i] = 0.12 * rawLine[(i + M - 2) % M] + 0.22 * rawLine[(i + M - 1) % M] + 0.32 * rawLine[i] +
              0.22 * rawLine[(i + 1) % M] + 0.12 * rawLine[(i + 2) % M];
    }
    rawLine.swap(sm);
  }
  for (size_t i = 0; i < M; i++) samples[i].racingLineLat = rawLine[i];
}

double NuerburgringTrack::idealLineLat(double s) const {
  if (samples.empty()) return 0.0;
  return atArc(s).racingLineLat;
}

TrackSample NuerburgringTrack::atArc(double s) const {
  if (samples.empty()) return {};
  const double M = static_cast<double>(samples.size());
  if (totalLength <= 1e-6) return samples[0];
  double w = std::fmod(s, totalLength);
  if (w < 0.0) w += totalLength;
  auto it = std::lower_bound(samples.begin(), samples.end(), w, [](const TrackSample& a, double v) { return a.s < v; });
  size_t i1 = (it == samples.end()) ? 0 : static_cast<size_t>(it - samples.begin());
  size_t i0 = (i1 + samples.size() - 1) % samples.size();
  const TrackSample& a = samples[i0];
  const TrackSample& b = samples[i1];
  const double seg = (i1 == 0) ? (totalLength - a.s) : (b.s - a.s);
  const double d = (i1 == 0 && w < a.s) ? (w + totalLength - a.s) : (w - a.s);
  const double t = seg > 1e-4 ? std::clamp(d / seg, 0.0, 1.0) : 0.0;
  (void)M;
  TrackSample out = a;
  out.x = a.x + (b.x - a.x) * t;
  out.y = a.y + (b.y - a.y) * t;
  out.z = a.z + (b.z - a.z) * t;
  out.tx = a.tx + (b.tx - a.tx) * t;
  out.tz = a.tz + (b.tz - a.tz) * t;
  const double l = std::max(1e-6, std::hypot(out.tx, out.tz));
  out.tx /= l;
  out.tz /= l;
  out.rx = -out.tz;
  out.rz = out.tx;
  out.s = w;
  out.bankRad = a.bankRad + (b.bankRad - a.bankRad) * t;
  out.concreteBlend = a.concreteBlend + (b.concreteBlend - a.concreteBlend) * t;
  out.concreteInner = out.concreteBlend > 0.5;
  out.curvature = a.curvature + (b.curvature - a.curvature) * t;
  out.corridorCurvature = std::lerp(a.corridorCurvature, b.corridorCurvature, t);
  out.tirePresenceL = std::lerp(a.tirePresenceL, b.tirePresenceL, t);
  out.tirePresenceR = std::lerp(a.tirePresenceR, b.tirePresenceR, t);
  out.racingLineLat = a.racingLineLat + (b.racingLineLat - a.racingLineLat) * t;
  out.curbLeft = a.curbLeft || b.curbLeft;
  out.curbRight = a.curbRight || b.curbRight;
  out.clipZone = a.clipZone || b.clipZone;
  out.brakeZone = a.brakeZone || b.brakeZone;
  out.sector = (t < 0.5) ? a.sector : b.sector;
  return out;
}

TrackProjection NuerburgringTrack::project(double x, double z, size_t hintIdx) const {
  TrackProjection out;
  if (samples.empty()) {
    out.y = originY;
    return out;
  }
  if (!std::isfinite(x) || !std::isfinite(z)) {
    // Defensive fallback: a non-finite coordinate never produces NaNs from projection.
    x = samples[0].x;
    z = samples[0].z;
  }
  const size_t M = samples.size();

  struct SegBest {
    size_t i = 0;
    double t = 0.0;
    double d2 = 1e18;
    double s = 0.0;
  };

  auto evalSegment = [&](size_t i) -> SegBest {
    const size_t j = (i + 1) % M;
    const TrackSample& a = samples[i];
    const TrackSample& b = samples[j];
    double t = 0.0, px = 0.0, pz = 0.0;
    const double d2 = projectSegment(x, z, a.x, a.z, b.x, b.z, t, px, pz);
    const double segLen = (j == 0) ? (totalLength - a.s) : (b.s - a.s);
    double s = a.s + segLen * t;
    if (s >= totalLength) s -= totalLength;
    return SegBest{i, t, d2, s};
  };

  // 1. Fast local window around hintIdx (radius 14 segments ~ 100 m covers one physics step easily).
  SegBest best;
  const int win = 14;
  bool bestAtEdge = false;
  if (hintIdx < M) {
    for (int off = -win; off <= win; off++) {
      const size_t i = wrapIndex(static_cast<int64_t>(hintIdx) + off, M);
      const SegBest cand = evalSegment(i);
      if (cand.d2 < best.d2) {
        best = cand;
        bestAtEdge = (off == -win || off == win);
      }
    }
  }
  // 2. Full-track fallback whenever far from centerline (>6 m) OR clamped at hint-window boundary.
  const double fullThresh = 16.0 * 16.0;
  if (hintIdx >= M || best.d2 > fullThresh || (bestAtEdge && best.d2 > 0.25)) {
    SegBest globalBest;
    for (size_t i = 0; i < M; i++) {
      const SegBest cand = evalSegment(i);
      if (cand.d2 < globalBest.d2) globalBest = cand;
    }
    best = globalBest;
  }

  const TrackSample& stA = samples[best.i];
  const TrackSample& stB = samples[(best.i + 1) % M];
  // Interpolate smoothly along the true projected segment
  const double t = best.t;
  double tx = stA.tx + (stB.tx - stA.tx) * t;
  double tz = stA.tz + (stB.tz - stA.tz) * t;
  const double tl = std::max(1e-6, std::hypot(tx, tz));
  tx /= tl;
  tz /= tl;
  const double rx = -tz;
  const double rz = tx;
  // Signed lateral offset relative to the exact segment point on the centerline
  const double segLen = (best.i + 1 == M) ? (totalLength - stA.s) : (stB.s - stA.s);
  const double cx = stA.x + (stB.x - stA.x) * t;
  const double cz = stA.z + (stB.z - stA.z) * t;
  const double lat = (x - cx) * rx + (z - cz) * rz;
  (void)segLen;

  // Use atArc for smooth banking, racingLine & curb interpolation at exact projected arc s
  const TrackSample interp = atArc(best.s);
  // Override tangent with the exact local segment tangent for maximum smoothness near corners
  const double useTx = (std::abs(interp.tx * tx + interp.tz * tz) > 0.92) ? interp.tx : tx;
  const double useTz = (std::abs(interp.tx * tx + interp.tz * tz) > 0.92) ? interp.tz : tz;
  const double useRx = -useTz;
  const double useRz = useTx;
  const double latExact = (x - interp.x) * useRx + (z - interp.z) * useRz;
  // Prefer lat computed on the segment between stations for exactness (avoids 1-2 cm chord sag on curves)
  const double finalLat = (best.t > 0.01 && best.t < 0.99) ? lat : latExact;

  const double hw = interp.width * 0.5;
  out.idx = best.i;
  out.s = best.s;
  out.lat = finalLat;
  out.yaw = std::atan2(-useTx, -useTz);
  out.bank = surfaceBankAt(interp, finalLat);
  out.curvature = interp.curvature;
  out.y = surfaceY(interp, finalLat);
  const double alat = std::abs(finalLat);
  out.onAsphalt = alat <= hw;
  out.onConcrete = out.onAsphalt && interp.concreteBlend > 0.5 && finalLat <= KARUSSELL_SPLIT_LAT;
  out.onCurb = alat > hw && alat <= hw + 1.15;
  out.onGravel = alat > hw + 1.15 && alat <= hw + 9.0;
  // Lateral distance to nearest active apex kerb (for drift proximity-to-apex bonus)
  double ad = 99.0;
  if (interp.curbLeft || interp.clipZone) ad = std::min(ad, std::abs(finalLat - (-hw)));
  if (interp.curbRight || interp.clipZone) ad = std::min(ad, std::abs(finalLat - hw));
  out.apexDist = ad;
  return out;
}

void NuerburgringTrack::sample(double x, double z, double yRef, GroundSample& out) {
  (void)yRef;
  if (!std::isfinite(x) || !std::isfinite(z)) {
    x = samples.empty() ? originX : samples[0].x;
    z = samples.empty() ? originZ : samples[0].z;
  }
  if (samples.empty()) {
    out.y = std::isfinite(originY) ? originY : 0.0;
    out.nx = 0.0;
    out.ny = 1.0;
    out.nz = 0.0;
    out.grip = 0.56;
    out.rolling = 3.2;
    return;
  }
  const TrackProjection p = project(x, z, sampleHint_);
  sampleHint_ = p.idx;
  const TrackSample st = atArc(p.s);
  out.y = std::isfinite(p.y) ? p.y : (std::isfinite(originY) ? originY : 0.0);
  // Normal tilted inward by exact local banking angle (real Karussell centripetal support!)
  const double sb = std::sin(p.bank);
  const double cb = std::cos(p.bank);
  out.nx = -st.rx * sb;
  out.ny = cb;
  out.nz = -st.rz * sb;
  if (p.onAsphalt) {
    out.grip = p.onConcrete ? 0.97 : 1.09;
    out.rolling = p.onConcrete ? 1.06 : 1.0;
    // Subtle C1-smooth concrete slab joint rumble in the Karussell trough
    if (p.onConcrete) {
      const double phase = std::fmod(p.s, 3.6) - 1.8;
      out.y -= 0.006 * std::exp(-(phase * phase) / 0.015);
    }
  } else if (p.onCurb) {
    out.grip = 0.92;
    out.rolling = 1.35;
    out.y += 0.032 * std::sin(p.s * 3.2);
  } else if (p.onGravel) {
    out.grip = 0.48;
    out.rolling = 5.4;
  } else {
    out.grip = 0.56;
    out.rolling = 3.2;
  }
  if (!std::isfinite(out.y)) out.y = std::isfinite(originY) ? originY : 0.0;
  if (!std::isfinite(out.nx) || !std::isfinite(out.ny) || !std::isfinite(out.nz)) {
    out.nx = 0.0;
    out.ny = 1.0;
    out.nz = 0.0;
  }
}

void NuerburgringTrack::gridPose(int slot, double& x, double& y, double& z, double& yaw) const {
  const double sBack = gridArc(slot, totalLength);
  const TrackSample st = atArc(sBack);
  const double lat = gridLat(slot);
  x = st.x + st.rx * lat;
  z = st.z + st.rz * lat;
  y = surfaceY(st, lat);
  yaw = std::atan2(-st.tx, -st.tz);
}

// ----------------------------------------------------------------------------- RacingSession

void RacingSession::start(RaceKind mode, int laps, int botCount, double ox, double oy, double oz) {
  kind = mode;
  totalLaps = std::clamp(laps, 1, 10);
  track.build(ox, oy, oz);
  bots.clear();
  remotes.clear();

  static const char* NAMES[5] = {"K. Schmidt", "L. Weber", "M. Hoffmann", "S. Braun", "T. Richter"};
  static const int PAINTS[5] = {0xc82222, 0x1d4e89, 0xd99b18, 0x1f6e43, 0x7c3298};
  // Real Blender GLB model identifiers (VehicleStream::carAssetId / carModelDims)
  static const char* MODELS[5] = {"passat3bg", "golf4", "bora", "e39", "a4"};
  // Realistic street/corner-carved rival stats: top speed (m/s), lateral grip m/s^2,
  // launch traction m/s^2, power-to-mass anchor (W/kg), planned braking decel m/s^2.
  struct BotStat {
    double topSpeed, latGrip, launchAccel, powerAnchor, brakeDecel;
  };
  // Tuned so bot 0-100 km/h (~6.8..8.6 s) and peak speeds (159..189 km/h) are realistic for
  // street/sport rivals and clearly beatable by a tuned 460 PS Passat W8 (~4.9 s automatic).
  static const BotStat STATS[5] = {
      {48.5, 8.85, 4.65, 99.0, 10.2},   // passat3bg rival (tuned TDI/GP)
      {44.5, 8.20, 4.20, 86.0, 9.9},    // golf4 rival
      {45.2, 8.30, 4.30, 89.0, 10.0},   // bora rival
      {52.5, 9.10, 4.75, 112.0, 10.6},  // e39 RWD rival (strong on Döttinger straight)
      {48.0, 8.90, 4.55, 99.0, 10.3},   // a4 rival
  };

  const int nBots = (mode == RaceKind::Drift) ? std::min(botCount, 2) : std::clamp(botCount, 0, 5);
  for (int i = 0; i < nBots; i++) {
    RaceBot b;
    b.name = NAMES[i % 5];
    b.paintHex = PAINTS[i % 5];
    b.modelId = MODELS[i % 5];
    track.gridPose(i, b.x, b.y, b.z, b.yaw);
    b.s = NuerburgringTrack::gridArc(i, track.totalLength);
    b.targetLat = NuerburgringTrack::gridLat(i);
    b.skill = 0.86 + static_cast<double>(i) * 0.042;
    const BotStat& st = STATS[i % 5];
    b.modelTopSpeed = st.topSpeed;
    b.modelLatGrip = st.latGrip;
    b.modelLaunchAccel = st.launchAccel;
    b.modelPowerAccel = st.powerAnchor;
    b.modelBrakeDecel = st.brakeDecel;
    b.lap = 1;
    b.crossedStartLine = false;
    b.hintIdx = 0;
    bots.push_back(std::move(b));
  }

  countdown = 3.5;
  startLightsLit = 1;
  goDisplayTimer = 0.0;
  raceTime = 0.0;
  playerLap = 1;
  currentSector = 0;
  playerS = NuerburgringTrack::gridArc(nBots, track.totalLength);
  playerPrevS = playerS;
  lapStartTime = 0.0;
  sectorStartTime = 0.0;
  bestLapTime = 0.0;
  lastLapTime = 0.0;
  sectorTimes = {0.0, 0.0, 0.0};
  bestSectorTimes = {0.0, 0.0, 0.0};
  gapToLeaderSec = 0.0;
  playerPosition = nBots + 1;
  playerFinished = false;
  playerCrossedLine = false;
  playerDrafting = false;
  playerDraftFactor = 0.0;
  lastBarrierHits = 0;
  playerHint = 0;
  drift = DriftTelemetry{};
  active = true;
}

void RacingSession::stop() {
  active = false;
  bots.clear();
  remotes.clear();
}

void RacingSession::stepBots(double dt, double playerX, double playerZ, double playerSpeedAlong) {
  if (track.samples.empty()) return;
  const TrackProjection pProj = track.project(playerX, playerZ, playerHint);

  const auto forwardGap = [&](double sFrom, double sTo) -> double {
    return signedDiffArc(sFrom, sTo, track.totalLength);
  };

  // Precompute all bots' current projected positions for mutual traffic checks.
  std::vector<double> botLat(bots.size(), 0.0);
  for (size_t i = 0; i < bots.size(); i++) {
    botLat[i] = bots[i].targetLat;
  }

  for (size_t i = 0; i < bots.size(); i++) {
    RaceBot& b = bots[i];
    if (countdown > 0.0) {
      b.speed = 0.0;
      b.braking = false;
      b.drafting = false;
      b.draftFactor = 0.0;
      b.steer = 0.0;
      b.s = NuerburgringTrack::gridArc(static_cast<int>(i), track.totalLength);
      b.targetLat = NuerburgringTrack::gridLat(static_cast<int>(i));
      const TrackSample st = track.atArc(b.s);
      b.x = st.x + st.rx * b.targetLat;
      b.z = st.z + st.rz * b.targetLat;
      b.y = NuerburgringTrack::surfaceY(st, b.targetLat);
      b.yaw = std::atan2(-st.tx, -st.tz);
      continue;
    }

    // 1. Realistic speed-dependent acceleration, cornering & braking speed profile.
    const double vTop = b.modelTopSpeed * (0.93 + 0.07 * b.skill);
    const double aLat = b.modelLatGrip * std::pow(b.skill, 1.35);
    const double aBrakePlan = b.modelBrakeDecel * b.skill;

    double targetSpd = vTop;
    // Look ahead for upcoming corner curvature + realistic braking distance.
    for (double dLook = 8.0; dLook <= 175.0; dLook += 11.0) {
      const TrackSample lk = track.atArc(b.s + dLook);
      const double curv = std::max(std::abs(lk.curvature), lk.corridorCurvature * 0.94);
      if (curv > 1e-4) {
        // Count bank centripetal assist ONLY from the actual lane surface slope (so the outer
        // flat lane of the Karussell does not get fake full-bank grip in either direction).
        double bankAssist = 0.0;
        if (lk.curvature >= 0.0) {
          const double laneBank = NuerburgringTrack::surfaceBankAt(lk, b.targetLat);
          if (laneBank > 0.0) bankAssist = 9.81 * std::sin(laneBank) * 0.68;
        }
        const double vCorner = std::sqrt(std::max(16.0, aLat + bankAssist) / curv);
        const double dEff = std::max(0.0, dLook - 6.0);
        const double vEntry = std::sqrt(vCorner * vCorner + 2.0 * aBrakePlan * dEff);
        targetSpd = std::min(targetSpd, vEntry);
      }
    }
    targetSpd = std::clamp(targetSpd, 11.5, vTop);
    if (b.finished) targetSpd = std::min(targetSpd, 20.0);

    // 2. Aerodynamic slipstream drafting & fair, smooth overtaking around bots + player.
    double bestDraft = 0.0;
    double desiredOvertake = 0.0;
    double avoidPush = 0.0;
    bool needPass = false;
    const TrackSample stNow = track.atArc(b.s);
    const double hwNow = stNow.width * 0.5;
    const double aheadS = b.s + std::clamp(11.0 + b.speed * 0.42, 11.0, 38.0);
    const TrackSample ahead = track.atArc(aheadS);
    const double baseLineLat = ahead.racingLineLat;

    auto evaluateTraffic = [&](double otherS, double otherLat, double otherSpd, bool isPlayer) {
      const double gap = forwardGap(b.s, otherS);
      const double dLat = otherLat - b.targetLat;
      // Slipstream draft pocket: 3.2 m .. 30 m behind another car within 2.25 m laterally at >16 m/s
      if (gap > 3.2 && gap < 30.0 && std::abs(dLat) < 2.25 && b.speed > 16.0) {
        const double distFactor = 1.0 - std::abs(gap - 13.5) / 16.8;
        const double latFactor = 1.0 - std::abs(dLat) / 2.25;
        bestDraft = std::max(bestDraft, std::clamp(distFactor * latFactor, 0.0, 1.0));
      }
      // Clean overtaking offset when closing on a slower car ahead within 26 m
      if (gap > 2.5 && gap < 26.0 && std::abs(dLat) < 2.85 && (b.speed > otherSpd - 1.5 || gap < 11.0)) {
        needPass = true;
        const double leftRoom = (otherLat - (-hwNow + 1.35));
        const double rightRoom = ((hwNow - 1.35) - otherLat);
        const double passSide = (leftRoom >= rightRoom) ? -1.0 : 1.0;
        desiredOvertake = passSide * 2.95;
        // Respect longitudinal safety if directly behind a slower car AHEAD at close range
        // (never slow down to match a car that is behind us!).
        if (gap > 0.0 && gap < 9.0 && std::abs(dLat) < 2.05) {
          const double followSpd = std::max(8.0, otherSpd - (isPlayer ? 0.3 : 0.6) +
                                                     (b.speed > otherSpd + 3.0 ? 1.2 : 0.0));
          targetSpd = std::min(targetSpd, followSpd);
        }
      }
      // Gentle side-by-side separation so bots never lock onto the player or another car.
      if (gap > -3.0 && gap < 4.2 && std::abs(dLat) < 2.30) {
        const double sideAway = (dLat <= 0.0) ? 1.0 : -1.0;  // steer away from other car
        // Do not push into outer track edge.
        if ((sideAway > 0.0 && b.targetLat < hwNow - 1.6) || (sideAway < 0.0 && b.targetLat > -hwNow + 1.6)) {
          avoidPush += sideAway * (2.30 - std::abs(dLat)) * 0.70;
        }
        if (gap > 0.0 && gap < 4.0 && std::abs(dLat) < 1.75) {
          targetSpd = std::min(targetSpd, std::max(6.0, otherSpd * 0.96));
        }
      }
    };

    for (size_t j = 0; j < bots.size(); j++) {
      if (j == i) continue;
      evaluateTraffic(bots[j].s, botLat[j], bots[j].speed, false);
    }
    evaluateTraffic(pProj.s, pProj.lat, playerSpeedAlong, true);

    b.draftFactor = bestDraft;
    b.drafting = bestDraft > 0.18;
    if (b.drafting) {
      // Subtle realistic slipstream top-end boost (max ~+1.4 m/s)
      targetSpd = std::min(vTop + 1.5, targetSpd + 1.4 * bestDraft);
    }

    if (needPass) {
      b.overtakeTimer = 1.55;
      b.overtakeOffset += (desiredOvertake - b.overtakeOffset) * std::min(1.0, dt * 3.0);
    } else if (b.overtakeTimer > 0.0) {
      b.overtakeTimer = std::max(0.0, b.overtakeTimer - dt);
    } else {
      b.overtakeOffset += (0.0 - b.overtakeOffset) * std::min(1.0, dt * 1.6);
    }

    // 3. Lateral racing line + overtaking & side-by-side avoidance clamped cleanly inside track limits.
    const double latGoal = std::clamp(baseLineLat + b.overtakeOffset + avoidPush, -hwNow + 1.35, hwNow - 1.35);
    const double maxLatRate = std::max(1.6, std::min(4.2, 2.2 + b.speed * 0.055));
    b.targetLat += std::clamp(latGoal - b.targetLat, -maxLatRate * dt, maxLatRate * dt);
    b.targetLat = std::clamp(b.targetLat, -hwNow + 1.35, hwNow - 1.35);
    botLat[i] = b.targetLat;

    // 4. Realistic power/traction-limited acceleration & braking + thermal brake glow
    const double fracTop = std::clamp(b.speed / std::max(12.0, vTop), 0.0, 1.15);
    const double aTrac = b.modelLaunchAccel * b.skill * std::clamp(1.0 - 0.42 * fracTop, 0.22, 1.0);
    const double aPower = b.modelPowerAccel * b.skill / std::max(8.0, b.speed);
    const double aDrag = 0.00028 * b.speed * b.speed;
    const double aMax = std::max(0.18, std::min(aTrac, aPower) - aDrag);
    const double aMaxDraft = b.drafting ? aMax * (1.0 + 0.08 * b.draftFactor) : aMax;

    double accel = 0.0;
    if (b.speed < targetSpd - 0.25) {
      accel = std::min(aMaxDraft, std::max(0.35, (targetSpd - b.speed) * 3.2));
    } else if (b.speed > targetSpd + 0.75) {
      accel = -std::min(b.modelBrakeDecel * b.skill, std::max(1.5, (b.speed - targetSpd) * 3.4));
    } else {
      accel = std::clamp((targetSpd - b.speed) * 2.5, -aBrakePlan, aMaxDraft);
    }
    b.braking = (accel < -1.6);
    if (b.braking) {
      b.brakeTempC = std::min(840.0, b.brakeTempC + (65.0 + b.speed * 4.6) * dt);
    } else {
      b.brakeTempC = std::max(60.0, b.brakeTempC - (28.0 + b.speed * 1.4) * dt);
    }
    b.brakeGlow = std::clamp((b.brakeTempC - 340.0) / 420.0, 0.0, 1.0);

    b.speed = std::clamp(b.speed + accel * dt, 0.0, 74.0);
    const double ds = b.speed * dt;
    const double prevS = b.s;
    b.s = std::fmod(b.s + ds, track.totalLength);
    if (b.s < 0.0) b.s += track.totalLength;
    b.currentSector = track.sectorAt(b.s);
    // Start-line crossing from grid (s > 0.75L -> s < 0.25L)
    if (prevS > track.totalLength * 0.75 && b.s < track.totalLength * 0.25) {
      if (!b.crossedStartLine) {
        b.crossedStartLine = true;
      } else {
        b.lap++;
        if (b.lap > totalLaps && !b.finished) {
          b.finished = true;
          b.finishTime = raceTime;
        }
      }
    }

    const TrackSample st = track.atArc(b.s);
    const double gx = st.x + st.rx * b.targetLat;
    const double gz = st.z + st.rz * b.targetLat;
    const TrackSample lookSt = track.atArc(b.s + std::clamp(5.0 + b.speed * 0.20, 5.0, 18.0));
    const double wantYaw = std::atan2(-(lookSt.x + lookSt.rx * b.targetLat - gx),
                                      -(lookSt.z + lookSt.rz * b.targetLat - gz));
    const double yawErr = wrapAngle(wantYaw - b.yaw);
    b.steer = std::clamp(-yawErr * 1.35 - st.curvature * 0.65, -0.55, 0.55);
    b.yaw = wrapAngle(b.yaw + std::clamp(yawErr, -3.2 * dt, 3.2 * dt));
    b.x = gx;
    b.z = gz;
    b.y = NuerburgringTrack::surfaceY(st, b.targetLat);
    b.wheelSpin += (b.speed / 0.32) * dt;
  }
}

void RacingSession::resolveBotContacts(Vehicle& v, const TrackProjection& proj, double playerSpeedAlong) {
  if (bots.empty()) return;
  const double carLen = v.spec.length.value_or(4.7);
  const double carWid = v.spec.width.value_or(1.8);
  const double halfL = carLen * 0.5;

  // Player forward axis
  const double fx = -std::sin(v.yaw);
  const double fz = -std::cos(v.yaw);

  // Player progress along track
  const TrackSample pSt = track.atArc(proj.s);

  for (size_t i = 0; i < bots.size(); i++) {
    RaceBot& b = bots[i];
    const double dx = b.x - v.pos[0];
    const double dz = b.z - v.pos[2];
    const double ds = dx * pSt.tx + dz * pSt.tz;
    const double dLat = dx * pSt.rx + dz * pSt.rz;
    // Broad-phase reject
    if (std::abs(ds) > carLen + 1.5 || std::abs(dLat) > carWid + 2.2) continue;

    // Approximate bot as an oriented box along its yaw; resolve using overlapping player sample points
    // against the bot box for smooth, non-sticky wheel-to-wheel contact.
    const double bfx = -std::sin(b.yaw);
    const double bfz = -std::cos(b.yaw);
    const double bxr = std::cos(b.yaw);
    const double bzr = -std::sin(b.yaw);

    // Check 3 player longitudinal sample points against bot box extents.
    const double bHL = 2.25;
    const double bHW = 0.92;
    const double pR = 0.88;
    for (const double off : {-halfL * 0.62, 0.0, halfL * 0.62}) {
      const double cx = v.pos[0] + fx * off;
      const double cz = v.pos[2] + fz * off;
      const double rxB = cx - b.x;
      const double rzB = cz - b.z;
      const double locF = rxB * bfx + rzB * bfz;   // along bot forward
      const double locR = rxB * bxr + rzB * bzr;   // along bot right
      const double penF = (bHL + pR) - std::abs(locF);
      const double penR = (bHW + pR) - std::abs(locR);
      if (penF <= 0.0 || penR <= 0.0) continue;

      // Minimum translation axis in world space
      double nX = 0.0, nZ = 0.0, depth = 0.0;
      if (penR < penF) {
        const double sgn = (locR >= 0.0) ? -1.0 : 1.0;  // push player away from bot center laterally
        nX = bxr * sgn;
        nZ = bzr * sgn;
        depth = penR;
      } else {
        const double sgn = (locF >= 0.0) ? 1.0 : -1.0;  // locF > 0 means player is ahead of bot
        nX = bfx * sgn;
        nZ = bfz * sgn;
        depth = penF;
      }
      // Split separation: move player 65%, shift bot 35% within track limits so bot doesn't glue to player.
      const double pushP = depth * 0.65;
      const double pushB = depth * 0.35;
      v.translate(nX * pushP, 0.0, nZ * pushP);
      b.x -= nX * pushB;
      b.z -= nZ * pushB;
      const TrackProjection bp = track.project(b.x, b.z, b.hintIdx);
      b.hintIdx = bp.idx;
      const TrackSample bst = track.atArc(bp.s);
      const double bhw = bst.width * 0.5;
      const double clampedLat = std::clamp(bp.lat, -bhw + 1.25, bhw - 1.25);
      b.x = bst.x + bst.rx * clampedLat;
      b.z = bst.z + bst.rz * clampedLat;
      b.targetLat = clampedLat;
      b.s = bp.s;
      b.y = NuerburgringTrack::surfaceY(bst, clampedLat);

      // Velocity response along contact normal: frame-rate-independent, gentle, non-sticky
      // two-body contact (identical mass scale) with low restitution and CoM-height impulse so
      // bumper-to-bumper nudges never glue the player behind a rival or launch it into orbit.
      const double vbx = bfx * std::max(0.0, b.speed);
      const double vbz = bfz * std::max(0.0, b.speed);
      const double relVn = (v.vel[0] - vbx) * nX + (v.vel[2] - vbz) * nZ;
      if (relVn < -0.05) {
        constexpr double restitution = 0.12;
        const double m1 = v.spec.mass;
        const double m2 = 1500.0;
        const double mEff = (m1 * m2) / (m1 + m2);
        const double jImp = -(1.0 + restitution) * relVn * mEff;
        // Apply to player at CoM height so bumping rarely flips either car.
        v.applyImpulse(v.pos[0], v.pos[1] - 0.05, v.pos[2], nX * jImp, 0.0, nZ * jImp);
        // Equal-and-opposite momentum transfer to the bot along its forward direction:
        // rear-ending a rival nudges it forward instead of freezing both cars.
        const double botPush = (-jImp * (nX * bfx + nZ * bfz)) / m2;
        b.speed = std::clamp(b.speed + botPush, 0.0, 70.0);
        // Off-center bumper contact adds a subtle glancing deflection so cars slide around
        // each other instead of locking bumper-to-bumper in the same lane.
        if (std::abs(nX * bfx + nZ * bfz) > 0.65) {
          double sideSign = (std::abs(locR) > 0.12) ? ((locR >= 0.0) ? 1.0 : -1.0)
                                                   : ((proj.lat > 0.0) ? -1.0 : 1.0);
          const double jLat = std::min(1100.0, std::abs(relVn) * v.spec.mass * 0.10);
          v.applyImpulse(v.pos[0], v.pos[1] - 0.05, v.pos[2], bxr * sideSign * jLat, 0.0, bzr * sideSign * jLat);
        }
      }
      break;
    }
    (void)playerSpeedAlong;
  }
}

int RacingSession::resolveBarriers(Vehicle& v, TrackProjection& proj, double dt) {
  int hits = 0;
  if (track.samples.empty()) return 0;
  const double h = std::clamp(dt, 0.0, 0.05);

  const double carLen = v.spec.length.value_or(4.7);
  const double carWid = v.spec.width.value_or(1.8);
  const double halfW = carWid * 0.5;
  const double margin = 0.06;  // small cushion so bodywork never visually clips wall
  const double bodyHalf = halfW + margin;

  const double fx = -std::sin(v.yaw);
  const double fz = -std::cos(v.yaw);

  // Probe front, center, and rear of the player vehicle along its heading, resolving only the
  // single deepest contact per step so parallel wall scrapes never get triple-damped or jittery.
  struct WallContact {
    double pen = 0.0;
    double nx = 0.0, nz = 0.0;
    double px = 0.0, pz = 0.0;
    bool isTire = false, isPit = false;
  };
  WallContact deepest;
  const std::array<double, 3> probes = {-carLen * 0.36, 0.0, carLen * 0.36};
  for (const double along : probes) {
    const double px = v.pos[0] + fx * along;
    const double pz = v.pos[2] + fz * along;
    const TrackProjection pp = track.project(px, pz, proj.idx);
    const TrackSample st = track.atArc(pp.s);

    // Evaluate both sides of the track
    for (const double side : {-1.0, 1.0}) {
      bool isTire = false, isPit = false;
      const double barLatMag = NuerburgringTrack::barrierLatAt(st, side, track.totalLength, &isTire, &isPit);
      const double pen = (side > 0.0) ? (pp.lat + bodyHalf - barLatMag)
                                      : ((-barLatMag) - (pp.lat - bodyHalf));
      if (pen > deepest.pen + 1e-4) {
        deepest.pen = pen;
        // Inward normal (away from barrier, toward track center)
        deepest.nx = -side * st.rx;
        deepest.nz = -side * st.rz;
        deepest.px = px;
        deepest.pz = pz;
        deepest.isTire = isTire;
        deepest.isPit = isPit;
      }
    }
  }

  if (deepest.pen > 0.0) {
    const double nx = deepest.nx;
    const double nz = deepest.nz;
    // Position correction: translate vehicle cleanly back inside the barrier line.
    const double push = deepest.pen + 0.015;
    v.translate(nx * push, 0.0, nz * push);

    // Velocity response: energy-absorbing wall (tires absorb more, Armco slightly stiffer, concrete pit wall firm).
    const double restitution = deepest.isPit ? 0.10 : (deepest.isTire ? 0.12 : 0.08);
    const double wallMu = deepest.isPit ? 0.24 : (deepest.isTire ? 0.32 : 0.20);

    // Contact point at probe world position, near CoM height minus slight drop to prevent launching/flipping.
    const double cx = deepest.px;
    const double cy = v.pos[1] - 0.06;
    const double cz = deepest.pz;
    const double rxArm = cx - v.pos[0];
    const double rzArm = cz - v.pos[2];
    // Velocity of the contact point (planar)
    const double vcx = v.vel[0] - v.angVel[1] * rzArm;
    const double vcz = v.vel[2] + v.angVel[1] * rxArm;
    const double vn = vcx * nx + vcz * nz;

    if (vn < 0.0) {
      // Normal impulse with energy-absorbing restitution
      const double jn = -(1.0 + restitution) * vn * v.spec.mass * 0.72;
      // Tangential direction along wall
      const double tx = -nz;
      const double tz = nx;
      const double vt = vcx * tx + vcz * tz;
      // Coulomb friction clamps tangential impulse smoothly so car scrapes/slides instead of snagging
      const double maxJt = wallMu * std::abs(jn);
      const double jt = std::clamp(-vt * v.spec.mass * 0.55, -maxJt, maxJt);
      v.applyImpulse(cx, cy, cz, nx * jn + tx * jt, 0.0, nz * jn + tz * jt);
      hits++;
    }
    // Extra planar rolling scrape damping when already pressed against wall (frame-rate independent)
    if (v.speed > 1.0 && h > 0.0) {
      const double scrapeDecel = deepest.isTire ? 7.5 : 5.0;
      const double fwdX = -std::sin(v.yaw);
      const double fwdZ = -std::cos(v.yaw);
      const double vFwd = v.vel[0] * fwdX + v.vel[2] * fwdZ;
      if (std::abs(vFwd) > 0.5) {
        const double dv = -std::clamp(vFwd, -45.0, 45.0) * std::min(0.5, (scrapeDecel / std::max(8.0, std::abs(vFwd))) * h);
        v.applyImpulse(v.pos[0], v.pos[1], v.pos[2], fwdX * dv * v.spec.mass, 0.0, fwdZ * dv * v.spec.mass);
      }
    }
  }

  // Unbreakable outer containment safety net: if vehicle ever lies outside the barrier corridor
  // (e.g. after teleport/reset/extreme glitch), pull it back inside and zero outward velocity.
  if (!std::isfinite(v.pos[0]) || !std::isfinite(v.pos[2])) {
    const TrackSample safeSt = track.atArc(proj.s);
    v.pos[0] = safeSt.x;
    v.pos[2] = safeSt.z;
    v.vel[0] = 0.0;
    v.vel[2] = 0.0;
    hits++;
  }
  const TrackProjection cp = track.project(v.pos[0], v.pos[2], proj.idx);
  proj = cp;
  const TrackSample st = track.atArc(cp.s);
  const double barL = NuerburgringTrack::barrierLatAt(st, -1.0, track.totalLength);
  const double barR = NuerburgringTrack::barrierLatAt(st, 1.0, track.totalLength);
  const double maxLeft = -(barL - bodyHalf - 0.35);
  const double maxRight = (barR - bodyHalf - 0.35);
  if (cp.lat < maxLeft || cp.lat > maxRight) {
    const double targetLat = std::clamp(cp.lat, maxLeft, maxRight);
    const double shift = targetLat - cp.lat;
    v.translate(st.rx * shift, 0.0, st.rz * shift);
    const double outSide = (cp.lat > maxRight) ? 1.0 : -1.0;
    const double vOut = v.vel[0] * (outSide * st.rx) + v.vel[2] * (outSide * st.rz);
    if (vOut > 0.0) {
      v.vel[0] -= outSide * st.rx * vOut * 1.05;
      v.vel[2] -= outSide * st.rz * vOut * 1.05;
    }
    hits++;
  }
  // Vertical safety net: never allow the vehicle to fall under the map surface.
  const double minY = cp.y + v.spec.cgHeight * 0.5;
  if (!std::isfinite(v.pos[1]) || !std::isfinite(v.vel[1]) || v.pos[1] < minY - 1.5) {
    if (!std::isfinite(v.pos[1])) v.pos[1] = cp.y + v.spec.cgHeight + 0.1;
    else v.pos[1] = cp.y + v.spec.cgHeight + 0.1;
    if (!std::isfinite(v.vel[1]) || v.vel[1] < 0.0) v.vel[1] = 0.0;
  }
  // Refresh final projection after any pushouts
  proj = track.project(v.pos[0], v.pos[2], proj.idx);
  return hits;
}

void RacingSession::updatePlayerDraft(Vehicle& v, const TrackProjection& proj, double dt) {
  (void)dt;
  double bestDraft = 0.0;
  const TrackSample pSt = track.atArc(proj.s);
  const double playerSpdAlong = v.vel[0] * pSt.tx + v.vel[2] * pSt.tz;
  if (kind == RaceKind::Circuit && countdown <= 0.0 && playerSpdAlong > 16.0) {
    for (const RaceBot& b : bots) {
      if (b.finished) continue;
      const double gap = signedDiffArc(proj.s, b.s, track.totalLength);
      const double dLat = b.targetLat - proj.lat;
      if (gap > 3.2 && gap < 30.0 && std::abs(dLat) < 2.25) {
        const double distFactor = 1.0 - std::abs(gap - 13.5) / 16.8;
        const double latFactor = 1.0 - std::abs(dLat) / 2.25;
        bestDraft = std::max(bestDraft, std::clamp(distFactor * latFactor, 0.0, 1.0));
      }
    }
  }
  playerDraftFactor = bestDraft;
  playerDrafting = bestDraft > 0.16;
  if (playerDrafting) {
    // Subtle slipstream pull: +0.15..+0.55 g depending on speed & proximity (faster at high speed).
    const double speedFactor = std::clamp(playerSpdAlong / 42.0, 0.35, 1.25);
    const double accel = 3.4 * bestDraft * speedFactor;
    const double fwdX = pSt.tx;
    const double fwdZ = pSt.tz;
    const double f = v.spec.mass * accel;
    v.extForce[0] += fwdX * f;
    v.extForce[2] += fwdZ * f;
  }
}

void RacingSession::stepDrift(const Vehicle& v, const TrackProjection& proj, double dt, bool barrierHit) {
  const double fwdX = -std::sin(v.yaw);
  const double fwdZ = -std::cos(v.yaw);
  const double rightX = std::cos(v.yaw);
  const double rightZ = -std::sin(v.yaw);
  const double vLong = v.vel[0] * fwdX + v.vel[2] * fwdZ;
  const double vLat = v.vel[0] * rightX + v.vel[2] * rightZ;
  const double spd = std::hypot(vLong, vLat);
  const double signedAngleDeg = (spd > 1.5) ? std::atan2(vLat, std::max(0.5, vLong)) * (180.0 / PI_V) : 0.0;
  const double angleDeg = std::abs(signedAngleDeg);
  drift.angleDeg = angleDeg;

  const bool clipActive = proj.idx < track.samples.size() && track.samples[proj.idx].clipZone &&
                          std::abs(proj.lat) < track.samples[proj.idx].width * 0.52;
  drift.inClipZone = clipActive;
  // Proximity-to-apex bonus: 1.0 right beside the red/white apex kerb (0..2.2 m)!
  drift.apexProximity = (proj.apexDist < 2.6) ? std::clamp(1.0 - proj.apexDist / 2.6, 0.0, 1.0) : 0.0;
  drift.apexKiss = drift.apexProximity > 0.62;

  // Update 4-wheel brake disc thermal glow (heavy deceleration heats front/rear rotors to cherry-red!)
  const bool heavyBraking = (v.accLong < -4.2 && spd > 6.0);
  const double brakePower = heavyBraking ? std::clamp((-v.accLong - 3.5) / 8.5, 0.0, 1.0) : 0.0;
  for (int i = 0; i < 4; i++) {
    const size_t wi = static_cast<size_t>(i);
    const double bias = (i < 2) ? 1.18 : 0.84;
    const double heatRate = brakePower * spd * 11.5 * bias;
    const double coolRate = (22.0 + spd * 1.85) * ((drift.brakeTempC[wi] - 50.0) / 380.0);
    drift.brakeTempC[wi] = std::clamp(drift.brakeTempC[wi] + (heatRate - coolRate) * dt, 45.0, 860.0);
    drift.brakeGlow[wi] = std::clamp((drift.brakeTempC[wi] - 340.0) / 420.0, 0.0, 1.0);
  }

  if (barrierHit || angleDeg > 84.0) {
    // Spin-out or barrier slam breaks the active drift combo!
    drift.chainPoints = 0.0;
    drift.multiplier = 1.0;
    drift.drifting = false;
    drift.smokeIntensity = 0.0;
    drift.skidIntensity = 0.0;
    drift.transitionTimer = 0.0;
    drift.driftDir = 0;
    drift.transitionCount = 0;
    drift.wheelSmoke = {0, 0, 0, 0};
    return;
  }

  const bool goodSlide = (spd > 6.0 && vLong > 2.2 && angleDeg >= 11.5 && angleDeg <= 78.0);
  if (goodSlide) {
    const int curDir = (signedAngleDeg >= 0.0) ? 1 : -1;
    // Detect clean left<->right drift transition -> reward transition multiplier jump!
    if (drift.driftDir != 0 && curDir != drift.driftDir && drift.chainPoints > 40.0) {
      drift.transitionCount++;
      drift.multiplier = std::min(6.0, drift.multiplier + 0.55);
      drift.chainPoints += 120.0;
    }
    drift.driftDir = curDir;
    drift.drifting = true;
    drift.transitionTimer = 0.85;  // grace window to transition into the next apex!

    const double clipBonus = drift.inClipZone ? 1.65 : 1.0;
    const double apexBonus = 1.0 + drift.apexProximity * 0.65 + (drift.apexKiss ? 0.35 : 0.0);
    const double speedFactor = std::clamp(spd / 14.0, 0.65, 2.8);
    const double ptsPerSec = spd * (angleDeg / 20.0) * 19.0 * clipBonus * apexBonus * (0.75 + 0.25 * speedFactor);
    drift.chainPoints += ptsPerSec * dt;
    drift.multiplier = std::min(6.0, drift.multiplier + dt * (0.45 + 0.20 * drift.apexProximity));
    drift.smokeIntensity = std::clamp((angleDeg - 9.0) / 34.0 * (spd / 14.5), 0.20, 1.0);
    drift.skidIntensity = std::clamp((angleDeg - 8.0) / 28.0 * (spd / 12.0), 0.25, 1.0);
    drift.wheelSmoke = {drift.smokeIntensity * 0.25, drift.smokeIntensity * 0.25, drift.smokeIntensity, drift.smokeIntensity};
  } else if (drift.transitionTimer > 0.0 && drift.chainPoints > 10.0 && spd > 5.5) {
    // Hold chain briefly across S-bend weight transfer so consecutive drifts link!
    drift.transitionTimer = std::max(0.0, drift.transitionTimer - dt);
    drift.drifting = true;
    drift.smokeIntensity = std::max(0.0, drift.smokeIntensity - dt * 1.4);
    drift.skidIntensity = std::max(0.0, drift.skidIntensity - dt * 1.8);
    drift.wheelSmoke = {0, 0, drift.smokeIntensity * 0.7, drift.smokeIntensity * 0.7};
  } else {
    if (drift.chainPoints > 25.0) {
      const double banked = drift.chainPoints * drift.multiplier;
      drift.totalScore += banked;
      drift.bestChain = std::max(drift.bestChain, banked);
    }
    drift.chainPoints = 0.0;
    drift.multiplier = 1.0;
    drift.drifting = false;
    drift.transitionTimer = 0.0;
    drift.driftDir = 0;
    drift.transitionCount = 0;
    // Still emit light skid/smoke under locked-wheel hard braking or burnout slip
    double maxWhSkid = 0.0;
    for (int i = 0; i < 4; i++) {
      const double sk = v.wheels[static_cast<size_t>(i)].skid;
      maxWhSkid = std::max(maxWhSkid, sk);
      drift.wheelSmoke[static_cast<size_t>(i)] = (sk > 0.35 && spd > 4.0) ? std::clamp((sk - 0.35) * 1.2, 0.0, 0.85) : 0.0;
    }
    drift.smokeIntensity = std::max({drift.wheelSmoke[0], drift.wheelSmoke[1], drift.wheelSmoke[2], drift.wheelSmoke[3]});
    drift.skidIntensity = (maxWhSkid > 0.30 && spd > 3.0) ? std::clamp((maxWhSkid - 0.25) * 1.3, 0.0, 1.0) : 0.0;
  }
}

void RacingSession::step(Vehicle& v, double dt, bool barrierHit) {
  if (!active) return;
  const double h = std::clamp(dt, 0.0, 0.1);
  if (h <= 0.0) return;

  // F1/GT 5-Red-Lights start countdown (launch-control hold on grid until lights out)
  if (countdown > 0.0) {
    countdown = std::max(0.0, countdown - h);
    startLightsLit = std::clamp(static_cast<int>(std::ceil((3.5 - countdown) / 0.65)), 1, 5);
    // Hold horizontal velocity at zero cleanly without killing vertical suspension settling or
    // letting grid throttle input build runaway wheel spin before lights out.
    v.vel[0] = 0.0;
    v.vel[2] = 0.0;
    v.angVel[1] *= std::max(0.0, 1.0 - h * 12.0);
    for (WheelState& wh : v.wheels) {
      wh.omega *= std::max(0.0, 1.0 - h * 18.0);
    }
    if (countdown <= 0.0) {
      startLightsLit = -1;  // LIGHTS OUT! GO!
      goDisplayTimer = 2.2;
      lapStartTime = 0.0;
      sectorStartTime = 0.0;
    }
  } else {
    raceTime += h;
    if (goDisplayTimer > 0.0) goDisplayTimer = std::max(0.0, goDisplayTimer - h);
  }

  TrackProjection proj = track.project(v.pos[0], v.pos[2], playerHint);
  playerHint = proj.idx;

  // Resolve solid tire/Armco/pit barriers + outer containment BEFORE recording progress.
  const int hits = resolveBarriers(v, proj, h);
  lastBarrierHits = hits;
  playerHint = proj.idx;

  // Compute player longitudinal speed along track tangent for fair AI traffic evaluation.
  const TrackSample pSt = track.atArc(proj.s);
  const double playerSpeedAlong = v.vel[0] * pSt.tx + v.vel[2] * pSt.tz;

  // Sector & lap crossing detection (wrapped from > 75% to < 25% of loop).
  if (countdown <= 0.0) {
    const int newSec = track.sectorAt(proj.s);
    if (playerCrossedLine && newSec != currentSector && newSec == (currentSector + 1) % 3) {
      const double secDur = raceTime - sectorStartTime;
      if (secDur > 3.0) {
        sectorTimes[static_cast<size_t>(currentSector)] = secDur;
        if (bestSectorTimes[static_cast<size_t>(currentSector)] <= 0.0 ||
            secDur < bestSectorTimes[static_cast<size_t>(currentSector)]) {
          bestSectorTimes[static_cast<size_t>(currentSector)] = secDur;
        }
        sectorStartTime = raceTime;
      }
      currentSector = newSec;
    }

    if (playerPrevS > track.totalLength * 0.75 && proj.s < track.totalLength * 0.25) {
      if (!playerCrossedLine) {
        // First crossing of start/finish line from the grid: begins Lap 1!
        playerCrossedLine = true;
        playerLap = 1;
        lapStartTime = raceTime;
        sectorStartTime = raceTime;
        currentSector = track.sectorAt(proj.s);
      } else {
        const double lapDur = raceTime - lapStartTime;
        if (lapDur > 12.0) {
          lastLapTime = lapDur;
          if (bestLapTime <= 0.0 || lapDur < bestLapTime) bestLapTime = lapDur;
          lapStartTime = raceTime;
          sectorStartTime = raceTime;
          currentSector = track.sectorAt(proj.s);
          playerLap++;
          if (kind == RaceKind::Circuit && playerLap > totalLaps && !playerFinished) {
            playerFinished = true;
          }
        }
      }
    }
    playerPrevS = proj.s;
    playerS = proj.s;
  } else {
    playerPrevS = proj.s;
    playerS = proj.s;
  }

  // Step AI bots, resolve wheel-to-wheel player-bot contact, player slipstream, and drift telemetry.
  stepBots(h, v.pos[0], v.pos[2], playerSpeedAlong);
  if (kind == RaceKind::Circuit && countdown <= 0.0) {
    resolveBotContacts(v, proj, playerSpeedAlong);
    proj = track.project(v.pos[0], v.pos[2], playerHint);
    playerHint = proj.idx;
    playerS = proj.s;
    // Re-check barrier containment after bot push so player is never squeezed through a wall.
    const int postHits = resolveBarriers(v, proj, h);
    if (postHits > 0) {
      lastBarrierHits += postHits;
      proj = track.project(v.pos[0], v.pos[2], playerHint);
      playerHint = proj.idx;
      playerS = proj.s;
    }
  }
  updatePlayerDraft(v, proj, h);
  stepDrift(v, proj, h, barrierHit || lastBarrierHits > 0);

  // Update live race / drift standing position & gap to leader
  const auto table = standings();
  const double leaderMetric = table.empty() ? 0.0 : table.front().metric;
  for (size_t i = 0; i < table.size(); i++) {
    if (table[i].isPlayer) {
      playerPosition = static_cast<int>(i) + 1;
      if (kind == RaceKind::Circuit) {
        const double distGap = std::max(0.0, leaderMetric - table[i].metric);
        gapToLeaderSec = distGap / std::max(16.0, std::abs(v.speed));
      } else {
        gapToLeaderSec = 0.0;
      }
      break;
    }
  }
}

std::vector<RaceStanding> RacingSession::standings() const {
  std::vector<RaceStanding> out;
  double pMetric = 0.0;
  if (kind == RaceKind::Drift) {
    pMetric = drift.totalScore + drift.chainPoints * drift.multiplier;
  } else if (!playerCrossedLine && playerLap <= 1) {
    pMetric = playerS - track.totalLength;
  } else {
    pMetric = static_cast<double>(playerLap - 1) * track.totalLength + playerS;
  }
  out.push_back(RaceStanding{"You", true, false, playerLap, pMetric});
  if (kind == RaceKind::Circuit) {
    for (const RaceBot& b : bots) {
      out.push_back(RaceStanding{b.name, false, false, b.lap, b.totalProgress(track.totalLength)});
    }
  }
  for (const auto& [id, r] : remotes) {
    const double rm = (kind == RaceKind::Drift) ? r.driftScore : (static_cast<double>(r.lap - 1) * track.totalLength + r.s);
    out.push_back(RaceStanding{r.name.empty() ? id : r.name, false, true, r.lap, rm});
  }
  std::sort(out.begin(), out.end(), [](const RaceStanding& a, const RaceStanding& b) { return a.metric > b.metric; });
  return out;
}

Json RacingSession::buildNetEvent(const std::string& type) const {
  Json o = Json::makeObject();
  o.set("type", Json(type));
  o.set("mode", Json(kind == RaceKind::Drift ? "drift" : "circuit"));
  o.set("laps", Json(static_cast<double>(totalLaps)));
  o.set("lap", Json(static_cast<double>(playerLap)));
  o.set("s", Json(playerS));
  o.set("drift", Json(drift.totalScore));
  o.set("bestLap", Json(bestLapTime));
  o.set("done", Json(playerFinished));
  return o;
}

void RacingSession::onNetEvent(const std::string& remoteId, const std::string& remoteName, const Json& data) {
  if (!data.isObject()) return;
  RemoteRacer& r = remotes[remoteId];
  r.id = remoteId;
  if (!remoteName.empty()) r.name = remoteName;
  if (data.at("lap").isNumber()) r.lap = static_cast<int>(data.at("lap").number);
  if (data.at("s").isNumber()) r.s = data.at("s").number;
  if (data.at("drift").isNumber()) r.driftScore = data.at("drift").number;
  if (data.at("bestLap").isNumber()) r.bestLap = data.at("bestLap").number;
  if (data.at("done").kind == Json::Kind::Bool) r.finished = data.at("done").boolean;
}

void RacingSession::onRemoteSnapshot(const std::string& remoteId, const std::string& remoteName, const Json& more) {
  if (!more.isObject() || !more.has("raceLap")) return;
  RemoteRacer& r = remotes[remoteId];
  r.id = remoteId;
  if (!remoteName.empty()) r.name = remoteName;
  if (more.at("raceLap").isNumber()) r.lap = static_cast<int>(more.at("raceLap").number);
  if (more.at("raceS").isNumber()) r.s = more.at("raceS").number;
  if (more.at("driftPts").isNumber()) r.driftScore = more.at("driftPts").number;
}

std::string RacingSession::hudTitle() const {
  char buf[192];
  if (countdown > 0.0) {
    std::snprintf(buf, sizeof buf, "NURBURGRING | START IN %.1f s | LIGHTS %d/5", countdown, std::clamp(startLightsLit, 0, 5));
    return buf;
  }
  if (goDisplayTimer > 0.0 && kind == RaceKind::Circuit) {
    std::snprintf(buf, sizeof buf, "LIGHTS OUT - GO! | P%d/%d | Lap %d/%d%s",
                  playerPosition, static_cast<int>(bots.size() + remotes.size() + 1),
                  std::min(playerLap, totalLaps), totalLaps,
                  playerDrafting ? " | SLIPSTREAM!" : "");
    return buf;
  }
  if (kind == RaceKind::Drift) {
    if (drift.drifting) {
      const char* tag = drift.apexKiss ? " APEX KISS!" : (drift.inClipZone ? " APEX!" : "");
      std::snprintf(buf, sizeof buf, "DRIFT %.0f pts (+%.0f x%.1f) | %.0f deg%s",
                    drift.totalScore, drift.chainPoints, drift.multiplier, drift.angleDeg, tag);
    } else {
      std::snprintf(buf, sizeof buf, "NURBURGRING DRIFT | %.0f pts (Best %.0f)", drift.totalScore, drift.bestChain);
    }
    return buf;
  }
  const int totalRacers = static_cast<int>(bots.size() + remotes.size() + 1);
  if (playerFinished) {
    std::snprintf(buf, sizeof buf, "FINISH P%d/%d | Time %s | Best %s", playerPosition, totalRacers,
                  fmtLapTime(raceTime).c_str(), fmtLapTime(bestLapTime).c_str());
    return buf;
  }
  std::snprintf(buf, sizeof buf, "NURBURGRING | P%d/%d | Lap %d/%d | S%d | %s%s",
                playerPosition, totalRacers, std::min(playerLap, totalLaps), totalLaps, currentSector + 1,
                fmtLapTime(raceTime - lapStartTime).c_str(),
                playerDrafting ? " | SLIPSTREAM" : "");
  return buf;
}

std::string RacingSession::hudSubtitle() const {
  if (kind == RaceKind::Drift) return "Slide 12-78 deg near red/white apex kerbs & link transitions for x6 combo!";
  const std::string bestStr = (bestLapTime > 0.0) ? ("Best Lap: " + fmtLapTime(bestLapTime)) : "Best Lap: --:--.--";
  char gapBuf[64];
  if (playerPosition == 1) {
    std::snprintf(gapBuf, sizeof gapBuf, "P1 LEADER");
  } else {
    std::snprintf(gapBuf, sizeof gapBuf, "Gap +%.1fs", gapToLeaderSec);
  }
  std::string out = bestStr + " | " + gapBuf;
  if (lastBarrierHits > 0) out += " | WALL CONTACT!";
  else if (playerDrafting) out += " | SLIPSTREAM ACTIVE";
  else if (playerFinished) out += " | Press T to restart / repair";
  else out += " | Tuck behind a rival for slipstream";
  return out;
}

}  // namespace fs
