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

struct CtrlPt {
  double x, y, z;
  double bankDeg;
  bool concrete;
  bool clip;
};

// Iconic scaled Nürburgring GP + Nordschleife control points (~3.2 km thrilling full-speed circuit!)
// Origin (0,0,0) = Start/Finish gantry halfway down a 270 m dead-straight main straight heading North (-Z).
// Features a genuine LEFT-hand 16.5-degree banked concrete Caracciola-Karussell bowl!
const std::vector<CtrlPt>& nuerburgringControlPoints() {
  static const auto* pts = new std::vector<CtrlPt>{
      {0, 0.0, 0, 0, false, false},           // Start/Finish Gantry (s = 0, dead-straight heading -Z!)
      {0, 0.0, -145, 0, false, false},        // Main straight -> 150/100/50m T1 braking zone
      {24, -2.5, -260, 0, false, true},       // T1 tight right-hander
      {98, -5.0, -298, 0, false, false},      // Hatzenbach approach
      {158, -7.5, -240, 0, false, true},      // Hatzenbach left-right S-bend
      {228, -4.0, -285, 0, false, true},      // Hatzenbach exit
      {318, 6.5, -320, 0, false, false},      // Quiddelbacher Höhe climb
      {408, 14.0, -282, 0, false, true},      // Flugplatz crest & blind right
      {486, 10.0, -172, 0, false, false},     // Kottenborn fast run
      {540, 3.0, -45, 0, false, true},        // Schwedenkreuz high-speed sweeper
      {520, -4.0, 95, 0, false, false},       // Aremberg braking zone
      {445, -9.0, 175, 0, false, true},       // Fuchsröhre compression dip
      {368, -3.5, 248, 0, false, true},       // Adenauer Forst chicane
      {332, 4.0, 338, 0, false, false},       // Metzgesfeld climb
      {246, 10.5, 372, 0, false, true},       // Kallenhard / Klostertal approach
      {195, 14.5, 410, 7.5, false, false},    // Steilstrecke / Karussell entry dip
      {195, 16.0, 464, 15.8, true, true},     // CARACCIOLA-KARUSSELL entry (16° concrete LEFT banking!)
      {248, 16.8, 498, 16.5, true, true},     // CARACCIOLA-KARUSSELL apex bowl (16.5° concrete banking!)
      {304, 17.5, 490, 15.0, true, true},     // CARACCIOLA-KARUSSELL banked exit
      {346, 16.0, 532, 0, false, false},      // Hohe Acht exit turn
      {266, 13.5, 592, 0, false, true},       // Wippermann right-hander
      {136, 11.5, 544, 0, false, true},       // Brünnchen spectator corner
      {35, 7.5, 458, 0, false, true},         // Pflanzgarten crest & jump
      {-58, 4.0, 378, 0, false, false},       // Schwalbenschwanz fast left-right
      {-142, 2.0, 294, 0, false, false},      // Galgenkopf entry
      {-160, 0.5, 180, 0, false, false},      // Döttinger Höhe long straight start
      {-145, 0.0, 75, 0, false, false},       // Döttinger Höhe flat-out 250 km/h!
      {-92, 0.0, 168, 0, false, true},        // Hohenrain chicane entry
      {-24, 0.0, 178, 0, false, true},        // Hohenrain exit corner
      {0, 0.0, 125, 0, false, false},         // Straight grid approach (125 m dead-straight behind gantry!)
  };
  return *pts;
}

double catmull(double p0, double p1, double p2, double p3, double t) {
  const double t2 = t * t, t3 = t2 * t;
  return 0.5 * ((2.0 * p1) + (-p0 + p2) * t + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2 + (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3);
}

std::string fmtLapTime(double sec) {
  if (!(sec > 0.0)) return "--:--.--";
  const int mins = static_cast<int>(sec) / 60;
  const double rem = sec - mins * 60.0;
  char buf[32];
  std::snprintf(buf, sizeof buf, "%d:%05.2f", mins, rem);
  return buf;
}

}  // namespace

// ----------------------------------------------------------------------------- NuerburgringTrack

