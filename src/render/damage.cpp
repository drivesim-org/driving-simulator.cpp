// SPDX-License-Identifier: AGPL-3.0-only
#include "render/damage.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "core/geom.h"
#include "engine/geometries.h"
#include "platform/canvas.h"
#include "render/car.h"
#include "render/expvehicle.h"
#include "render/fleet.h"

namespace fs {

namespace {

double rand01(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return static_cast<double>(s & 0x00ffffffu) / static_cast<double>(0x01000000u);
}

double randSym(uint32_t& s) { return rand01(s) * 2.0 - 1.0; }

/** Spiderweb shattered windscreen texture (procedural, alpha-blended). */
TexturePtr shatterTexture() {
  static TexturePtr tex;
  if (tex) return tex;
  Canvas cv(256, 256);
  Ctx2D g = cv.getContext2D();
  g.clearRect(0, 0, 256, 256);
  const double cx = 112.0, cy = 136.0;
  g.strokeStyle("rgba(235, 245, 255, 0.92)");
  g.lineWidth(2.0);
  for (int i = 0; i < 18; i++) {
    const double a = (static_cast<double>(i) / 18.0) * 6.2831853 + (i % 3) * 0.06;
    g.beginPath();
    g.moveTo(cx, cy);
    const double r1 = 42.0 + (i % 4) * 14.0;
    const double r2 = 135.0 + (i % 5) * 18.0;
    g.lineTo(cx + std::cos(a + 0.05) * r1, cy + std::sin(a + 0.05) * r1);
    g.lineTo(cx + std::cos(a - 0.04) * r2, cy + std::sin(a - 0.04) * r2);
    g.stroke();
  }
  g.lineWidth(1.4);
  for (const double rad : {22.0, 44.0, 74.0, 108.0}) {
    g.beginPath();
    for (int j = 0; j <= 18; j++) {
      const double a = (static_cast<double>(j) / 18.0) * 6.2831853;
      const double rr = rad * (0.90 + 0.18 * std::sin(j * 2.3));
      const double px = cx + std::cos(a) * rr;
      const double py = cy + std::sin(a) * rr;
      if (j == 0) g.moveTo(px, py);
      else g.lineTo(px, py);
    }
    g.stroke();
  }
  tex = canvasTexture(cv);
  tex->srgb = true;
  return tex;
}

bool skipMeshForDeform(const Object3D& obj) {
  const std::string& n = obj.name;
  if (n.find("wheel") != std::string::npos || n.find("Wheel") != std::string::npos || n.find("tyre") != std::string::npos ||
      n.find("mirror") != std::string::npos || n.find("screen") != std::string::npos || n.find("dial") != std::string::npos ||
      n.find("crew") != std::string::npos || n.find("internals") != std::string::npos || n.find("crack") != std::string::npos ||
      n.find("dual:") != std::string::npos || n.find("steering") != std::string::npos) {
    return true;
  }
  return false;
}

}  // namespace

VehicleDamageRig::VehicleDamageRig() { worldGroup->name = "damage:worldFx"; }

VehicleDamageRig::~VehicleDamageRig() { repair(); }

void VehicleDamageRig::attachTo(VehicleModel* model, double length, double width, double height) {
  repair();
  if (target_ && internals_) target_->root->remove(internals_);
  if (target_ && crackOverlay_) target_->root->remove(crackOverlay_);
  target_ = model;
  length_ = std::clamp(length, 2.8, 12.0);
  width_ = std::clamp(width, 1.3, 2.6);
  height_ = std::clamp(height, 1.1, 3.6);
  tracks_.clear();
  if (!target_) return;
  buildInternals();
  target_->root->add(internals_);
  target_->root->add(crackOverlay_);
}

void VehicleDamageRig::buildInternals() {
  internals_ = make<Group>();
  internals_->name = "damage:internals";
  const double hl = length_ * 0.5;
  const double hw = width_ * 0.5;

  static MaterialPtr steel = phong({.color = Color(0x525860), .specular = Color(0x88909a), .shininess = 42});
  static MaterialPtr darkMetal = lambert({.color = Color(0x2a2d32)});
  static MaterialPtr alu = phong({.color = Color(0x9ca4ad), .specular = Color(0xd0d8e0), .shininess = 60});
  static MaterialPtr radCore = lambert({.color = Color(0x6c747c)});
  static MaterialPtr coolantTankMat = lambert({.color = Color(0xd87c8a)});
  static MaterialPtr washerTankMat = lambert({.color = Color(0x4b93d6)});
  static MaterialPtr springMat = lambert({.color = Color(0xba2c2c)});

  // 1. Twin longitudinal chassis rails (лонжероны) running front to rear under the body floor
  const double railX = hw * 0.44;
  for (const double sx : {-railX, railX}) {
    auto rail = make<Mesh>(boxGeometry(0.085, 0.11, length_ * 0.84), steel);
    rail->position.set(sx, 0.36, 0.0);
    internals_->add(rail);
  }

  // 2. Front & rear steel crash beams + energy-absorbing crash boxes (behind bumpers!)
  auto frontBeam = make<Mesh>(boxGeometry(width_ * 0.78, 0.11, 0.075), alu);
  frontBeam->position.set(0, 0.44, -hl + 0.14);
  internals_->add(frontBeam);
  for (const double sx : {-railX, railX}) {
    auto boxF = make<Mesh>(boxGeometry(0.095, 0.10, 0.22), darkMetal);
    boxF->position.set(sx, 0.40, -hl + 0.26);
    internals_->add(boxF);
  }
  auto rearBeam = make<Mesh>(boxGeometry(width_ * 0.76, 0.10, 0.07), steel);
  rearBeam->position.set(0, 0.45, hl - 0.14);
  internals_->add(rearBeam);

  // 3. Front radiator core + shroud + spinning electric cooling fan (stops when fanHealth < 0.3!)
  auto rad = make<Mesh>(boxGeometry(width_ * 0.48, 0.36, 0.055), radCore);
  rad->position.set(0, 0.56, -hl + 0.34);
  internals_->add(rad);
  fanBlade_ = make<Group>();
  fanBlade_->name = "internals:fan";
  fanBlade_->position.set(0.08, 0.56, -hl + 0.39);
  fanBlade_->add(make<Mesh>(cylinderGeometry(0.045, 0.045, 0.03, 10)->rotateX(PI / 2).shared_from_this(), darkMetal));
  for (int b = 0; b < 5; b++) {
    auto blade = make<Mesh>(boxGeometry(0.036, 0.13, 0.012), darkMetal);
    const double a = (static_cast<double>(b) / 5.0) * 2.0 * PI;
    blade->position.set(std::cos(a) * 0.085, std::sin(a) * 0.085, 0.0);
    blade->rotation.z = a;
    fanBlade_->add(blade);
  }
  internals_->add(fanBlade_);

  // 4. Engine block, valve cover, exhaust header & fluid tanks (coolant expansion tank + washer tank)
  auto block = make<Mesh>(boxGeometry(0.46, 0.42, 0.58), alu);
  block->position.set(0, 0.54, -hl + 0.82);
  auto valveCover = make<Mesh>(boxGeometry(0.40, 0.09, 0.52), darkMetal);
  valveCover->position.set(0, 0.78, -hl + 0.82);
  auto battery = make<Mesh>(boxGeometry(0.24, 0.19, 0.18), darkMetal);
  battery->position.set(-hw * 0.54, 0.64, -hl + 0.96);
  auto coolantTank = make<Mesh>(sphereGeometry(0.10, 10, 8), coolantTankMat);
  coolantTank->position.set(hw * 0.50, 0.68, -hl + 0.88);
  auto washerTank = make<Mesh>(boxGeometry(0.15, 0.22, 0.14), washerTankMat);
  washerTank->position.set(hw * 0.54, 0.52, -hl + 0.48);
  internals_->add(block, valveCover, battery, coolantTank, washerTank);

  // 5. Four-corner suspension McPherson struts, coil springs & lower A-arm control wishbones
  const double wb = length_ * 0.58;
  for (int i = 0; i < 4; i++) {
    const double sx = (i % 2 == 0) ? -1.0 : 1.0;
    const double sz = (i < 2) ? -wb * 0.5 : wb * 0.5;
    auto arm = make<Mesh>(boxGeometry(hw * 0.48, 0.045, 0.14), steel);
    arm->position.set(sx * hw * 0.62, 0.30, sz);
    auto strut = make<Mesh>(cylinderGeometry(0.032, 0.036, 0.44, 8), springMat);
    strut->position.set(sx * hw * 0.76, 0.54, sz);
    strut->rotation.z = sx * 0.12;
    internals_->add(arm, strut);
  }

  // 6. Shattered windscreen spiderweb overlay (initially hidden; alpha tracks health.windscreenCrack)
  crackMat_ = lambert({.color = Color(0xffffff), .map = shatterTexture(), .transparent = true, .opacity = 0.0, .side = Side::Double, .depthWrite = false});
  crackOverlay_ = make<Mesh>(planeGeometry(width_ * 0.76, height_ * 0.42), crackMat_);
  crackOverlay_->name = "damage:windscreenCrack";
  crackOverlay_->position.set(0, height_ * 0.74, -length_ * 0.14);
  crackOverlay_->rotation.x = -0.82;
  crackOverlay_->visible = false;
}

void VehicleDamageRig::captureDeformableMeshes() {
  if (!target_) return;
  target_->root->updateMatrixWorld(true);
  Matrix4 invRoot = target_->root->matrixWorld.clone().invert();

  std::unordered_set<const Mesh*> already;
  for (const MeshTrack& tr : tracks_)
    if (auto sp = tr.mesh.lock()) already.insert(sp.get());

  // Traverse vehicle hierarchy, safely cloning shared geometries on first touch so traffic/pools are NEVER mutated!
  std::function<void(const ObjectPtr&, bool)> walk = [&](const ObjectPtr& obj, bool skipBranch) {
    if (!obj) return;
    if (skipBranch || skipMeshForDeform(*obj)) return;
    if (obj->type == ObjectType::Mesh) {
      auto m = std::static_pointer_cast<Mesh>(obj);
      if (m && m->geometry && !already.count(m.get())) {
        const AttrPtr pos = m->geometry->getAttribute("position");
        if (pos && pos->count() >= 12 && pos->count() <= 40000) {
          // Clone geometry so deformations are strictly per-instance!
          GeometryPtr cloned = m->geometry->clone();
          AttrPtr cpos = cloned->getAttribute("position");
          AttrPtr cnor = cloned->getAttribute("normal");
          if (cpos) cpos->setDynamic();
          if (cnor) cnor->setDynamic();
          m->geometry = cloned;

          MeshTrack tr;
          tr.mesh = m;
          tr.geom = cloned;
          tr.restPos = cpos->clone();
          if (cnor) tr.restNor = cnor->clone();
          tr.toRoot.multiplyMatrices(invRoot, m->matrixWorld);
          tr.fromRoot = tr.toRoot.clone().invert();
          tracks_.push_back(std::move(tr));
          already.insert(m.get());
        }
      }
    }
    for (const ObjectPtr& ch : obj->children) walk(ch, false);
  };
  walk(target_->root, false);
}

void VehicleDamageRig::onImpact(const LocalImpact& imp, const VehicleHealth& health, const Vector3& carWorldPos, const Quaternion& carWorldQuat, const Vector3& carVel, int paintHex) {
  if (!target_ || imp.speed < 2.0) return;
  captureDeformableMeshes();

  // Compute localized soft-body crush radius & maximum inward displacement (BeamNG-style crumple zones)
  const double energy = std::clamp((imp.speed - 1.8) / 22.0, 0.0, 1.4);
  const double radius = (imp.pole ? 0.65 : 1.05) + energy * 0.55;
  const double maxCrush = std::min(0.58, energy * (imp.pole ? 0.44 : 0.34));
  const double hl = length_ * 0.5;
  const double hw = width_ * 0.5;
  Vector3 dir(imp.nx, imp.ny, imp.nz);
  if (dir.lengthSq() < 1e-6) dir.set(0, 0, imp.lz < 0 ? 1 : -1);
  dir.normalize();
  if (imp.roof) dir.set(0, -1, 0);

  Vector3 pt;
  for (MeshTrack& tr : tracks_) {
    auto m = tr.mesh.lock();
    if (!m || !tr.geom) continue;
    AttrPtr pos = tr.geom->getAttribute("position");
    if (!pos || !tr.restPos || pos->length() != tr.restPos->length()) continue;
    bool touched = false;
    const size_t n = pos->count();
    for (size_t i = 0; i < n; i++) {
      pt.set(pos->getX(i), pos->getY(i), pos->getZ(i));
      pt.applyMatrix4(tr.toRoot);
      const double dx = pt.x - imp.lx;
      const double dy = pt.y - imp.ly;
      const double dz = pt.z - imp.lz;
      const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
      if (dist >= radius) continue;

      // Smooth cubic falloff + metallic buckling crease wave (gives crisp folded sheet-metal look!)
      const double t = 1.0 - dist / radius;
      const double falloff = t * t * (3.0 - 2.0 * t);
      // Protect passenger survival cell slightly more than front/rear crumple zones (unless roof rollover!)
      const bool inCabin = !imp.roof && std::abs(pt.z) < hl * 0.36 && pt.y > 0.55 && pt.y < height_ * 0.85;
      const double zoneStiff = inCabin ? 0.52 : 1.0;
      const double disp = maxCrush * falloff * zoneStiff;
      const double crease = std::sin(pt.x * 16.0 + pt.z * 14.0) * 0.022 * falloff * energy;
      const double hoodBuckle = (!imp.roof && pt.z < -hl * 0.28 && pt.y > 0.65) ? (0.14 * disp) : 0.0;

      pt.x += dir.x * disp + crease * 0.7;
      pt.y += dir.y * disp + hoodBuckle + crease * 0.5;
      pt.z += dir.z * disp + crease * 0.7;

      // Keep deformed vertices from inverting through the opposite side of the car
      pt.x = std::clamp(pt.x, -hw * 1.15, hw * 1.15);
      pt.y = std::max(0.14, pt.y);
      pt.z = std::clamp(pt.z, -hl * 1.15, hl * 1.15);

      pt.applyMatrix4(tr.fromRoot);
      pos->setXYZ(i, pt.x, pt.y, pt.z);
      totalDisp_ += disp;
      touched = true;
    }
    if (touched) {
      pos->needsUpdate();
      tr.geom->computeVertexNormals();
      if (auto nor = tr.geom->getAttribute("normal")) nor->needsUpdate();
    }
  }

  // World contact point for sparks, glass shards & detached panels
  Vector3 worldPt(imp.lx, imp.ly, imp.lz);
  worldPt.applyQuaternion(carWorldQuat).add(carWorldPos);
  Vector3 worldDir = dir.clone().applyQuaternion(carWorldQuat);

  // Sparks on moderate/hard metal impacts
  if (imp.speed > 4.5) {
    spawnSparks(worldPt, worldDir, std::min(22, 6 + static_cast<int>(imp.speed * 0.8)));
  }
  // Glass shards when windscreen cracks
  if (health.windscreenCrack > 0.25 && imp.speed > 6.5) {
    Vector3 winPt(0, height_ * 0.75, -length_ * 0.14);
    winPt.applyQuaternion(carWorldQuat).add(carWorldPos);
    spawnGlassShards(winPt, carVel, 10);
  }

  // Detach bumpers / hood / fenders / doors as tumbling rigid debris on heavy localized damage!
  const double frontAvg = (health.zoneCrush[0] + health.zoneCrush[1] + health.zoneCrush[2]) / 3.0;
  const double rearAvg = (health.zoneCrush[5] + health.zoneCrush[6] + health.zoneCrush[7]) / 3.0;
  if (!detachedFlags_[0] && (health.zoneCrush[1] > 0.48 || frontAvg > 0.42)) {
    detachedFlags_[0] = true;
    spawnDebris("frontBumper", Vector3(0, 0.36, -hl - 0.04), Vector3(width_ * 0.92, 0.26, 0.22), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed);
  }
  if (!detachedFlags_[1] && (health.zoneCrush[6] > 0.48 || rearAvg > 0.42)) {
    detachedFlags_[1] = true;
    spawnDebris("rearBumper", Vector3(0, 0.38, hl + 0.04), Vector3(width_ * 0.92, 0.28, 0.20), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed);
  }
  if (!detachedFlags_[2] && health.zoneCrush[1] > 0.72) {
    detachedFlags_[2] = true;
    spawnDebris("hood", Vector3(0, 0.88, -hl * 0.62), Vector3(width_ * 0.78, 0.06, length_ * 0.26), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed * 1.15);
  }
  if (!detachedFlags_[3] && health.zoneCrush[0] > 0.68) {
    detachedFlags_[3] = true;
    spawnDebris("fenderL", Vector3(-hw, 0.58, -hl * 0.56), Vector3(0.10, 0.38, 0.86), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed);
  }
  if (!detachedFlags_[4] && health.zoneCrush[2] > 0.68) {
    detachedFlags_[4] = true;
    spawnDebris("fenderR", Vector3(hw, 0.58, -hl * 0.56), Vector3(0.10, 0.38, 0.86), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed);
  }
  if (!detachedFlags_[5] && health.zoneCrush[3] > 0.72) {
    detachedFlags_[5] = true;
    spawnDebris("doorL", Vector3(-hw - 0.05, 0.68, -0.05), Vector3(0.08, 0.66, 0.96), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed);
  }
  if (!detachedFlags_[6] && health.zoneCrush[4] > 0.72) {
    detachedFlags_[6] = true;
    spawnDebris("doorR", Vector3(hw + 0.05, 0.68, -0.05), Vector3(0.08, 0.66, 0.96), paintHex, carWorldPos, carWorldQuat, carVel, imp.speed);
  }
  // Snapped wheel detaching & rolling away!
  for (int i = 0; i < 4; i++) {
    if (health.wheelDetached[static_cast<size_t>(i)] && !detachedWheels_[static_cast<size_t>(i)]) {
      detachedWheels_[static_cast<size_t>(i)] = true;
      spawnWheelDebris(i, carWorldPos, carWorldQuat, carVel);
    }
  }
}

void VehicleDamageRig::spawnDebris(const std::string& partName, const Vector3& localPos, const Vector3& dims, int colorHex, const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse) {
  if (debris_.size() >= 18) {
    worldGroup->remove(debris_.front().obj);
    debris_.erase(debris_.begin());
  }
  auto g = make<Group>();
  g->name = "debris:" + partName;
  MaterialPtr mat = phong({.color = Color(colorHex), .specular = Color(0x444850), .shininess = 28});
  auto mesh = make<Mesh>(boxGeometry(dims.x, dims.y, dims.z), mat);
  mesh->castShadow = true;
  g->add(mesh);
  g->position.copy(localPos).applyQuaternion(carQuat).add(carPos);
  g->quaternion.copy(carQuat);

  Vector3 kick(localPos.x * 1.4 + randSym(rng_) * 2.2, 2.2 + rand01(rng_) * std::min(5.0, impulse * 0.22), localPos.z * 0.8 + randSym(rng_) * 2.2);
  kick.applyQuaternion(carQuat);
  DebrisPiece p;
  p.obj = g;
  p.vel.set(carVel.x * 0.55 + kick.x, std::max(1.2, kick.y), carVel.z * 0.55 + kick.z);
  p.angVel.set(randSym(rng_) * 6.5, randSym(rng_) * 6.5, randSym(rng_) * 6.5);
  p.radius = std::max(0.14, std::min({dims.x, dims.y, dims.z}) * 0.6);
  worldGroup->add(g);
  debris_.push_back(std::move(p));
}

void VehicleDamageRig::spawnWheelDebris(int corner, const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel) {
  auto g = make<Group>();
  g->name = "debris:wheel_" + std::to_string(corner);
  static MaterialPtr tyreMat = lambert({.color = Color(0x1f2124)});
  static MaterialPtr rimMat = phong({.color = Color(0xb8c0c8), .specular = Color(0xffffff), .shininess = 60});
  auto tyre = make<Mesh>(cylinderGeometry(0.32, 0.32, 0.22, 16)->rotateZ(PI / 2).shared_from_this(), tyreMat);
  auto rim = make<Mesh>(cylinderGeometry(0.19, 0.19, 0.23, 12)->rotateZ(PI / 2).shared_from_this(), rimMat);
  g->add(tyre, rim);
  const double sx = (corner % 2 == 0) ? -width_ * 0.46 : width_ * 0.46;
  const double sz = (corner < 2) ? -length_ * 0.30 : length_ * 0.30;
  g->position.set(sx, 0.34, sz).applyQuaternion(carQuat).add(carPos);
  g->quaternion.copy(carQuat);

  Vector3 out(sx * 3.5, 2.4, sz * 1.2);
  out.applyQuaternion(carQuat);
  DebrisPiece p;
  p.obj = g;
  p.vel.set(carVel.x * 0.7 + out.x, 2.5 + rand01(rng_) * 2.0, carVel.z * 0.7 + out.z);
  p.angVel.set(randSym(rng_) * 10.0, randSym(rng_) * 5.0, randSym(rng_) * 8.0);
  p.radius = 0.32;
  worldGroup->add(g);
  debris_.push_back(std::move(p));
}

void VehicleDamageRig::spawnSparks(const Vector3& worldPt, const Vector3& worldNormal, int count) {
  static GeometryPtr sparkGeo = boxGeometry(0.035, 0.035, 0.12);
  static MaterialPtr sparkMat = basic({.color = Color(0xffcc44)});
  for (int i = 0; i < count && particles_.size() < 90; i++) {
    auto m = make<Mesh>(sparkGeo, sparkMat);
    m->position.copy(worldPt);
    Particle p;
    p.mesh = m;
    p.vel.set(-worldNormal.x * 3.0 + randSym(rng_) * 6.5, 2.0 + rand01(rng_) * 5.5, -worldNormal.z * 3.0 + randSym(rng_) * 6.5);
    p.life = 0.25 + rand01(rng_) * 0.45;
    p.maxLife = p.life;
    p.gravity = true;
    worldGroup->add(m);
    particles_.push_back(std::move(p));
  }
}

void VehicleDamageRig::spawnGlassShards(const Vector3& worldPt, const Vector3& carVel, int count) {
  static GeometryPtr shardGeo = boxGeometry(0.055, 0.012, 0.055);
  static MaterialPtr shardMat = lambert({.color = Color(0xcce4f5), .transparent = true, .opacity = 0.75});
  for (int i = 0; i < count && particles_.size() < 90; i++) {
    auto m = make<Mesh>(shardGeo, shardMat);
    m->position.set(worldPt.x + randSym(rng_) * 0.45, worldPt.y + randSym(rng_) * 0.15, worldPt.z + randSym(rng_) * 0.25);
    Particle p;
    p.mesh = m;
    p.vel.set(carVel.x * 0.4 + randSym(rng_) * 3.5, 1.5 + rand01(rng_) * 3.2, carVel.z * 0.4 + randSym(rng_) * 3.5);
    p.life = 0.9 + rand01(rng_) * 0.9;
    p.maxLife = p.life;
    p.gravity = true;
    worldGroup->add(m);
    particles_.push_back(std::move(p));
  }
}

void VehicleDamageRig::spawnFluidPuddle(const Vector3& worldPt, int colorHex, double radius, double groundY) {
  if (puddles_.size() >= 16) {
    worldGroup->remove(puddles_.front());
    puddles_.erase(puddles_.begin());
  }
  MaterialPtr mat = lambert({.color = Color(colorHex), .transparent = true, .opacity = 0.78, .depthWrite = false});
  auto disc = make<Mesh>(cylinderGeometry(radius, radius * 1.05, 0.008, 14), mat);
  disc->position.set(worldPt.x, groundY + 0.014, worldPt.z);
  worldGroup->add(disc);
  puddles_.push_back(disc);
}

void VehicleDamageRig::step(const VehicleHealth& health, const Vector3& carWorldPos, const Quaternion& carWorldQuat, double dt, double now, const std::function<double(double, double)>& heightAt) {
  (void)now;
  const double h = std::clamp(dt, 0.0, 0.1);
  if (h <= 0.0) return;

  // 1. Update spinning radiator fan & shattered windscreen opacity
  if (fanBlade_) fanBlade_->rotation.z = health.fanAngle;
  if (crackOverlay_ && crackMat_) {
    const bool show = health.windscreenCrack > 0.08;
    crackOverlay_->visible = show;
    if (show) crackMat_->opacity = std::clamp(health.windscreenCrack * 0.92, 0.0, 0.92);
  }

  // 2. Reflect bent suspension camber/toe & detached wheels visually on PlayerCar!
  if (auto* pc = dynamic_cast<PlayerCar*>(target_)) {
    for (int i = 0; i < 4 && i < static_cast<int>(pc->exterior.wheels.size()); i++) {
      const size_t idx = static_cast<size_t>(i);
      const auto& wg = pc->exterior.wheels[idx];
      if (!wg) continue;
      wg->visible = !health.wheelDetached[idx];
      const double sideSign = (i % 2 == 0) ? -1.0 : 1.0;
      wg->rotation.z = sideSign * health.suspBend[idx] * 0.38;
    }
  }

  // 3. Emit under-hood steam (overheating coolant > 103 °C) or dark engine smoke (damaged engine)
  const bool steaming = health.coolantTemp > 103.0 || health.engineHealth < 0.45;
  if (steaming && target_) {
    const double rate = health.coolantTemp > 112.0 ? 11.0 : 5.0;
    steamAccum_ += h * rate;
    while (steamAccum_ >= 1.0 && particles_.size() < 90) {
      steamAccum_ -= 1.0;
      static GeometryPtr puffGeo = sphereGeometry(0.14, 8, 6);
      const bool darkSmoke = health.engineHealth < 0.42 && health.coolantTemp < 110.0;
      MaterialPtr mat = lambert({.color = Color(darkSmoke ? 0x323438 : 0xe4eaef), .transparent = true, .opacity = 0.58, .depthWrite = false});
      auto m = make<Mesh>(puffGeo, mat);
      Vector3 hoodPt(randSym(rng_) * 0.35, 0.88, -length_ * 0.36 + randSym(rng_) * 0.22);
      hoodPt.applyQuaternion(carWorldQuat).add(carWorldPos);
      m->position.copy(hoodPt);
      Particle p;
      p.mesh = m;
      p.vel.set(randSym(rng_) * 0.55, 1.35 + rand01(rng_) * 1.1, randSym(rng_) * 0.55);
      p.life = 1.4 + rand01(rng_) * 0.8;
      p.maxLife = p.life;
      p.gravity = false;
      p.grow = 1.8;
      worldGroup->add(m);
      particles_.push_back(std::move(p));
    }
  }

  // 4. Emit leaking coolant / oil puddles under a ruptured front end
  if ((health.fluidLeakCoolant && health.coolantLevel > 0.02) || (health.fluidLeakOil && health.oilLevel > 0.02)) {
    puddleAccum_ += h;
    if (puddleAccum_ > 1.25) {
      puddleAccum_ = 0.0;
      Vector3 leakPt(randSym(rng_) * 0.22, 0.2, -length_ * 0.34);
      leakPt.applyQuaternion(carWorldQuat).add(carWorldPos);
      double gy = carWorldPos.y;
      if (heightAt) {
        const double s = heightAt(leakPt.x, leakPt.z);
        if (std::isfinite(s)) gy = s;
      }
      if (health.fluidLeakCoolant && health.coolantLevel > 0.02) spawnFluidPuddle(leakPt, 0x34b87a, 0.36 + rand01(rng_) * 0.24, gy);
      if (health.fluidLeakOil && health.oilLevel > 0.02) spawnFluidPuddle(leakPt, 0x181512, 0.30 + rand01(rng_) * 0.20, gy);
    }
  }

  // 5. Step tumbling detached rigid-body debris with gravity & ground bounce
  for (auto it = debris_.begin(); it != debris_.end();) {
    it->life -= h;
    if (it->life <= 0.0) {
      worldGroup->remove(it->obj);
      it = debris_.erase(it);
      continue;
    }
    it->vel.y -= 9.81 * h;
    it->obj->position.x += it->vel.x * h;
    it->obj->position.y += it->vel.y * h;
    it->obj->position.z += it->vel.z * h;
    double gy = carWorldPos.y;
    if (heightAt) {
      const double s = heightAt(it->obj->position.x, it->obj->position.z);
      if (std::isfinite(s)) gy = s;
    }
    if (it->obj->position.y < gy + it->radius) {
      it->obj->position.y = gy + it->radius;
      if (it->vel.y < -0.6) it->vel.y = -it->vel.y * 0.36;
      else it->vel.y = 0.0;
      const double damp = std::max(0.0, 1.0 - 4.2 * h);
      it->vel.x *= damp;
      it->vel.z *= damp;
      it->angVel.multiplyScalar(damp);
    }
    it->obj->rotation.x += it->angVel.x * h;
    it->obj->rotation.y += it->angVel.y * h;
    it->obj->rotation.z += it->angVel.z * h;
    ++it;
  }

  // 6. Step sparks, glass shards & steam/smoke particles
  for (auto it = particles_.begin(); it != particles_.end();) {
    it->life -= h;
    if (it->life <= 0.0) {
      worldGroup->remove(it->mesh);
      it = particles_.erase(it);
      continue;
    }
    if (it->gravity) it->vel.y -= 9.81 * h;
    it->mesh->position.x += it->vel.x * h;
    it->mesh->position.y += it->vel.y * h;
    it->mesh->position.z += it->vel.z * h;
    if (it->grow > 0.0) {
      const double age = 1.0 - it->life / std::max(0.05, it->maxLife);
      const double sc = 1.0 + age * it->grow;
      it->mesh->scale.set(sc, sc, sc);
      if (it->mesh->material) it->mesh->material->opacity = 0.58 * (1.0 - age);
    }
    ++it;
  }
}

void VehicleDamageRig::repair() {
  for (MeshTrack& tr : tracks_) {
    if (!tr.geom) continue;
    if (AttrPtr pos = tr.geom->getAttribute("position"); pos && tr.restPos && pos->length() == tr.restPos->length()) {
      for (size_t i = 0; i < pos->length(); i++) pos->put(i, tr.restPos->at(i));
      pos->needsUpdate();
    }
    if (AttrPtr nor = tr.geom->getAttribute("normal"); nor && tr.restNor && nor->length() == tr.restNor->length()) {
      for (size_t i = 0; i < nor->length(); i++) nor->put(i, tr.restNor->at(i));
      nor->needsUpdate();
    }
  }
  for (const auto& d : debris_)
    if (d.obj) worldGroup->remove(d.obj);
  debris_.clear();
  for (const auto& p : particles_)
    if (p.mesh) worldGroup->remove(p.mesh);
  particles_.clear();
  for (const auto& pd : puddles_)
    if (pd) worldGroup->remove(pd);
  puddles_.clear();
  detachedFlags_.fill(false);
  detachedWheels_.fill(false);
  totalDisp_ = 0.0;
  steamAccum_ = 0.0;
  puddleAccum_ = 0.0;
  if (crackOverlay_) crackOverlay_->visible = false;
  if (auto* pc = dynamic_cast<PlayerCar*>(target_)) {
    for (const auto& wg : pc->exterior.wheels) {
      if (!wg) continue;
      wg->visible = true;
      wg->rotation.z = 0.0;
    }
  }
}

}  // namespace fs
