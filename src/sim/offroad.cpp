// SPDX-License-Identifier: AGPL-3.0-only
#include "sim/offroad.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "sim/vehicle/spec.h"

namespace fs {

namespace {

constexpr double PI_V = 3.14159265358979323846;

double hash2(int x, int z, uint32_t seed) {
  uint32_t h = static_cast<uint32_t>(x * 374761393 + z * 668265263) ^ seed;
  h = (h ^ (h >> 13)) * 1274126177u;
  return static_cast<double>((h ^ (h >> 16)) & 0xffffffu) / static_cast<double>(0x1000000u);
}

double smoothNoise(double x, double z, uint32_t seed) {
  const int ix = static_cast<int>(std::floor(x));
  const int iz = static_cast<int>(std::floor(z));
  const double fx = x - ix, fz = z - iz;
  const double ux = fx * fx * (3.0 - 2.0 * fx);
  const double uz = fz * fz * (3.0 - 2.0 * fz);
  const double a = hash2(ix, iz, seed);
  const double b = hash2(ix + 1, iz, seed);
  const double c = hash2(ix, iz + 1, seed);
  const double d = hash2(ix + 1, iz + 1, seed);
  return (a * (1.0 - ux) + b * ux) * (1.0 - uz) + (c * (1.0 - ux) + d * ux) * uz;
}

VehicleSpec makeOffroadSpec(const std::string& name, double mass, double wb, double track, double wr, double travel, double cgH, double torqueScale, double lowRatio, double length, double width) {
  VehicleSpec s = COMPACT_CAR;
  s.name = name;
  s.mass = mass;
  s.inertia = {mass * 1.45, mass * 1.95, mass * 0.65};
  s.wheelbase = wb;
  s.track = track;
  s.cgHeight = cgH;
  s.cgToFront = wb * 0.47;
  s.wheelRadius = wr;
  s.wheelInertia = 2.4 * (wr / 0.36);
  s.springRate = {mass * 18.0, mass * 20.0};
  s.damperBump = {mass * 2.1, mass * 2.3};
  s.damperRebound = {mass * 2.8, mass * 3.0};
  s.antiRoll = {mass * 4.5, mass * 4.0};
  s.travel = travel;
  s.muPeak = 1.08;          // deep aggressive mud-terrain lugs
  s.slipRatioPeak = 0.18;
  s.slipAnglePeak = 0.22;
  s.rollingResistance = 0.022;
  s.torqueCurve = {
      {650, 260 * torqueScale}, {1200, 390 * torqueScale}, {1800, 480 * torqueScale}, {2400, 470 * torqueScale},
      {3200, 430 * torqueScale}, {4000, 370 * torqueScale}, {4600, 280 * torqueScale},
  };
  s.idleRpm = 680;
  s.limiterRpm = 4600;
  s.stallRpm = 420;
  s.gearRatios = {4.35, 2.55, 1.62, 1.12, 0.82};
  s.reverseRatio = 4.10;
  s.finalDrive = 4.10;
  s.clutchTorque = 680 * torqueScale;
  s.brakeTorque = mass * 3.6;
  s.handbrakeTorque = mass * 2.4;
  s.maxWheelAngle = 0.64;
  s.dragArea = 1.35;
  s.rearDrive = true;
  s.awd = true;
  s.lowRangeRatio = lowRatio;
  s.length = length;
  s.width = width;
  return s;
}

const char* surfaceName(OffroadSurface s) {
  switch (s) {
    case OffroadSurface::Dirt: return "Dirt";
    case OffroadSurface::Mud: return "Deep Mud";
    case OffroadSurface::DeepSwamp: return "Swamp Bog";
    case OffroadSurface::DeepSnow: return "Deep Snow";
    case OffroadSurface::RiverBed: return "River Water";
    case OffroadSurface::ThinIce: return "Thin Ice!";
    case OffroadSurface::ThickIce: return "Thick Ice";
    case OffroadSurface::LogBridge: return "Log Bridge";
  }
  return "Off-Road";
}

}  // namespace

const std::vector<OffroadRigDef>& offroadRigs() {
  static const auto* list = new std::vector<OffroadRigDef>{
      OffroadRigDef{
          .id = "offroad_4x4",
          .name = "Euro 4x4 Scout",
          .layout = OffroadDriveLayout::Wheeled4x4,
          .axles = 2,
          .winchForceN = 28000.0,
          .snorkelHeight = 1.68,
          .paintHex = 0x4b5c3e,
          .spec = makeOffroadSpec("Euro 4x4 Scout", 2250, 2.85, 1.74, 0.44, 0.30, 0.72, 1.0, 2.45, 4.65, 1.94),
      },
      OffroadRigDef{
          .id = "offroad_6x6",
          .name = "Taiga 6x6 Timber Truck",
          .layout = OffroadDriveLayout::Wheeled6x6,
          .axles = 3,
          .winchForceN = 52000.0,
          .snorkelHeight = 2.35,
          .paintHex = 0xb85e24,
          .spec = makeOffroadSpec("Taiga 6x6 Timber", 6800, 4.10, 2.12, 0.56, 0.34, 1.08, 2.55, 2.65, 7.20, 2.42),
      },
      OffroadRigDef{
          .id = "offroad_8x8",
          .name = "Arctic 8x8 Recovery",
          .layout = OffroadDriveLayout::Wheeled8x8,
          .axles = 4,
          .winchForceN = 82000.0,
          .snorkelHeight = 2.70,
          .paintHex = 0x2c4b6e,
          .spec = makeOffroadSpec("Arctic 8x8 Recovery", 10400, 4.85, 2.30, 0.64, 0.38, 1.22, 3.85, 2.85, 8.60, 2.56),
      },
  };
  return *list;
}

const OffroadRigDef* findOffroadRig(const std::string& id) {
  for (const OffroadRigDef& r : offroadRigs())
    if (r.id == id) return &r;
  return &offroadRigs()[0];
}

const std::vector<std::string>& offroadMaps() {
  static const auto* v = new std::vector<std::string>{"mud_taiga", "swamp_crossing", "frozen_river"};
  return *v;
}

// ----------------------------------------------------------------------------- OffroadTerrain

OffroadTerrain::OffroadTerrain() : cells(static_cast<size_t>(GRID_N) * GRID_N) {}

void OffroadTerrain::markDirty(int gx, int gz) {
  const int x0 = std::max(0, gx - 2), x1 = std::min(GRID_N - 1, gx + 2);
  const int z0 = std::max(0, gz - 2), z1 = std::min(GRID_N - 1, gz + 2);
  if (!meshDirty) {
    dirtyX0 = x0; dirtyZ0 = z0; dirtyX1 = x1; dirtyZ1 = z1;
    meshDirty = true;
  } else {
    dirtyX0 = std::min(dirtyX0, x0); dirtyZ0 = std::min(dirtyZ0, z0);
    dirtyX1 = std::max(dirtyX1, x1); dirtyZ1 = std::max(dirtyZ1, z1);
  }
}

void OffroadTerrain::generate(const std::string& map, double ox, double oy, double oz) {
  mapId = map;
  originX = ox;
  originY = oy;
  originZ = oz;
  anchors.clear();
  checkpoints.clear();

  const uint32_t seed = (map == "swamp_crossing") ? 2026u : (map == "frozen_river" ? 3033u : 1011u);

  // Trail centerline x(zLocal) winding northwards from zLocal = +76 m to zLocal = -76 m
  auto trailX = [&](double zl) -> double {
    if (map == "swamp_crossing") return std::sin(zl * 0.045) * 18.0 + std::cos(zl * 0.022) * 8.0;
    if (map == "frozen_river") return std::sin(zl * 0.032) * 22.0;
    return std::sin(zl * 0.052) * 15.0 + std::sin(zl * 0.018) * 10.0;
  };

  for (int gz = 0; gz < GRID_N; gz++) {
    const double zl = (static_cast<double>(gz) - GRID_N * 0.5) * CELL_M;
    const double tx = trailX(zl);
    for (int gx = 0; gx < GRID_N; gx++) {
      const double xl = (static_cast<double>(gx) - GRID_N * 0.5) * CELL_M;
      const double dTrail = std::abs(xl - tx);
      const double n1 = smoothNoise(xl * 0.045 + 10.0, zl * 0.045 + 10.0, seed);
      const double n2 = smoothNoise(xl * 0.14 + 33.0, zl * 0.14 + 33.0, seed ^ 0x9e3779b9u);

      Cell& c = cellAt(gx, gz);
      c.rutDepth = 0.0f;
      c.bermH = 0.0f;
      c.iceIntegrity = 1.0f;
      c.flowX = 0.0f;
      c.flowZ = 0.0f;
      c.waterY = static_cast<float>(oy - 10.0);

      // Gentle hills outside the trail
      const double bankLift = std::clamp((dTrail - 5.5) * 0.24, 0.0, 5.5) * (0.65 + 0.7 * n1);
      double h = oy + bankLift + (n1 - 0.5) * 1.4 + (n2 - 0.5) * 0.35;

      if (map == "frozen_river") {
        // Deep snow valley crossing a wide rushing frozen river between zl = -22 and zl = +18
        const bool inRiver = (zl > -22.0 && zl < 18.0);
        if (inRiver) {
          const double edge = std::min(zl + 22.0, 18.0 - zl);
          const double depth = std::clamp(edge * 0.16, 0.0, 1.55);
          h = oy - depth;
          c.waterY = static_cast<float>(oy - 0.18);
          c.flowX = 2.8f;  // brisk lateral river current!
          c.flowZ = 0.25f;
          // Safe thick-ice crossing follows the trail; straying off puts you onto thin cracking ice!
          if (dTrail < 6.0) {
            c.surface = OffroadSurface::ThickIce;
          } else if (dTrail < 16.0) {
            c.surface = OffroadSurface::ThinIce;
          } else {
            c.surface = OffroadSurface::RiverBed;
            c.iceIntegrity = 0.0f;  // open rushing water
          }
        } else {
          c.surface = (dTrail < 9.0) ? OffroadSurface::DeepSnow : OffroadSurface::DeepSnow;
          if (dTrail < 5.0) h = oy + 0.35 + (n2 - 0.5) * 0.25;
        }
      } else if (map == "swamp_crossing") {
        // Low waterlogged peat bog with deep suction pits & short corduroy log bridge around zl = -5..+5
        const bool onBridge = (zl > -6.0 && zl < 6.0 && dTrail < 3.0);
        if (onBridge) {
          h = oy + 0.18;
          c.surface = OffroadSurface::LogBridge;
        } else if (zl > -48.0 && zl < 44.0 && dTrail < 14.0) {
          const double bogDip = 0.35 + 0.45 * n1;
          h = oy - bogDip + (n2 - 0.5) * 0.22;
          c.waterY = static_cast<float>(oy - 0.12);
          c.surface = (dTrail < 7.5 || n1 > 0.48) ? OffroadSurface::DeepSwamp : OffroadSurface::Mud;
          c.rutDepth = static_cast<float>((dTrail < 4.0) ? 0.12 * n2 : 0.0);
        } else {
          c.surface = (dTrail < 6.5) ? OffroadSurface::Mud : OffroadSurface::Dirt;
        }
      } else {
        // "mud_taiga": MudRunner classic! Deep mud pits, shallow creek crossing at zl = -14..-2, hill climbs!
        const bool inCreek = (zl > -15.0 && zl < -1.0);
        if (inCreek) {
          const double edge = std::min(zl + 15.0, -1.0 - zl);
          h = oy - std::clamp(edge * 0.14, 0.0, 0.92);
          c.waterY = static_cast<float>(oy - 0.22);
          c.flowX = 1.9f;
          c.surface = OffroadSurface::RiverBed;
        } else if (dTrail < 6.2) {
          // Чередование глубоких грязевых ванн, бревенчатой гати и разбитой лесной колеи
          const bool pit = (zl > 14.0 && zl < 42.0) || (zl > -52.0 && zl < -24.0);
          const bool corduroy = (zl > -20.0 && zl <= -15.0 && dTrail < 2.9);
          if (corduroy) {
            h = oy + 0.14;
            c.surface = OffroadSurface::LogBridge;
          } else if (pit) {
            h = oy - 0.18 + (n2 - 0.5) * 0.26;
            c.waterY = static_cast<float>(oy - 0.14);
            c.surface = (n1 > 0.58) ? OffroadSurface::DeepSwamp : OffroadSurface::Mud;
            const double trackDist = std::abs(dTrail - 1.05);
            const double trackRut = std::max(0.0, 1.0 - trackDist / 0.85) * 0.11;
            c.rutDepth = static_cast<float>(0.08 * n2 + trackRut);
          } else {
            h = oy + 0.30 + std::sin(zl * 0.06) * 1.15 + (n2 - 0.5) * 0.22;
            c.surface = OffroadSurface::Mud;
            // Естественная наезженная лесовозная колея вдоль трассы
            const double trackDist = std::abs(dTrail - 1.05);
            if (trackDist < 0.85) {
              c.rutDepth = static_cast<float>((1.0 - trackDist / 0.85) * (0.06 + 0.05 * n2));
            }
          }
        } else {
          c.surface = OffroadSurface::Dirt;
        }
      }
      c.baseH = static_cast<float>(h);
    }
  }

  // Place roadside pine trees, wooden winch posts & boulders as real winch anchor points every ~10 m!
  for (double zl = 68.0; zl >= -68.0; zl -= 9.5) {
    const double tx = trailX(zl);
    for (const double side : {-1.0, 1.0}) {
      const double ax = ox + tx + side * (7.2 + hash2(static_cast<int>(zl), side > 0 ? 1 : 2, seed) * 5.0);
      const double az = oz + zl;
      int gx = 0, gz = 0;
      if (inGrid(ax, az, gx, gz)) {
        const Cell& c = cellAt(gx, gz);
        if (c.surface == OffroadSurface::RiverBed || c.surface == OffroadSurface::ThinIce) continue;
        anchors.push_back(WinchAnchor{ax, cellSurfaceY(gx, gz), az, (std::abs(static_cast<int>(zl)) % 3 == 0) ? "boulder" : "tree"});
      }
    }
  }

  // Spawn at southern trailhead facing north (-Z); 3 sequential trail checkpoints!
  const double startZ = 66.0;
  spawnX = ox + trailX(startZ);
  spawnZ = oz + startZ;
  int sgx = GRID_N / 2, sgz = GRID_N - 10;
  inGrid(spawnX, spawnZ, sgx, sgz);
  spawnY = cellSurfaceY(sgx, sgz);
  spawnYaw = 0.0;

  for (const double cz : {24.0, -14.0, -58.0}) {
    const double cx = ox + trailX(cz);
    const double wz = oz + cz;
    int cgx = 0, cgz = 0;
    const double cy = inGrid(cx, wz, cgx, cgz) ? cellSurfaceY(cgx, cgz) : oy;
    checkpoints.push_back({cx, cy, wz});
  }

  meshDirty = true;
  dirtyX0 = 0; dirtyZ0 = 0; dirtyX1 = GRID_N - 1; dirtyZ1 = GRID_N - 1;
}

bool OffroadTerrain::inGrid(double x, double z, int& gx, int& gz) const {
  gx = static_cast<int>(std::floor((x - originX) / CELL_M + GRID_N * 0.5));
  gz = static_cast<int>(std::floor((z - originZ) / CELL_M + GRID_N * 0.5));
  return gx >= 0 && gx < GRID_N && gz >= 0 && gz < GRID_N;
}

double OffroadTerrain::cellSurfaceY(int gx, int gz) const {
  const Cell& c = cellAt(std::clamp(gx, 0, GRID_N - 1), std::clamp(gz, 0, GRID_N - 1));
  if ((c.surface == OffroadSurface::ThinIce || c.surface == OffroadSurface::ThickIce) && c.iceIntegrity > 0.25f) {
    return static_cast<double>(c.waterY) + 0.05;
  }
  return static_cast<double>(c.baseH) + static_cast<double>(c.bermH) - static_cast<double>(c.rutDepth);
}

void OffroadTerrain::sample(double x, double z, double yRef, GroundSample& out) {
  (void)yRef;
  const double fx = (x - originX) / CELL_M + GRID_N * 0.5;
  const double fz = (z - originZ) / CELL_M + GRID_N * 0.5;
  const int gx = std::clamp(static_cast<int>(std::floor(fx)), 0, GRID_N - 2);
  const int gz = std::clamp(static_cast<int>(std::floor(fz)), 0, GRID_N - 2);
  const double tx = std::clamp(fx - gx, 0.0, 1.0);
  const double tz = std::clamp(fz - gz, 0.0, 1.0);

  const double h00 = cellSurfaceY(gx, gz);
  const double h10 = cellSurfaceY(gx + 1, gz);
  const double h01 = cellSurfaceY(gx, gz + 1);
  const double h11 = cellSurfaceY(gx + 1, gz + 1);
  out.y = (h00 * (1.0 - tx) + h10 * tx) * (1.0 - tz) + (h01 * (1.0 - tx) + h11 * tx) * tz;

  // Surface normal from bilinear gradient
  const double dhdx = ((h10 - h00) * (1.0 - tz) + (h11 - h01) * tz) / CELL_M;
  const double dhdz = ((h01 - h00) * (1.0 - tx) + (h11 - h10) * tx) / CELL_M;
  const double invL = 1.0 / std::sqrt(dhdx * dhdx + 1.0 + dhdz * dhdz);
  out.nx = -dhdx * invL;
  out.ny = invL;
  out.nz = -dhdz * invL;

  const Cell& c = cellAt(gx, gz);
  switch (c.surface) {
    case OffroadSurface::LogBridge:
      out.grip = 0.78; out.rolling = 1.4; break;
    case OffroadSurface::Dirt:
      out.grip = 0.74; out.rolling = 1.8; break;
    case OffroadSurface::Mud:
      out.grip = std::max(0.26, 0.48 - c.rutDepth * 0.35);
      out.rolling = 3.2 + c.rutDepth * 6.5;
      break;
    case OffroadSurface::DeepSwamp:
      out.grip = std::max(0.18, 0.34 - c.rutDepth * 0.32);
      out.rolling = 5.2 + c.rutDepth * 9.5;
      break;
    case OffroadSurface::DeepSnow:
      out.grip = std::max(0.24, 0.44 - c.rutDepth * 0.25);
      out.rolling = 3.6 + c.rutDepth * 6.0;
      break;
    case OffroadSurface::RiverBed:
      out.grip = 0.46; out.rolling = 4.2; break;
    case OffroadSurface::ThinIce:
      out.grip = c.iceIntegrity > 0.25f ? 0.22 : 0.42;
      out.rolling = c.iceIntegrity > 0.25f ? 1.1 : 4.5;
      break;
    case OffroadSurface::ThickIce:
      out.grip = 0.26; out.rolling = 1.15; break;
  }
}

void OffroadTerrain::stepVehicleInteraction(Vehicle& v, double dt, double& outMaxRut, double& outWaterDepth, OffroadSurface& outDominantSurf, int& outIceCracks,
                                            std::vector<OffroadSprayEvent>* outSpray) {
  const double h = std::clamp(dt, 0.0, 0.08);
  if (h <= 0.0) return;

  outMaxRut = 0.0;
  outWaterDepth = 0.0;
  outDominantSurf = OffroadSurface::Dirt;
  int surfScore = -1;

  for (int i = 0; i < 4; i++) {
    const WheelState& wh = v.wheels[static_cast<size_t>(i)];
    int gx = 0, gz = 0;
    if (!inGrid(wh.hx, wh.hz, gx, gz)) continue;
    Cell& c = cellAt(gx, gz);

    // Track dominant difficult surface for HUD readout
    const int prio = (c.surface == OffroadSurface::ThinIce) ? 6 : (c.surface == OffroadSurface::DeepSwamp) ? 5 : (c.surface == OffroadSurface::RiverBed) ? 4 : (c.surface == OffroadSurface::Mud) ? 3 : (c.surface == OffroadSurface::DeepSnow) ? 2 : 1;
    if (prio > surfScore) {
      surfScore = prio;
      outDominantSurf = c.surface;
    }

    // 1. Live wheel rut carving & displaced side berms in mud, swamp, and deep snow!
    const double wheelSpd = std::abs(wh.omega) * v.spec.wheelRadius;
    const double slip = std::abs(wheelSpd - std::abs(v.speed)) + std::abs(wh.slipRatio) * 2.0;
    const double loadNorm = std::clamp(wh.load / std::max(4000.0, v.spec.mass * 2.4), 0.0, 2.5);
    const bool soft = (c.surface == OffroadSurface::Mud || c.surface == OffroadSurface::DeepSwamp || c.surface == OffroadSurface::DeepSnow);
    if (wh.contact && soft) {
      const float maxSink = (c.surface == OffroadSurface::DeepSwamp) ? 0.62f : (c.surface == OffroadSurface::Mud ? 0.44f : 0.36f);
      // Spinning wheels aggressively dig deeper (real MudRunner bogging!); crawling gently in low-range digs much less!
      const double digRate = (0.045 + slip * 0.065) * loadNorm * (c.surface == OffroadSurface::DeepSwamp ? 1.55 : 1.0);
      const float prevRut = c.rutDepth;
      c.rutDepth = std::min(maxSink, c.rutDepth + static_cast<float>(digRate * h));
      if (c.rutDepth > prevRut + 0.001f) {
        const float delta = c.rutDepth - prevRut;
        // Push displaced mud/snow up into neighboring side berms
        for (const int dx : {-1, 1}) {
          const int nx = std::clamp(gx + dx, 0, GRID_N - 1);
          cellAt(nx, gz).bermH = std::min(0.22f, cellAt(nx, gz).bermH + delta * 0.32f);
        }
        markDirty(gx, gz);
      }
      outMaxRut = std::max(outMaxRut, static_cast<double>(c.rutDepth));

      // Viscous bog suction drag opposing velocity when deeply sunk into mud/swamp!
      if (c.rutDepth > 0.16f) {
        const double dragK = (c.rutDepth - 0.14) * v.spec.mass * (c.surface == OffroadSurface::DeepSwamp ? 3.8 : 2.1);
        v.extForce[0] -= v.vel[0] * dragK * 0.25;
        v.extForce[2] -= v.vel[2] * dragK * 0.25;
      }

      // Emit mud clods / snow plumes from spinning tires
      if (outSpray && wheelSpd > 2.2 && slip > 0.6) {
        outSpray->push_back(OffroadSprayEvent{wh.hx, wh.hy - v.spec.wheelRadius * 0.4, wh.hz, -v.vel[0] * 0.2, 1.8 + wheelSpd * 0.25, -v.vel[2] * 0.2, c.surface});
      }
    }

    // 2. Cracking river ice under heavy axle load!
    if (wh.contact && c.surface == OffroadSurface::ThinIce && c.iceIntegrity > 0.0f) {
      const double crackRate = (0.28 + loadNorm * 0.45) * (std::abs(v.speed) < 2.0 ? 1.4 : 0.85);
      const float before = c.iceIntegrity;
      c.iceIntegrity = std::max(0.0f, c.iceIntegrity - static_cast<float>(crackRate * h));
      if (before >= 0.25f && c.iceIntegrity < 0.25f) {
        // Fracture adjacent ice cells around the breakthrough hole!
        outIceCracks++;
        for (int dz = -1; dz <= 1; dz++)
          for (int dx = -1; dx <= 1; dx++) {
            const int nx = std::clamp(gx + dx, 0, GRID_N - 1);
            const int nz = std::clamp(gz + dz, 0, GRID_N - 1);
            if (cellAt(nx, nz).surface == OffroadSurface::ThinIce) cellAt(nx, nz).iceIntegrity = 0.0f;
          }
        markDirty(gx, gz);
      }
    }

    // 3. Water buoyancy, rushing river cross-current & hydrodynamic splash!
    const double waterDepth = static_cast<double>(c.waterY) - (wh.hy - v.spec.wheelRadius);
    if (waterDepth > 0.05 && !(c.surface == OffroadSurface::ThickIce || (c.surface == OffroadSurface::ThinIce && c.iceIntegrity > 0.25f))) {
      outWaterDepth = std::max(outWaterDepth, waterDepth);
      // Gentle upward buoyancy + hydrodynamic drag + rushing river current push!
      const double sub = std::clamp(waterDepth / 1.4, 0.0, 1.0);
      v.extForce[1] += v.spec.mass * 2.2 * sub * 0.25;
      v.extForce[0] += (static_cast<double>(c.flowX) - v.vel[0]) * v.spec.mass * 0.55 * sub * 0.25;
      v.extForce[2] += (static_cast<double>(c.flowZ) - v.vel[2]) * v.spec.mass * 0.55 * sub * 0.25;
      if (outSpray && (std::abs(v.speed) > 1.4 || wheelSpd > 1.8)) {
        outSpray->push_back(OffroadSprayEvent{wh.hx, static_cast<double>(c.waterY) + 0.05, wh.hz, static_cast<double>(c.flowX) * 0.3, 1.6 + std::abs(v.speed) * 0.35, 0.0, OffroadSurface::RiverBed});
      }
    }
  }
}

// ----------------------------------------------------------------------------- OffroadSession

void OffroadSession::start(const std::string& mapId, const std::string& rig, double ox, double oy, double oz) {
  rigId = rig;
  const OffroadRigDef* r = findOffroadRig(rig);
  terrain.generate(mapId, ox, oy, oz);
  winch = WinchState{};
  winch.maxForceN = r ? r->winchForceN : 30000.0;
  nextCheckpoint = 0;
  missionComplete = false;
  maxRutDepth = 0.0;
  currentWaterDepth = 0.0;
  dominantSurface = OffroadSurface::Dirt;
  iceCracksTotal = 0;
  active = true;
}

void OffroadSession::stop() {
  active = false;
  winch.attached = false;
}

bool OffroadSession::toggleWinch(const Vehicle& v) {
  if (!active) return false;
  if (winch.attached) {
    winch.attached = false;
    winch.currentTensionN = 0.0;
    return false;
  }
  // Find best forward winch anchor within maxRange (prefer trees ahead of the vehicle!)
  const double fx = -std::sin(v.yaw);
  const double fz = -std::cos(v.yaw);
  const WinchAnchor* best = nullptr;
  double bestScore = -1e9;
  for (const WinchAnchor& a : terrain.anchors) {
    const double dx = a.x - v.pos[0];
    const double dz = a.z - v.pos[2];
    const double d = std::hypot(dx, dz);
    if (d < 2.2 || d > winch.maxRange) continue;
    const double fwdDot = (dx * fx + dz * fz) / d;
    if (fwdDot < -0.25) continue;  // allow front & slight side anchors
    const double score = fwdDot * 18.0 - std::abs(d - 14.0) * 0.6;
    if (score > bestScore) {
      bestScore = score;
      best = &a;
    }
  }
  if (!best) return false;
  winch.attached = true;
  winch.anchor = *best;
  winch.cableLength = std::hypot(best->x - v.pos[0], best->z - v.pos[2]);
  return true;
}

void OffroadSession::step(Vehicle& v, bool winchPull, double dt, std::vector<OffroadSprayEvent>* outSpray) {
  if (!active) return;
  terrain.stepVehicleInteraction(v, dt, maxRutDepth, currentWaterDepth, dominantSurface, iceCracksTotal, outSpray);

  // Interactive Winch physics: pulls taut cable steadily toward anchor point!
  if (winch.attached) {
    const double dx = winch.anchor.x - v.pos[0];
    const double dy = (winch.anchor.y + 0.6) - v.pos[1];
    const double dz = winch.anchor.z - v.pos[2];
    const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (dist > winch.maxRange * 1.15 || dist < 1.8) {
      winch.attached = false;
      winch.currentTensionN = 0.0;
    } else {
      if (winchPull) winch.cableLength = std::max(2.0, std::min(winch.cableLength, dist) - 2.2 * dt);
      const double stretch = dist - winch.cableLength;
      double pull = 0.0;
      if (winchPull) pull = winch.maxForceN;
      else if (stretch > 0.02) pull = std::min(winch.maxForceN, stretch * winch.maxForceN * 1.8);
      winch.currentTensionN = pull;
      if (pull > 1.0 && dist > 1e-4) {
        const double ux = dx / dist, uy = dy / dist, uz = dz / dist;
        v.extForce[0] += ux * pull;
        v.extForce[1] += std::max(0.0, uy * pull * 0.4);
        v.extForce[2] += uz * pull;
      }
    }
  } else {
    winch.currentTensionN = 0.0;
  }

  // Advance delivery / trail checkpoints
  if (nextCheckpoint < terrain.checkpoints.size()) {
    const auto& cp = terrain.checkpoints[nextCheckpoint];
    if (std::hypot(v.pos[0] - cp[0], v.pos[2] - cp[2]) < 7.5) {
      nextCheckpoint++;
      if (nextCheckpoint >= terrain.checkpoints.size()) missionComplete = true;
    }
  }
}

std::string OffroadSession::statusLine(const Vehicle& v) const {
  char buf[220];
  std::snprintf(buf, sizeof buf, "OFF-ROAD · %s%s%s%s · %s (rut %.0f cm, H2O %.1f m) · CP %zu/%zu",
                v.awdActive ? "[AWD] " : "[2WD] ",
                v.diffLock ? "[DIFF] " : "",
                v.lowRange ? "[LOW] " : "[HI] ",
                winch.attached ? "[WINCH] " : "",
                surfaceName(dominantSurface),
                maxRutDepth * 100.0,
                currentWaterDepth,
                std::min(nextCheckpoint, terrain.checkpoints.size()),
                terrain.checkpoints.size());
  return buf;
}

}  // namespace fs
