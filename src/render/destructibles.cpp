// SPDX-License-Identifier: AGPL-3.0-only
#include "render/destructibles.h"

#include <algorithm>
#include <cmath>

#include "engine/geometries.h"

namespace fs {

namespace {

constexpr double DISC_CELL_M = 4.0;

pe::physics::SignPlateStyle classifySignStyle(std::string_view code, uint32_t& outColorHex) {
  const size_t colon = code.find(':');
  const std::string_view base = (colon == std::string_view::npos) ? code : code.substr(0, colon);
  if (base == "205" || base == "206" || base.rfind("101", 0) == 0 || base.rfind("10", 0) == 0 ||
      base.rfind("11", 0) == 0 || base.rfind("12", 0) == 0 || base.rfind("13", 0) == 0) {
    outColorHex = 0xdc2626u;
    return pe::physics::SignPlateStyle::YieldTriangle205;
  }
  if (base == "350" || base.rfind("350-", 0) == 0 || base == "314" || base.rfind("314-", 0) == 0 ||
      base.rfind("209", 0) == 0 || base.rfind("211", 0) == 0 || base.rfind("222", 0) == 0 ||
      base.rfind("237", 0) == 0 || base.rfind("239", 0) == 0 || base.rfind("240", 0) == 0 ||
      base.rfind("241", 0) == 0 || base == "325.1") {
    outColorHex = 0x1d4ed8u;
    return pe::physics::SignPlateStyle::CrossingBlue350;
  }
  if (base == "306" || base == "310" || base == "311" || base == "457.1") {
    outColorHex = 0xeab308u;
    return pe::physics::SignPlateStyle::SpeedCircle274;
  }
  outColorHex = 0xe11d48u;
  return pe::physics::SignPlateStyle::SpeedCircle274;
}

uint32_t colorForDebris(const pe::physics::DestructibleDebris3D& d) {
  if (d.color_hex != 0u) return d.color_hex;
  switch (d.kind) {
    case 0: return 0x9ca3afu;  // concrete spall
    case 1: return 0x64748bu;  // anchor bolt
    case 2: return 0xbfe7f5u;  // tempered glass shard
    default: return 0xd4d4d8u;
  }
}

void pushInstance(std::vector<Matrix4>& mats, std::vector<Color>& cols,
                  const Vector3& pos, const Quaternion& q, const Vector3& scale, uint32_t hex) {
  Matrix4 m;
  m.compose(pos, q, scale);
  mats.push_back(m);
  cols.emplace_back(static_cast<int>(hex));
}

}  // namespace

DestructibleWorldSystem::DestructibleWorldSystem() {
  group->name = "destructibles:world";

  // Unit reusable primitives (all centered at origin for O(1) instanced transforms)
  tubePool_.geo = cylinderGeometry(1.0, 1.0, 1.0, 8, 1, false);
  tubePool_.mat = lambert({.color = Color(0xffffff)});

  boxPool_.geo = boxGeometry(1.0, 1.0, 1.0);
  boxPool_.mat = lambert({.color = Color(0xffffff)});

  // Sign plate disc facing +Z (flat thin cylinder rotated onto XY plane)
  platePool_.geo = cylinderGeometry(0.5, 0.5, 1.0, 12, 1, false)->rotateX(PI * 0.5).shared_from_this();
  platePool_.mat = lambert({.color = Color(0xffffff)});

  foliagePool_.geo = icosahedronGeometry(1.0, 1);
  foliagePool_.mat = lambert({.color = Color(0xffffff)});

  glassPool_.geo = boxGeometry(1.0, 1.0, 1.0);
  glassPool_.mat = lambert({.color = Color(0xd8f3ff), .transparent = true, .opacity = 0.68, .depthWrite = false});

  sparkPool_.geo = boxGeometry(1.0, 1.0, 1.0);
  sparkPool_.mat = basic({.color = Color(0xffd266), .transparent = true, .opacity = 0.92,
                          .depthWrite = false, .toneMapped = false, .blending = Blending::Additive});
}

DestructibleWorldSystem::~DestructibleWorldSystem() { clear(); }

int64_t DestructibleWorldSystem::discCellKey(double x, double z) {
  const int64_t cx = static_cast<int64_t>(std::floor(x / DISC_CELL_M));
  const int64_t cz = static_cast<int64_t>(std::floor(z / DISC_CELL_M));
  return (cx + 32768LL) * 65536LL + (cz + 32768LL);
}

void DestructibleWorldSystem::registerMeta(int objectId, ObjectMeta meta) {
  if (objectId < 0) return;
  meta.objectId = objectId;
  if (static_cast<size_t>(objectId) >= meta_.size()) {
    meta_.resize(static_cast<size_t>(objectId) + 1u);
  }
  const int64_t ck = discCellKey(meta.x, meta.z);
  meta_[static_cast<size_t>(objectId)] = std::move(meta);
  discGrid_[ck].push_back(objectId);
  world_.setObjectUserTag(objectId, static_cast<uint64_t>(objectId));
}

void DestructibleWorldSystem::clear() {
  world_.clear();
  meta_.clear();
  discGrid_.clear();
  hideAllPools();
}

void DestructibleWorldSystem::removeTile(std::string_view tileKey) {
  world_.removeTile(tileKey);
  bool anyRemoved = false;
  for (ObjectMeta& m : meta_) {
    if (!m.removed && m.tileKey == tileKey) {
      m.removed = true;
      anyRemoved = true;
    }
  }
  if (anyRemoved) {
    // Compact removed entries out of discGrid_ cells cleanly
    for (auto it = discGrid_.begin(); it != discGrid_.end();) {
      auto& ids = it->second;
      ids.erase(std::remove_if(ids.begin(), ids.end(),
                               [&](int id) {
                                 return id < 0 || static_cast<size_t>(id) >= meta_.size() ||
                                        meta_[static_cast<size_t>(id)].removed;
                               }),
                ids.end());
      if (ids.empty()) it = discGrid_.erase(it);
      else ++it;
    }
  }
}

int DestructibleWorldSystem::addSign(std::string_view tileKey, double x, double y, double z, double yawRad,
                                     std::string_view primaryCode) {
  uint32_t colorHex = 0xe11d48u;
  const pe::physics::SignPlateStyle style = classifySignStyle(primaryCode, colorHex);
  const int id = world_.addStvoRoadSign(tileKey, x, y, z, yawRad, style,
                                        pe::physics::AnchorType::BreakawaySlipBase);
  registerMeta(id, ObjectMeta{id, std::string(tileKey), "sign", x, y, z, 0.06, colorHex, false});
  return id;
}

int DestructibleWorldSystem::addLamp(std::string_view tileKey, double x, double y, double z, double yawRad) {
  const int id = world_.addStreetLampLaterne(tileKey, x, y, z, yawRad,
                                             pe::physics::AnchorType::BoltedFlange4xM12);
  registerMeta(id, ObjectMeta{id, std::string(tileKey), "lamp", x, y, z, 0.09, 0xfef3c7u, false});
  return id;
}

int DestructibleWorldSystem::addBollard(std::string_view tileKey, double x, double y, double z) {
  const int id = world_.addSteelBollard(tileKey, x, y, z, pe::physics::AnchorType::BreakawaySlipBase);
  registerMeta(id, ObjectMeta{id, std::string(tileKey), "bollard", x, y, z, 0.08, 0xdc2626u, false});
  return id;
}

int DestructibleWorldSystem::addMirrorPost(std::string_view tileKey, double x, double y, double z, double yawRad) {
  const int id = world_.addStvoRoadSign(tileKey, x, y, z, yawRad,
                                        pe::physics::SignPlateStyle::SpeedCircle274,
                                        pe::physics::AnchorType::BreakawaySlipBase);
  registerMeta(id, ObjectMeta{id, std::string(tileKey), "mirror", x, y, z, 0.05, 0xf97316u, false});
  return id;
}

int DestructibleWorldSystem::addTree(std::string_view tileKey, double x, double y, double z,
                                     double trunkDiamM, double heightM) {
  const double d = std::clamp(trunkDiamM, 0.16, 0.56);
  const double h = std::clamp(heightM, 3.6, 12.0);
  const int id = world_.addRoadsideTree(tileKey, x, y, z, d, h);
  registerMeta(id, ObjectMeta{id, std::string(tileKey), "tree", x, y, z, d * 0.5, 0x3f7a38u, false});
  return id;
}

int DestructibleWorldSystem::addSignalPole(std::string_view tileKey, double x, double y, double z,
                                           double yawRad, bool isPedLight) {
  const auto anchor = isPedLight ? pe::physics::AnchorType::BreakawaySlipBase
                                 : pe::physics::AnchorType::BoltedFlange4xM12;
  const int id = world_.addTrafficLightAmpel(tileKey, x, y, z, yawRad, anchor);
  registerMeta(id, ObjectMeta{id, std::string(tileKey), isPedLight ? "pedlight" : "signal",
                              x, y, z, isPedLight ? 0.07 : 0.08, 0x1f2937u, false});
  return id;
}

int DestructibleWorldSystem::addZobCanopy(std::string_view tileKey, double p0x, double p0z,
                                          double p1x, double p1z, double groundY) {
  const int id = world_.addZobCanopyShelter(tileKey, p0x, p0z, p1x, p1z, groundY,
                                            pe::physics::AnchorType::CastInConcrete);
  registerMeta(id, ObjectMeta{id, std::string(tileKey), "canopy",
                              0.5 * (p0x + p1x), groundY, 0.5 * (p0z + p1z), 0.14, 0x475569u, false});
  return id;
}

int DestructibleWorldSystem::addZobRailing(std::string_view tileKey, double x0, double z0,
                                           double x1, double z1, double groundY) {
  const int id = world_.addZobUmlaufsperreRun(tileKey, x0, z0, x1, z1, groundY,
                                              pe::physics::AnchorType::CastInConcrete);
  registerMeta(id, ObjectMeta{id, std::string(tileKey), "railing",
                              0.5 * (x0 + x1), groundY, 0.5 * (z0 + z1), 0.06, 0xdc2626u, false});
  return id;
}

int DestructibleWorldSystem::addWBeamGuardrail(std::string_view tileKey, double x0, double z0,
                                               double x1, double z1, double groundY, double postSpacingM) {
  const int id = world_.addWBeamGuardrail(tileKey, x0, z0, x1, z1, groundY, postSpacingM);
  registerMeta(id, ObjectMeta{id, std::string(tileKey), "guardrail",
                              0.5 * (x0 + x1), groundY, 0.5 * (z0 + z1), 0.08, 0x94a3b8u, false});
  return id;
}

void DestructibleWorldSystem::syncSignals(const std::vector<HeadSpot>& spots) {
  removeTile("signals");
  for (const HeadSpot& p : spots) {
    if (p.turn >= 0) continue;  // Auxiliary turn heads sit on the same mast as the main head
    addSignalPole("signals", p.x, p.y, p.z, p.yaw, false);
  }
}

void DestructibleWorldSystem::syncPedLights(const std::vector<PedPole>& poles) {
  removeTile("pedlights");
  for (const PedPole& p : poles) {
    addSignalPole("pedlights", p.x, p.y, p.z, p.yaw, true);
  }
}

bool DestructibleWorldSystem::ownsDiscAt(double x, double z, double r) const {
  if (discGrid_.empty()) return false;
  const double maxDist = std::max(0.45, r + 0.35);
  const double maxD2 = maxDist * maxDist;
  const int64_t cx0 = static_cast<int64_t>(std::floor((x - maxDist) / DISC_CELL_M));
  const int64_t cx1 = static_cast<int64_t>(std::floor((x + maxDist) / DISC_CELL_M));
  const int64_t cz0 = static_cast<int64_t>(std::floor((z - maxDist) / DISC_CELL_M));
  const int64_t cz1 = static_cast<int64_t>(std::floor((z + maxDist) / DISC_CELL_M));
  for (int64_t cx = cx0; cx <= cx1; ++cx) {
    for (int64_t cz = cz0; cz <= cz1; ++cz) {
      const int64_t ck = (cx + 32768LL) * 65536LL + (cz + 32768LL);
      auto it = discGrid_.find(ck);
      if (it == discGrid_.end()) continue;
      for (int id : it->second) {
        if (id < 0 || static_cast<size_t>(id) >= meta_.size()) continue;
        const ObjectMeta& m = meta_[static_cast<size_t>(id)];
        if (m.removed) continue;
        const double dx = m.x - x;
        const double dz = m.z - z;
        if (dx * dx + dz * dz <= maxD2) return true;
      }
    }
  }
  return false;
}

double DestructibleWorldSystem::step(double dt, Vehicle& v, const Vector3& carPos, const Quaternion& carQuat,
                                     double width, double length, double height, bool isBus,
                                     std::vector<LocalImpact>* outLocalHits,
                                     std::vector<pe::physics::DestructibleAudioEvent>* outAudio,
                                     const std::function<void(const ObjectMeta&)>& onFirstStrike) {
  if (dt <= 0.0 || world_.objects().empty()) return 0.0;

  // Convert DriveSim vehicle orientation (body -Z forward) to PE heading_rad where forward = (cos h, sin h)
  Vector3 fwd(0.0, 0.0, -1.0);
  fwd.applyQuaternion(carQuat);
  const double headingRad = std::atan2(fwd.z, fwd.x);

  vehScratch_.resize(1);
  pe::physics::VehicleRigidState& vs = vehScratch_[0];
  vs.vehicle_id = 0;
  vs.x = carPos.x;
  vs.y = carPos.y;
  vs.z = carPos.z;
  vs.vx = v.vel[0];
  vs.vz = v.vel[2];
  vs.heading_rad = headingRad;
  vs.omega_y = v.angVel[1];
  vs.mass_kg = std::max(600.0, v.spec.mass);
  vs.iyaw_kgm2 = std::max(800.0, vs.mass_kg * (length * length + width * width) / 12.0);
  vs.half_w = std::max(0.55, width * 0.5);
  vs.half_l = std::max(1.20, length * 0.5);
  vs.height = std::max(1.00, height);
  vs.is_bus = isBus;

  fbScratch_.clear();
  hitScratch_.clear();
  audioScratch_.clear();
  world_.step(dt, vehScratch_, fbScratch_, hitScratch_, audioScratch_);

  // 1. Apply clamped Newton-3rd-law linear & yaw recoil to DriveSim Vehicle rigid body
  if (!fbScratch_.empty()) {
    const pe::physics::VehicleImpactFeedback& fb = fbScratch_[0];
    if (fb.hit_count > 0) {
      const double dvx = std::clamp(fb.dvx, -14.0, 14.0);
      const double dvz = std::clamp(fb.dvz, -14.0, 14.0);
      const double dwy = std::clamp(fb.d_omega_y, -3.5, 3.5);
      if (std::isfinite(dvx)) v.vel[0] += dvx;
      if (std::isfinite(dvz)) v.vel[2] += dvz;
      if (std::isfinite(dwy)) v.angVel[1] += dwy;
    }
  }

  // 2. Dispatch O(1) static -> live dynamic visibility swap for newly struck objects
  if (onFirstStrike) {
    for (int id : world_.newlyStruckObjectIds()) {
      if (id >= 0 && static_cast<size_t>(id) < meta_.size() && !meta_[static_cast<size_t>(id)].removed) {
        onFirstStrike(meta_[static_cast<size_t>(id)]);
      }
    }
  }

  // 3. Convert world contacts to vehicle-local LocalImpact records for 44-node JBeamChassis & VehicleGlassRig
  double maxHitSpeed = 0.0;
  if (!hitScratch_.empty()) {
    const Quaternion invQ = carQuat.clone().conjugate();
    for (const pe::physics::DestructibleContactHit& ch : hitScratch_) {
      if (!std::isfinite(ch.speed_m_s) || ch.speed_m_s < 1.5) continue;
      maxHitSpeed = std::max(maxHitSpeed, ch.speed_m_s);
      if (outLocalHits && ch.speed_m_s >= 2.0) {
        Vector3 lp(ch.wx - carPos.x, ch.wy - carPos.y, ch.wz - carPos.z);
        lp.applyQuaternion(invQ);
        Vector3 ln(ch.nx, ch.ny, ch.nz);
        ln.applyQuaternion(invQ);
        if (ln.lengthSq() < 1e-6) ln.set(0.0, 0.0, 1.0);
        else ln.normalize();
        outLocalHits->push_back(LocalImpact{
            .lx = std::clamp(lp.x, -vs.half_w * 1.05, vs.half_w * 1.05),
            .ly = std::clamp(lp.y, 0.22, vs.height),
            .lz = std::clamp(lp.z, -vs.half_l * 1.05, vs.half_l * 1.05),
            .nx = ln.x,
            .ny = ln.y,
            .nz = ln.z,
            .speed = ch.speed_m_s,
            .impulse = ch.impulse_ns,
            .pole = ch.pole,
            .roof = false,
            .geometry = ch.pole ? ImpactGeometry::RigidPole : ImpactGeometry::Auto,
            .contactWidth = ch.heavy_structure ? 0.55 : 0.24,
        });
      }
    }
  }

  // 4. Forward spatial audio cues to caller
  if (outAudio && !audioScratch_.empty()) {
    outAudio->insert(outAudio->end(), audioScratch_.begin(), audioScratch_.end());
  }

  return maxHitSpeed;
}

void DestructibleWorldSystem::ensurePoolCapacity(Pool& pool, int needed, const char* name, bool castShadow) {
  if (needed <= 0) {
    if (pool.mesh) {
      pool.mesh->count = 0;
      pool.mesh->visible = false;
    }
    pool.count = 0;
    return;
  }
  if (!pool.mesh || pool.mesh->capacity() < needed) {
    if (pool.mesh) {
      group->remove(pool.mesh);
      pool.mesh->dispose();
      pool.mesh.reset();
    }
    const int cap = std::max(64, needed + needed / 2);
    pool.mesh = make<InstancedMesh>(pool.geo, pool.mat, cap);
    pool.mesh->name = name;
    pool.mesh->castShadow = castShadow;
    pool.mesh->receiveShadow = castShadow;
    pool.mesh->frustumCulled = false;
    group->add(pool.mesh);
  }
}

void DestructibleWorldSystem::hideAllPools() {
  for (Pool* p : {&tubePool_, &boxPool_, &platePool_, &foliagePool_, &glassPool_, &sparkPool_}) {
    p->count = 0;
    if (p->mesh) {
      p->mesh->count = 0;
      p->mesh->visible = false;
    }
  }
  anyRendered_ = false;
}

void DestructibleWorldSystem::syncMeshes(const Vector3& anchorRef) {
  const auto& objs = world_.objects();
  const auto& nodes = world_.nodes();
  const auto& beams = world_.beams();
  const auto& atts = world_.attachments();
  const auto& branches = world_.fallingBranches();
  const auto& debris = world_.debris();
  const auto& sparks = world_.sparks();

  bool hasAny = false;
  for (const auto& o : objs) {
    if (o.ever_struck && !o.removed) { hasAny = true; break; }
  }
  if (!hasAny) {
    for (const auto& b : branches) if (b.active) { hasAny = true; break; }
  }
  if (!hasAny) {
    for (const auto& d : debris) if (d.active) { hasAny = true; break; }
  }
  if (!hasAny) {
    for (const auto& s : sparks) if (s.active) { hasAny = true; break; }
  }
  if (!hasAny) {
    if (anyRendered_) hideAllPools();
    return;
  }

  // Anchor group to 500 m floating-origin grid for sub-millimetre 32-bit float precision anywhere on Earth
  anchorX_ = std::round(anchorRef.x / 500.0) * 500.0;
  anchorZ_ = std::round(anchorRef.z / 500.0) * 500.0;
  group->position.set(anchorX_, 0.0, anchorZ_);
  group->updateMatrix();

  std::vector<Matrix4> tubeMats, boxMats, plateMats, foliageMats, glassMats, sparkMats;
  std::vector<Color> tubeCols, boxCols, plateCols, foliageCols, glassCols, sparkCols;
  const Vector3 upAxis(0.0, 1.0, 0.0);
  Quaternion q;

  // 1. Deformed beams (tubular poles/trunks + box W-beams / DB703 columns) ONLY for ever_struck objects!
  for (const auto& b : beams) {
    if (b.broken || b.object_id < 0 || static_cast<size_t>(b.object_id) >= objs.size()) continue;
    const auto& obj = objs[static_cast<size_t>(b.object_id)];
    if (!obj.ever_struck || obj.removed) continue;
    if (b.a < 0 || b.b < 0 || static_cast<size_t>(b.a) >= nodes.size() ||
        static_cast<size_t>(b.b) >= nodes.size()) continue;
    const auto& na = nodes[static_cast<size_t>(b.a)];
    const auto& nb = nodes[static_cast<size_t>(b.b)];
    const double dx = nb.x - na.x;
    const double dy = nb.y - na.y;
    const double dz = nb.z - na.z;
    const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (len < 1e-4) continue;
    const Vector3 mid(0.5 * (na.x + nb.x) - anchorX_, 0.5 * (na.y + nb.y), 0.5 * (na.z + nb.z) - anchorZ_);
    const Vector3 dir(dx / len, dy / len, dz / len);
    q.setFromUnitVectors(upAxis, dir);
    const double r = std::max(0.015, b.radius_m);
    const uint32_t colHex = b.color_hex ? b.color_hex : 0x94a3b8u;
    if (b.is_box_profile) {
      const double sx = std::max(0.04, r * 2.0 * std::max(0.5, b.width_scale));
      const double sz = std::max(0.04, r * 2.0 * std::max(0.5, b.depth_scale));
      pushInstance(boxMats, boxCols, mid, q, Vector3(sx, len, sz), colHex);
    } else {
      const double rx = r * std::max(0.5, b.width_scale);
      const double rz = r * std::max(0.5, b.depth_scale);
      pushInstance(tubeMats, tubeCols, mid, q, Vector3(rx, len, rz), colHex);
    }
  }

  // 2. Attached plates, Ampel heads, luminaire heads, canopy roofs & tree crowns
  for (const auto& att : atts) {
    if (att.object_id < 0 || static_cast<size_t>(att.object_id) >= objs.size()) continue;
    const auto& obj = objs[static_cast<size_t>(att.object_id)];
    if (!obj.ever_struck || obj.removed) continue;
    const Vector3 pos(att.x - anchorX_, att.y, att.z - anchorZ_);

    if (att.is_canopy_roof) {
      q.setFromEuler(Euler(att.pitch_rad, att.yaw_rad, att.roll_rad, Euler::YXZ));
      pushInstance(boxMats, boxCols, pos, q, Vector3(std::max(1.8, att.span_m), 0.14, 1.95), 0x475569u);
      if (att.has_glass_pane && !att.glass_shattered) {
        const Vector3 gp(att.glass_cx - anchorX_, att.glass_cy, att.glass_cz - anchorZ_);
        pushInstance(glassMats, glassCols, gp, q, Vector3(att.glass_w, att.glass_h, 0.03), 0xbfe7f5u);
      }
      continue;
    }

    Vector3 dir(att.dir_x, att.dir_y, att.dir_z);
    if (dir.lengthSq() < 1e-6) dir.set(0.0, 1.0, 0.0);
    else dir.normalize();
    q.setFromUnitVectors(upAxis, dir);
    Quaternion qYaw;
    qYaw.setFromAxisAngle(upAxis, att.yaw_rad);
    q.multiply(qYaw);

    uint32_t plateHex = 0xe11d48u;
    if (static_cast<size_t>(att.object_id) < meta_.size()) {
      plateHex = meta_[static_cast<size_t>(att.object_id)].plateColorHex;
    }

    switch (att.style) {
      case pe::physics::SignPlateStyle::YieldTriangle205:
      case pe::physics::SignPlateStyle::SpeedCircle274:
      case pe::physics::SignPlateStyle::CrossingBlue350:
        pushInstance(plateMats, plateCols, pos, q, Vector3(0.68, 0.68, 0.035), plateHex);
        break;
      case pe::physics::SignPlateStyle::TrafficLightHead:
        pushInstance(boxMats, boxCols, pos, q, Vector3(0.30, 0.92, 0.24), 0x1d2022u);
        break;
      case pe::physics::SignPlateStyle::StreetLampHead:
        pushInstance(boxMats, boxCols, pos, q, Vector3(0.28, 0.14, 0.85), 0x475569u);
        break;
      case pe::physics::SignPlateStyle::TreeCanopyCrown: {
        const double cr = std::clamp(att.crown_radius_m, 1.1, 3.6);
        pushInstance(foliageMats, foliageCols, pos, q, Vector3(cr, cr * 0.92, cr), 0x4a7a36u);
        break;
      }
      default:
        break;
    }
  }

  // 3. Tumbling falling tree branches (wood cylinder + leafy cluster)
  for (const auto& br : branches) {
    if (!br.active) continue;
    const Vector3 pos(br.x - anchorX_, br.y, br.z - anchorZ_);
    q.setFromEuler(Euler(br.rx, br.ry, br.rz, Euler::YXZ));
    pushInstance(tubeMats, tubeCols, pos, q, Vector3(br.radius_m, br.length_m, br.radius_m), 0x5c4028u);
    Vector3 tip(0.0, br.length_m * 0.35, 0.0);
    tip.applyQuaternion(q).add(pos);
    const double lr = std::max(0.18, br.leaf_radius_m);
    pushInstance(foliageMats, foliageCols, tip, q, Vector3(lr, lr * 0.82, lr), 0x52823bu);
  }

  // 4. Concrete spalls, sheared bolts, glass shards, bark & leaf flecks
  for (const auto& d : debris) {
    if (!d.active) continue;
    const Vector3 pos(d.x - anchorX_, d.y, d.z - anchorZ_);
    q.setFromEuler(Euler(d.rx, d.ry, d.rz, Euler::YXZ));
    const Vector3 sc(std::max(0.015, d.sx), std::max(0.012, d.sy), std::max(0.015, d.sz));
    const uint32_t hex = colorForDebris(d);
    if (d.kind == 2) {
      pushInstance(glassMats, glassCols, pos, q, sc, hex);
    } else {
      pushInstance(boxMats, boxCols, pos, q, sc, hex);
    }
  }

  // 5. Metallic impact sparks
  for (const auto& sp : sparks) {
    if (!sp.active) continue;
    const Vector3 pos(sp.x - anchorX_, sp.y, sp.z - anchorZ_);
    Vector3 vel(sp.vx, sp.vy, sp.vz);
    const double spd = vel.length();
    if (spd > 0.1) vel.multiplyScalar(1.0 / spd);
    else vel.set(0.0, 1.0, 0.0);
    q.setFromUnitVectors(upAxis, vel);
    const double streak = std::clamp(0.05 + spd * 0.022, 0.05, 0.32);
    pushInstance(sparkMats, sparkCols, pos, q, Vector3(0.016, streak, 0.016), 0xffcf5au);
  }

  auto uploadPool = [&](Pool& pool, const std::vector<Matrix4>& mats, const std::vector<Color>& cols,
                        const char* name, bool castShadow) {
    const int n = static_cast<int>(mats.size());
    ensurePoolCapacity(pool, n, name, castShadow);
    pool.count = n;
    if (!pool.mesh) return;
    pool.mesh->count = n;
    pool.mesh->visible = n > 0;
    if (n <= 0) return;
    for (int i = 0; i < n; ++i) {
      pool.mesh->setMatrixAt(i, mats[static_cast<size_t>(i)]);
      pool.mesh->setColorAt(i, cols[static_cast<size_t>(i)]);
    }
    pool.mesh->instanceMatrix->needsUpdate();
    if (pool.mesh->instanceColor) pool.mesh->instanceColor->needsUpdate();
    pool.mesh->computeBoundingSphere();
  };

  uploadPool(tubePool_, tubeMats, tubeCols, "destructibles:tubes", true);
  uploadPool(boxPool_, boxMats, boxCols, "destructibles:boxes", true);
  uploadPool(platePool_, plateMats, plateCols, "destructibles:plates", true);
  uploadPool(foliagePool_, foliageMats, foliageCols, "destructibles:foliage", true);
  uploadPool(glassPool_, glassMats, glassCols, "destructibles:glass", false);
  uploadPool(sparkPool_, sparkMats, sparkCols, "destructibles:sparks", false);

  anyRendered_ = (tubePool_.count + boxPool_.count + platePool_.count +
                  foliagePool_.count + glassPool_.count + sparkPool_.count) > 0;
}

size_t DestructibleWorldSystem::registeredObjectCount() const {
  size_t c = 0;
  for (const ObjectMeta& m : meta_)
    if (!m.removed) ++c;
  return c;
}

size_t DestructibleWorldSystem::activeDrawCalls() const {
  size_t c = 0;
  for (const Pool* p : {&tubePool_, &boxPool_, &platePool_, &foliagePool_, &glassPool_, &sparkPool_}) {
    if (p->mesh && p->mesh->visible && p->count > 0) ++c;
  }
  return c;
}

size_t DestructibleWorldSystem::renderedInstances() const {
  return static_cast<size_t>(tubePool_.count + boxPool_.count + platePool_.count +
                             foliagePool_.count + glassPool_.count + sparkPool_.count);
}

}  // namespace fs
