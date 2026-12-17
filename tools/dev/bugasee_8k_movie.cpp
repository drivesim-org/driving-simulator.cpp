// SPDX-License-Identifier: AGPL-3.0-only
/**
 * @file bugasee_8k_movie.cpp
 * Native 8K60 (7680x4320) Cinema Showcase Renderer for DriveSim 3.0.0
 * ("Showcase of DriveSim's water in 3.0.0 Bugasee Kassel").
 *
 * Renders directly through the real C++ DriveSim 3.0.0 engine (`Game`) at full
 * `--quality nomercy` fidelity with zero graphics-loss optimizations:
 *   - True native 7680x4320 framebuffer (no 4K clamp, zero upscaling)
 *   - 2K Poly Haven World CC0 PBR textures + OpenGL normal maps + LOD0 branched trees
 *   - Zero-lag per-frame 2048x1152 RGBA16F planar reflections (`refreshWaterReflectionNow`)
 *   - 4096x4096 directional sun shadow maps (`setCinemaShadowMapSize`)
 *   - 24-slot curved Huygens spline Kelvin V-wakes (`pushTrailWake`) + deterministic spray
 *   - Articulated hierarchical GLB hero boats (propeller, rudder, helm, skipper, kayak paddler, sails)
 *   - C2 centripetal Catmull-Rom SOTA camera splines with smooth FOV, roll & time-of-day arcs
 *   - Stateless deterministic frame-slice streaming (`--raw-rgb-stdout`) for multi-worker HEVC encoding
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "editor/tools/asset.h"
#include "editor/tools/look.h"
#include "editor/tools/phworld.h"
#include "engine/gltf.h"
#include "engine/renderer.h"
#include "game/clock.h"
#include "game/game.h"
#include "game/outdoors.h"
#include "game/settings.h"
#include "patch/assets.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/json.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/grass.h"
#include "render/landmarks.h"
#include "render/props.h"
#include "render/sierra_water.h"
#include "render/skinmat.h"
#include "render/tiles.h"
#include "render/vehiclestream.h"
#include "render/water.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBIW_ASSERT(x) ((void)0)
#include "../../third_party/plutovg/source/plutovg-stb-image-write.h"
#pragma GCC diagnostic pop

using namespace fs;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;
/** 2026-06-15T00:00:00Z in ms since epoch (long bright summer daylight + dramatic golden hour in Kassel). */
constexpr double kFilmDayMs = 1781481600000.0;

double nowMs() {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool readWholeFile(const std::string& path, std::string& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  out = ss.str();
  return !out.empty();
}

bool readFileBytes(const std::string& path, Bytes& out) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) return false;
  const std::streamsize sz = f.tellg();
  if (sz <= 0) return false;
  f.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(sz));
  return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
}

std::string lowerExt(const std::filesystem::path& p) {
  std::string ext = p.extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return ext;
}

double jsonNum(const Json& obj, const char* key, double def) {
  if (!obj.isObject() || !obj.has(key)) return def;
  const Json& v = obj.at(key);
  return v.isNumber() ? v.number : def;
}

bool jsonBool(const Json& obj, const char* key, bool def) {
  if (!obj.isObject() || !obj.has(key)) return def;
  const Json& v = obj.at(key);
  return v.isBool() ? v.boolean : def;
}

std::string jsonStr(const Json& obj, const char* key, const std::string& def = "") {
  if (!obj.isObject() || !obj.has(key)) return def;
  const Json& v = obj.at(key);
  return v.isString() ? v.str : def;
}

bool jsonVec3(const Json& obj, const char* key, Vector3& out) {
  if (!obj.isObject() || !obj.has(key)) return false;
  const Json& a = obj.at(key);
  if (!a.isArray() || a.array.size() < 3) return false;
  if (!a.array[0].isNumber() || !a.array[1].isNumber() || !a.array[2].isNumber()) return false;
  out.set(a.array[0].number, a.array[1].number, a.array[2].number);
  return true;
}

bool jsonVec2(const Json& obj, const char* key, double& x, double& y) {
  if (!obj.isObject() || !obj.has(key)) return false;
  const Json& a = obj.at(key);
  if (!a.isArray() || a.array.size() < 2) return false;
  if (!a.array[0].isNumber() || !a.array[1].isNumber()) return false;
  x = a.array[0].number;
  y = a.array[1].number;
  return true;
}

// ---------------------------------------------------------------------------
// Catmull-Rom C2 smooth spline interpolation (with non-uniform time clamping)
// ---------------------------------------------------------------------------