double NuerburgringTrack::surfaceY(const TrackSample& st, double lat) {
  const double hw = st.width * 0.5;
  const double bLat = std::clamp(lat, -hw, hw);
  if (std::abs(st.bankRad) < 1e-6) return st.y;
  // Caracciola-Karussell inner concrete dish spans [-hw, +0.4] at full bankRad (~16 deg),
  // transitioning smoothly onto the gently cambered outer asphalt ring [+0.4, +hw].
  constexpr double SPLIT_LAT = 0.4;
  constexpr double REF_LAT = -1.6;
  const double sb = std::sin(st.bankRad);
  if (st.concreteInner && bLat > SPLIT_LAT) {
    const double ySplit = st.y + sb * (SPLIT_LAT - REF_LAT);
    return ySplit + std::sin(st.bankRad * 0.24) * (bLat - SPLIT_LAT);
  }
  return st.y + sb * (bLat - REF_LAT);
}

double NuerburgringTrack::surfaceBankAt(const TrackSample& st, double lat) {
  if (st.concreteInner && lat > 0.4) return st.bankRad * 0.24;
  return st.bankRad;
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

void NuerburgringTrack::build(double ox, double oy, double oz) {
  originX = ox;
  originY = oy;
  originZ = oz;
  samples.clear();

  const auto& cp = nuerburgringControlPoints();
  const size_t N = cp.size();
  constexpr int SUB = 14;  // 29 x 14 = 406 smooth track stations (~9.0 m spacing)
  samples.reserve(N * SUB);

  for (size_t i = 0; i < N; i++) {
    const CtrlPt& p0 = cp[(i + N - 1) % N];
    const CtrlPt& p1 = cp[i];
    const CtrlPt& p2 = cp[(i + 1) % N];
    const CtrlPt& p3 = cp[(i + 2) % N];
    for (int k = 0; k < SUB; k++) {
      const double t = static_cast<double>(k) / SUB;
      // Smoothstep easing for Karussell banking entry/exit transitions
      const double stBank = t * t * (3.0 - 2.0 * t);
      TrackSample s;
      s.x = ox + catmull(p0.x, p1.x, p2.x, p3.x, t);
      s.y = oy + catmull(p0.y, p1.y, p2.y, p3.y, t);
      s.z = oz + catmull(p0.z, p1.z, p2.z, p3.z, t);
      const double bankDeg = p1.bankDeg * (1.0 - stBank) + p2.bankDeg * stBank;
      s.bankRad = bankDeg * (PI_V / 180.0);
      s.concreteInner = (p1.concrete && p2.concrete) || (p1.concrete && t < 0.72) || (p2.concrete && t > 0.28);
      s.clipZone = (p1.clip && t < 0.45) || (p2.clip && t > 0.55);
      s.width = 12.0;
      samples.push_back(s);
    }
  }

  // Compute tangents, right vectors, arc length, curvature, sectors & red/white apex curbs!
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

  // Compute true out-in-out apex racing line & braking zones via forward/backward curvature kernel!
  std::vector<double> rawLine(M, 0.0);
  for (size_t i = 0; i < M; i++) {
    const double hw = samples[i].width * 0.5;
    if (samples[i].concreteInner) {
      // Dive cleanly into the banked Caracciola-Karussell inner concrete dish!
      rawLine[i] = -hw * 0.56;
    } else {
      const double cHere = samples[i].curvature;
      const double cAhead = samples[(i + 7) % M].curvature;
      const double cBack = samples[(i + M - 6) % M].curvature;
      // Swing wide before turn-in (+outer), hug apex (-inner), track out cleanly on exit!
      double target = -cHere * 290.0;
      if (std::abs(cHere) < 0.0045 && std::abs(cAhead) >= 0.0060) {
        target += cAhead * 210.0;  // setup wide on braking approach
      }
      if (std::abs(cHere) < 0.0045 && std::abs(cBack) >= 0.0060) {
        target += cBack * 175.0;   // natural exit track-out
      }
      rawLine[i] = std::clamp(target, -hw * 0.66, hw * 0.66);
    }
    const double cJump = std::abs(samples[(i + 5) % M].curvature) - std::abs(samples[i].curvature);
    samples[i].brakeZone = (cJump > 0.0045) || (std::abs(samples[(i + 4) % M].curvature) > 0.011 && std::abs(samples[i].curvature) < 0.0075);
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
  TrackSample out = a;
  out.x = a.x + (b.x - a.x) * t;
  out.y = a.y + (b.y - a.y) * t;
  out.z = a.z + (b.z - a.z) * t;
  out.tx = a.tx + (b.tx - a.tx) * t;
  out.tz = a.tz + (b.tz - a.tz) * t;
  const double l = std::max(1e-6, std::hypot(out.tx, out.tz));
  out.tx /= l; out.tz /= l;
  out.rx = -out.tz; out.rz = out.tx;
  out.s = w;
  out.bankRad = a.bankRad + (b.bankRad - a.bankRad) * t;
  out.curvature = a.curvature + (b.curvature - a.curvature) * t;
  out.racingLineLat = a.racingLineLat + (b.racingLineLat - a.racingLineLat) * t;
  out.concreteInner = (t < 0.5) ? a.concreteInner : b.concreteInner;
  out.curbLeft = a.curbLeft || b.curbLeft;
  out.curbRight = a.curbRight || b.curbRight;
  out.clipZone = a.clipZone || b.clipZone;
  out.brakeZone = a.brakeZone || b.brakeZone;
  out.sector = (t < 0.5) ? a.sector : b.sector;
  return out;
}

TrackProjection NuerburgringTrack::project(double x, double z, size_t hintIdx) const {
  TrackProjection out;
  if (samples.empty()) return out;
  const size_t M = samples.size();
  size_t best = 0;
  double bestD2 = 1e18;

  // Fast local window search around hint, falling back to full scan if far
  const size_t win = 24;
  if (hintIdx < M) {
    for (int off = -static_cast<int>(win); off <= static_cast<int>(win); off++) {
      const size_t i = (hintIdx + M + static_cast<size_t>(off)) % M;
      const double dx = x - samples[i].x, dz = z - samples[i].z;
      const double d2 = dx * dx + dz * dz;
      if (d2 < bestD2) { bestD2 = d2; best = i; }
    }
  }
  if (bestD2 > 400.0) {
    for (size_t i = 0; i < M; i++) {
      const double dx = x - samples[i].x, dz = z - samples[i].z;
      const double d2 = dx * dx + dz * dz;
      if (d2 < bestD2) { bestD2 = d2; best = i; }
    }
  }

  const TrackSample& st = samples[best];
  const double dx = x - st.x, dz = z - st.z;
  const double along = dx * st.tx + dz * st.tz;
  const double lat = dx * st.rx + dz * st.rz;
  double s = std::fmod(st.s + along, totalLength);
  if (s < 0.0) s += totalLength;

  // Interpolate smoothly along arc so banking & height have zero 9 m step artifacts!
  const TrackSample interp = atArc(s);
  const double hw = interp.width * 0.5;
  out.idx = best;
  out.s = s;
  out.lat = lat;
  out.yaw = std::atan2(-interp.tx, -interp.tz);
  out.bank = surfaceBankAt(interp, lat);
  out.curvature = interp.curvature;
  out.y = surfaceY(interp, lat);
  const double alat = std::abs(lat);
  out.onAsphalt = alat <= hw;
  out.onConcrete = out.onAsphalt && interp.concreteInner && lat <= 0.4;
  out.onCurb = alat > hw && alat <= hw + 1.15;
  out.onGravel = alat > hw + 1.15 && alat <= hw + 9.0;
  // Lateral distance to nearest active apex kerb (for drift proximity-to-apex bonus)
  double ad = 99.0;
  if (interp.curbLeft || interp.clipZone) ad = std::min(ad, std::abs(lat - (-hw)));
  if (interp.curbRight || interp.clipZone) ad = std::min(ad, std::abs(lat - hw));
  out.apexDist = ad;
  return out;
}

void NuerburgringTrack::sample(double x, double z, double yRef, GroundSample& out) {
  (void)yRef;
  const TrackProjection p = project(x, z);
  const TrackSample st = atArc(p.s);
  out.y = p.y;
  // Normal tilted inward by exact local banking angle (real Karussell centripetal support!)
  const double sb = std::sin(p.bank);
  const double cb = std::cos(p.bank);
  out.nx = -st.rx * sb;
  out.ny = cb;
  out.nz = -st.rz * sb;
  if (p.onAsphalt) {
    out.grip = p.onConcrete ? 0.97 : 1.09;
    out.rolling = p.onConcrete ? 1.06 : 1.0;
    // Subtle concrete slab joint vibration in the Karussell trough
    if (p.onConcrete) {
      const double seam = std::abs(std::fmod(p.s, 3.6) - 1.8);
      if (seam < 0.08) out.y -= 0.008;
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
}

void NuerburgringTrack::gridPose(int slot, double& x, double& y, double& z, double& yaw) const {
  const double sBack = totalLength - 18.0 - slot * 8.5;
  const TrackSample st = atArc(sBack);
  const double lat = (slot % 2 == 0) ? -2.6 : 2.6;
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

  const int nBots = (mode == RaceKind::Drift) ? std::min(botCount, 2) : std::clamp(botCount, 0, 5);
  for (int i = 0; i < nBots; i++) {
    RaceBot b;
    b.name = NAMES[i % 5];
    b.paintHex = PAINTS[i % 5];
    b.modelId = MODELS[i % 5];
    track.gridPose(i, b.x, b.y, b.z, b.yaw);
    b.s = track.totalLength - 18.0 - i * 8.5;
    b.targetLat = (i % 2 == 0) ? -2.4 : 2.4;
    b.skill = 0.86 + static_cast<double>(i) * 0.042;
    b.lap = 1;
    bots.push_back(std::move(b));
  }

  countdown = 3.5;
  startLightsLit = 1;
  raceTime = 0.0;
  playerLap = 1;
  currentSector = 0;
  playerS = track.totalLength - 18.0 - nBots * 8.5;
  lapStartTime = 0.0;
  sectorStartTime = 0.0;
  bestLapTime = 0.0;
  lastLapTime = 0.0;
  sectorTimes = {0.0, 0.0, 0.0};
  bestSectorTimes = {0.0, 0.0, 0.0};
  gapToLeaderSec = 0.0;
  playerPosition = nBots + 1;
  playerFinished = false;
  playerHint = 0;
  drift = DriftTelemetry{};
  active = true;
}

void RacingSession::stop() {
  active = false;
  bots.clear();
  remotes.clear();
}

void RacingSession::stepBots(double dt, double playerX, double playerZ) {
  if (track.samples.empty()) return;
  const TrackProjection pProj = track.project(playerX, playerZ, playerHint);

  auto forwardGap = [&](double sFrom, double sTo) -> double {
    double d = sTo - sFrom;
    if (d < -track.totalLength * 0.5) d += track.totalLength;
    if (d > track.totalLength * 0.5) d -= track.totalLength;
    return d;
  };

  for (size_t i = 0; i < bots.size(); i++) {
    RaceBot& b = bots[i];
    if (countdown > 0.0) {
      b.speed = 0.0;
      b.braking = true;
      b.drafting = false;
      b.draftFactor = 0.0;
      continue;
    }

    // 1. Multi-point braking-distance corner-speed lookahead (with Karussell banking grip assist!)
    const double aLatBase = 11.4 * b.skill * b.skill;
    const double aBrakePlan = 14.5 * b.skill;
    double targetSpd = 64.5 * b.skill;
    for (double dLook = 10.0; dLook <= 155.0; dLook += 14.0) {
      const TrackSample lk = track.atArc(b.s + dLook);
      const double curv = std::abs(lk.curvature);
      if (curv > 1e-4) {
        // Inward banking adds genuine centripetal component g * sin(|bank|)
        const double bankAssist = 9.81 * std::sin(std::abs(lk.bankRad)) * 0.92;
        const double vCorner = std::sqrt((aLatBase + bankAssist) / curv);
        const double vEntry = std::sqrt(vCorner * vCorner + 2.0 * aBrakePlan * std::max(0.0, dLook - 8.0));
        targetSpd = std::min(targetSpd, vEntry);
      }
    }
    targetSpd = std::clamp(targetSpd, 14.5, 65.5 * b.skill);
    if (b.finished) targetSpd = std::min(targetSpd, 22.0);

    // 2. Aerodynamic slipstream drafting & clean overtaking offset around bots + player
    double bestDraft = 0.0;
    double desiredOvertake = 0.0;
    bool needPass = false;
    const double hwNow = track.atArc(b.s).width * 0.5;

    auto evaluateTraffic = [&](double otherS, double otherLat, double otherSpd) {
      const double gap = forwardGap(b.s, otherS);
      const double dLat = otherLat - b.targetLat;
      // Slipstream draft pocket: 3.5 m .. 28 m behind another car within 2.1 m laterally at >26 m/s
      if (gap > 3.5 && gap < 28.0 && std::abs(dLat) < 2.1 && b.speed > 26.0) {
        const double distFactor = 1.0 - std::abs(gap - 13.0) / 16.0;
        const double latFactor = 1.0 - std::abs(dLat) / 2.1;
        bestDraft = std::max(bestDraft, std::clamp(distFactor * latFactor, 0.0, 1.0));
      }
      // Clean overtaking offset when closing on a slower car ahead within 24 m
      if (gap > 2.5 && gap < 24.0 && std::abs(dLat) < 2.75 && (b.speed > otherSpd - 1.5 || gap < 11.0)) {
        needPass = true;
        // Pick the side with more asphalt room inside track limits
        const double leftRoom = (otherLat - (-hwNow + 1.4));
        const double rightRoom = ((hwNow - 1.4) - otherLat);
        const double passSide = (leftRoom >= rightRoom) ? -1.0 : 1.0;
        desiredOvertake = passSide * 2.85;
        // Respect longitudinal safety if still directly behind at very close range
        if (gap < 7.0 && std::abs(dLat) < 1.85) {
          targetSpd = std::min(targetSpd, std::max(10.0, otherSpd * 0.94));
        }
      }
    };

    for (size_t j = 0; j < bots.size(); j++) {
      if (j == i) continue;
      evaluateTraffic(bots[j].s, bots[j].targetLat, bots[j].speed);
    }
    evaluateTraffic(pProj.s, pProj.lat, std::max(0.0, b.speed - 2.0));

    b.draftFactor = bestDraft;
    b.drafting = bestDraft > 0.18;
    if (b.drafting) {
      targetSpd += 3.8 * bestDraft;
    }

    if (needPass) {
      b.overtakeTimer = 1.6;
      b.overtakeOffset += (desiredOvertake - b.overtakeOffset) * std::min(1.0, dt * 3.2);
    } else if (b.overtakeTimer > 0.0) {
      b.overtakeTimer = std::max(0.0, b.overtakeTimer - dt);
    } else {
      b.overtakeOffset += (0.0 - b.overtakeOffset) * std::min(1.0, dt * 1.4);
    }

    // 3. True apex-to-apex racing line + smooth overtaking offset clamped strictly inside track limits
    const TrackSample ahead = track.atArc(b.s + std::clamp(14.0 + b.speed * 0.48, 14.0, 44.0));
    const double idealLat = ahead.racingLineLat;
    const double latGoal = std::clamp(idealLat + b.overtakeOffset, -hwNow + 1.45, hwNow - 1.45);
    b.targetLat += (latGoal - b.targetLat) * std::min(1.0, dt * 2.4);

    // 4. Longitudinal acceleration / heavy braking + thermal brake glow
    const double draftAccel = b.drafting ? (1.0 + 0.09 * b.draftFactor) : 1.0;
    const double accel = (targetSpd > b.speed) ? (10.2 * b.skill * draftAccel) : -18.2;
    b.braking = (targetSpd < b.speed - 1.6);
    if (b.braking) {
      b.brakeTempC = std::min(840.0, b.brakeTempC + (65.0 + b.speed * 5.2) * dt);
    } else {
      b.brakeTempC = std::max(60.0, b.brakeTempC - (28.0 + b.speed * 1.4) * dt);
    }
    b.brakeGlow = std::clamp((b.brakeTempC - 340.0) / 420.0, 0.0, 1.0);

    b.speed = std::clamp(b.speed + accel * dt, 0.0, 71.0);
    const double ds = b.speed * dt;
    const double prevS = b.s;
    b.s = std::fmod(b.s + ds, track.totalLength);
    b.currentSector = track.sectorAt(b.s);
    if (prevS > track.totalLength * 0.75 && b.s < track.totalLength * 0.25) {
      b.lap++;
      if (b.lap > totalLaps && !b.finished) {
        b.finished = true;
        b.finishTime = raceTime;
      }
    }

    const TrackSample st = track.atArc(b.s);
    const double gx = st.x + st.rx * b.targetLat;
    const double gz = st.z + st.rz * b.targetLat;
    const double wantYaw = std::atan2(-(ahead.x + ahead.rx * b.targetLat - b.x), -(ahead.z + ahead.rz * b.targetLat - b.z));
    const double yawErr = wrapAngle(wantYaw - b.yaw);
    b.steer = std::clamp(-yawErr * 1.4, -0.55, 0.55);
    b.yaw = wrapAngle(b.yaw + std::clamp(yawErr, -3.8 * dt, 3.8 * dt));
    b.x = gx;
    b.z = gz;
    b.y = NuerburgringTrack::surfaceY(st, b.targetLat);
    b.wheelSpin += (b.speed / 0.32) * dt;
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

  // F1/GT 5-Red-Lights start countdown (holds car cleanly on the starting grid until lights out!)
  if (countdown > 0.0) {
    countdown = std::max(0.0, countdown - h);
    startLightsLit = std::clamp(static_cast<int>(std::ceil((3.5 - countdown) / 0.65)), 1, 5);
    v.vel = {0, 0, 0};
    if (countdown <= 0.0) {
      startLightsLit = -1;  // LIGHTS OUT! GO!
      lapStartTime = 0.0;
      sectorStartTime = 0.0;
    }
  } else {
    raceTime += h;
  }

  const TrackProjection proj = track.project(v.pos[0], v.pos[2], playerHint);
  playerHint = proj.idx;

  // Sector & lap crossing detection (wrapped from > 75% to < 25% of loop)
  if (countdown <= 0.0) {
    const int newSec = track.sectorAt(proj.s);
    if (newSec != currentSector && newSec == (currentSector + 1) % 3) {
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

    if (playerS > track.totalLength * 0.75 && proj.s < track.totalLength * 0.25) {
      const double lapDur = raceTime - lapStartTime;
      if (lapDur > 12.0) {
        lastLapTime = lapDur;
        if (bestLapTime <= 0.0 || lapDur < bestLapTime) bestLapTime = lapDur;
        lapStartTime = raceTime;
        sectorStartTime = raceTime;
        currentSector = 0;
        playerLap++;
        if (kind == RaceKind::Circuit && playerLap > totalLaps && !playerFinished) {
          playerFinished = true;
        }
      }
    }
    playerS = proj.s;
  }

  stepBots(h, v.pos[0], v.pos[2]);
  stepDrift(v, proj, h, barrierHit);

  // Update live race / drift standing position & gap to leader
  const auto table = standings();
  const double leaderMetric = table.empty() ? 0.0 : table.front().metric;
  for (size_t i = 0; i < table.size(); i++) {
    if (table[i].isPlayer) {
      playerPosition = static_cast<int>(i) + 1;
      if (kind == RaceKind::Circuit) {
        const double distGap = std::max(0.0, leaderMetric - table[i].metric);
        gapToLeaderSec = distGap / std::max(18.0, v.speed);
      } else {
        gapToLeaderSec = 0.0;
      }
      break;
    }
  }
}

std::vector<RaceStanding> RacingSession::standings() const {
  std::vector<RaceStanding> out;
  const double pMetric = (kind == RaceKind::Drift) ? (drift.totalScore + drift.chainPoints * drift.multiplier)
                                                   : (static_cast<double>(playerLap - 1) * track.totalLength + playerS);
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
  char buf[160];
  if (countdown > 0.0) {
    std::snprintf(buf, sizeof buf, "NÜRBURGRING · START IN %.1f s", countdown);
    return buf;
  }
  if (kind == RaceKind::Drift) {
    if (drift.drifting) {
      const char* tag = drift.apexKiss ? " APEX KISS!" : (drift.inClipZone ? " APEX!" : "");
      std::snprintf(buf, sizeof buf, "DRIFT %.0f pts (+%.0f ×%.1f) · %.0f°%s",
                    drift.totalScore, drift.chainPoints, drift.multiplier, drift.angleDeg, tag);
    } else {
      std::snprintf(buf, sizeof buf, "NÜRBURGRING DRIFT · %.0f pts (Best %.0f)", drift.totalScore, drift.bestChain);
    }
    return buf;
  }
  const int totalRacers = static_cast<int>(bots.size() + remotes.size() + 1);
  if (playerFinished) {
    std::snprintf(buf, sizeof buf, "FINISH P%d/%d · Time %s · Best %s", playerPosition, totalRacers, fmtLapTime(raceTime).c_str(), fmtLapTime(bestLapTime).c_str());
    return buf;
  }
  std::snprintf(buf, sizeof buf, "NÜRBURGRING · P%d/%d · Lap %d/%d · S%d · %s",
                playerPosition, totalRacers, std::min(playerLap, totalLaps), totalLaps, currentSector + 1,
                fmtLapTime(raceTime - lapStartTime).c_str());
  return buf;
}

std::string RacingSession::hudSubtitle() const {
  if (kind == RaceKind::Drift) return "Slide 12°–78° near red/white apex kerbs & link transitions for ×6 combo!";
  if (bestLapTime > 0.0) return "Best Lap: " + fmtLapTime(bestLapTime) + " · Karussell Banking · Online Sync Ready";
  return "Nürburgring Nordschleife · Karussell 16° Concrete Bowl · Döttinger Höhe";
}

}  // namespace fs
