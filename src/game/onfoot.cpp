// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/onfoot.ts @ v1.7.7
#include "game/onfoot.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "engine/geometries.h"
#include "world/types.h"

namespace fs {

const std::vector<CheckId> CHECK_ORDER = {"tyres", "front", "rear", "coupling"};

namespace {

constexpr double RADIUS = 0.28;
/** how long something has to be looked at (s) */
constexpr double LOOK = 0.45;
/** Velocity controller time constants: accel ~0.18 s (90%), decel ~0.14 s (90%), 180-deg pivot */
constexpr double TAU_ACCEL = 0.075;
constexpr double TAU_DECEL = 0.060;
constexpr double TAU_PIVOT = 0.095;
constexpr double TAU_AIR = 0.45;

struct XZ {
  double x = 0;
  double z = 0;
};

/** A point `ahead` metres ahead of and `right` metres to the right of a unit's origin. */
XZ at(double ux, double uz, double uyaw, double ahead, double right) {
  const double s = std::sin(uyaw);
  const double c = std::cos(uyaw);
  return {ux - s * ahead + c * right, uz - c * ahead - s * right};
}

/** Inside a unit's outline (grown by `margin`)? */
bool inside(const WalkUnit& u, double x, double z, double margin) {
  const double s = std::sin(u.yaw);
  const double c = std::cos(u.yaw);
  const double dx = x - u.x;
  const double dz = z - u.z;
  const double ahead = -dx * s - dz * c;
  const double right = dx * c - dz * s;
  return ahead < u.front + margin && ahead > -u.rear - margin && std::abs(right) < u.hw + margin;
}

double wrapRad(double a) {
  a -= PI * 2.0 * std::round(a / (PI * 2.0));
  return a;
}

/**
 * Estimates the unit outward obstacle normal at (cx, cz) via a 16-ray dual-ring
 * radial probe — equally accurate for 45-degree walls, building corners, poles,
 * kerbs, and parked vehicles.
 */
bool estimateWallNormal(double cx, double cz, double remX, double remZ,
                        const std::function<bool(double x, double z)>& isFree, double& outNx, double& outNz) {
  constexpr int N = 16;
  constexpr std::array<double, 2> RINGS = {0.06, 0.16};
  constexpr std::array<double, 2> WEIGHTS = {1.6, 1.0};

  auto probeAt = [&](double px, double pz, double& nx, double& nz) {
    nx = 0;
    nz = 0;
    for (size_t ri = 0; ri < RINGS.size(); ri++) {
      const double r = RINGS[ri];
      const double w = WEIGHTS[ri];
      for (int k = 0; k < N; k++) {
        const double ang = (2.0 * PI * k) / N;
        const double ux = std::cos(ang);
        const double uz = std::sin(ang);
        if (!isFree(px + ux * r, pz + uz * r)) {
          nx -= ux * w;
          nz -= uz * w;
        }
      }
    }
  };

  double nx = 0, nz = 0;
  probeAt(cx, cz, nx, nz);
  double len = std::hypot(nx, nz);

  // If probes cancelled symmetrically on the boundary, nudge slightly into the contact direction
  if (len < 1e-4) {
    const double rlen = std::hypot(remX, remZ);
    if (rlen > 1e-6) {
      probeAt(cx + (remX / rlen) * 0.06, cz + (remZ / rlen) * 0.06, nx, nz);
      len = std::hypot(nx, nz);
    }
  }
  if (len < 1e-4) return false;
  outNx = nx / len;
  outNz = nz / len;
  return true;
}

}  // namespace

// ------------------------------------------------- 3.0.0 surface footsteps, spring-arm & transit helpers

FootSurface detectFootSurface(bool onSurface, int zone, int surf, double wetness) {
  if (wetness > 0.35 && onSurface && zone != 2) return FootSurface::Wet;
  if (!onSurface || zone == 2) return FootSurface::Grass;
  if (surf == SURF_GRAVEL || surf == SURF_DIRT) return FootSurface::Gravel;
  if (zone == 1 || surf == SURF_PAVING || surf == SURF_SETT) return FootSurface::Cobble;
  if (surf == SURF_GRASS) return FootSurface::Grass;
  return FootSurface::Asphalt;
}

FootstepAcoustic footstepAcoustic(FootSurface surface, double wetness, bool running, bool crouching, bool landed) {
  FootstepAcoustic a;
  a.surface = surface;
  switch (surface) {
    case FootSurface::Asphalt:
      a.heelFreq = 185.0;
      a.soleFreq = 1120.0;
      a.soleQ = 2.1;
      a.soleDur = 0.042;
      a.gain = 0.95;
      break;
    case FootSurface::Cobble:
      a.heelFreq = 295.0;
      a.soleFreq = 1680.0;
      a.soleQ = 1.9;
      a.soleDur = 0.048;
      a.gain = 1.05;
      break;
    case FootSurface::Grass:
      a.heelFreq = 120.0;
      a.soleFreq = 2750.0;
      a.soleQ = 0.85;
      a.soleDur = 0.095;
      a.gain = 0.65;
      break;
    case FootSurface::Gravel:
      a.heelFreq = 230.0;
      a.soleFreq = 3150.0;
      a.soleQ = 1.1;
      a.soleDur = 0.115;
      a.gain = 1.12;
      break;
    case FootSurface::Wet:
      a.heelFreq = 210.0;
      a.soleFreq = 2450.0;
      a.soleQ = 1.25;
      a.soleDur = 0.085;
      a.gain = 1.08;
      a.splashGain = std::clamp(0.45 + wetness * 0.55, 0.35, 1.0);
      break;
  }
  if (surface != FootSurface::Wet && wetness > 0.25) {
    a.splashGain = std::clamp((wetness - 0.25) * 0.9, 0.0, 0.85);
  }
  const double stanceMul = landed ? 1.55 : (crouching ? 0.42 : (running ? 1.38 : 1.0));
  a.gain *= stanceMul;
  a.splashGain *= stanceMul;
  if (running) {
    a.heelFreq *= 1.12;
    a.soleFreq *= 1.08;
  } else if (crouching) {
    a.heelFreq *= 0.86;
    a.soleFreq *= 0.88;
  }
  return a;
}

SpringArmHit solveSpringArm(double ox, double oy, double oz, double dx, double dy, double dz, double maxDist, double minDist,
                            const std::function<bool(double x, double y, double z)>& obstructed) {
  const double clampedMin = std::min(minDist, maxDist);
  if (!obstructed || maxDist <= clampedMin) {
    return {maxDist, ox + dx * maxDist, oy + dy * maxDist, oz + dz * maxDist, false};
  }
  constexpr int STEPS = 16;
  double prevFree = 0.0;
  for (int i = 1; i <= STEPS; i++) {
    const double d = (maxDist * i) / STEPS;
    const double px = ox + dx * d;
    const double py = oy + dy * d;
    const double pz = oz + dz * d;
    if (obstructed(px, py, pz)) {
      // Binary-search exact contact distance, then pull inward by 0.18 m safety buffer
      double lo = prevFree;
      double hi = d;
      for (int b = 0; b < 4; b++) {
        const double mid = 0.5 * (lo + hi);
        if (obstructed(ox + dx * mid, oy + dy * mid, oz + dz * mid)) hi = mid;
        else lo = mid;
      }
      const double safe = std::max(clampedMin, lo - 0.18);
      return {safe, ox + dx * safe, oy + dy * safe, oz + dz * safe, true};
    }
    prevFree = d;
  }
  return {maxDist, ox + dx * maxDist, oy + dy * maxDist, oz + dz * maxDist, false};
}

TransitDoorMatch matchTransitDoors(double wx, double wz, double vx, double vz, double vyaw, double length, double width, double speed,
                                   int doorSide, bool isBus, double maxDist, double maxSpeed) {
  TransitDoorMatch best;
  if (std::abs(speed) >= maxSpeed || length <= 0.5 || width <= 0.5) return best;
  const double hw = width * 0.5;
  const double hl = length * 0.5;
  std::vector<int> sides;
  if (isBus) sides = {1};  // bus doors always open on the right kerb side
  else if (doorSide == 0) sides = {1, -1};
  else sides = {doorSide > 0 ? 1 : -1};

  // Longitudinal passenger door offsets (front, middle, rear)
  const std::array<double, 3> doorOffsets = isBus
      ? std::array<double, 3>{hl * 0.72, -hl * 0.05, -hl * 0.55}
      : std::array<double, 3>{hl * 0.52, 0.0, -hl * 0.52};

  for (const int side : sides) {
    for (const double ahead : doorOffsets) {
      const XZ dp = at(vx, vz, vyaw, ahead, static_cast<double>(side) * (hw + 0.15));
      const double d = std::hypot(wx - dp.x, wz - dp.z);
      if (d <= maxDist && d < best.dist) {
        best.found = true;
        best.dist = d;
        best.side = side;
        best.doorX = dp.x;
        best.doorZ = dp.z;
      }
    }
  }
  return best;
}

CabinSeatPose transitSeatPose(double vx, double vy, double vz, double vyaw, double length, bool isBus, double lookYaw) {
  // Right-side cabin window seat coordinates (aligned with render/trams.cpp and game/spectate.cpp)
  const double fwd = isBus ? std::max(0.0, length * 0.5 - 4.4) : std::max(0.0, length * 0.5 - 3.6);
  const double right = isBus ? 0.80 : 0.78;
  const double up = isBus ? 2.10 : 2.05;
  const XZ p = at(vx, vz, vyaw, fwd, right);
  return {p.x, vy + up, p.z, vyaw + lookYaw};
}

AlightSpot findAlightSpot(double vx, double vy, double vz, double vyaw, double width, int preferredSide,
                          const std::function<double(double, double, double)>& ground,
                          const std::function<bool(double, double, double, double)>& blocked,
                          const std::function<bool(double, double)>& isCarriageway) {
  const double hw = std::max(0.9, width * 0.5);
  const int pSide = preferredSide < 0 ? -1 : 1;
  const std::array<int, 2> sides = {pSide, -pSide};
  const std::array<double, 3> lats = {hw + 1.15, hw + 1.65, hw + 2.20};
  const std::array<double, 3> fwds = {0.0, 1.4, -1.4};

  // First pass: prefer clear pavement/platform spot off the carriageway; second pass: any unblocked spot
  for (int pass = 0; pass < 2; pass++) {
    for (const int side : sides) {
      for (const double lat : lats) {
        for (const double fwd : fwds) {
          const XZ p = at(vx, vz, vyaw, fwd, static_cast<double>(side) * lat);
          const double gy = ground ? ground(p.x, p.z, vy + 1.5) : vy;
          if (!std::isfinite(gy) || std::abs(gy - vy) > 2.0) continue;
          if (blocked && blocked(p.x, gy, p.z, 0.30)) continue;
          if (pass == 0 && isCarriageway && isCarriageway(p.x, p.z)) continue;
          // Face outward away from the vehicle side toward the platform/pavement
          const double outYaw = wrapRad(vyaw + (side > 0 ? -PI * 0.5 : PI * 0.5));
          return {p.x, gy, p.z, outYaw, true};
        }
      }
    }
  }
  // Fallback: step onto the platform side clear of the vehicle width
  const XZ fb = at(vx, vz, vyaw, 0.0, static_cast<double>(pSide) * (hw + 1.25));
  const double gy = ground ? ground(fb.x, fb.z, vy + 1.5) : vy;
  return {fb.x, std::isfinite(gy) ? gy : vy, fb.z, wrapRad(vyaw + (pSide > 0 ? -PI * 0.5 : PI * 0.5)), false};
}

// ------------------------------------------------- checkSpots & OnFoot

std::vector<CheckSpot> checkSpots(const WalkVehicle& v) {
  std::vector<CheckSpot> out;
  auto add = [&](const CheckId& id, const WalkUnit& u, double ahead, double right, double y, double reach, double ringAhead, double ringRight) {
    const XZ p = at(u.x, u.z, u.yaw, ahead, right);
    const XZ r = at(u.x, u.z, u.yaw, ringAhead, ringRight);
    out.push_back({id, p.x, v.y + y, p.z, r.x, r.z, reach, 0, false});
  };
  for (size_t i = 0; i < v.units.size(); i++) {
    const WalkUnit& u = v.units[i];
    // (a tandem axle is looked at as one: the tyres stand close together)
    std::vector<double> axles;
    for (const double a : u.axles)
      if (std::none_of(axles.begin(), axles.end(), [a](double b) { return std::abs(b - a) < 1.6; })) axles.push_back(a);
    for (const double a : axles) {
      std::vector<double> group;
      for (const double b : u.axles)
        if (std::abs(b - a) < 1.6) group.push_back(b);
      double mid = 0;
      for (const double b : group) mid = mid + b / static_cast<double>(group.size());
      for (const double side : {-1.0, 1.0}) add("tyres", u, mid, side * u.track, 0.35, 2.3, mid, side * (u.hw + 0.75));
    }
    if (i == 0) add("front", u, u.front, 0, 0.7, 2.8, u.front + 0.9, 0);
    if (i == v.units.size() - 1) add("rear", u, -u.rear, 0, 0.85, 2.8, -u.rear - 0.9, 0);
  }
  if (v.hitch && v.units.size() > 1) {
    // the coupling is between the two: seen from beside it
    const WalkUnit& u = v.units[0];
    const XZ ring = at(v.hitch->x, v.hitch->z, u.yaw, 0, -(u.hw + 0.7));
    out.push_back({"coupling", v.hitch->x, v.hitch->y, v.hitch->z, ring.x, ring.z, 3.4, 0, false});
  }
  return out;
}

OnFoot::OnFoot(std::optional<WalkVehicle> vehicle_, std::optional<Start> start) : vehicle(std::move(vehicle_)) {
  if (vehicle) spots = checkSpots(*vehicle);
  if (vehicle) {
    const Spot p = doorSpot();
    x = p.x;
    z = p.z;
    y = vehicle->y;
    yaw = vehicle->units[0].yaw + 0.35;
  } else {
    x = start ? start->x : 0;
    y = start ? start->y : 0;
    z = start ? start->z : 0;
    yaw = start ? start->yaw : 0;
  }
  bodyYaw = yaw;
  eyeHeight = EYE;
  eyeY = y + eyeHeight;
  lastGroundY = y;
  eyeYInit = true;
}

void OnFoot::resetKinematics() {
  vx = vy = vz = 0;
  speed = 0;
  running = false;
  grounded = true;
  vaulting = false;
  coyoteT = FOOT_COYOTE_S;
  jumpBufT = 0;
  stepSmoothOffset = 0;
  stepSmoothVel = 0;
  landingDip = 0;
  bobAmp = 0;
  strafeRoll = 0;
  bodyYaw = yaw;
  eyeHeight = crouching ? EYE_CROUCH : EYE;
  eyeY = y + eyeHeight;
  lastGroundY = y;
  eyeYInit = true;
}

OnFoot::Spot OnFoot::doorSpot() const {
  if (!vehicle) return {x, z};
  const WalkUnit& u = vehicle->units[0];
  const XZ p = at(u.x, u.z, u.yaw, vehicle->door, vehicle->doorSide.value_or(-1) * (u.hw + 0.6));
  return {p.x, p.z};
}

bool OnFoot::atDoor() const {
  if (!vehicle) return false;
  const Spot p = doorSpot();
  return std::hypot(x - p.x, z - p.z) < 1.3;
}

std::vector<OnFoot::Progress> OnFoot::progress() const {
  std::vector<Progress> out;
  for (const CheckId& id : CHECK_ORDER) {
    int of = 0;
    int done = 0;
    for (const CheckSpot& s : spots) {
      if (s.id != id) continue;
      of++;
      if (s.done) done++;
    }
    if (of > 0) out.push_back({id, done, of});
  }
  return out;
}

bool OnFoot::allChecked() const {
  return std::all_of(spots.begin(), spots.end(), [](const CheckSpot& s) { return s.done; });
}

std::vector<CheckId> OnFoot::missing() const {
  std::vector<CheckId> out;
  for (const Progress& p : progress())
    if (p.done < p.of) out.push_back(p.id);
  return out;
}

OnFoot::Result OnFoot::update(double dt, const WalkMove& move, const WalkLook& look, const std::function<double(double, double, double)>& ground,
                              const std::function<bool(double, double, double, double)>& blocked) {
  if (dt <= 0) return {};
  // If y changed externally (teleport/spawn), resync the eye spring without lag
  if (!eyeYInit || std::abs(y - lastGroundY) > 2.0) {
    stepSmoothOffset = 0;
    stepSmoothVel = 0;
    lastGroundY = y;
    eyeY = y + eyeHeight;
    eyeYInit = true;
  }

  yaw += look.yaw + move.turn * 1.9 * dt;
  pitch = std::max(-1.3, std::min(1.1, pitch + look.pitch));

  // Analog pace multiplier (mouse wheel: 0.45 .. 1.35)
  if (move.paceDelta != 0) {
    paceScale = std::clamp(paceScale + move.paceDelta * 0.12, PACE_MIN, PACE_MAX);
  }

  // Smooth crouch transition (1.62 m <-> 0.96 m) and RMB focus zoom blend
  crouching = move.crouch;
  const double targetEyeH = crouching ? EYE_CROUCH : EYE;
  eyeHeight += (targetEyeH - eyeHeight) * (1.0 - std::exp(-dt * 11.0));
  const double targetFocus = move.focusZoom ? 1.0 : 0.0;
  focusBlend += (targetFocus - focusBlend) * (1.0 - std::exp(-dt * 10.0));

  // Jump buffering (0.12 s) and coyote time (0.10 s)
  if (move.jump && !prevJump) jumpBufT = FOOT_JUMP_BUF_S;
  prevJump = move.jump;
  if (grounded) coyoteT = FOOT_COYOTE_S;
  else coyoteT = std::max(0.0, coyoteT - dt);

  const double x0 = x;
  const double z0 = z;
  const double s = std::sin(yaw);
  const double c = std::cos(yaw);
  bool step = false;
  bool landed = false;
  bool jumped = false;

  auto vehicleBlocks = [&](double px, double pz) {
    return vehicle && std::any_of(vehicle->units.begin(), vehicle->units.end(), [&](const WalkUnit& u) { return inside(u, px, pz, RADIUS); });
  };

  auto checkFree = [&](double px, double pz, double refY, double& nyOut) -> bool {
    if (vehicleBlocks(px, pz)) return false;
    const double ny = ground(px, pz, refY + 0.6);
    if (!std::isfinite(ny) || ny > refY + FOOT_STEP_UP) return false;
    const double testY = std::max(refY, ny);
    if (blocked(px, testY, pz, RADIUS)) return false;
    nyOut = ny;
    return true;
  };

  // --- Active low-obstacle vault (<= 0.95 m) ---
  if (vaulting) {
    vaultT += dt;
    const double u = std::clamp(vaultT / vaultDur, 0.0, 1.0);
    // Smooth horizontal S-curve + parabolic clearance arc over the ledge edge
    const double smooth = u * u * (3.0 - 2.0 * u);
    const double prevY = y;
    x = vaultX0 + (vaultX1 - vaultX0) * smooth;
    z = vaultZ0 + (vaultZ1 - vaultZ0) * smooth;
    y = vaultY0 + (vaultY1 - vaultY0) * smooth + std::sin(u * PI) * 0.14;
    stepSmoothOffset = 0;
    stepSmoothVel = 0;
    vx = (x - x0) / dt;
    vz = (z - z0) / dt;
    vy = (y - prevY) / dt;
    if (u >= 1.0) {
      vaulting = false;
      grounded = true;
      vy = 0;
      y = vaultY1;
      landed = true;
      landingDip = -0.05;
      step = true;
    }
  } else {
    // Try initiating a low-obstacle vault (<= 0.95 m) or jump on Space (with coyote time & jump buffer)
    if (jumpBufT > 0 && (grounded || coyoteT > 0)) {
      bool startedVault = false;
      for (const double probeD : {0.55, 0.88}) {
        const double px = x - s * probeD;
        const double pz = z - c * probeD;
        if (vehicleBlocks(px, pz)) continue;
        const double ledgeY = ground(px, pz, y + FOOT_VAULT_MAX + 0.2);
        if (std::isfinite(ledgeY) && ledgeY > y + FOOT_STEP_UP && ledgeY <= y + FOOT_VAULT_MAX && !blocked(px, ledgeY, pz, RADIUS)) {
          vaulting = true;
          grounded = false;
          vaultT = 0;
          vaultDur = 0.28;
          vaultX0 = x;
          vaultY0 = y;
          vaultZ0 = z;
          vaultX1 = px;
          vaultY1 = ledgeY;
          vaultZ1 = pz;
          jumpBufT = 0;
          coyoteT = 0;
          jumped = true;
          startedVault = true;
          break;
        }
      }
      if (!startedVault) {
        vy = crouching ? (FOOT_JUMP_VEL * 0.80) : FOOT_JUMP_VEL;
        grounded = false;
        coyoteT = 0;
        jumpBufT = 0;
        jumped = true;
      }
    }

    if (!vaulting) {
      // --- Physical horizontal velocity controller with inertia ---
      double targetSp = WALK * paceScale;
      if (crouching) targetSp = WALK_CROUCH * std::clamp(paceScale, 0.65, 1.15);
      else if (move.slow) targetSp = WALK_SLOW;
      else if (move.run) targetSp = runSpeed * std::clamp(paceScale, 0.85, 1.15);

      const double side = move.side.value_or(0);
      const double norm = std::max(1.0, std::hypot(move.fwd, side));
      const double wishAhead = (move.fwd / norm) * targetSp;
      const double wishRight = (side / norm) * targetSp;
      const double wishVx = -s * wishAhead + c * wishRight;
      const double wishVz = -c * wishAhead - s * wishRight;

      const double curSpeed = std::hypot(vx, vz);
      const double wishSpeed = std::hypot(wishVx, wishVz);
      double tau = TAU_ACCEL;
      if (!grounded) {
        tau = TAU_AIR;
      } else if (wishSpeed < 0.05) {
        tau = TAU_DECEL;
      } else if (curSpeed > 0.35) {
        // Smooth 180-degree pivot inertia when reversing direction sharply
        const double dotDir = (vx * wishVx + vz * wishVz) / (curSpeed * wishSpeed);
        if (dotDir < -0.25) tau = TAU_PIVOT;
      }
      const double blend = 1.0 - std::exp(-dt / tau);
      vx += (wishVx - vx) * blend;
      vz += (wishVz - vz) * blend;
      if (wishSpeed < 0.05 && std::hypot(vx, vz) < 0.02) {
        vx = 0;
        vz = 0;
      }

      // Desired horizontal displacement (including two-finger look.fwd/look.right pan)
      const double totalDx = vx * dt + (-s * look.fwd + c * look.right) * 4.0;
      const double totalDz = vz * dt + (-c * look.fwd - s * look.right) * 4.0;

      // --- True 2D capsule wall-normal sliding (zero snagging at 45-deg corners) ---
      const double totalLen = std::hypot(totalDx, totalDz);
      if (totalLen > 1e-9) {
        const int subSteps = std::max(1, static_cast<int>(std::ceil(totalLen / 0.14)));
        const double stepDx = totalDx / subSteps;
        const double stepDz = totalDz / subSteps;

        auto freeAtCurrentY = [&](double px, double pz) -> bool {
          double tmpY = 0;
          return checkFree(px, pz, y, tmpY);
        };

        auto applyGroundY = [&](double ny) {
          if (grounded) {
            const double dy = ny - y;
            if (dy >= -0.35 && dy <= FOOT_STEP_UP) {
              y = ny;
              // Compensate height delta with spring offset so eyeY glides smoothly over kerbs/stairs
              stepSmoothOffset = std::clamp(stepSmoothOffset - dy, -0.60, 0.60);
            } else if (dy < -0.35) {
              // Stepped off a tall drop: enter airborne fall while preserving coyote time (0.10 s)
              grounded = false;
              coyoteT = FOOT_COYOTE_S;
            }
          }
        };

        for (int sub = 0; sub < subSteps; sub++) {
          double remX = stepDx;
          double remZ = stepDz;
          for (int iter = 0; iter < 2; iter++) {
            const double remLen = std::hypot(remX, remZ);
            if (remLen < 1e-7) break;
            double ny = y;
            if (checkFree(x + remX, z + remZ, y, ny)) {
              x += remX;
              z += remZ;
              applyGroundY(ny);
              walked += remLen;
              break;
            }
            // Binary-search safe contact point right before the obstacle
            double lo = 0.0;
            double hi = 1.0;
            double safeY = y;
            for (int b = 0; b < 5; b++) {
              const double mid = 0.5 * (lo + hi);
              double midY = y;
              if (checkFree(x + remX * mid, z + remZ * mid, y, midY)) {
                lo = mid;
                safeY = midY;
              } else {
                hi = mid;
              }
            }
            if (lo > 1e-4) {
              x += remX * lo;
              z += remZ * lo;
              applyGroundY(safeY);
              walked += remLen * lo;
              remX *= (1.0 - lo);
              remZ *= (1.0 - lo);
            }
            // Estimate wall normal and project remaining displacement and velocity onto tangent
            double nx = 0, nz = 0;
            if (!estimateWallNormal(x, z, remX, remZ, freeAtCurrentY, nx, nz)) {
              // Axis slide fallback if wedged in a tight acute corner
              double nyX = y, nyZ = y;
              if (std::abs(remX) > 1e-6 && checkFree(x + remX, z, y, nyX)) {
                x += remX;
                applyGroundY(nyX);
                walked += std::abs(remX);
                vz = 0;
              } else if (std::abs(remZ) > 1e-6 && checkFree(x, z + remZ, y, nyZ)) {
                z += remZ;
                applyGroundY(nyZ);
                walked += std::abs(remZ);
                vx = 0;
              } else {
                vx = 0;
                vz = 0;
              }
              break;
            }
            const double vn = remX * nx + remZ * nz;
            if (vn < 0) {
              remX -= vn * nx;
              remZ -= vn * nz;
            } else {
              // Not moving into the estimated normal: break to avoid looping
              break;
            }
            // Project horizontal velocity onto the wall tangent: v - dot(v, n) * n
            const double velN = vx * nx + vz * nz;
            if (velN < 0) {
              vx -= velN * nx;
              vz -= velN * nz;
            }
            // 2 mm skin nudge away from wall so subsequent sub-steps do not snag the edge
            double nudgeY = y;
            if (checkFree(x + nx * 0.002, z + nz * 0.002, y, nudgeY)) {
              x += nx * 0.002;
              z += nz * 0.002;
            }
          }
        }
      }

      // --- Vertical gravity and landing ---
      if (!grounded) {
        vy = std::max(-28.0, vy + FOOT_GRAVITY * dt);
        y += vy * dt;
        const double gy = ground(x, z, y + 0.6);
        if (!std::isfinite(gy)) {
          vy = 0;
          grounded = true;
        } else if (y <= gy && vy <= 0) {
          const double impactSp = -vy;
          y = gy;
          vy = 0;
          grounded = true;
          coyoteT = FOOT_COYOTE_S;
          stepSmoothOffset = 0;
          stepSmoothVel = 0;
          if (impactSp > 1.4) {
            landed = true;
            step = true;
            walked = 0;
            landingDip = -std::min(0.14, impactSp * 0.022);
          }
        }
      } else {
        // Verify ground support while standing still (e.g. moving platform or step)
        const double gy = ground(x, z, y + 0.6);
        if (std::isfinite(gy)) {
          const double dy = gy - y;
          if (dy >= -0.35 && dy <= FOOT_STEP_UP && std::abs(dy) > 1e-5) {
            y = gy;
            stepSmoothOffset = std::clamp(stepSmoothOffset - dy, -0.60, 0.60);
          } else if (dy < -0.35) {
            grounded = false;
            coyoteT = FOOT_COYOTE_S;
          }
        }
      }

      // Jump buffering: if Space was pressed within 0.12 s before touchdown, launch immediately
      if (jumpBufT > 0) {
        if (grounded) {
          vy = crouching ? (FOOT_JUMP_VEL * 0.80) : FOOT_JUMP_VEL;
          grounded = false;
          coyoteT = 0;
          jumpBufT = 0;
          jumped = true;
        } else {
          jumpBufT = std::max(0.0, jumpBufT - dt);
        }
      }
    }
  }

  // Tether distance hint relative to the player's vehicle
  if (const WalkUnit* u = vehicle && !vehicle->units.empty() ? &vehicle->units[0] : nullptr) {
    tooFar = std::hypot(x - u->x, z - u->z) > TETHER;
  } else {
    tooFar = false;
  }

  const double moved = std::hypot(x - x0, z - z0);
  distance += moved;
  speed = dt > 0 ? moved / dt : 0;
  running = move.run && !crouching && !move.slow && speed > WALK * 1.2;

  // Synchronise footsteps and phase-locked head-bob
  const double strideLen = running ? 1.1 : crouching ? 0.56 : 0.72;
  if (grounded && walked > strideLen) {
    walked = std::fmod(walked, strideLen);
    step = true;
  }
  if (grounded && moved > 1e-4) {
    bobPhase += (moved / strideLen) * PI;
    if (bobPhase > PI * 200.0) bobPhase = std::fmod(bobPhase, PI * 2.0);
  }
  const double targetBob = grounded ? std::clamp(speed / std::max(1.0, runSpeed), 0.0, 1.0) * (crouching ? 0.35 : 1.0) : 0.0;
  bobAmp += (targetBob - bobAmp) * (1.0 - std::exp(-dt * 10.0));

  // Subtle first-person strafe roll (<= 1.2 deg)
  const double vRight = vx * c - vz * s;
  const double targetRoll = std::clamp(-vRight / std::max(1.0, runSpeed), -1.0, 1.0) * FOOT_MAX_ROLL_RAD;
  strafeRoll += (targetRoll - strafeRoll) * (1.0 - std::exp(-dt * 9.0));

  // Smooth GTA/RDR2 body facing alignment: body follows travel velocity, eases toward look when idle
  if (speed > 0.25) {
    const double moveYaw = std::atan2(-vx, -vz);
    bodyYaw = wrapRad(bodyYaw + wrapRad(moveYaw - bodyYaw) * (1.0 - std::exp(-dt * 9.5)));
  } else {
    const double headDelta = wrapRad(yaw - bodyYaw);
    if (move.focusZoom || std::abs(headDelta) > 0.75) {
      bodyYaw = wrapRad(bodyYaw + headDelta * (1.0 - std::exp(-dt * (move.focusZoom ? 10.0 : 4.5))));
    }
  }

  // Critically damped spring for smooth kerb & stair eye-height transitions (Rathaus Freitreppe)
  if (dt <= 0.05) {
    constexpr double OMEGA = 18.0;
    const double springAcc = -OMEGA * OMEGA * stepSmoothOffset - 2.0 * OMEGA * stepSmoothVel;
    stepSmoothVel += springAcc * dt;
    stepSmoothOffset += stepSmoothVel * dt;
    if (std::abs(stepSmoothOffset) < 1e-4 && std::abs(stepSmoothVel) < 1e-4) {
      stepSmoothOffset = 0;
      stepSmoothVel = 0;
    }
  } else {
    // Stability guard for large dt steps (e.g., dt = 1 s in unit tests)
    stepSmoothOffset *= std::exp(-dt * 18.0);
    stepSmoothVel = 0;
  }
  landingDip *= std::exp(-dt * 14.0);
  if (std::abs(landingDip) < 1e-4) landingDip = 0;

  eyeY = y + stepSmoothOffset + eyeHeight + landingDip;
  lastGroundY = y;

  // --- what is looked at (Abfahrtkontrolle) ---
  const CheckSpot* checked = nullptr;
  const double cp = std::cos(pitch);
  const double fx = -s * cp;
  const double fy = std::sin(pitch);
  const double fz = -c * cp;
  const double ey = eyeY;
  for (CheckSpot& sp2 : spots) {
    if (sp2.done) continue;
    const double hx = sp2.x - x;
    const double hz = sp2.z - z;
    const double hd = std::hypot(hx, hz);
    const double dy = sp2.y - ey;
    const double d = std::hypot(hd, dy);
    const double facing = (hx * fx + dy * fy + hz * fz) / std::max(d, 1e-6);
    if (hd < sp2.reach && facing > 0.82) {
      sp2.seen += dt;
      if (sp2.seen >= LOOK) {
        sp2.done = true;
        checked = &sp2;
      }
    } else sp2.seen = std::max(0.0, sp2.seen - dt);
  }
  return {step, checked, landed, jumped};
}

CheckMarkers::CheckMarkers() {
  open = basic({.color = Color(0xffb000), .transparent = true, .opacity = 0.9, .depthWrite = false});
  done = basic({.color = Color(0x2fd06a), .transparent = true, .opacity = 0.9, .depthWrite = false});
  ring = ringGeometry(0.2, 0.3, 28);
  ring->rotateX(-PI / 2);
  group->name = "check markers";
  group->visible = false;
}

void CheckMarkers::show(const std::vector<CheckSpot>& spots, const std::function<double(double, double)>& ground) {
  hide();
  for (const CheckSpot& s : spots) {
    auto m = make<Mesh>(ring, s.done ? done : open);
    const double g = ground(s.rx, s.rz);
    m->position.set(s.rx, (std::isfinite(g) ? g : s.y) + 0.035, s.rz);
    m->renderOrder = 2;
    meshes.push_back(m);
    group->add(m);
  }
  group->visible = true;
}

void CheckMarkers::update(const std::vector<CheckSpot>& spots) {
  for (size_t i = 0; i < spots.size(); i++) {
    if (i < meshes.size()) meshes[i]->material = spots[i].done ? done : open;
  }
}

void CheckMarkers::hide() {
  for (const auto& m : meshes) group->remove(m);
  meshes.clear();
  group->visible = false;
}

}  // namespace fs