double catmullRom1D(double p0, double p1, double p2, double p3, double u) {
  const double u2 = u * u;
  const double u3 = u2 * u;
  return 0.5 * ((2.0 * p1) + (-p0 + p2) * u + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * u2 +
                (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * u3);
}

Vector3 catmullRomVec3(const Vector3& p0, const Vector3& p1, const Vector3& p2, const Vector3& p3, double u) {
  return Vector3(catmullRom1D(p0.x, p1.x, p2.x, p3.x, u), catmullRom1D(p0.y, p1.y, p2.y, p3.y, u),
                 catmullRom1D(p0.z, p1.z, p2.z, p3.z, u));
}

double wrapAngleRad(double a) {
  while (a > kPi) a -= 2.0 * kPi;
  while (a < -kPi) a += 2.0 * kPi;
  return a;
}

double hash01(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return static_cast<double>(x & 0x00ffffffu) / static_cast<double>(0x01000000u);
}

// ---------------------------------------------------------------------------
// Choreography Data Model
// ---------------------------------------------------------------------------

struct CamKey {
  double t = 0.0;
  Vector3 pos{7050.0, 145.0, -4550.0};
  Vector3 lookAt{7000.0, 137.0, -4600.0};
  double vfovDeg = 46.0;
  double rollDeg = 0.0;
  double hour = 12.0;
  double windForce = 0.65;
  double windDirX = 0.72;
  double windDirZ = -0.69;
  double clarity = 1.22;
  bool hasSunOverride = false;
  double sunElevDeg = 45.0;
  double sunAzimDeg = 200.0;
  bool cutBefore = false;
};

struct BoatKey {
  double t = 0.0;
  double x = 0.0;
  double z = 0.0;
  bool hasHeading = false;
  double headingDeg = 0.0;
  bool hasSpeed = false;
  double speed = 0.0;
  bool hasPitch = false;
  double pitchDeg = 0.0;
  bool hasRoll = false;
  double rollDeg = 0.0;
};

struct BoatTrack {
  std::string id;
  std::string glb;
  std::string anim = "moored";  // "launch" | "kayak" | "sailboat" | "moored"
  std::string forwardAxis = "+Z";
  double scale = 1.0;
  double beamM = 1.5;
  double yOffset = 0.0;
  double depth = 2.4;
  bool wake = true;
  bool spray = true;
  double wakeStrength = 1.0;
  int wakeSlots = 0;  // 0 = auto-allocate
  std::vector<BoatKey> keys;
};

struct Choreography {
  double fps = 60.0;
  double durationSec = 40.0;
  int totalFrames = 2400;
  bool hasWaterY = false;
  double waterY = 136.63;
  std::vector<std::string> extraGlbs;
  std::vector<std::string> excludeLandmarks;
  std::vector<CamKey> camera;
  std::vector<BoatTrack> boats;
};

struct EvalCam {
  Vector3 pos;
  Vector3 lookAt;
  double vfovDeg = 46.0;
  double rollDeg = 0.0;
  double hour = 12.0;
  double windForce = 0.65;
  double windDirX = 0.72;
  double windDirZ = -0.69;
  double clarity = 1.22;
  bool hasSunOverride = false;
  double sunElevDeg = 45.0;
  double sunAzimDeg = 200.0;
};

struct EvalBoat {
  double x = 0.0;
  double z = 0.0;
  double vx = 0.0;
  double vz = 0.0;
  double speed = 0.0;
  double headingRad = 0.0;  // compass radians: 0=N(-Z), +pi/2=E(+X)
  double omegaRadS = 0.0;   // yaw rate (rad/s)
  double pitchDeg = 0.0;
  double rollDeg = 0.0;
  bool hasPitch = false;
  bool hasRoll = false;
};

EvalCam evaluateCamera(const std::vector<CamKey>& keys, double t) {
  EvalCam out;
  if (keys.empty()) return out;
  if (keys.size() == 1 || t <= keys.front().t) {
    const CamKey& k = keys.front();
    out.pos = k.pos;
    out.lookAt = k.lookAt;
    out.vfovDeg = k.vfovDeg;
    out.rollDeg = k.rollDeg;
    out.hour = k.hour;
    out.windForce = k.windForce;
    out.windDirX = k.windDirX;
    out.windDirZ = k.windDirZ;
    out.clarity = k.clarity;
    out.hasSunOverride = k.hasSunOverride;
    out.sunElevDeg = k.sunElevDeg;
    out.sunAzimDeg = k.sunAzimDeg;
    return out;
  }
  if (t >= keys.back().t) {
    const CamKey& k = keys.back();
    out.pos = k.pos;
    out.lookAt = k.lookAt;
    out.vfovDeg = k.vfovDeg;
    out.rollDeg = k.rollDeg;
    out.hour = k.hour;
    out.windForce = k.windForce;
    out.windDirX = k.windDirX;
    out.windDirZ = k.windDirZ;
    out.clarity = k.clarity;
    out.hasSunOverride = k.hasSunOverride;
    out.sunElevDeg = k.sunElevDeg;
    out.sunAzimDeg = k.sunAzimDeg;
    return out;
  }

  // Locate segment [segStart..segEnd] separated by `cutBefore == true`.
  size_t idx = 0;
  for (size_t i = 0; i + 1 < keys.size(); i++) {
    if (t >= keys[i].t && t < keys[i + 1].t) {
      idx = i;
      break;
    }
  }
  // If the next key starts a new cut, snap cleanly right at keys[idx] until t >= keys[idx+1].t,
  // or if keys[idx+1] has cutBefore and keys[idx] is the exact same timestamp, jump to idx+1.
  while (idx + 1 < keys.size() && keys[idx + 1].cutBefore && t >= keys[idx + 1].t - 1e-6) {
    idx++;
  }
  if (idx + 1 >= keys.size() || keys[idx + 1].cutBefore) {
    const CamKey& k = keys[idx];
    out.pos = k.pos;
    out.lookAt = k.lookAt;
    out.vfovDeg = k.vfovDeg;
    out.rollDeg = k.rollDeg;
    out.hour = k.hour;
    out.windForce = k.windForce;
    out.windDirX = k.windDirX;
    out.windDirZ = k.windDirZ;
    out.clarity = k.clarity;
    out.hasSunOverride = k.hasSunOverride;
    out.sunElevDeg = k.sunElevDeg;
    out.sunAzimDeg = k.sunAzimDeg;
    return out;
  }

  size_t segStart = idx;
  while (segStart > 0 && !keys[segStart].cutBefore) segStart--;
  size_t segEnd = idx + 1;
  while (segEnd + 1 < keys.size() && !keys[segEnd + 1].cutBefore) segEnd++;

  const size_t i1 = idx;
  const size_t i2 = idx + 1;
  const size_t i0 = (i1 > segStart) ? (i1 - 1) : i1;
  const size_t i3 = (i2 < segEnd) ? (i2 + 1) : i2;

  const double dtSeg = std::max(1e-6, keys[i2].t - keys[i1].t);
  const double u = std::clamp((t - keys[i1].t) / dtSeg, 0.0, 1.0);

  const CamKey& k0 = keys[i0];
  const CamKey& k1 = keys[i1];
  const CamKey& k2 = keys[i2];
  const CamKey& k3 = keys[i3];

  out.pos = catmullRomVec3(k0.pos, k1.pos, k2.pos, k3.pos, u);
  out.lookAt = catmullRomVec3(k0.lookAt, k1.lookAt, k2.lookAt, k3.lookAt, u);
  out.vfovDeg = std::clamp(catmullRom1D(k0.vfovDeg, k1.vfovDeg, k2.vfovDeg, k3.vfovDeg, u), 14.0, 90.0);
  out.rollDeg = std::clamp(catmullRom1D(k0.rollDeg, k1.rollDeg, k2.rollDeg, k3.rollDeg, u), -25.0, 25.0);
  // Linear blend for monotonic environment scalars avoids any time-of-day overshoot.
  out.hour = k1.hour + (k2.hour - k1.hour) * u;
  out.windForce = std::clamp(k1.windForce + (k2.windForce - k1.windForce) * u, 0.2, 2.0);
  out.windDirX = k1.windDirX + (k2.windDirX - k1.windDirX) * u;
  out.windDirZ = k1.windDirZ + (k2.windDirZ - k1.windDirZ) * u;
  out.clarity = std::clamp(k1.clarity + (k2.clarity - k1.clarity) * u, 0.4, 1.6);
  if (k1.hasSunOverride && k2.hasSunOverride) {
    out.hasSunOverride = true;
    out.sunElevDeg = k1.sunElevDeg + (k2.sunElevDeg - k1.sunElevDeg) * u;
    out.sunAzimDeg = k1.sunAzimDeg + (k2.sunAzimDeg - k1.sunAzimDeg) * u;
  } else if (k1.hasSunOverride) {
    out.hasSunOverride = true;
    out.sunElevDeg = k1.sunElevDeg;
    out.sunAzimDeg = k1.sunAzimDeg;
  }
  return out;
}

void evalBoatPos(const std::vector<BoatKey>& keys, double t, double& outX, double& outZ, size_t& outIdx, double& outU) {
  if (keys.empty()) {
    outX = outZ = 0.0;
    outIdx = 0;
    outU = 0.0;
    return;
  }
  if (keys.size() == 1) {
    outX = keys[0].x;
    outZ = keys[0].z;
    outIdx = 0;
    outU = 0.0;
    return;
  }
  // Allow slight linear extrapolation before first key so pre-warmed wake at t=0 flows cleanly from aft!
  if (t <= keys.front().t) {
    const double dt = std::max(1e-4, keys[1].t - keys[0].t);
    const double vx = (keys[1].x - keys[0].x) / dt;
    const double vz = (keys[1].z - keys[0].z) / dt;
    const double extra = t - keys.front().t;  // negative
    outX = keys[0].x + vx * extra;
    outZ = keys[0].z + vz * extra;
    outIdx = 0;
    outU = 0.0;
    return;
  }
  if (t >= keys.back().t) {
    const size_t n = keys.size();
    const double dt = std::max(1e-4, keys[n - 1].t - keys[n - 2].t);
    const double vx = (keys[n - 1].x - keys[n - 2].x) / dt;
    const double vz = (keys[n - 1].z - keys[n - 2].z) / dt;
    const double extra = t - keys.back().t;
    outX = keys[n - 1].x + vx * extra;
    outZ = keys[n - 1].z + vz * extra;
    outIdx = n - 2;
    outU = 1.0;
    return;
  }
  size_t i1 = 0;
  for (size_t i = 0; i + 1 < keys.size(); i++) {
    if (t >= keys[i].t && t <= keys[i + 1].t) {
      i1 = i;
      break;
    }
  }
  const size_t i2 = i1 + 1;
  const size_t i0 = i1 > 0 ? i1 - 1 : i1;
  const size_t i3 = i2 + 1 < keys.size() ? i2 + 1 : i2;
  const double dtSeg = std::max(1e-6, keys[i2].t - keys[i1].t);
  const double u = std::clamp((t - keys[i1].t) / dtSeg, 0.0, 1.0);
  outX = catmullRom1D(keys[i0].x, keys[i1].x, keys[i2].x, keys[i3].x, u);
  outZ = catmullRom1D(keys[i0].z, keys[i1].z, keys[i2].z, keys[i3].z, u);
  outIdx = i1;
  outU = u;
}

EvalBoat evaluateBoat(const BoatTrack& bt, double t) {
  EvalBoat out;
  if (bt.keys.empty()) return out;
  if (bt.keys.size() == 1) {
    const BoatKey& k = bt.keys[0];
    out.x = k.x;
    out.z = k.z;
    out.headingRad = k.headingDeg * kDeg;
    out.speed = k.hasSpeed ? k.speed : 0.0;
    out.vx = std::sin(out.headingRad) * out.speed;
    out.vz = -std::cos(out.headingRad) * out.speed;
    out.hasPitch = k.hasPitch;
    out.pitchDeg = k.pitchDeg;
    out.hasRoll = k.hasRoll;
    out.rollDeg = k.rollDeg;
    return out;
  }

  size_t idx = 0;
  double u = 0.0;
  evalBoatPos(bt.keys, t, out.x, out.z, idx, u);

  // Finite-difference velocity & yaw rate along the spline for smooth tangent heading and turn banking.
  const double h = 0.08;
  double xM = 0.0, zM = 0.0, xP = 0.0, zP = 0.0;
  size_t dIdx = 0;
  double dU = 0.0;
  evalBoatPos(bt.keys, t - h, xM, zM, dIdx, dU);
  evalBoatPos(bt.keys, t + h, xP, zP, dIdx, dU);
  out.vx = (xP - xM) / (2.0 * h);
  out.vz = (zP - zM) / (2.0 * h);
  const double splineSpeed = std::hypot(out.vx, out.vz);

  const BoatKey& k1 = bt.keys[idx];
  const BoatKey& k2 = bt.keys[std::min(idx + 1, bt.keys.size() - 1)];
  out.speed = (k1.hasSpeed && k2.hasSpeed) ? (k1.speed + (k2.speed - k1.speed) * u) : splineSpeed;

  if (k1.hasHeading && k2.hasHeading && splineSpeed < 0.25) {
    const double h1 = k1.headingDeg * kDeg;
    const double h2 = k2.headingDeg * kDeg;
    out.headingRad = h1 + wrapAngleRad(h2 - h1) * u;
  } else if (splineSpeed > 0.05) {
    out.headingRad = std::atan2(out.vx, -out.vz);
  } else if (k1.hasHeading) {
    out.headingRad = k1.headingDeg * kDeg;
  }

  // Turn rate omega (rad/s): positive = turning clockwise (starboard) on compass.
  if (splineSpeed > 0.2) {
    double xM2 = 0.0, zM2 = 0.0, xP2 = 0.0, zP2 = 0.0;
    evalBoatPos(bt.keys, t - 0.18, xM2, zM2, dIdx, dU);
    evalBoatPos(bt.keys, t + 0.18, xP2, zP2, dIdx, dU);
    const double vx1 = (out.x - xM2) / 0.18;
    const double vz1 = (out.z - zM2) / 0.18;
    const double vx2 = (xP2 - out.x) / 0.18;
    const double vz2 = (zP2 - out.z) / 0.18;
    if (std::hypot(vx1, vz1) > 0.1 && std::hypot(vx2, vz2) > 0.1) {
      const double h1 = std::atan2(vx1, -vz1);
      const double h2 = std::atan2(vx2, -vz2);
      out.omegaRadS = wrapAngleRad(h2 - h1) / 0.18;
    }
  }

  if (k1.hasPitch && k2.hasPitch) {
    out.hasPitch = true;
    out.pitchDeg = k1.pitchDeg + (k2.pitchDeg - k1.pitchDeg) * u;
  }
  if (k1.hasRoll && k2.hasRoll) {
    out.hasRoll = true;
    out.rollDeg = k1.rollDeg + (k2.rollDeg - k1.rollDeg) * u;
  }
  return out;
}

bool parseChoreography(const std::string& path, Choreography& out, std::string& err) {
  std::string text;
  if (!readWholeFile(path, text)) {
    err = "cannot read choreography JSON: " + path;
    return false;
  }
  Json root;
  if (!Json::parse(text, root) || !root.isObject()) {
    err = "invalid JSON object in " + path;
    return false;
  }

  out.fps = jsonNum(root, "fps", 60.0);
  out.durationSec = jsonNum(root, "durationSec", 40.0);
  out.totalFrames = static_cast<int>(std::lround(jsonNum(root, "totalFrames", out.fps * out.durationSec)));
  if (root.has("waterY") && root.at("waterY").isNumber()) {
    out.hasWaterY = true;
    out.waterY = root.at("waterY").number;
  }
  if (root.has("extraGlbs") && root.at("extraGlbs").isArray()) {
    for (const Json& g : root.at("extraGlbs").array) {
      if (g.isString() && !g.str.empty()) out.extraGlbs.push_back(g.str);
    }
  }
  if (root.has("excludeLandmarks") && root.at("excludeLandmarks").isArray()) {
    for (const Json& id : root.at("excludeLandmarks").array) {
      if (id.isString() && !id.str.empty()) out.excludeLandmarks.push_back(id.str);
    }
  }

  if (!root.has("camera") || !root.at("camera").isArray() || root.at("camera").array.empty()) {
    err = "choreography JSON missing non-empty 'camera' array";
    return false;
  }
  for (const Json& item : root.at("camera").array) {
    if (!item.isObject()) continue;
    CamKey k;
    k.t = jsonNum(item, "t", 0.0);
    if (!jsonVec3(item, "pos", k.pos)) {
      k.pos.set(jsonNum(item, "x", 7050.0), jsonNum(item, "y", 145.0), jsonNum(item, "z", -4550.0));
    }
    if (!jsonVec3(item, "lookAt", k.lookAt)) {
      const double hdg = jsonNum(item, "headingDeg", 0.0) * kDeg;
      const double pitch = jsonNum(item, "pitchDeg", -5.0) * kDeg;
      const double cp = std::cos(pitch);
      k.lookAt.set(k.pos.x + std::sin(hdg) * cp * 30.0, k.pos.y + std::sin(pitch) * 30.0,
                   k.pos.z - std::cos(hdg) * cp * 30.0);
    }
    k.vfovDeg = jsonNum(item, "vfovDeg", jsonNum(item, "fov", 46.0));
    k.rollDeg = jsonNum(item, "rollDeg", 0.0);
    k.hour = jsonNum(item, "hour", 12.0);
    k.windForce = jsonNum(item, "windForce", 0.65);
    if (!jsonVec2(item, "windDir", k.windDirX, k.windDirZ)) {
      k.windDirX = jsonNum(item, "windDirX", 0.72);
      k.windDirZ = jsonNum(item, "windDirZ", -0.69);
    }
    k.clarity = jsonNum(item, "clarity", 1.22);
    if (item.has("sunElevDeg") && item.at("sunElevDeg").isNumber()) {
      k.hasSunOverride = true;
      k.sunElevDeg = item.at("sunElevDeg").number;
      k.sunAzimDeg = jsonNum(item, "sunAzimDeg", 210.0);
    }
    k.cutBefore = jsonBool(item, "cutBefore", false);
    out.camera.push_back(k);
  }

  if (root.has("boats") && root.at("boats").isArray()) {
    for (const Json& bItem : root.at("boats").array) {
      if (!bItem.isObject()) continue;
      BoatTrack bt;
      bt.id = jsonStr(bItem, "id", "boat_" + std::to_string(out.boats.size()));
      bt.glb = jsonStr(bItem, "glb");
      if (bt.glb.empty()) continue;
      bt.anim = jsonStr(bItem, "anim", "moored");
      bt.forwardAxis = jsonStr(bItem, "forwardAxis", "+Z");
      bt.scale = jsonNum(bItem, "scale", 1.0);
      bt.beamM = jsonNum(bItem, "beamM", 1.5);
      bt.yOffset = jsonNum(bItem, "yOffset", jsonNum(bItem, "draftOffset", 0.0));
      bt.depth = jsonNum(bItem, "depth", 2.4);
      bt.wake = jsonBool(bItem, "wake", true);
      bt.spray = jsonBool(bItem, "spray", true);
      bt.wakeStrength = jsonNum(bItem, "wakeStrength", 1.0);
      bt.wakeSlots = static_cast<int>(std::lround(jsonNum(bItem, "wakeSlots", 0.0)));
      if (bItem.has("keyframes") && bItem.at("keyframes").isArray()) {
        for (const Json& kf : bItem.at("keyframes").array) {
          if (!kf.isObject()) continue;
          BoatKey bk;
          bk.t = jsonNum(kf, "t", 0.0);
          bk.x = jsonNum(kf, "x", 0.0);
          bk.z = jsonNum(kf, "z", 0.0);
          if (kf.has("headingDeg") && kf.at("headingDeg").isNumber()) {
            bk.hasHeading = true;
            bk.headingDeg = kf.at("headingDeg").number;
          }
          if (kf.has("speed") && kf.at("speed").isNumber()) {
            bk.hasSpeed = true;
            bk.speed = kf.at("speed").number;
          }
          if (kf.has("pitchDeg") && kf.at("pitchDeg").isNumber()) {
            bk.hasPitch = true;
            bk.pitchDeg = kf.at("pitchDeg").number;
          }
          if (kf.has("rollDeg") && kf.at("rollDeg").isNumber()) {
            bk.hasRoll = true;
            bk.rollDeg = kf.at("rollDeg").number;
          }
          bt.keys.push_back(bk);
        }
      } else if (bItem.has("x") && bItem.has("z")) {
        BoatKey bk;
        bk.t = 0.0;
        bk.x = jsonNum(bItem, "x", 0.0);
        bk.z = jsonNum(bItem, "z", 0.0);
        bk.hasHeading = true;
        bk.headingDeg = jsonNum(bItem, "headingDeg", 0.0);
        bk.hasSpeed = true;
        bk.speed = jsonNum(bItem, "speed", 0.0);
        bt.keys.push_back(bk);
      }
      if (!bt.keys.empty()) out.boats.push_back(std::move(bt));
    }
  }
  return !out.camera.empty();
}

// ---------------------------------------------------------------------------
// 2K / 1K Poly Haven World Offline Preloader & PBR GLB Loaders
// ---------------------------------------------------------------------------

void preloadLocalPolyHavenWorld(const std::string& cacheDir, const std::string& fallbackCacheDir,
                                const std::string& webDir, const std::string& assetsDir,
                                size_t& outTexLoaded, size_t& outTex2k, size_t& outModelsLoaded) {
  outTexLoaded = 0;
  outTex2k = 0;
  outModelsLoaded = 0;
  struct Entry {
    std::string slug;
    std::string name;
    std::string authors;
    double metres = 2.0;
    bool wantsNor = false;
  };
  std::vector<Entry> entries;
  const ed::LookData& table = ed::lookTable();
  for (const ed::LookTexture& t : table.textures) {
    entries.push_back({t.slug, t.name, t.authors, t.metres, table.wantsNormal(t.slug)});
  }
  for (const ed::PhWorldTexture& t : ed::phWorldExtraTextures()) {
    entries.push_back({t.slug, t.name, t.authors, t.metres, true});
  }

  auto tryReadTex = [&](const std::string& slug, const char* kind, Bytes& bytes, bool& is2k) -> bool {
    is2k = false;
    const std::string s2k = "/" + slug + "_" + kind + "_2k.jpg";
    const std::string s1k = "/" + slug + "_" + kind + "_1k.jpg";
    if (!cacheDir.empty() && readFileBytes(cacheDir + s2k, bytes)) {
      is2k = true;
      return true;
    }
    if (!cacheDir.empty() && readFileBytes(cacheDir + s1k, bytes)) return true;
    if (!fallbackCacheDir.empty() && readFileBytes(fallbackCacheDir + s2k, bytes)) {
      is2k = true;
      return true;
    }
    if (!fallbackCacheDir.empty() && readFileBytes(fallbackCacheDir + s1k, bytes)) return true;
    return false;
  };

  for (const Entry& e : entries) {
    if (!ed::lookAsset(e.slug).empty()) {
      outTexLoaded++;
      continue;
    }
    Bytes diffBytes;
    bool diff2k = false;
    if (!tryReadTex(e.slug, "diff", diffBytes, diff2k)) continue;
    int w = 0, h = 0;
    if (!gltf::imageSize(diffBytes, w, h)) continue;

    patch::AssetMeta diffMeta;
    diffMeta.kind = "texture";
    diffMeta.name = e.name;
    diffMeta.mime = gltf::imageMime(diffBytes);
    if (diffMeta.mime.empty()) diffMeta.mime = "image/jpeg";
    diffMeta.w = w;
    diffMeta.h = h;
    diffMeta.from = "polyhaven:" + e.slug;
    diffMeta.role.clear();
    diffMeta.tile = e.metres;
    diffMeta.licence.spdx = "CC0-1.0";
    diffMeta.licence.author = e.authors;
    diffMeta.licence.source = "https://polyhaven.com/a/" + e.slug;

    if (e.wantsNor) {
      Bytes norBytes;
      bool nor2k = false;
      int nw = 0, nh = 0;
      if (tryReadTex(e.slug, "nor_gl", norBytes, nor2k) && gltf::imageSize(norBytes, nw, nh)) {
        patch::AssetMeta norMeta;
        norMeta.kind = "texture";
        norMeta.name = e.name + " (normal)";
        norMeta.mime = gltf::imageMime(norBytes);
        if (norMeta.mime.empty()) norMeta.mime = "image/jpeg";
        norMeta.w = nw;
        norMeta.h = nh;
        norMeta.from = "polyhaven:" + e.slug;
        norMeta.role = "nor";
        norMeta.tile = e.metres;
        norMeta.licence = diffMeta.licence;
        if (const std::optional<patch::AssetMeta> keptNor = patch::Assets::get().keep(norMeta, std::move(norBytes), false)) {
          diffMeta.nor = keptNor->id;
        }
      }
    }
    if (patch::Assets::get().keep(diffMeta, std::move(diffBytes), false)) {
      outTexLoaded++;
      if (diff2k) outTex2k++;
    }
  }

  struct BundledModel {
    const char* gameId;
    const char* file;
    const char* displayName;
    const char* authors;
  };
  const BundledModel models[] = {
      {"ph_tree_broadleaf", "ph_tree_broadleaf_lod0.glb", "Tree Small 02", "Rico Cilliers"},
      {"ph_tree_conifer", "ph_tree_conifer_lod0.glb", "Fir Sapling Medium", "Rob Tuytel, Rico Cilliers"},
      {"ph_shrub", "ph_shrub_lod0.glb", "Tree Small 02 (crown as shrub)", "Rico Cilliers"},
      {"street_lamp_modern_de", "street_lamp_modern_de.glb", "Modern German LED Street Lamp", "DriveSim CC0 Assets"},
  };
  std::vector<std::string> searchDirs;
  if (!webDir.empty()) searchDirs.push_back(webDir + "/game_assets");
  if (!assetsDir.empty()) searchDirs.push_back(assetsDir);
  for (const BundledModel& bm : models) {
    if (!ed::phWorldGameAsset(bm.gameId).empty()) {
      outModelsLoaded++;
      continue;
    }
    Bytes glb;
    for (const std::string& d : searchDirs) {
      if (readFileBytes(d + "/" + bm.file, glb) && gltf::isGlb(glb)) break;
      glb.clear();
    }
    if (glb.empty()) continue;
    ed::Imported im = ed::importModel(std::string(bm.gameId) + ".glb", std::move(glb), false);
    if (!im.ok() || im.bytes.empty()) continue;
    im.meta.name = bm.displayName;
    im.meta.from = std::string("game_assets:") + bm.gameId;
    im.meta.licence.spdx = "CC0-1.0";
    im.meta.licence.author = bm.authors;
    im.meta.licence.source = std::string("game_assets:") + bm.gameId;
    if (patch::Assets::get().keep(im.meta, std::move(im.bytes), false)) {
      outModelsLoaded++;
    }
  }
}

template <typename ModelT>
gltf::MaterialMaker makeSkinMatFactory(const std::shared_ptr<const ModelT>& kept) {
  const auto maps = std::make_shared<std::vector<TexturePtr>>(kept->images.size());
  return [maps, kept](const MaterialParams& plain, const gltf::Material& of) -> MaterialPtr {
    if (of.alphaMode == "BLEND") return nullptr;
    const int normal = of.normalTex, rough = of.roughTex;
    const bool occlusion = of.occlusionTex >= 0 && of.occlusionTex == of.roughTex;
    const double roughness = std::clamp(of.roughness, 0.05, 0.99);
    const double metallic = std::clamp(of.metallic, 0.0, 1.0);
    return skinmat::make(plain, [maps, kept, normal, rough, occlusion, roughness, metallic] {
      const auto texture = [&](int i) -> TexturePtr {
        if (i < 0 || static_cast<size_t>(i) >= kept->images.size()) return nullptr;
        if (!(*maps)[static_cast<size_t>(i)]) (*maps)[static_cast<size_t>(i)] = gltf::mapTexture(kept->images[static_cast<size_t>(i)]);
        return (*maps)[static_cast<size_t>(i)];
      };
      skinmat::Maps out;
      out.normal = texture(normal);
      out.arm = texture(rough);
      out.occlusion = occlusion;
      out.gltf = true;
      out.roughness = roughness;
      out.metallic = metallic;
      out.allowNoMap = true;
      return out;
    });
  };
}

struct LiveBoat {
  BoatTrack spec;
  std::shared_ptr<Group> holder;
  gltf::BuiltHierarchy built;
  std::unordered_map<std::string, Vector3> restRot;
  int allocWakeSlots = 0;

  std::shared_ptr<Group> findNode(const char* name) const {
    auto it = built.nodes.find(name);
    return it != built.nodes.end() ? it->second : nullptr;
  }

  void setRelRot(const char* name, double rx, double ry, double rz, Euler::Order order = Euler::Order::YXZ) const {
    auto node = findNode(name);
    if (!node) return;
    Vector3 base(0.0, 0.0, 0.0);
    auto it = restRot.find(name);
    if (it != restRot.end()) base = it->second;
    node->rotation.set(base.x + rx, base.y + ry, base.z + rz, order);
  }
};

std::string findWebDir(const char* argv0, const std::string& explicitDir) {
  if (!explicitDir.empty() && std::filesystem::exists(explicitDir + "/game_assets")) return explicitDir;
  std::vector<std::filesystem::path> candidates;
  if (argv0 && *argv0) {
    std::error_code ec;
    const std::filesystem::path exe = std::filesystem::weakly_canonical(argv0, ec);
    if (!ec && exe.has_parent_path()) {
      candidates.push_back(exe.parent_path().parent_path() / "web");
      candidates.push_back(exe.parent_path() / "web");
    }
  }
  candidates.push_back("/home/user/Projects/drivesim/driving-simulator.cpp/web");
  candidates.push_back("web");
  for (const auto& c : candidates) {
    if (std::filesystem::exists(c / "game_assets" / "ph_tree_broadleaf_lod0.glb")) {
      return c.string();
    }
  }
  return "";
}

std::string filterManifestJson(const std::string& rawText, const std::unordered_set<std::string>& excludeIds) {
  if (excludeIds.empty()) return rawText;
  Json root;
  if (!Json::parse(rawText, root) || !root.isObject()) return rawText;
  auto filterArr = [&](const char* key) {
    if (!root.has(key) || !root.at(key).isArray()) return;
    Json kept = Json::makeArray();
    for (const Json& item : root.at(key).array) {
      if (item.isObject() && item.has("id") && item.at("id").isString() && excludeIds.count(item.at("id").str)) {
        std::fprintf(stderr, "[bugasee_8k_movie] excluded landmark from manifest (%s): %s\n", key, item.at("id").str.c_str());
        continue;
      }
      kept.push(item);
    }
    root.set(key, std::move(kept));
  };
  filterArr("buildings");
  filterArr("landmarks");
  return root.stringify();
}

void rgbaBottomUpToRgbTopDown(int W, int H, const std::vector<uint8_t>& rgba, std::vector<uint8_t>& rgb) {
  rgb.resize(static_cast<size_t>(W) * static_cast<size_t>(H) * 3u);
  for (int y = 0; y < H; y++) {
    const uint8_t* src = rgba.data() + static_cast<size_t>(H - 1 - y) * static_cast<size_t>(W) * 4u;
    uint8_t* dst = rgb.data() + static_cast<size_t>(y) * static_cast<size_t>(W) * 3u;
    for (int x = 0; x < W; x++) {
      dst[x * 3 + 0] = src[x * 4 + 0];
      dst[x * 3 + 1] = src[x * 4 + 1];
      dst[x * 3 + 2] = src[x * 4 + 2];
    }
  }
}

bool saveRgbImage(const std::string& path, int W, int H, const std::vector<uint8_t>& rgb) {
  const std::filesystem::path p(path);
  if (p.has_parent_path()) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
  }
  const std::string ext = lowerExt(p);
  if (ext == ".png") {
    return stbi_write_png(path.c_str(), W, H, 3, rgb.data(), W * 3) != 0;
  }
  return stbi_write_jpg(path.c_str(), W, H, 3, rgb.data(), 95) != 0;
}

