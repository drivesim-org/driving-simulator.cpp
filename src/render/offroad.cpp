// SPDX-License-Identifier: AGPL-3.0-only
#include "render/offroad.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "engine/geometries.h"

namespace fs {

namespace {

double rand01(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return static_cast<double>(s & 0x00ffffffu) / static_cast<double>(0x01000000u);
}

void surfaceColor(const OffroadTerrain::Cell& c, float& r, float& g, float& b) {
  const float rutDark = std::clamp(c.rutDepth * 0.85f, 0.0f, 0.45f);
  switch (c.surface) {
    case OffroadSurface::Dirt:
      r = std::max(0.03f, 0.16f - rutDark * 0.14f);
      g = std::max(0.04f, 0.21f - rutDark * 0.17f);
      b = std::max(0.02f, 0.10f - rutDark * 0.08f);
      break;
    case OffroadSurface::Mud:
      r = std::max(0.02f, 0.12f - rutDark * 0.14f);
      g = std::max(0.015f, 0.075f - rutDark * 0.09f);
      b = std::max(0.01f, 0.040f - rutDark * 0.05f);
      break;
    case OffroadSurface::DeepSwamp:
      r = std::max(0.015f, 0.065f - rutDark * 0.06f);
      g = std::max(0.02f, 0.085f - rutDark * 0.07f);
      b = std::max(0.01f, 0.040f - rutDark * 0.04f);
      break;
    case OffroadSurface::DeepSnow:
      // Bright snow surface; carved ruts expose dark frozen blue-grey slush underneath!
      r = 0.90f - rutDark * 0.55f; g = 0.93f - rutDark * 0.48f; b = 0.97f - rutDark * 0.35f; break;
    case OffroadSurface::RiverBed:
      r = 0.22f; g = 0.25f; b = 0.22f; break;
    case OffroadSurface::ThinIce:
      if (c.iceIntegrity > 0.25f) {
        const float stress = 1.0f - c.iceIntegrity;
        r = 0.68f - stress * 0.35f; g = 0.84f - stress * 0.28f; b = 0.95f - stress * 0.18f;
      } else {
        r = 0.12f; g = 0.22f; b = 0.30f;  // shattered dark freezing water hole
      }
      break;
    case OffroadSurface::ThickIce:
      r = 0.78f; g = 0.88f; b = 0.96f; break;
    case OffroadSurface::LogBridge:
      r = 0.48f; g = 0.35f; b = 0.22f; break;
  }
}

}  // namespace

OffroadRenderer::OffroadRenderer() { root->name = "offroad:world"; }

OffroadRenderer::~OffroadRenderer() { clear(); }

void OffroadRenderer::clear() {
  root->clear();
  terrainGeo_.reset();
  terrainMesh_.reset();
  waterMesh_.reset();
  propsGroup_.reset();
  cpGroup_.reset();
  winchCable_.reset();
  winchRing_.reset();
  spray_.clear();
}

void OffroadRenderer::build(OffroadSession& session) {
  clear();
  OffroadTerrain& t = session.terrain;
  const int N = OffroadTerrain::GRID_N;
  const size_t vCount = static_cast<size_t>(N) * N;

  std::vector<float> pos(vCount * 3, 0.0f);
  std::vector<float> col(vCount * 3, 0.4f);
  std::vector<float> nor(vCount * 3, 0.0f);
  std::vector<uint32_t> idx;
  idx.reserve(static_cast<size_t>(N - 1) * (N - 1) * 6);
  for (int z = 0; z < N - 1; z++) {
    for (int x = 0; x < N - 1; x++) {
      const uint32_t a = static_cast<uint32_t>(z * N + x);
      const uint32_t b = a + 1;
      const uint32_t c = a + static_cast<uint32_t>(N);
      const uint32_t d = c + 1;
      idx.insert(idx.end(), {a, c, b, b, c, d});
    }
  }

  terrainGeo_ = make<BufferGeometry>();
  auto pAttr = attr(std::move(pos), 3);
  auto cAttr = attr(std::move(col), 3);
  auto nAttr = attr(std::move(nor), 3);
  pAttr->setDynamic();
  cAttr->setDynamic();
  nAttr->setDynamic();
  terrainGeo_->setAttribute("position", pAttr);
  terrainGeo_->setAttribute("color", cAttr);
  terrainGeo_->setAttribute("normal", nAttr);
  terrainGeo_->setIndex(idx);

  MaterialPtr terrMat = lambert({.color = Color(0xffffff), .vertexColors = true});
  terrainMesh_ = make<Mesh>(terrainGeo_, terrMat);
  terrainMesh_->name = "offroad:terrain";
  terrainMesh_->receiveShadow = true;
  root->add(terrainMesh_);
  syncTerrainMesh(t, true);

  // Translucent river / swamp water surface plane
  const double waterY = (t.mapId == "swamp_crossing") ? (t.originY - 0.12) : (t.mapId == "frozen_river" ? (t.originY - 0.18) : (t.originY - 0.22));
  const int waterHex = (t.mapId == "swamp_crossing") ? 0x2f3b26 : (t.mapId == "frozen_river" ? 0x1b4668 : 0x2a5468);
  MaterialPtr waterMat = phong({.color = Color(waterHex), .transparent = true, .opacity = 0.72, .depthWrite = false, .specular = Color(0x99ccff), .shininess = 70});
  const double span = OffroadTerrain::GRID_N * OffroadTerrain::CELL_M;
  waterMesh_ = make<Mesh>(planeGeometry(span, span)->rotateX(-PI * 0.5).shared_from_this(), waterMat);
  waterMesh_->name = "offroad:water";
  waterMesh_->position.set(t.originX, waterY, t.originZ);
  root->add(waterMesh_);

  // Roadside winch anchor trees & boulders
  propsGroup_ = make<Group>();
  propsGroup_->name = "offroad:anchors";
  static MaterialPtr trunkMat = lambert({.color = Color(0x523926)});
  static MaterialPtr pineMat = lambert({.color = Color(0x284e2c)});
  static MaterialPtr snowPineMat = lambert({.color = Color(0x7c969e)});
  static MaterialPtr rockMat = lambert({.color = Color(0x64686d)});
  const MaterialPtr& foliage = (t.mapId == "frozen_river") ? snowPineMat : pineMat;

  for (const WinchAnchor& a : t.anchors) {
    auto g = make<Group>();
    g->position.set(a.x, a.y, a.z);
    if (a.kind == "boulder") {
      auto rk = make<Mesh>(sphereGeometry(0.95, 8, 6), rockMat);
      rk->scale.set(1.2, 0.75, 1.0);
      rk->position.set(0, 0.55, 0);
      rk->castShadow = true;
      g->add(rk);
    } else {
      auto tr = make<Mesh>(cylinderGeometry(0.18, 0.26, 2.4, 8), trunkMat);
      tr->position.set(0, 1.2, 0);
      tr->castShadow = true;
      auto cr1 = make<Mesh>(cylinderGeometry(0.15, 1.85, 3.8, 8), foliage);
      cr1->position.set(0, 3.6, 0);
      cr1->castShadow = true;
      auto cr2 = make<Mesh>(cylinderGeometry(0.05, 1.35, 3.0, 8), foliage);
      cr2->position.set(0, 5.8, 0);
      g->add(tr, cr1, cr2);
    }
    propsGroup_->add(g);
  }
  root->add(propsGroup_);

  // Glowing checkpoint beacons along the off-road trail
  cpGroup_ = make<Group>();
  cpGroup_->name = "offroad:checkpoints";
  static MaterialPtr cpMat = basic({.color = Color(0xf5a623), .transparent = true, .opacity = 0.65, .depthWrite = false});
  for (size_t i = 0; i < t.checkpoints.size(); i++) {
    auto ring = make<Mesh>(torusGeometry(3.2, 0.14, 8, 24)->rotateX(PI * 0.5).shared_from_this(), cpMat);
    ring->position.set(t.checkpoints[i][0], t.checkpoints[i][1] + 0.35, t.checkpoints[i][2]);
    cpGroup_->add(ring);
  }
  root->add(cpGroup_);

  // Interactive taut steel winch cable & anchor highlight ring
  static MaterialPtr cableMat = phong({.color = Color(0xd0d6dc), .specular = Color(0xffffff), .shininess = 80});
  winchCable_ = make<Mesh>(cylinderGeometry(0.024, 0.024, 1.0, 6)->rotateX(PI * 0.5).shared_from_this(), cableMat);
  winchCable_->name = "offroad:winchCable";
  winchCable_->visible = false;
  static MaterialPtr ringMat = basic({.color = Color(0xff9900)});
  winchRing_ = make<Mesh>(torusGeometry(0.55, 0.06, 8, 16)->rotateX(PI * 0.5).shared_from_this(), ringMat);
  winchRing_->name = "offroad:winchRing";
  winchRing_->visible = false;
  root->add(winchCable_, winchRing_);
}

void OffroadRenderer::syncTerrainMesh(OffroadTerrain& t, bool full) {
  if (!terrainGeo_) return;
  AttrPtr p = terrainGeo_->getAttribute("position");
  AttrPtr c = terrainGeo_->getAttribute("color");
  AttrPtr n = terrainGeo_->getAttribute("normal");
  if (!p || !c || !n) return;

  const int N = OffroadTerrain::GRID_N;
  const int x0 = full ? 0 : std::max(0, t.dirtyX0);
  const int z0 = full ? 0 : std::max(0, t.dirtyZ0);
  const int x1 = full ? N - 1 : std::min(N - 1, t.dirtyX1);
  const int z1 = full ? N - 1 : std::min(N - 1, t.dirtyZ1);

  for (int gz = z0; gz <= z1; gz++) {
    const double wz = t.worldZ(gz);
    for (int gx = x0; gx <= x1; gx++) {
      const size_t idx = static_cast<size_t>(gz) * N + static_cast<size_t>(gx);
      const double wx = t.worldX(gx);
      const double wy = t.cellSurfaceY(gx, gz);
      p->setXYZ(idx, wx, wy, wz);
      float r = 0.4f, g = 0.35f, b = 0.25f;
      surfaceColor(t.cellAt(gx, gz), r, g, b);
      c->setXYZ(idx, r, g, b);

      const double hL = t.cellSurfaceY(gx - 1, gz);
      const double hR = t.cellSurfaceY(gx + 1, gz);
      const double hD = t.cellSurfaceY(gx, gz - 1);
      const double hU = t.cellSurfaceY(gx, gz + 1);
      const double dx = (hR - hL) / (2.0 * OffroadTerrain::CELL_M);
      const double dz = (hU - hD) / (2.0 * OffroadTerrain::CELL_M);
      const double inv = 1.0 / std::sqrt(dx * dx + 1.0 + dz * dz);
      n->setXYZ(idx, -dx * inv, inv, -dz * inv);
    }
  }
  p->needsUpdate();
  c->needsUpdate();
  n->needsUpdate();
  if (full) terrainGeo_->computeBoundingSphere();
  t.meshDirty = false;
}

void OffroadRenderer::update(OffroadSession& session, const Vehicle& v, const std::vector<OffroadSprayEvent>& spray, double dt, double now) {
  if (!session.active) return;
  if (session.terrain.meshDirty) syncTerrainMesh(session.terrain, false);

  // Subtle animated water shimmer
  if (waterMesh_) {
    waterMesh_->position.y += std::sin(now * 2.4) * 0.0004;
  }

  // Checkpoint rings: show only upcoming checkpoints
  if (cpGroup_) {
    for (size_t i = 0; i < cpGroup_->children.size(); i++) {
      cpGroup_->children[i]->visible = (i >= session.nextCheckpoint);
      if (i == session.nextCheckpoint) {
        const double pulse = 1.0 + 0.08 * std::sin(now * 4.5);
        cpGroup_->children[i]->scale.set(pulse, 1.0, pulse);
      }
    }
  }

  // Update taut steel winch cable geometry from vehicle front bumper to active anchor
  if (winchCable_ && winchRing_) {
    if (session.winch.attached) {
      const double halfL = v.spec.length.value_or(4.6) * 0.48;
      const Vector3 a(v.pos[0] - std::sin(v.yaw) * halfL, v.pos[1] + 0.1, v.pos[2] - std::cos(v.yaw) * halfL);
      const Vector3 b(session.winch.anchor.x, session.winch.anchor.y + 0.85, session.winch.anchor.z);
      const double len = a.distanceTo(b);
      winchCable_->visible = len > 0.2;
      winchCable_->position.set((a.x + b.x) * 0.5, (a.y + b.y) * 0.5, (a.z + b.z) * 0.5);
      winchCable_->scale.set(1.0, 1.0, std::max(0.1, len));
      winchCable_->lookAt(b);
      winchRing_->visible = true;
      winchRing_->position.copy(b);
    } else {
      winchCable_->visible = false;
      winchRing_->visible = false;
    }
  }

  // Spawn & step mud clods, snow plumes, and river splash spray particles
  static GeometryPtr clodGeo = boxGeometry(0.12, 0.10, 0.12);
  static MaterialPtr mudMat = lambert({.color = Color(0x3a2818)});
  static MaterialPtr snowMat = lambert({.color = Color(0xe8f2fc)});
  static MaterialPtr waterSprayMat = lambert({.color = Color(0x88b8d8), .transparent = true, .opacity = 0.75});
  for (const OffroadSprayEvent& ev : spray) {
    if (spray_.size() >= 60) break;
    const MaterialPtr& mat = (ev.surface == OffroadSurface::DeepSnow) ? snowMat : (ev.surface == OffroadSurface::RiverBed ? waterSprayMat : mudMat);
    auto m = make<Mesh>(clodGeo, mat);
    m->position.set(ev.x, ev.y, ev.z);
    SprayParticle sp;
    sp.mesh = m;
    sp.vel.set(ev.vx + (rand01(rng_) - 0.5) * 2.2, ev.vy + rand01(rng_) * 1.4, ev.vz + (rand01(rng_) - 0.5) * 2.2);
    sp.life = 0.45 + rand01(rng_) * 0.55;
    root->add(m);
    spray_.push_back(std::move(sp));
  }
  const double h = std::clamp(dt, 0.0, 0.1);
  for (auto it = spray_.begin(); it != spray_.end();) {
    it->life -= h;
    if (it->life <= 0.0) {
      root->remove(it->mesh);
      it = spray_.erase(it);
      continue;
    }
    it->vel.y -= 9.81 * h;
    it->mesh->position.x += it->vel.x * h;
    it->mesh->position.y += it->vel.y * h;
    it->mesh->position.z += it->vel.z * h;
    ++it;
  }
}

std::shared_ptr<Group> OffroadRenderer::buildRigVisual(const OffroadRigDef& rig) {
  auto g = make<Group>();
  g->name = "offroad:rig:" + rig.id;
  const double L = rig.spec.length.value_or(4.8);
  const double W = rig.spec.width.value_or(2.0);
  const double wr = rig.spec.wheelRadius;

  MaterialPtr paint = phong({.color = Color(rig.paintHex), .specular = Color(0x404448), .shininess = 24});
  static MaterialPtr steel = lambert({.color = Color(0x25282c)});
  static MaterialPtr tyre = lambert({.color = Color(0x181a1d)});
  static MaterialPtr rim = phong({.color = Color(0x8a929a), .specular = Color(0xffffff), .shininess = 50});
  static MaterialPtr glass = phong({.color = Color(0x486278), .transparent = true, .opacity = 0.65, .specular = Color(0xffffff), .shininess = 80});
  static MaterialPtr led = basic({.color = Color(0xfff4cc)});

  // Heavy steel ladder frame + lifted body cab + rear expedition/timber bed
  auto chassis = make<Mesh>(boxGeometry(W * 0.58, 0.24, L * 0.92), steel);
  chassis->position.set(0, wr * 1.15, 0);
  g->add(chassis);

  const double deckY = wr * 1.35;
  auto cab = make<Mesh>(boxGeometry(W * 0.92, 1.05, L * 0.38), paint);
  cab->position.set(0, deckY + 0.55, -L * 0.16);
  cab->castShadow = true;
  auto wind = make<Mesh>(boxGeometry(W * 0.82, 0.48, 0.08), glass);
  wind->position.set(0, deckY + 0.74, -L * 0.35);
  auto hood = make<Mesh>(boxGeometry(W * 0.86, 0.52, L * 0.24), paint);
  hood->position.set(0, deckY + 0.28, -L * 0.42);
  auto bed = make<Mesh>(boxGeometry(W * 0.94, 0.62, L * 0.44), rig.axles >= 3 ? steel : paint);
  bed->position.set(0, deckY + 0.35, L * 0.26);
  bed->castShadow = true;
  g->add(cab, wind, hood, bed);

  // Steel winch front bull-bar + raised air snorkel + roof expedition rack & LED lightbar
  auto bumper = make<Mesh>(boxGeometry(W * 0.98, 0.28, 0.24), steel);
  bumper->position.set(0, deckY + 0.08, -L * 0.54);
  auto snorkel = make<Mesh>(cylinderGeometry(0.055, 0.055, 1.05, 8), steel);
  snorkel->position.set(W * 0.48, deckY + 0.72, -L * 0.30);
  auto rack = make<Mesh>(boxGeometry(W * 0.80, 0.09, L * 0.30), steel);
  rack->position.set(0, deckY + 1.14, -L * 0.14);
  auto lightbar = make<Mesh>(boxGeometry(W * 0.62, 0.07, 0.07), led);
  lightbar->position.set(0, deckY + 1.18, -L * 0.30);
  g->add(bumper, snorkel, rack, lightbar);

  // Oversized mud-terrain wheels for ALL axles (2 for 4×4, 3 for 6×6, 4 for 8×8!)
  const double halfT = rig.spec.track * 0.5;
  for (int a = 0; a < rig.axles; a++) {
    const double t = (rig.axles > 1) ? (static_cast<double>(a) / static_cast<double>(rig.axles - 1)) : 0.5;
    const double az = -L * 0.34 + t * (L * 0.68);
    for (const double sx : {-halfT, halfT}) {
      auto tw = make<Mesh>(cylinderGeometry(wr, wr, 0.34, 18)->rotateZ(PI * 0.5).shared_from_this(), tyre);
      tw->position.set(sx, wr, az);
      tw->castShadow = true;
      auto rm = make<Mesh>(cylinderGeometry(wr * 0.52, wr * 0.52, 0.35, 12)->rotateZ(PI * 0.5).shared_from_this(), rim);
      rm->position.set(sx, wr, az);
      g->add(tw, rm);
    }
  }
  return g;
}

}  // namespace fs
