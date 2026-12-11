// SPDX-License-Identifier: AGPL-3.0-only
#include "game/crashtest.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "core/geom.h"
#include "engine/geometries.h"

namespace fs {

const std::vector<std::string>& crashTestObstacles() {
  static const auto* v = new std::vector<std::string>{
      "concreteWall", "offsetBarrier", "rigidPole", "oncomingCar", "oncomingTruck", "rampWall", "fluidBarrels",
  };
  return *v;
}

CrashTestSession::CrashTestSession() { root->name = "crashtest:arena"; }

CrashTestSession::~CrashTestSession() = default;

void CrashTestSession::setup(double originX, double originY, double originZ, double yaw, const CrashTestConfig& cfg) {
  config = cfg;
  config.vehicleSpeedKmh = std::clamp(config.vehicleSpeedKmh, 10.0, 250.0);
  config.obstacleSpeedKmh = std::clamp(config.obstacleSpeedKmh, 0.0, 160.0);
  ox_ = originX;
  oy_ = originY;
  oz_ = originZ;
  yaw_ = yaw;
  fx_ = -std::sin(yaw);
  fz_ = -std::cos(yaw);
  rx_ = std::cos(yaw);
  rz_ = -std::sin(yaw);

  obsDist_ = (cfg.obstacle == "oncomingCar" || cfg.obstacle == "oncomingTruck") ? 68.0 : 44.0;
  obsLat_ = (cfg.obstacle == "offsetBarrier") ? -0.62 : (cfg.obstacle == "rampWall" ? -0.58 : 0.0);
  obsVel_ = 0.0;
  obsPole_ = (cfg.obstacle == "rigidPole");
  obsRamp_ = (cfg.obstacle == "rampWall");
  obsBarrels_ = (cfg.obstacle == "fluidBarrels");
  hitHandled_ = false;
  launched = false;
  impacted = false;
  active = true;
  buildObstacleVisuals();
}

void CrashTestSession::buildObstacleVisuals() {
  root->clear();
  barrels_.clear();

  // Checkered Euro NCAP crash-test calibration runway strip + distance markers
  static MaterialPtr yellowStripe = lambert({.color = Color(0xf0b820)});
  static MaterialPtr darkStripe = lambert({.color = Color(0x1f2226)});
  for (int i = 0; i < 12; i++) {
    const double d = 4.0 + i * 5.0;
    auto mk = make<Mesh>(boxGeometry(3.8, 0.02, 0.35), (i % 2 == 0) ? yellowStripe : darkStripe);
    mk->position.set(ox_ + fx_ * d, oy_ + 0.02, oz_ + fz_ * d);
    mk->rotation.y = yaw_;
    root->add(mk);
  }

  obstacleObj_ = make<Group>();
  obstacleObj_->name = "crashtest:obstacle:" + config.obstacle;
  obstacleObj_->position.set(ox_ + fx_ * obsDist_ + rx_ * obsLat_, oy_, oz_ + fz_ * obsDist_ + rz_ * obsLat_);
  obstacleObj_->rotation.y = yaw_;

  static MaterialPtr concrete = lambert({.color = Color(0x9ea4aa)});
  static MaterialPtr hazardYellow = lambert({.color = Color(0xf2be22)});
  static MaterialPtr hazardBlack = lambert({.color = Color(0x1b1e22)});
  static MaterialPtr poleSteel = phong({.color = Color(0xd64028), .specular = Color(0xffffff), .shininess = 50});
  static MaterialPtr oncomingCarMat = phong({.color = Color(0x285698), .specular = Color(0x6688aa), .shininess = 36});
  static MaterialPtr oncomingTruckMat = lambert({.color = Color(0xbe3428)});
  static MaterialPtr barrelMat = phong({.color = Color(0x2a88c8), .specular = Color(0x99ccff), .shininess = 45});

  if (config.obstacle == "rigidPole") {
    obsHalfW_ = 0.22;
    obsHalfL_ = 0.22;
    auto pole = make<Mesh>(cylinderGeometry(0.18, 0.18, 2.8, 18), poleSteel);
    pole->position.set(0, 1.4, 0);
    pole->castShadow = true;
    auto base = make<Mesh>(boxGeometry(1.1, 0.22, 1.1), concrete);
    base->position.set(0, 0.11, 0);
    obstacleObj_->add(pole, base);
  } else if (config.obstacle == "offsetBarrier") {
    obsHalfW_ = 0.88;
    obsHalfL_ = 0.65;
    auto block = make<Mesh>(boxGeometry(1.76, 1.45, 1.30), concrete);
    block->position.set(0, 0.725, 0);
    block->castShadow = true;
    auto face = make<Mesh>(boxGeometry(1.78, 0.56, 0.14), hazardYellow);
    face->position.set(0, 0.56, 0.68);
    obstacleObj_->add(block, face);
  } else if (config.obstacle == "oncomingCar") {
    obsHalfW_ = 0.88;
    obsHalfL_ = 2.25;
    auto lower = make<Mesh>(boxGeometry(1.76, 0.72, 4.50), oncomingCarMat);
    lower->position.set(0, 0.62, 0);
    lower->castShadow = true;
    auto cabin = make<Mesh>(boxGeometry(1.52, 0.56, 2.05), hazardBlack);
    cabin->position.set(0, 1.18, -0.10);
    obstacleObj_->add(lower, cabin);
  } else if (config.obstacle == "oncomingTruck") {
    obsHalfW_ = 1.24;
    obsHalfL_ = 3.80;
    auto cab = make<Mesh>(boxGeometry(2.44, 2.35, 2.15), oncomingTruckMat);
    cab->position.set(0, 1.60, 2.65);
    cab->castShadow = true;
    auto boxBody = make<Mesh>(boxGeometry(2.48, 2.65, 5.40), concrete);
    boxBody->position.set(0, 1.90, -1.15);
    boxBody->castShadow = true;
    obstacleObj_->add(cab, boxBody);
  } else if (config.obstacle == "rampWall") {
    obsHalfW_ = 0.78;
    obsHalfL_ = 1.95;
    auto ramp = make<Mesh>(boxGeometry(1.56, 0.16, 3.90), hazardYellow);
    ramp->position.set(0, 0.56, 0);
    ramp->rotation.x = 0.28;
    ramp->castShadow = true;
    obstacleObj_->add(ramp);
  } else if (config.obstacle == "fluidBarrels") {
    obsHalfW_ = 1.55;
    obsHalfL_ = 1.45;
    for (int r = 0; r < 3; r++) {
      for (int c = -r; c <= r; c += 2) {
        auto m = make<Mesh>(cylinderGeometry(0.30, 0.30, 0.96, 14), barrelMat);
        m->position.set(c * 0.38, 0.48, (1 - r) * 0.68);
        m->castShadow = true;
        obstacleObj_->add(m);
        barrels_.push_back(Barrel{m, Vector3(0, 0, 0), false});
      }
    }
  } else {
    // Full-width rigid reinforced concrete Euro NCAP wall
    obsHalfW_ = 2.60;
    obsHalfL_ = 0.90;
    auto wall = make<Mesh>(boxGeometry(5.20, 2.20, 1.80), concrete);
    wall->position.set(0, 1.10, 0);
    wall->castShadow = true;
    for (int i = -2; i <= 2; i++) {
      auto st = make<Mesh>(boxGeometry(0.55, 0.42, 0.06), (i % 2 == 0) ? hazardYellow : hazardBlack);
      st->position.set(i * 0.92, 0.62, 0.92);
      obstacleObj_->add(st);
    }
  }
  root->add(obstacleObj_);
}

void CrashTestSession::launch(Vehicle& v) {
  if (!active) return;
  v.teleport(ox_, oy_ + 0.06, oz_, yaw_);
  v.resetDrivetrain(true);
  const double vms = config.vehicleSpeedKmh / 3.6;
  v.vel = {fx_ * vms, 0.0, fz_ * vms};
  v.speed = vms;
  if (config.obstacle == "oncomingCar" || config.obstacle == "oncomingTruck") {
    obsVel_ = config.obstacleSpeedKmh / 3.6;
  } else {
    obsVel_ = 0.0;
  }
  launched = true;
  impacted = false;
  hitHandled_ = false;
}

std::vector<LocalImpact> CrashTestSession::step(Vehicle& v, double dt, std::vector<Vector3>* outSpillPts) {
  std::vector<LocalImpact> hits;
  if (!active) return hits;
  const double h = std::clamp(dt, 0.0, 0.1);
  if (h <= 0.0) return hits;

  // Advance moving oncoming obstacle toward the player
  if (launched && !impacted && obsVel_ > 0.0) {
    obsDist_ -= obsVel_ * h;
    if (obstacleObj_) {
      obstacleObj_->position.set(ox_ + fx_ * obsDist_ + rx_ * obsLat_, oy_, oz_ + fz_ * obsDist_ + rz_ * obsLat_);
    }
  }

  // Step flying fluid barrels once hit
  if (obsBarrels_) {
    for (Barrel& b : barrels_) {
      if (!b.hit) continue;
      b.vel.y -= 9.81 * h;
      b.mesh->position.x += b.vel.x * h;
      b.mesh->position.y = std::max(0.30, b.mesh->position.y + b.vel.y * h);
      b.mesh->position.z += b.vel.z * h;
      b.mesh->rotation.x += 4.5 * h;
    }
  }

  if (hitHandled_) return hits;

  // Project vehicle onto crash-test lane coordinates
  const double dx = v.pos[0] - ox_;
  const double dz = v.pos[2] - oz_;
  const double vDist = dx * fx_ + dz * fz_;
  const double vLat = dx * rx_ + dz * rz_;
  const double carHalfL = v.spec.length.value_or(4.6) * 0.5;
  const double carHalfW = v.spec.width.value_or(1.76) * 0.5;

  const double gapZ = (obsDist_ - obsHalfL_) - (vDist + carHalfL);
  const bool latOverlap = std::abs(vLat - obsLat_) < (carHalfW + obsHalfW_);

  if (gapZ <= 0.05 && latOverlap) {
    const double closing = std::max(0.0, (v.vel[0] * fx_ + v.vel[2] * fz_) + obsVel_);
    if (closing > 1.5) {
      impacted = true;
      hitHandled_ = true;
      const double localHitX = std::clamp(obsLat_ - vLat, -carHalfW * 0.9, carHalfW * 0.9);
      const double localHitZ = -carHalfL + 0.12;

      if (obsRamp_) {
        // Launch one side upward & induce strong roll velocity for authentic rollover / roof-crush testing!
        v.vel[1] += closing * 0.34;
        v.angVel[2] += (localHitX < 0 ? 4.8 : -4.8) * std::min(1.6, closing / 16.0);
        v.angVel[0] += 1.2;
        hits.push_back(LocalImpact{.lx = localHitX, .ly = 0.35, .lz = localHitZ, .nx = 0, .ny = 0.45, .nz = 0.89, .speed = closing * 0.45, .impulse = v.spec.mass * closing * 0.3});
      } else if (obsBarrels_) {
        // Burst liquid-filled attenuator barrels, spray fluid & moderate front crush!
        const double slowFactor = 0.52;
        v.vel[0] *= slowFactor;
        v.vel[2] *= slowFactor;
        for (size_t i = 0; i < barrels_.size(); i++) {
          barrels_[i].hit = true;
          const double spread = (static_cast<double>(i % 3) - 1.0) * 4.5;
          barrels_[i].vel.set(spread, 4.2 + (i % 2) * 2.5, -closing * 0.85);
          if (outSpillPts && obstacleObj_) {
            Vector3 wp = barrels_[i].mesh->position.clone();
            wp.applyAxisAngle(Vector3(0, 1, 0), yaw_).add(obstacleObj_->position);
            outSpillPts->push_back(wp);
          }
        }
        hits.push_back(LocalImpact{.lx = localHitX, .ly = 0.55, .lz = localHitZ, .nx = 0, .ny = 0, .nz = 1.0, .speed = closing * 0.58, .impulse = v.spec.mass * closing * 0.48});
      } else {
        // Rigid / oncoming barrier impact: heavy momentum transfer + realistic rebound & yaw spin on offset hits!
        const double massRatio = (config.obstacle == "oncomingCar") ? 0.52 : (config.obstacle == "oncomingTruck" ? 0.86 : 1.0);
        const double dv = closing * massRatio;
        const double j = v.spec.mass * dv * 1.12;
        const double wx = v.pos[0] + fx_ * carHalfL + rx_ * localHitX;
        const double wz = v.pos[2] + fz_ * carHalfL + rz_ * localHitX;
        v.applyImpulse(wx, v.pos[1], wz, -fx_ * j, 0.0, -fz_ * j);
        // Pitch nose down & induce yaw spin on asymmetric offset impacts
        if (std::abs(localHitX) > 0.25) v.angVel[1] += (localHitX < 0 ? -1.0 : 1.0) * std::min(4.2, dv * 0.14);
        obsVel_ *= 0.18;
        hits.push_back(LocalImpact{
            .lx = localHitX, .ly = 0.58, .lz = localHitZ,
            .nx = 0.0, .ny = 0.0, .nz = 1.0,
            .speed = dv, .impulse = j, .pole = obsPole_, .roof = false,
        });
      }
    }
  }
  return hits;
}

double CrashTestSession::cycleSlowMo() {
  if (config.timeScale > 0.6) config.timeScale = 0.25;
  else if (config.timeScale > 0.15) config.timeScale = 0.10;
  else config.timeScale = 1.0;
  return config.timeScale;
}

void CrashTestSession::stop() {
  active = false;
  launched = false;
  impacted = false;
  hitHandled_ = false;
  config.timeScale = 1.0;
  root->clear();
  barrels_.clear();
}

std::string CrashTestSession::telemetryLine(const VehicleHealth& health) const {
  char buf[220];
  const int dmgPct = static_cast<int>(std::round(health.totalDamage * 100.0));
  std::snprintf(buf, sizeof buf, "CRASH-TEST · %.0f km/h · Peak %.1f G · Crush %.0f cm · Dmg %d%% · %.2fx (F8 slow-mo, T repair)",
                health.lastImpactKmh > 1.0 ? health.lastImpactKmh : config.vehicleSpeedKmh,
                health.peakG, health.maxCrushCm, dmgPct, config.timeScale);
  return buf;
}

}  // namespace fs