void parseIntCsv(const std::string& s, std::vector<int>& out) {
  std::stringstream ss(s);
  std::string tok;
  while (std::getline(ss, tok, ',')) {
    if (!tok.empty()) out.push_back(std::atoi(tok.c_str()));
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::string choreoPath;
  std::string mapDir = "/home/user/.cache/drivesim-map";
  std::string assetsDir = "/home/user/Projects/drivesim/driving-simulator.blend/docs/game_assets";
  std::string webDir;
  std::string phCacheDir = "/dev/shm/antigravity-ramdisk-1000/cache/drivesim_ph_world_2k";
  std::string phFallbackDir = "/dev/shm/antigravity-ramdisk-1000/cache/drivesim_ph_world";
  std::string quality = "nomercy";
  std::string outPath;
  std::string outDir;
  std::vector<std::string> cliExtraGlbs;
  std::vector<std::string> cliExcludeLandmarks;
  std::vector<int> keyframeList;
  int startFrame = 0;
  int endFrame = -1;
  bool hasSingleKeyframe = false;
  int singleKeyframe = 0;
  bool rawRgbStdout = false;
  int width = 7680;
  int height = 4320;
  double fpsOverride = 0.0;
  double viewRadius = 1800.0;
  double phRadius = 250.0;
  int reflW = 2048;
  int reflH = 1152;
  int shadowSize = 4096;
  double shadowReach = 220.0;

  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--choreography") choreoPath = next();
    else if (a == "--start-frame") startFrame = std::atoi(next().c_str());
    else if (a == "--end-frame") endFrame = std::atoi(next().c_str());
    else if (a == "--keyframe") {
      hasSingleKeyframe = true;
      singleKeyframe = std::atoi(next().c_str());
    } else if (a == "--keyframes") parseIntCsv(next(), keyframeList);
    else if (a == "--out") outPath = next();
    else if (a == "--out-dir") outDir = next();
    else if (a == "--raw-rgb-stdout") rawRgbStdout = true;
    else if (a == "--width") width = std::atoi(next().c_str());
    else if (a == "--height") height = std::atoi(next().c_str());
    else if (a == "--fps") fpsOverride = std::atof(next().c_str());
    else if (a == "--quality") quality = next();
    else if (a == "--view-radius") viewRadius = std::atof(next().c_str());
    else if (a == "--ph-radius") phRadius = std::atof(next().c_str());
    else if (a == "--refl-width") reflW = std::atoi(next().c_str());
    else if (a == "--refl-height") reflH = std::atoi(next().c_str());
    else if (a == "--shadow-size") shadowSize = std::atoi(next().c_str());
    else if (a == "--shadow-reach") shadowReach = std::atof(next().c_str());
    else if (a == "--map-dir") mapDir = next();
    else if (a == "--assets-dir") assetsDir = next();
    else if (a == "--web-dir") webDir = next();
    else if (a == "--ph-cache-dir") phCacheDir = next();
    else if (a == "--extra-glb") cliExtraGlbs.push_back(next());
    else if (a == "--exclude-landmark") cliExcludeLandmarks.push_back(next());
    else if (a == "--help" || a == "-h") {
      std::fprintf(stderr,
                   "usage: bugasee_8k_movie --choreography <file.json> [--start-frame N --end-frame M --raw-rgb-stdout]\n"
                   "                        [--keyframe F --out file.jpg] [--keyframes F1,F2 --out-dir DIR]\n"
                   "                        [--width 7680 --height 4320 --fps 60 --quality nomercy]\n"
                   "                        [--view-radius 1800 --ph-radius 250 --refl-width 2048 --refl-height 1152]\n"
                   "                        [--shadow-size 4096 --shadow-reach 220 --extra-glb PATH --exclude-landmark ID]\n");
      return 0;
    } else {
      std::fprintf(stderr, "[bugasee_8k_movie] unknown argument: %s\n", a.c_str());
      return 2;
    }
  }

  if (choreoPath.empty()) {
    std::fprintf(stderr, "[bugasee_8k_movie] --choreography is required\n");
    return 2;
  }
  if (!mapDir.empty() && mapDir.back() != '/') mapDir += '/';
  if (!assetsDir.empty() && assetsDir.back() != '/') assetsDir += '/';
  width = std::clamp(width, 160, 16384);
  height = std::clamp(height, 90, 8640);
  viewRadius = std::clamp(viewRadius, 400.0, 2400.0);
  phRadius = std::clamp(phRadius, 60.0, 600.0);

  Choreography choreo;
  std::string parseErr;
  if (!parseChoreography(choreoPath, choreo, parseErr)) {
    std::fprintf(stderr, "[bugasee_8k_movie] %s\n", parseErr.c_str());
    return 1;
  }
  const double fps = fpsOverride > 0.0 ? fpsOverride : choreo.fps;
  if (endFrame < 0) endFrame = std::max(0, choreo.totalFrames - 1);

  std::vector<int> framesToRender;
  if (hasSingleKeyframe) {
    framesToRender.push_back(singleKeyframe);
  } else if (!keyframeList.empty()) {
    framesToRender = keyframeList;
  } else {
    for (int f = startFrame; f <= endFrame; f++) framesToRender.push_back(f);
  }
  if (framesToRender.empty()) {
    std::fprintf(stderr, "[bugasee_8k_movie] empty frame range\n");
    return 1;
  }

  webDir = findWebDir(argc > 0 ? argv[0] : nullptr, webDir);
  if (!webDir.empty()) {
    while (webDir.size() > 1 && webDir.back() == '/') webDir.pop_back();
    setenv("FS_EXPERIMENTAL_ASSETS", (webDir + "/game_assets").c_str(), 1);
  }

  std::string regionMapDir = mapDir;
  if (std::filesystem::exists(mapDir + "regions/he/map.json")) {
    regionMapDir = mapDir + "regions/he/";
  } else if (!std::filesystem::exists(mapDir + "map.json")) {
    std::fprintf(stderr, "[bugasee_8k_movie] no map.json found under %s\n", mapDir.c_str());
    return 1;
  }
  if (regionMapDir.back() != '/') regionMapDir += '/';

  plat::native::useNetwork(false);
  plat::native::mount(plat::locationBase() + "map/", regionMapDir);
  plat::native::mount(plat::locationBase() + "map/tiles/", mapDir + "tiles/");
  plat::native::mount(plat::locationBase() + "game_assets/", assetsDir);
  if (!webDir.empty()) {
    if (std::filesystem::exists(webDir + "/assets/")) plat::native::mount(plat::locationBase() + "assets/", webDir + "/assets/");
    if (std::filesystem::exists(webDir + "/data/")) plat::native::mount(plat::locationBase() + "data/", webDir + "/data/");
  }
  if (std::filesystem::exists(assetsDir + "signs/")) plat::native::mount(plat::locationBase() + "signs/", assetsDir + "signs/");
  VehicleStream::get().setLocalDir(assetsDir);

  // Boot and settle invisible warmup frames at tiny 320x180 viewport (100x faster startup, zero visual loss!),
  // then switch EGL FBO & renderer to exact native W x H (e.g. 7680x4320) right before rendering frame 0!
  constexpr int kBootW = 320;
  constexpr int kBootH = 180;
  plat::native::setViewport(kBootW, kBootH, 1);
  plat::native::setLanguages({"de"});
  if (!plat::gl::createContext("bugasee_8k_movie", kBootW, kBootH)) {
    std::fprintf(stderr, "[bugasee_8k_movie] failed to create headless EGL context (%dx%d)\n", kBootW, kBootH);
    return 1;
  }
  const std::string driver = plat::gl::rendererName();
  std::fprintf(stderr, "[bugasee_8k_movie] driver=%s res=%dx%d refl=%dx%d shadow=%d quality=%s frames=%zu\n",
               driver.c_str(), width, height, reflW, reflH, shadowSize, quality.c_str(), framesToRender.size());

  const EvalCam initCam = evaluateCamera(choreo.camera, framesToRender.front() / fps);
  plat::native::manualClock(true, kFilmDayMs + initCam.hour * 3600000.0);

  Game game(dom::el("canvas"), dom::el("div"));
  char query[256];
  // Boot right at the heart of Bugasee so terrain & tiles start centered on the lake.
  std::snprintf(query, sizeof query, "?start=free&vehicle=car&quality=low&traffic=0&region=local&at=%.3f,%.3f,0",
                initCam.pos.x, initCam.pos.z);
  const double tBoot0 = nowMs();
  plat::native::wait(game.boot(URLSearchParams(query)));
  game.looping = false;
  double now = plat::nowMs();

  const auto step = [&](double dtMs) {
    plat::native::pump();
    plat::native::advance(dtMs);
    now += dtMs;
    game.frame(now);
  };

  for (int i = 0; i < 20000 && game.state != "drive"; i++) step(1000.0 / 30.0);
  if (game.state != "drive") {
    std::fprintf(stderr, "[bugasee_8k_movie] failed to reach drive state (state=%s)\n", game.state.c_str());
    return 1;
  }
  std::fprintf(stderr, "[bugasee_8k_movie] boot -> drive in %.0f ms\n", nowMs() - tBoot0);

  // Max game graphics, zero graphics-loss optimizations!
  game.settings.quality = quality;
  if (const Graphics* gx = GRAPHICS_PRESETS.find(quality)) {
    game.settings.graphics = *gx;
  } else {
    game.settings.graphics = GRAPHICS_PRESETS.nomercy;
    game.settings.quality = "nomercy";
  }
  game.settings.graphics.viewDistance = viewRadius;
  game.settings.graphics.water = true;
  game.settings.graphics.shadows = true;
  game.settings.graphics.vehicleDetail = true;
  game.settings.experimentalModels = true;
  game.settings.experimentalModelsSet = true;
  game.settings.polyhavenWorld = true;
  game.settings.polyhavenWorldSet = true;
  game.settings.polyhavenRadius = phRadius;
  game.settings.drivetrainView = "never";
  game.settings.weather = "off";
  game.settings.season = "summer";
  game.settings.daylight = "clock";
  game.settings.mirrors = "off";
  game.settings.traffic = 0.0;
  game.settings.pixelCap = 1.0;
  game.settings.render3d = 1.0;
  skinmat::setPhone(false);
  skinmat::setDetailed(true);
  game.applySettings();
  game.app.tiles->maxConcurrent = 16;

  // Upgrade shadow map to 4096x4096 after applySettings!
  game.setCinemaShadowMapSize(shadowSize, shadowReach);

  // Keep viewport tiny (320x180) during tile/landmark/texture settling; resize to exact W x H right before frame 0.
  plat::native::setViewport(kBootW, kBootH, 1);
  game.app.resize();

  // Synchronously preload 2K Poly Haven World PBR textures + OpenGL normal maps + bundled LOD0 trees.
  {
    const double tPh0 = nowMs();
    ed::setLookOn(true);
    size_t texLoaded = 0, tex2k = 0, modelsLoaded = 0;
    preloadLocalPolyHavenWorld(phCacheDir, phFallbackDir, webDir, assetsDir, texLoaded, tex2k, modelsLoaded);
    for (int i = 0; i < 3; i++) step(1000.0 / 30.0);
    std::fprintf(stderr, "[bugasee_8k_movie] phworld: tex=%zu (2K=%zu) models=%zu in %.0f ms\n",
                 texLoaded, tex2k, modelsLoaded, nowMs() - tPh0);
  }

  // Load landmarks.json (with optional non-destructive exclusion of any broken neighbor water sheet).
  std::unordered_set<std::string> excludeSet(choreo.excludeLandmarks.begin(), choreo.excludeLandmarks.end());
  for (const std::string& id : cliExcludeLandmarks) excludeSet.insert(id);
  if (std::filesystem::exists(assetsDir + "landmarks.json") && game.landmarks) {
    std::string manifestText;
    if (readWholeFile(assetsDir + "landmarks.json", manifestText)) {
      manifestText = filterManifestJson(manifestText, excludeSet);
      game.landmarks->setManifestJson(manifestText, plat::locationBase() + "game_assets/");
      game.landmarks->setMaxActive(320);
      game.landmarks->setMaxMemoryBytes(1536ull * 1024ull * 1024ull);
      game.landmarks->setLayerVisible(true);
    }
  }

  // Load additive cinema environment GLBs (e.g., Bugasee Sandstrand beach, reeds, boulders, lakeside props).
  auto extraGroup = make<Group>();
  extraGroup->name = "bugasee_cinema_env";
  game.app.scene->add(extraGroup);
  std::vector<std::string> allExtraGlbs = choreo.extraGlbs;
  for (const std::string& p : cliExtraGlbs) allExtraGlbs.push_back(p);
  for (const std::string& glbPath : allExtraGlbs) {
    if (glbPath.empty() || !std::filesystem::exists(glbPath)) {
      std::fprintf(stderr, "[bugasee_8k_movie] warning: extra GLB missing: %s\n", glbPath.c_str());
      continue;
    }
    Bytes bytes;
    if (!readFileBytes(glbPath, bytes) || !gltf::isGlb(bytes)) continue;
    auto model = std::make_shared<gltf::Model>();
    std::string why;
    if (!gltf::parseGlb(bytes, *model, &why)) {
      std::fprintf(stderr, "[bugasee_8k_movie] failed to parse extra GLB %s: %s\n", glbPath.c_str(), why.c_str());
      continue;
    }
    ObjectPtr obj = gltf::buildObject(*model, makeSkinMatFactory<gltf::Model>(model));
    if (obj) {
      obj->name = "extra_env:" + std::filesystem::path(glbPath).filename().string();
      extraGroup->add(obj);
      std::fprintf(stderr, "[bugasee_8k_movie] loaded extra GLB: %s (tris=%zu images=%zu)\n",
                   glbPath.c_str(), model->triangles, model->images.size());
    }
  }

  // Load all articulated hero & background boats via gltf::parseGlbHierarchy + buildHierarchy.
  auto boatRoot = make<Group>();
  boatRoot->name = "bugasee_cinema_boats";
  game.app.scene->add(boatRoot);
  std::unordered_map<std::string, std::shared_ptr<gltf::HierarchyModel>> hierCache;
  std::vector<LiveBoat> liveBoats;
  for (const BoatTrack& bt : choreo.boats) {
    auto it = hierCache.find(bt.glb);
    if (it == hierCache.end()) {
      Bytes bytes;
      auto hm = std::make_shared<gltf::HierarchyModel>();
      std::string why;
      if (!readFileBytes(bt.glb, bytes) || !gltf::isGlb(bytes) || !gltf::parseGlbHierarchy(bytes, *hm, &why)) {
        std::fprintf(stderr, "[bugasee_8k_movie] failed to load boat GLB %s: %s\n", bt.glb.c_str(), why.c_str());
        continue;
      }
      std::fprintf(stderr, "[bugasee_8k_movie] parsed boat GLB: %s (tris=%zu nodes=%zu images=%zu)\n",
                   bt.glb.c_str(), hm->triangles, hm->nodes.size(), hm->images.size());
      it = hierCache.emplace(bt.glb, std::move(hm)).first;
    }
    LiveBoat lb;
    lb.spec = bt;
    lb.built = gltf::buildHierarchy(*it->second, makeSkinMatFactory<gltf::HierarchyModel>(it->second));
    if (!lb.built.root) continue;
    for (const auto& [name, grp] : lb.built.nodes) {
      if (grp) lb.restRot[name] = Vector3(static_cast<double>(grp->rotation.x), static_cast<double>(grp->rotation.y), static_cast<double>(grp->rotation.z));
    }
    lb.holder = make<Group>();
    lb.holder->name = "boat:" + bt.id;
    lb.holder->add(lb.built.root);
    boatRoot->add(lb.holder);
    liveBoats.push_back(std::move(lb));
  }

  // Allocate the 24 curved Huygens wake slots across active wake-emitting craft.
  {
    int remaining = 24;
    int autoCount = 0;
    for (LiveBoat& lb : liveBoats) {
      if (!lb.spec.wake) continue;
      if (lb.spec.wakeSlots > 0) {
        lb.allocWakeSlots = std::min(remaining, lb.spec.wakeSlots);
        remaining -= lb.allocWakeSlots;
      } else {
        autoCount++;
      }
    }
    for (LiveBoat& lb : liveBoats) {
      if (!lb.spec.wake || lb.allocWakeSlots > 0) continue;
      if (lb.spec.anim == "launch") {
        lb.allocWakeSlots = std::min(remaining, autoCount > 1 ? 15 : 22);
      } else if (lb.spec.anim == "kayak") {
        lb.allocWakeSlots = std::min(remaining, 7);
      } else {
        lb.allocWakeSlots = std::min(remaining, std::max(2, remaining / std::max(1, autoCount)));
      }
      remaining -= lb.allocWakeSlots;
      autoCount = std::max(0, autoCount - 1);
    }
  }

  auto boatSpray = std::make_unique<WaterSpray>(512);
  game.app.scene->add(boatSpray->points);

  // Settle all terrain tiles, landmarks, Poly Haven LOD0 trees, and async boat textures around Bugasee ONCE!
  {
    const double tSettle0 = nowMs();
    // Visit center of Bugasee + start + mid + end camera positions so every surrounding tile & landmark loads.
    std::vector<Vector3> probes = {
        Vector3(7020.0, 145.0, -4580.0),
        initCam.pos,
        evaluateCamera(choreo.camera, choreo.durationSec * 0.35).pos,
        evaluateCamera(choreo.camera, choreo.durationSec * 0.70).pos,
        evaluateCamera(choreo.camera, choreo.durationSec * 0.98).pos,
    };
    for (const Vector3& p : probes) {
      game.devView(p.x, p.y, p.z, 0.0, -5.0, 50.0, true);
      int settled = 0;
      for (int i = 0; i < 600; i++) {
        step(1000.0 / 30.0);
        if (std::isfinite(game.app.tiles->heightAt(p.x, p.z)) && game.app.tiles->settled()) {
          if (++settled >= 4) break;
        } else {
          settled = 0;
        }
      }
    }
    // Wait for all landmarks + async GLB textures to finish decoding completely.
    int prevLm = -1;
    for (int i = 0; i < 120; i++) {
      step(1000.0 / 30.0);
      const auto st = game.landmarks ? game.landmarks->stats() : LandmarkRenderer::Stats{};
      if (i >= 18 && st.inflightFetches == 0 && static_cast<int>(st.loadedBuildings) == prevLm) break;
      prevLm = static_cast<int>(st.loadedBuildings);
    }
    const auto lst = game.landmarks ? game.landmarks->stats() : LandmarkRenderer::Stats{};
    const size_t phTrees = game.props ? game.props->treeModels.stats().trees : 0;
    std::fprintf(stderr, "[bugasee_8k_movie] settled in %.0f ms (tiles=%zu lm=%zu/%zu phTrees=%zu boats=%zu)\n",
                 nowMs() - tSettle0, game.app.tiles->tiles.size(), lst.visibleBuildings, lst.loadedBuildings, phTrees, liveBoats.size());
  }

  // Lock exact Bugasee water plane elevation for zero-drift planar reflections at ALL altitudes!
  double lakeWaterY = choreo.waterY;
  if (!choreo.hasWaterY) {
    double sampled = 0.0;
    if (game.app.tiles->waterSurfaceNear(7020.0, -4580.0, 200.0, sampled) && std::isfinite(sampled)) {
      lakeWaterY = sampled;
    } else {
      const double gy = game.app.tiles->heightAt(7020.0, -4580.0);
      if (std::isfinite(gy)) lakeWaterY = gy - WATER_DROP;
    }
  }
  game.setWaterReflectionOverride(reflW, reflH, true, lakeWaterY);
  std::fprintf(stderr, "[bugasee_8k_movie] locked lakeWaterY=%.3f refl=%dx%d shadow=%d\n", lakeWaterY, reflW, reflH, shadowSize);

  // Hide player's car completely.
  for (const ObjectPtr& c : game.model().root->children) c->visible = false;

  // NOW switch the EGL framebuffer & DriveSim renderer to true native W x H (e.g. 7680x4320)!
  plat::native::setViewport(width, height, 1);
  if (!plat::gl::createContext("bugasee_8k_movie", width, height)) {
    std::fprintf(stderr, "[bugasee_8k_movie] failed to resize EGL framebuffer to %dx%d\n", width, height);
    return 1;
  }
  game.app.resize();
  if (game.app.renderer.bufferWidth() != width || game.app.renderer.bufferHeight() != height) {
    game.app.renderer.setPixelRatio(1.0);
    game.app.renderer.setSize(width, height);
  }
  game.app.camera->aspect = static_cast<double>(width) / static_cast<double>(height);
  game.app.camera->updateProjectionMatrix();

  const int trueW = game.app.renderer.bufferWidth();
  const int trueH = game.app.renderer.bufferHeight();
  if (trueW != width || trueH != height) {
    std::fprintf(stderr, "[bugasee_8k_movie] WARNING: framebuffer %dx%d != requested %dx%d\n", trueW, trueH, width, height);
  }
  std::vector<uint8_t> rgba(static_cast<size_t>(trueW) * static_cast<size_t>(trueH) * 4u);
  std::vector<uint8_t> rgb(static_cast<size_t>(trueW) * static_cast<size_t>(trueH) * 3u);

  const OutdoorsSettings odSettings{.weather = "off", .season = "summer", .weatherFx = true};
  const OutdoorsClock odClock = outdoorsClock();

  const double tRenderAll0 = nowMs();
  size_t doneCount = 0;

  for (int frameIdx : framesToRender) {
    const double tFrame0 = nowMs();
    const double t = static_cast<double>(frameIdx) / fps;
    const EvalCam camState = evaluateCamera(choreo.camera, t);

    // 1. Exact deterministic solar time, sky dome, clouds & fog for this frame.
    gameClock.set(kFilmDayMs + camState.hour * 3600000.0);
    game.clockJumped();
    if (camState.hasSunOverride) {
      game.app.sky.setSun(camState.sunElevDeg, camState.sunAzimDeg);
    } else {
      game.updateSun();
    }

    // 2. Exact SOTA camera pose (pos, lookAt, vfov, roll) with Euler::YXZ banking.
    const double dx = camState.lookAt.x - camState.pos.x;
    const double dy = camState.lookAt.y - camState.pos.y;
    const double dz = camState.lookAt.z - camState.pos.z;
    const double horiz = std::max(1e-5, std::hypot(dx, dz));
    const double yawRad = std::atan2(-dx, -dz);
    const double pitchRad = std::atan2(dy, horiz);
    const double rollRad = camState.rollDeg * kDeg;

    Camera& cam = *game.app.camera;
    cam.near = 0.25;
    cam.far = 4500.0;
    cam.fov = camState.vfovDeg;
    cam.aspect = static_cast<double>(trueW) / static_cast<double>(trueH);
    cam.position.copy(camState.pos);
    cam.rotation.set(pitchRad, yawRad, rollRad, Euler::Order::YXZ);
    cam.updateProjectionMatrix();
    cam.updateMatrixWorld(true);
    game.free.pos.copy(cam.position);
    game.free.yaw = yawRad;
    game.free.pitch = pitchRad;
    game.devFov = camState.vfovDeg;
    game.time = t;

    // Keep tiles/landmarks/props centered around moving camera (near-zero cost once settled).
    game.app.tiles->update(cam.position.x, cam.position.z);
    if (game.landmarks) game.landmarks->update(cam.position.x, cam.position.z, *game.app.tiles, true, 1.0);
    if (game.props) {
      const double fx = dx / horiz;
      const double fz = dz / horiz;
      game.props->update(cam.position.x, cam.position.z, fx, fz);
    }
    if (game.grass) {
      const double hemiScale = std::clamp(game.app.sky.hemi->intensity / 1.1, 0.12, 1.4);
      game.grass->setLight(std::get<Vector3>(game.app.sky.uSunDir->value), game.app.sky.sun->color,
                           game.app.sky.sun->intensity / 3.0,
                           game.app.sky.hemi->color.clone().multiplyScalar(hemiScale),
                           game.app.sky.hemi->groundColor.clone().multiplyScalar(hemiScale));
      game.grass->update(cam.position.x, cam.position.z, 1.0 / fps);
    }
    if (game.outdoors) {
      game.outdoors->update(0.0, cam.position, cam.position, odSettings, nullptr, &odClock);
      // Lock exact deterministic water wave time & environment after outdoors->update!
      game.outdoors->water.uniforms.uFsWtrTime->value = std::fmod(t + 12.0, 3600.0);
      game.outdoors->water.setEnvironment(camState.windForce, camState.clarity, camState.windDirX, camState.windDirZ);
      game.outdoors->water.clearWakes();
    }

    // 3. Evaluate all boats, hydrodynamic swell buoyancy, articulated joints, 24-slot curved wakes & spray!
    boatSpray->clear();
    for (LiveBoat& lb : liveBoats) {
      const EvalBoat eb = evaluateBoat(lb.spec, t);
      const double fwdX = std::sin(eb.headingRad);
      const double fwdZ = -std::cos(eb.headingRad);
      const double rightX = std::cos(eb.headingRad);
      const double rightZ = std::sin(eb.headingRad);

      // Exact Sierra Water CPU surface wave elevation & slope right under the hull!
      const double waveTime = std::fmod(t + 12.0, 3600.0);
      const fs::sierra::WaveProbeResult wp =
          fs::sierra::surfaceHeightAndSlope(eb.x, eb.z, waveTime, camState.windForce, lb.spec.depth, 1.0);
      const double slopeFwd = wp.dx * fwdX + wp.dz * fwdZ;
      const double slopeRight = wp.dx * rightX + wp.dz * rightZ;

      double pitchDeg = eb.hasPitch ? eb.pitchDeg : (std::atan(slopeFwd) / kDeg * 0.65);
      double rollDeg = eb.hasRoll ? eb.rollDeg : (std::atan(slopeRight) / kDeg * 0.65);
      double heaveM = wp.height * 0.68;

      if (lb.spec.anim == "launch") {
        // Planing bow rise + hydrodynamic inward turn banking.
        pitchDeg += std::clamp(eb.speed * 0.36, 0.0, 3.6);
        rollDeg += std::clamp(eb.omegaRadS * eb.speed * 1.9, -11.5, 11.5);
        // Articulated launch joints: spinning brass propeller, rudder, helm wheel, leaning skipper, fluttering flag!
        lb.setRelRot("propeller", 0.0, 0.0, t * (4.0 + eb.speed * 13.5), Euler::Order::XYZ);
        const double steerRad = std::clamp(-eb.omegaRadS * 1.25, -0.55, 0.55);
        lb.setRelRot("rudder", 0.0, steerRad, 0.0);
        lb.setRelRot("steering_wheel", 0.0, 0.0, steerRad * 2.4, Euler::Order::XYZ);
        lb.setRelRot("skipper_torso", 0.04, steerRad * 0.35, -steerRad * 0.28);
        lb.setRelRot("skipper_head", -0.02, steerRad * 0.55, 0.0);
        lb.setRelRot("flag_mast", 0.0, std::sin(t * 7.5 + eb.x * 0.1) * 0.18, 0.0);
        lb.setRelRot("pennant", 0.0, std::sin(t * 9.5) * 0.25, 0.0);
      } else if (lb.spec.anim == "kayak") {
        // Double-bladed kayak stroke cycle synchronized with subtle hull roll & surge!
        const double strokeFreq = 1.65 + 0.35 * std::clamp(eb.speed, 0.0, 3.0);
        const double ph = t * strokeFreq * 2.0 * kPi;
        const double s1 = std::sin(ph);
        const double c1 = std::cos(ph);
        rollDeg += s1 * 4.2 + std::clamp(eb.omegaRadS * 3.5, -6.0, 6.0);
        pitchDeg += std::abs(c1) * 0.9;
        lb.setRelRot("paddler_torso", 0.08 + 0.05 * std::abs(s1), s1 * 0.36, -s1 * 0.10);
        lb.setRelRot("paddler_head", -0.05, -s1 * 0.18, 0.0);
        lb.setRelRot("paddle_assembly", c1 * 0.34, s1 * 0.42, s1 * 0.58);
        lb.setRelRot("paddler_arm_l", -0.22 + c1 * 0.28, s1 * 0.20, 0.12 * s1);
        lb.setRelRot("paddler_arm_r", -0.22 - c1 * 0.28, s1 * 0.20, 0.12 * s1);
      } else if (lb.spec.anim == "sailboat") {
        // Steady windward heel + gentle sail trim.
        rollDeg += 6.5 * std::clamp(camState.windForce, 0.3, 1.4) + std::sin(t * 1.1 + eb.x * 0.05) * 1.4;
        lb.setRelRot("boom", 0.0, 0.24 + 0.05 * std::sin(t * 0.8 + eb.z * 0.05), 0.0);
        lb.setRelRot("mainsail", 0.0, 0.24 + 0.05 * std::sin(t * 0.8 + eb.z * 0.05), 0.0);
        lb.setRelRot("jib", 0.0, 0.18 + 0.04 * std::sin(t * 0.9), 0.0);
        lb.setRelRot("rudder", 0.0, std::clamp(-eb.omegaRadS * 0.9, -0.4, 0.4), 0.0);
      } else {
        // Gentle anchored bobbing.
        heaveM *= 0.85;
        rollDeg += std::sin(t * 1.35 + eb.x * 0.23) * 1.2;
        pitchDeg += std::cos(t * 1.05 + eb.z * 0.19) * 0.8;
      }

      const double modelYawOffset = (lb.spec.forwardAxis == "-Z") ? 0.0 : kPi;
      lb.holder->position.set(eb.x, lakeWaterY + lb.spec.yOffset + heaveM, eb.z);
      lb.holder->rotation.set(-pitchDeg * kDeg, modelYawOffset - eb.headingRad, rollDeg * kDeg, Euler::Order::YXZ);
      lb.holder->scale.set(lb.spec.scale, lb.spec.scale, lb.spec.scale);

      // Push curved Huygens spline wake packets along the boat's true historical spline!
      if (lb.spec.wake && lb.allocWakeSlots > 0 && eb.speed > 0.2 && game.outdoors) {
        const int nSlots = lb.allocWakeSlots;
        const double maxAge = (lb.spec.anim == "launch") ? 4.8 : 3.2;
        for (int k = 0; k < nSlots; k++) {
          const double frac = static_cast<double>(k) / static_cast<double>(std::max(1, nSlots - 1));
          // Slightly denser sampling right behind the hull, gently widening astern for long curved S-wakes.
          const double ageSec = 0.04 + (maxAge - 0.04) * std::pow(frac, 1.18);
          const EvalBoat past = evaluateBoat(lb.spec, t - ageSec);
          if (past.speed < 0.15) continue;
          const double pFwdX = std::sin(past.headingRad);
          const double pFwdZ = -std::cos(past.headingRad);
          game.outdoors->water.pushTrailWake(past.x, past.z, pFwdX, pFwdZ, past.speed, lb.spec.depth, ageSec,
                                             lb.spec.beamM, lb.spec.wakeStrength);
        }
      }

      // Deterministic animated bow-cheek spray mist (fine crisp droplets at native 8K 1:1 zoom!).
      if (lb.spec.spray && eb.speed > 1.2 && boatSpray) {
        const int nDrops = (lb.spec.anim == "launch") ? 96 : 24;
        const double cycleDur = (lb.spec.anim == "launch") ? 0.44 : 0.34;
        for (int k = 0; k < nDrops; k++) {
          const uint32_t seed = static_cast<uint32_t>(k * 2654435761u + 17u);
          const double phase0 = hash01(seed);
          const double age = std::fmod(t + phase0 * cycleDur, cycleDur);
          const double u = age / cycleDur;
          const double side = (k & 1) ? 1.0 : -1.0;
          const double rnd1 = hash01(seed ^ 0x51a7u);
          const double rnd2 = hash01(seed ^ 0x9e37u);
          const double rnd3 = hash01(seed ^ 0x1337u);
          const double bowPos = (lb.spec.anim == "launch") ? (2.15 - 2.65 * rnd1) : (0.42 - 0.85 * rnd1);
          const double halfBeam = lb.spec.beamM * (0.36 + 0.12 * (1.0 - rnd1));
          const double vOut = (lb.spec.anim == "launch" ? 1.45 : 0.65) + 0.95 * rnd2;
          const double vUp = (lb.spec.anim == "launch" ? 1.15 : 0.65) + 0.72 * rnd3;
          const double yDrop = lakeWaterY + 0.03 + vUp * age - 4.905 * age * age;
          if (yDrop < lakeWaterY - 0.01) continue;

          SprayParticle p;
          p.x = eb.x + fwdX * (bowPos - eb.speed * 0.28 * age) + rightX * (side * (halfBeam + vOut * age));
          p.y = yDrop;
          p.z = eb.z + fwdZ * (bowPos - eb.speed * 0.28 * age) + rightZ * (side * (halfBeam + vOut * age));
          p.vx = 0.0;
          p.vy = 0.0;
          p.vz = 0.0;
          p.size0 = (lb.spec.anim == "launch" ? 0.042 : 0.028) * (0.65 + 0.75 * rnd2);
          p.size1 = p.size0 * 1.55;
          p.floor = lakeWaterY;
          p.age = u * 0.55;
          p.life = 0.55;
          p.foam = (k % 2 == 0);
          boatSpray->emit(p);
        }
      }
    }

    if (boatSpray) {
      const Vector3 sunDir = std::get<Vector3>(game.app.sky.uSunDir->value);
      boatSpray->light = std::clamp(0.42 + 0.65 * std::max(0.0, sunDir.y), 0.35, 1.0);
      boatSpray->update(0.001);
    }

    // 4. Zero-lag planar reflection pass at exact current frame pose, followed by native 8K main render!
    game.refreshWaterReflectionNow(camState.lookAt);
    game.app.render(camState.lookAt);

    // 5. Readback native framebuffer and stream/write!
    game.app.renderer.readPixels(0, 0, trueW, trueH, rgba.data());
    rgbaBottomUpToRgbTopDown(trueW, trueH, rgba, rgb);

    if (rawRgbStdout) {
      const size_t nBytes = rgb.size();
      const size_t written = std::fwrite(rgb.data(), 1, nBytes, stdout);
      if (written != nBytes) {
        std::fprintf(stderr, "[bugasee_8k_movie] stdout write error at frame %d (wrote %zu / %zu)\n", frameIdx, written, nBytes);
        return 1;
      }
      std::fflush(stdout);
    } else {
      std::string target = outPath;
      if (target.empty()) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "frame_%04d.jpg", frameIdx);
        target = outDir.empty() ? std::string(buf) : (outDir + "/" + buf);
      }
      if (!saveRgbImage(target, trueW, trueH, rgb)) {
        std::fprintf(stderr, "[bugasee_8k_movie] failed to save %s\n", target.c_str());
        return 1;
      }
      std::fprintf(stderr, "[bugasee_8k_movie] saved %s (%dx%d)\n", target.c_str(), trueW, trueH);
    }

    doneCount++;
    const double frameMs = nowMs() - tFrame0;
    if (doneCount == 1 || doneCount == framesToRender.size() || (doneCount % 10 == 0) || !rawRgbStdout) {
      const Renderer::Info& info = game.app.renderer.info;
      std::fprintf(stderr,
                   "[bugasee_8k_movie] frame %d (%zu/%zu) t=%.3fs hr=%.2f tris=%d calls=%d reflPasses=%llu %.1f ms\n",
                   frameIdx, doneCount, framesToRender.size(), t, camState.hour, info.frameTriangles(), info.frameCalls(),
                   static_cast<unsigned long long>(game.waterReflectionPasses()), frameMs);
    }
  }

  const double totalSec = (nowMs() - tRenderAll0) / 1000.0;
  std::fprintf(stderr, "[bugasee_8k_movie] DONE: %zu frames in %.2f s (%.2f s/frame)\n",
               doneCount, totalSec, doneCount > 0 ? totalSec / static_cast<double>(doneCount) : 0.0);
  return 0;
}
