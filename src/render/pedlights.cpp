// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/render/pedlights.ts @ v1.7.7
#include "render/pedlights.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>

#include "engine/geometries.h"
#include "platform/canvas.h"
#include "sim/signals.h"

namespace fs {

namespace {

constexpr double HEAD_Y = 2.25;
constexpr double BOX_Y = 1.05;

/** The two figures side by side, white on dark (the lamp's colour comes from the instance). */
TexturePtr figures() {
  const Canvas c(128, 64);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#161616");
  g.fillRect(0, 0, 128, 64);
  g.fillStyle("#ffffff");
  g.strokeStyle("#ffffff");
  g.lineCap("round");
  // standing: head, body, arms down, legs together
  g.beginPath();
  g.arc(32, 13, 6, 0, PI * 2);
  g.fill();
  g.fillRect(25, 21, 14, 20);
  g.lineWidth(5);
  g.beginPath();
  g.moveTo(22, 23);
  g.lineTo(21, 38);
  g.moveTo(42, 23);
  g.lineTo(43, 38);
  g.moveTo(29, 41);
  g.lineTo(29, 58);
  g.moveTo(35, 41);
  g.lineTo(35, 58);
  g.stroke();
  // walking: leaning forwards, legs and arms apart
  g.beginPath();
  g.arc(98, 12, 6, 0, PI * 2);
  g.fill();
  g.lineWidth(9);
  g.beginPath();
  g.moveTo(96, 22);
  g.lineTo(93, 38);
  g.stroke();
  g.lineWidth(5);
  g.beginPath();
  g.moveTo(95, 24);
  g.lineTo(84, 33);
  g.moveTo(96, 24);
  g.lineTo(107, 32);
  g.moveTo(93, 38);
  g.lineTo(84, 57);
  g.moveTo(93, 38);
  g.lineTo(104, 57);
  g.stroke();
  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  t->anisotropy = 4;
  return t;
}

/** "Signal kommt" in white on black. */
TexturePtr requestText() {
  const Canvas c(128, 48);
  const Ctx2D g = c.getContext2D();
  g.fillStyle("#101010");
  g.fillRect(0, 0, 128, 48);
  g.fillStyle("#ffffff");
  g.font("bold 19px Arial, sans-serif");
  g.textAlign("center");
  g.textBaseline("middle");
  g.fillText("Signal", 64, 15);
  g.fillText("kommt", 64, 35);
  TexturePtr t = canvasTexture(c);
  t->srgb = true;
  return t;
}

/** A quad facing −z, showing the part u0…u1 of a texture. */
GeometryPtr quad(double w, double h, double u0, double u1) {
  GeometryPtr g = planeGeometry(w, h);
  const AttrPtr uv = g->getAttribute("uv");
  for (size_t i = 0; i < uv->count(); i++) uv->setX(i, uv->getX(i) < 0.5 ? u0 : u1);
  // (PlaneGeometry faces +z: turned round)
  g->rotateY(PI);
  return g;
}

const Color RED(1, 0.16, 0.1);
const Color GREEN(0.25, 1, 0.5);
const Color OFF(0.13, 0.13, 0.13);
const Color WHITE(1, 0.95, 0.85);

}  // namespace

PedLightRenderer::PedLightRenderer()
    : figureTex_(figures()),
      requestTex_(requestText()),
      figureMat_(basic({.map = figureTex_, .fog = true, .polygonOffset = true, .polygonOffsetFactor = -2, .polygonOffsetUnits = -4})),
      requestMat_(basic({.map = requestTex_, .fog = true, .polygonOffset = true, .polygonOffsetFactor = -2, .polygonOffsetUnits = -4})),
      housingMat_(lambert({.color = Color(0x1d2022)})),
      boxMat_(lambert({.color = Color(0xe8b800)})) {
  group->name = "pedestrian lights";
}

void PedLightRenderer::rebuild(const std::vector<PedPole>& poles) {
  for (const auto& m : meshes_) {
    group->remove(m);
    m->geometry->dispose();
    m->dispose();
  }
  meshes_.clear();
  refs_.clear();
  buckets_.clear();
  poles_ = poles;
  const int n = static_cast<int>(poles.size());
  shown_.assign(poles.size(), -1);
  asked_.assign(poles.size(), -1);
  if (n == 0) {
    red_ = green_ = lamp_ = nullptr;
    return;
  }
  const auto bare = [](const GeometryPtr& g) {
    GeometryPtr k = g->index ? g->toNonIndexed() : g;
    k->deleteAttribute("uv");
    return k;
  };
  // For dense city networks (n > 64, e.g. Kassel with 1,400+ pedestrian poles), bucket into 500 m
  // distance- and frustum-culled cells with compact 6-sided poles/buttons and no thin-pole shadows.
  // Keep small scenes (n <= 64) on the exact 5-mesh layout expected by unit tests.
  const bool dense = n > 64;
  const int poleSegs = dense ? 6 : 8;
  const int btnSegs = dense ? 6 : 12;
  // pole and head (the head turned to face across the road is placed by the instance; the pole is round)
  const GeometryPtr housing = mergeGeometries({bare(cylinderGeometry(0.045, 0.05, HEAD_Y + 0.35, poleSegs, 1, true)->translate(0, (HEAD_Y + 0.35) / 2, 0).shared_from_this()),
                                               bare(boxGeometry(0.26, 0.62, 0.17)->translate(0, HEAD_Y, 0.05).shared_from_this())},
                                              false);
  housing->computeVertexNormals();
  // the box with its button, on the pole (turned by its own instance)
  const GeometryPtr box = mergeGeometries({bare(boxGeometry(0.13, 0.26, 0.1)->translate(0, BOX_Y, -0.09).shared_from_this()),
                                           bare(cylinderGeometry(0.03, 0.03, 0.02, btnSegs)->rotateX(PI / 2).translate(0, BOX_Y - 0.06, -0.145).shared_from_this())},
                                          false);
  box->computeVertexNormals();
  const GeometryPtr redGeo = quad(0.2, 0.2, 0, 0.5)->translate(0, HEAD_Y + 0.15, -0.039).shared_from_this();
  const GeometryPtr greenGeo = quad(0.2, 0.2, 0.5, 1)->translate(0, HEAD_Y - 0.15, -0.039).shared_from_this();
  const GeometryPtr lampGeo = quad(0.1, 0.0375, 0, 1)->translate(0, BOX_Y + 0.07, -0.144).shared_from_this();

  refs_.resize(poles.size());
  red_ = green_ = lamp_ = nullptr;

  auto buildBucket = [&](const std::vector<size_t>& indices, bool cull) {
    const int cnt = static_cast<int>(indices.size());
    double sumX = 0.0, sumZ = 0.0;
    for (size_t idx : indices) {
      sumX += poles[idx].x;
      sumZ += poles[idx].z;
    }
    const double anchorX = std::round((sumX / cnt) / 500.0) * 500.0;
    const double anchorZ = std::round((sumZ / cnt) / 500.0) * 500.0;
    const auto mk = [this, anchorX, anchorZ, cull](const GeometryPtr& geo, const MaterialPtr& mat, int count) {
      auto m = make<InstancedMesh>(geo, mat, count);
      m->position.set(anchorX, 0.0, anchorZ);
      m->updateMatrix();
      m->frustumCulled = cull;
      meshes_.push_back(m);
      group->add(m);
      return m;
    };
    const auto housingMesh = mk(housing, housingMat_, cnt);
    const auto boxMesh = mk(box, boxMat_, cnt);
    const auto red = mk(redGeo, figureMat_, cnt);
    const auto green = mk(greenGeo, figureMat_, cnt);
    const auto lamp = mk(lampGeo, requestMat_, cnt);
    if (!red_) {
      red_ = red;
      green_ = green;
      lamp_ = lamp;
    }
    housingMesh->castShadow = !dense;
    Matrix4 m4;
    Quaternion q;
    const Vector3 up(0, 1, 0);
    const Vector3 one(1, 1, 1);
    Vector3 at;
    const int bucketId = cull ? static_cast<int>(buckets_.size()) : -1;
    double cx = 0.0, cz = 0.0;
    for (int i = 0; i < cnt; i++) {
      const size_t pi = indices[static_cast<size_t>(i)];
      const PedPole& p = poles[pi];
      cx += p.x;
      cz += p.z;
      at.set(p.x - anchorX, p.y, p.z - anchorZ);
      q.setFromAxisAngle(up, p.yaw);
      Matrix4 mHousing;
      mHousing.compose(at, q, one);
      housingMesh->setMatrixAt(i, mHousing);
      red->setMatrixAt(i, mHousing);
      green->setMatrixAt(i, mHousing);
      red->setColorAt(i, OFF);
      green->setColorAt(i, OFF);
      q.setFromAxisAngle(up, p.boxYaw);
      m4.compose(at, q, one);
      boxMesh->setMatrixAt(i, m4);
      lamp->setMatrixAt(i, m4);
      lamp->setColorAt(i, OFF);
      refs_[pi] = PoleRef{housingMesh, boxMesh, red, green, lamp, i, bucketId, false, mHousing, m4};
    }
    for (const auto& m : {housingMesh, boxMesh, red, green, lamp}) {
      m->instanceMatrix->needsUpdate();
      if (cull) m->computeBoundingSphere();
    }
    if (cull) {
      cx /= cnt;
      cz /= cnt;
      double rMax = 4.0;
      for (size_t pi : indices) {
        const double d = std::hypot(poles[pi].x - cx, poles[pi].z - cz) + 4.0;
        if (d > rMax) rMax = d;
      }
      buckets_.push_back(Bucket{cx, cz, rMax, {housingMesh, boxMesh, red, green, lamp}, indices, true});
    }
  };

  if (!dense) {
    std::vector<size_t> all(poles.size());
    for (size_t i = 0; i < poles.size(); i++) all[i] = i;
    buildBucket(all, false);
  } else {
    constexpr double CELL = 500.0;
    std::map<std::pair<int, int>, std::vector<size_t>> cells;
    for (size_t i = 0; i < poles.size(); i++) {
      const int gx = static_cast<int>(std::floor(poles[i].x / CELL));
      const int gz = static_cast<int>(std::floor(poles[i].z / CELL));
      cells[{gx, gz}].push_back(i);
    }
    for (const auto& [cell, list] : cells) buildBucket(list, true);
  }
}

void PedLightRenderer::update(SignalSystem& signals, double camX, double camZ) {
  if (refs_.empty()) return;
  if (!buckets_.empty() && std::isfinite(camX) && std::isfinite(camZ)) {
    constexpr double MAX_DIST = 420.0;
    for (Bucket& b : buckets_) {
      const double dx = b.cx - camX;
      const double dz = b.cz - camZ;
      const double lim = MAX_DIST + b.radius;
      const bool vis = (dx * dx + dz * dz) <= lim * lim;
      if (vis != b.visible) {
        b.visible = vis;
        for (const auto& m : b.meshes)
          if (m) m->visible = vis;
        if (vis) {
          for (size_t pi : b.poleIndices) {
            shown_[pi] = -1;
            asked_[pi] = -1;
          }
        }
      }
    }
  }
  dirtyColors_.clear();
  for (size_t i = 0; i < poles_.size(); i++) {
    const PoleRef& r = refs_[i];
    if (r.bucket >= 0 && !buckets_[static_cast<size_t>(r.bucket)].visible) continue;
    const PedPole& p = poles_[i];
    const std::string st = signals.pedestrian(p.controller, p.group);
    const int8_t v = st == "green" ? 1 : st == "red" ? 0 : 2;
    if (v != shown_[i]) {
      shown_[i] = v;
      r.red->setColorAt(r.idx, v == 0 ? RED : OFF);
      r.green->setColorAt(r.idx, v == 1 ? GREEN : OFF);
      dirtyColors_.push_back(r.red);
      dirtyColors_.push_back(r.green);
    }
    const int8_t a = signals.requested(p.controller) && st == "red" ? 1 : 0;
    if (a != asked_[i]) {
      asked_[i] = a;
      r.lamp->setColorAt(r.idx, a ? WHITE : OFF);
      dirtyColors_.push_back(r.lamp);
    }
  }
  if (!dirtyColors_.empty()) {
    std::sort(dirtyColors_.begin(), dirtyColors_.end());
    dirtyColors_.erase(std::unique(dirtyColors_.begin(), dirtyColors_.end()), dirtyColors_.end());
    for (const auto& m : dirtyColors_)
      if (m && m->instanceColor) m->instanceColor->needsUpdate();
  }
}

void PedLightRenderer::dispose() {
  rebuild({});
  figureTex_->dispose();
  requestTex_->dispose();
  figureMat_->dispose();
  requestMat_->dispose();
  housingMat_->dispose();
  boxMat_->dispose();
}

bool PedLightRenderer::hidePoleNear(double x, double z, double maxDist) {
  double bestD2 = maxDist * maxDist;
  size_t bestIdx = poles_.size();
  for (size_t i = 0; i < poles_.size() && i < refs_.size(); ++i) {
    if (refs_[i].hidden) continue;
    const double dx = poles_[i].x - x;
    const double dz = poles_[i].z - z;
    const double d2 = dx * dx + dz * dz;
    if (d2 <= bestD2) {
      bestD2 = d2;
      bestIdx = i;
    }
  }
  if (bestIdx >= poles_.size()) return false;
  PoleRef& r = refs_[bestIdx];
  r.hidden = true;
  const Matrix4 zero = Matrix4().makeScale(0, 0, 0);
  for (const auto& m : {r.housing, r.box, r.red, r.green, r.lamp}) {
    if (m) {
      m->setMatrixAt(r.idx, zero);
      m->instanceMatrix->needsUpdate();
    }
  }
  return true;
}

void PedLightRenderer::restoreHiddenPoles() {
  for (PoleRef& r : refs_) {
    if (!r.hidden) continue;
    r.hidden = false;
    if (r.housing) {
      r.housing->setMatrixAt(r.idx, r.savedHousing);
      r.housing->instanceMatrix->needsUpdate();
    }
    if (r.red) {
      r.red->setMatrixAt(r.idx, r.savedHousing);
      r.red->instanceMatrix->needsUpdate();
    }
    if (r.green) {
      r.green->setMatrixAt(r.idx, r.savedHousing);
      r.green->instanceMatrix->needsUpdate();
    }
    if (r.box) {
      r.box->setMatrixAt(r.idx, r.savedBox);
      r.box->instanceMatrix->needsUpdate();
    }
    if (r.lamp) {
      r.lamp->setMatrixAt(r.idx, r.savedBox);
      r.lamp->instanceMatrix->needsUpdate();
    }
  }
}

}  // namespace fs
