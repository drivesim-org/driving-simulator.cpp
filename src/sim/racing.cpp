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

// Iconic scaled Nürburgring GP + Nordschleife control points (~3.3 km thrilling full-speed circuit!)
// Origin (0,0,0) = Start/Finish straight heading North (-Z).
const std::vector<CtrlPt>& nuerburgringControlPoints() {
  static const auto* pts = new std::vector<CtrlPt>{
      {0, 0.0, 40, 0, false, false},          // Start/Finish straight entry
      {0, 0.0, -140, 0, false, false},        // Start/Finish gantry -> T1 braking
      {18, -2.5, -245, 0, false, true},       // T1 tight right-hander
      {85, -5.0, -280, 0, false, false},      // Hatzenbach approach
      {145, -7.5, -225, 0, false, true},      // Hatzenbach left-right S-bend
      {215, -4.0, -270, 0, false, true},      // Hatzenbach exit
      {305, 6.5, -310, 0, false, false},      // Quiddelbacher Höhe climb
      {395, 14.0, -275, 0, false, true},      // Flugplatz crest & blind right
      {475, 10.0, -170, 0, false, false},     // Kottenborn fast run
      {530, 3.0, -45, 0, false, true},        // Schwedenkreuz high-speed sweeper
      {510, -4.0, 95, 0, false, false},       // Aremberg braking zone
      {435, -9.0, 165, 0, false, true},       // Fuchsröhre compression dip
      {355, -3.5, 225, 0, false, true},       // Adenauer Forst chicane
      {395, 4.0, 320, 0, false, false},       // Metzgesfeld climb
      {340, 11.0, 415, 0, false, true},       // Kallenhard right-hander
      {245, 16.0, 455, 16.0, true, true},     // CARACCIOLA-KARUSSELL (16° concrete banking!)
      {170, 17.5, 425, 16.0, true, true},     // Karussell banked exit
      {125, 15.0, 345, 0, false, false},      // Hohe Acht climb
      {45, 11.5, 385, 0, false, true},        // Brünnchen spectator corner
      {-45, 6.0, 355, 0, false, true},        // Pflanzgarten crest & jump
      {-120, 2.5, 290, 0, false, false},      // Schwalbenschwanz
      {-145, 0.5, 185, 0, false, false},      // Döttinger Höhe long straight start
      {-135, 0.0, 35, 0, false, false},       // Döttinger Höhe flat-out 250 km/h!
      {-95, 0.0, 105, 0, false, true},        // Hohenrain chicane entry
      {-35, 0.0, 115, 0, false, true},        // Hohenrain exit onto main straight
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

void NuerburgringTrack::build(double ox, double oy, double oz) {
  originX = ox;
  originY = oy;
  originZ = oz;
  samples.clear();

  const auto& cp = nuerburgringControlPoints();
  const size_t N = cp.size();
  constexpr int SUB = 14;  // 25 × 14 = 350 smooth track stations (~9.5 m spacing)
  samples.reserve(N * SUB);

  for (size_t i = 0; i < N; i++) {
    const CtrlPt& p0 = cp[(i + N - 1) % N];
    const CtrlPt& p1 = cp[i];
    const CtrlPt& p2 = cp[(i + 1) % N];
    const CtrlPt& p3 = cp[(i + 2) % N];
    for (int k = 0; k < SUB; k++) {
      const double t = static_cast<double>(k) / SUB;
      TrackSample s;
      s.x = ox + catmull(p0.x, p1.x, p2.x, p3.x, t);
      s.y = oy + catmull(p0.y, p1.y, p2.y, p3.y, t);
      s.z = oz + catmull(p0.z, p1.z, p2.z, p3.z, t);
      const double bankDeg = p1.bankDeg * (1.0 - t) + p2.bankDeg * t;
      s.bankRad = bankDeg * (PI_V / 180.0);
      s.concreteInner = p1.concrete || (t > 0.5 && p2.concrete);
      s.clipZone = (p1.clip && t < 0.45) || (p2.clip && t > 0.55);
      s.width = 12.0;
      samples.push_back(s);
    }
  }

  // Compute tangents, right vectors, arc length, curvature & red/white apex curbs!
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
    samples[i].curbLeft = samples[i].curvature > 0.0045;
    samples[i].curbRight = samples[i].curvature < -0.0045;
  }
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

  out.idx = best;
  out.s = s;
  out.lat = lat;
  out.yaw = std::atan2(-st.tx, -st.tz);
  out.bank = st.bankRad;
  out.curvature = st.curvature;
  // Banking lifts outer edge and dips inner dish (Karussell!)
  const double hw = st.width * 0.5;
  const double bankedLat = std::clamp(lat, -hw, hw);
  out.y = st.y + std::sin(st.bankRad) * (bankedLat + hw * 0.45);
  const double alat = std::abs(lat);
  out.onAsphalt = alat <= hw;
  out.onCurb = alat > hw && alat <= hw + 1.15;
  out.onGravel = alat > hw + 1.15 && alat <= hw + 9.0;
  return out;
}

void NuerburgringTrack::sample(double x, double z, double yRef, GroundSample& out) {
  (void)yRef;
  const TrackProjection p = project(x, z);
  const TrackSample& st = samples[p.idx];
  out.y = p.y;
  // Normal tilted inward by banking angle (real Karussell centripetal support!)
  const double sb = std::sin(p.bank);
  const double cb = std::cos(p.bank);
  out.nx = -st.rx * sb;
  out.ny = cb;
  out.nz = -st.rz * sb;
  if (p.onAsphalt) {
    out.grip = st.concreteInner && p.lat < -1.0 ? 0.96 : 1.08;
    out.rolling = 1.0;
  } else if (p.onCurb) {
    out.grip = 0.92;
    out.rolling = 1.35;
    out.y += 0.03 * std::sin(p.s * 3.5);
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
  y = st.y;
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
  // Реальные идентификаторы Blender GLB-моделей (VehicleStream::carAssetId / carModelDims)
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
  playerS = track.totalLength - 18.0 - nBots * 8.5;
  lapStartTime = 0.0;
  bestLapTime = 0.0;
  lastLapTime = 0.0;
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
  for (size_t i = 0; i < bots.size(); i++) {
    RaceBot& b = bots[i];
    if (countdown > 0.0) {
      b.speed = 0.0;
      b.braking = true;
      continue;
    }
    const TrackSample ahead = track.atArc(b.s + std::clamp(14.0 + b.speed * 0.55, 14.0, 48.0));
    const TrackSample farAhead = track.atArc(b.s + std::clamp(32.0 + b.speed * 1.45, 30.0, 120.0));
    const double maxCurv = std::max(std::abs(ahead.curvature), std::abs(farAhead.curvature));
    // High-G racing cornering speed profile (up to ~62 m/s = 223 km/h on Döttinger Höhe!)
    const double aLat = 10.8 * b.skill * b.skill;
    double targetSpd = (maxCurv > 1e-4) ? std::sqrt(aLat / maxCurv) : 64.0;
    targetSpd = std::clamp(targetSpd * b.skill, 13.0, 62.0 * b.skill);
    if (b.finished) targetSpd = std::min(targetSpd, 22.0);

    // Subtle overtaking / collision avoidance around player and other bots
    double latGoal = (ahead.curvature > 0.005) ? -3.4 : (ahead.curvature < -0.005 ? 3.4 : b.targetLat);
    const double dp = std::hypot(playerX - b.x, playerZ - b.z);
    if (dp < 8.0) latGoal = (latGoal > 0) ? -3.6 : 3.6;
    b.targetLat += (latGoal - b.targetLat) * std::min(1.0, dt * 1.8);

    const double accel = (targetSpd > b.speed) ? (9.5 * b.skill) : -17.5;
    b.braking = (targetSpd < b.speed - 2.0);
    b.speed = std::clamp(b.speed + accel * dt, 0.0, 68.0);
    const double ds = b.speed * dt;
    const double prevS = b.s;
    b.s = std::fmod(b.s + ds, track.totalLength);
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
    b.yaw = wrapAngle(b.yaw + std::clamp(yawErr, -3.5 * dt, 3.5 * dt));
    b.x = gx;
    b.z = gz;
    const double hw = st.width * 0.5;
    const double bankedLat = std::clamp(b.targetLat, -hw, hw);
    b.y = st.y + std::sin(st.bankRad) * (bankedLat + hw * 0.45);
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
  const double angleDeg = (spd > 1.5) ? std::abs(std::atan2(vLat, std::max(0.5, vLong))) * (180.0 / PI_V) : 0.0;
  drift.angleDeg = angleDeg;
  drift.inClipZone = proj.idx < track.samples.size() && track.samples[proj.idx].clipZone && std::abs(proj.lat) < track.samples[proj.idx].width * 0.45;

  if (barrierHit || angleDeg > 84.0) {
    // Spin-out or barrier slam breaks the active drift combo!
    drift.chainPoints = 0.0;
    drift.multiplier = 1.0;
    drift.drifting = false;
    drift.smokeIntensity = 0.0;
    return;
  }

  const bool goodSlide = (spd > 6.2 && vLong > 2.5 && angleDeg >= 12.0 && angleDeg <= 78.0);
  if (goodSlide) {
    drift.drifting = true;
    const double clipBonus = drift.inClipZone ? 1.75 : 1.0;
    const double ptsPerSec = spd * (angleDeg / 22.0) * 18.0 * clipBonus;
    drift.chainPoints += ptsPerSec * dt;
    drift.multiplier = std::min(5.0, drift.multiplier + dt * 0.42);
    drift.smokeIntensity = std::clamp((angleDeg - 10.0) / 38.0 * (spd / 16.0), 0.15, 1.0);
  } else {
    if (drift.chainPoints > 25.0) {
      const double banked = drift.chainPoints * drift.multiplier;
      drift.totalScore += banked;
      drift.bestChain = std::max(drift.bestChain, banked);
    }
    drift.chainPoints = 0.0;
    drift.multiplier = 1.0;
    drift.drifting = false;
    drift.smokeIntensity = 0.0;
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
    }
  } else {
    raceTime += h;
  }

  const TrackProjection proj = track.project(v.pos[0], v.pos[2], playerHint);
  playerHint = proj.idx;

  // Lap crossing detection (wrapped from > 75% to < 25% of loop)
  if (countdown <= 0.0) {
    if (playerS > track.totalLength * 0.75 && proj.s < track.totalLength * 0.25) {
      const double lapDur = raceTime - lapStartTime;
      if (lapDur > 12.0) {
        lastLapTime = lapDur;
        if (bestLapTime <= 0.0 || lapDur < bestLapTime) bestLapTime = lapDur;
        lapStartTime = raceTime;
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

  // Update live race / drift standing position
  const auto table = standings();
  for (size_t i = 0; i < table.size(); i++) {
    if (table[i].isPlayer) {
      playerPosition = static_cast<int>(i) + 1;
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
      std::snprintf(buf, sizeof buf, "DRIFT %.0f pts (+%.0f ×%.1f) · %.0f°%s",
                    drift.totalScore, drift.chainPoints, drift.multiplier, drift.angleDeg, drift.inClipZone ? " APEX!" : "");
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
  std::snprintf(buf, sizeof buf, "NÜRBURGRING · P%d/%d · Lap %d/%d · %s", playerPosition, totalRacers, std::min(playerLap, totalLaps), totalLaps, fmtLapTime(raceTime - lapStartTime).c_str());
  return buf;
}

std::string RacingSession::hudSubtitle() const {
  if (kind == RaceKind::Drift) return "Slide 12°–78° near red/white apex curbs for ×5 combo!";
  if (bestLapTime > 0.0) return "Best Lap: " + fmtLapTime(bestLapTime) + " · Karussell Banking · Online Sync Ready";
  return "Nürburgring Circuit · Karussell Banking · Döttinger Höhe";
}

}  // namespace fs
