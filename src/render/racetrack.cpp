// SPDX-License-Identifier: AGPL-3.0-only
#include "render/racetrack.h"

#include <algorithm>
#include <cmath>

#include "core/geom.h"
#include "engine/geometries.h"
#include "render/expvehicle.h"

namespace fs {

namespace {

double rand01(uint32_t& s) {
  s ^= s << 13;
  s ^= s >> 17;
  s ^= s << 5;
  return static_cast<double>(s & 0x00ffffffu) / static_cast<double>(0x01000000u);
}

void pushQuad(std::vector<float>& pos, std::vector<float>& col, std::vector<uint32_t>& idx,
              const Vector3& a, const Vector3& b, const Vector3& c, const Vector3& d,
              float r, float g, float bl) {
  const uint32_t base = static_cast<uint32_t>(pos.size() / 3);
  for (const Vector3& p : {a, b, c, d}) {
    pos.insert(pos.end(), {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)});
    col.insert(col.end(), {r, g, bl});
  }
  idx.insert(idx.end(), {base, base + 2, base + 1, base + 1, base + 2, base + 3});
}

}  // namespace

RaceTrackRenderer::RaceTrackRenderer() { root->name = "racing:nuerburgring"; }

RaceTrackRenderer::~RaceTrackRenderer() { clear(); }

void RaceTrackRenderer::clear() {
  root->clear();
  startLights_.clear();
  botCars_.clear();
  smoke_.clear();
}

void RaceTrackRenderer::build(const RacingSession& session) {
  clear();
  const auto& samples = session.track.samples;
  const size_t M = samples.size();
  if (M < 4) return;

  // 1. Build merged banked asphalt ribbon + curbs + gravel runoff + Karussell concrete inner dish!
  std::vector<float> pos, col;
  std::vector<uint32_t> idx;
  pos.reserve(M * 18 * 3);
  col.reserve(M * 18 * 3);
  idx.reserve(M * 18 * 3);

  auto ptAt = [&](const TrackSample& s, double lat, double yOff = 0.0) -> Vector3 {
    const double hw = s.width * 0.5;
    const double bLat = std::clamp(lat, -hw, hw);
    const double y = s.y + std::sin(s.bankRad) * (bLat + hw * 0.45) + yOff;
    return Vector3(s.x + s.rx * lat, y, s.z + s.rz * lat);
  };

  for (size_t i = 0; i < M; i++) {
    const TrackSample& s0 = samples[i];
    const TrackSample& s1 = samples[(i + 1) % M];
    const double hw0 = s0.width * 0.5, hw1 = s1.width * 0.5;

    // Gravel runoff shoulders
    pushQuad(pos, col, idx, ptAt(s0, -hw0 - 7.5, -0.05), ptAt(s0, -hw0 - 1.1, -0.02), ptAt(s1, -hw1 - 7.5, -0.05), ptAt(s1, -hw1 - 1.1, -0.02), 0.58f, 0.54f, 0.46f);
    pushQuad(pos, col, idx, ptAt(s0, hw0 + 1.1, -0.02), ptAt(s0, hw0 + 7.5, -0.05), ptAt(s1, hw1 + 1.1, -0.02), ptAt(s1, hw1 + 7.5, -0.05), 0.58f, 0.54f, 0.46f);

    // Main racing asphalt (with concrete inner dish on the banked Karussell!)
    if (s0.concreteInner) {
      pushQuad(pos, col, idx, ptAt(s0, -hw0, 0.01), ptAt(s0, -1.2, 0.01), ptAt(s1, -hw1, 0.01), ptAt(s1, -1.2, 0.01), 0.54f, 0.53f, 0.50f);
      pushQuad(pos, col, idx, ptAt(s0, -1.2, 0.01), ptAt(s0, hw0, 0.01), ptAt(s1, -1.2, 0.01), ptAt(s1, hw1, 0.01), 0.21f, 0.22f, 0.24f);
    } else {
      const float shade = (i % 2 == 0) ? 0.20f : 0.215f;
      pushQuad(pos, col, idx, ptAt(s0, -hw0, 0.01), ptAt(s0, hw0, 0.01), ptAt(s1, -hw1, 0.01), ptAt(s1, hw1, 0.01), shade, shade + 0.01f, shade + 0.02f);
    }

    // White track-edge lines
    pushQuad(pos, col, idx, ptAt(s0, -hw0, 0.025), ptAt(s0, -hw0 + 0.24, 0.025), ptAt(s1, -hw1, 0.025), ptAt(s1, -hw1 + 0.24, 0.025), 0.92f, 0.92f, 0.92f);
    pushQuad(pos, col, idx, ptAt(s0, hw0 - 0.24, 0.025), ptAt(s0, hw0, 0.025), ptAt(s1, hw1 - 0.24, 0.025), ptAt(s1, hw1, 0.025), 0.92f, 0.92f, 0.92f);

    // Iconic alternating Red & White Apex Curbs
    const bool red = (i % 2 == 0);
    if (s0.curbLeft || s0.clipZone) {
      pushQuad(pos, col, idx, ptAt(s0, -hw0 - 1.05, 0.04), ptAt(s0, -hw0, 0.03), ptAt(s1, -hw1 - 1.05, 0.04), ptAt(s1, -hw1, 0.03),
               red ? 0.85f : 0.94f, red ? 0.14f : 0.94f, red ? 0.14f : 0.94f);
    }
    if (s0.curbRight || s0.clipZone) {
      pushQuad(pos, col, idx, ptAt(s0, hw0, 0.03), ptAt(s0, hw0 + 1.05, 0.04), ptAt(s1, hw1, 0.03), ptAt(s1, hw1 + 1.05, 0.04),
               red ? 0.85f : 0.94f, red ? 0.14f : 0.94f, red ? 0.14f : 0.94f);
    }

    // Armco crash guardrails along the outer edge of the gravel traps
    pushQuad(pos, col, idx, ptAt(s0, -hw0 - 7.8, 0.15), ptAt(s0, -hw0 - 7.8, 0.95), ptAt(s1, -hw1 - 7.8, 0.15), ptAt(s1, -hw1 - 7.8, 0.95), 0.72f, 0.75f, 0.78f);
    pushQuad(pos, col, idx, ptAt(s0, hw0 + 7.8, 0.15), ptAt(s0, hw0 + 7.8, 0.95), ptAt(s1, hw1 + 7.8, 0.15), ptAt(s1, hw1 + 7.8, 0.95), 0.72f, 0.75f, 0.78f);
  }

  auto trackGeo = make<BufferGeometry>();
  trackGeo->setAttribute("position", attr(std::move(pos), 3));
  trackGeo->setAttribute("color", attr(std::move(col), 3));
  trackGeo->setIndex(idx);
  trackGeo->computeVertexNormals();
  trackGeo->computeBoundingSphere();
  MaterialPtr trackMat = lambert({.color = Color(0xffffff), .vertexColors = true, .side = Side::Double});
  auto trackMesh = make<Mesh>(trackGeo, trackMat);
  trackMesh->name = "racing:asphalt";
  trackMesh->receiveShadow = true;
  root->add(trackMesh);

  // 2. Start / Finish Gantry with 5 live F1/GT start lights + Checkered Start Line + Main Grandstand & Pit Garages!
  const TrackSample sf = session.track.atArc(0.0);
  const double sfYaw = std::atan2(-sf.tx, -sf.tz);
  auto gantry = make<Group>();
  gantry->name = "racing:startGantry";
  gantry->position.set(sf.x, sf.y, sf.z);
  gantry->rotation.y = sfYaw;

  static MaterialPtr trussMat = lambert({.color = Color(0x282c32)});
  static MaterialPtr bannerMat = lambert({.color = Color(0xb81d24)});
  static MaterialPtr whiteMat = lambert({.color = Color(0xf4f4f0)});
  static MaterialPtr standMat = lambert({.color = Color(0x4a525c)});
  const double span = sf.width + 2.4;
  for (const double sx : {-span * 0.5, span * 0.5}) {
    auto colP = make<Mesh>(boxGeometry(0.65, 6.8, 0.65), trussMat);
    colP->position.set(sx, 3.4, 0);
    gantry->add(colP);
  }
  auto beam = make<Mesh>(boxGeometry(span + 0.8, 1.35, 0.9), bannerMat);
  beam->position.set(0, 6.2, 0);
  gantry->add(beam);
  // Checkered start line strip across asphalt
  for (int c = -5; c <= 5; c++) {
    auto sq = make<Mesh>(boxGeometry(1.0, 0.04, 1.2), (c % 2 == 0) ? whiteMat : trussMat);
    sq->position.set(c * 1.05, 0.03, 0);
    gantry->add(sq);
  }
  // 5 Start Lights mounted under gantry facing approaching grid (+Z)
  for (int l = 0; l < 5; l++) {
    MaterialPtr lMat = basic({.color = Color(0x2a1414)});
    auto bulb = make<Mesh>(sphereGeometry(0.24, 10, 8), lMat);
    bulb->position.set((l - 2) * 0.95, 5.2, 0.48);
    gantry->add(bulb);
    startLights_.push_back(bulb);
  }
  // Main Grandstand (left) & Pit Lane Garages (right)
  auto grand = make<Mesh>(boxGeometry(9.0, 8.5, 64.0), standMat);
  grand->position.set(-span * 0.5 - 9.0, 4.25, 16.0);
  grand->castShadow = true;
  auto pit = make<Mesh>(boxGeometry(8.5, 5.2, 58.0), whiteMat);
  pit->position.set(span * 0.5 + 9.0, 2.6, 16.0);
  pit->castShadow = true;
  gantry->add(grand, pit);
  root->add(gantry);

  // 3. Build 3D opponent AI RaceBot cars!
  for (const RaceBot& b : session.bots) {
    auto car = std::make_unique<CarExterior>(b.paintHex);
    car->group->name = "racebot:" + b.name;
    car->group->position.set(b.x, b.y, b.z);
    car->group->rotation.y = b.yaw;
    root->add(car->group);
    botCars_.push_back(std::move(car));
  }
}

void RaceTrackRenderer::update(const RacingSession& session, const Vehicle& v, double dt, double now) {
  (void)now;
  if (!session.active) return;

  // 1. Update 5 F1/GT Start Gantry Lights (1..5 red staging -> green GO!)
  for (size_t i = 0; i < startLights_.size(); i++) {
    if (!startLights_[i] || !startLights_[i]->material) continue;
    if (session.startLightsLit < 0) {
      startLights_[i]->material->color.setHex(0x22e848);  // GREEN GO!
    } else if (static_cast<int>(i) < session.startLightsLit) {
      startLights_[i]->material->color.setHex(0xff1e1e);  // LIT RED!
    } else {
      startLights_[i]->material->color.setHex(0x261212);  // OFF
    }
  }

  // 2. Sync AI RaceBot 3D cars (position, heading, steering wheels, brake lights, optional GLB!)
  const bool useExp = expvehicle::enabled();
  for (size_t i = 0; i < session.bots.size() && i < botCars_.size(); i++) {
    const RaceBot& b = session.bots[i];
    CarExterior& c = *botCars_[i];
    c.group->position.set(b.x, b.y, b.z);
    c.group->rotation.set(0, b.yaw, 0, Euler::YXZ);
    const std::vector<double> ws = {b.steer, b.steer, 0, 0};
    const std::vector<double> wsp = {b.wheelSpin, b.wheelSpin, b.wheelSpin, b.wheelSpin};
    const double wr = c.dims.wheelRadius;
    c.setWheels(ws, wsp, {wr, wr, wr, wr});
    c.setLamps({.low = true, .brake = b.braking});
    if (useExp) {
      const bool ok = c.syncExperimental(b.modelId, ModelLod::Mid, b.paintHex);
      if (ok && c.expRig()) {
        c.expRig()->setWheels(ws, wsp);
        c.expRig()->setLamps(true, false, b.braking, false, false, false);
      }
    } else if (c.experimentalActive()) {
      c.syncExperimental("", ModelLod::Mid, b.paintHex);
    }
  }

  // 3. Billowing white tire smoke plumes during drifts!
  const double h = std::clamp(dt, 0.0, 0.1);
  if (session.drift.smokeIntensity > 0.12) {
    smokeAccum_ += h * (16.0 * session.drift.smokeIntensity);
    static GeometryPtr puffGeo = sphereGeometry(0.22, 8, 6);
    while (smokeAccum_ >= 1.0 && smoke_.size() < 70) {
      smokeAccum_ -= 1.0;
      for (const int wi : {2, 3}) {
        const WheelState& wh = v.wheels[static_cast<size_t>(wi)];
        if (!wh.contact) continue;
        MaterialPtr mat = lambert({.color = Color(0xe8eef4), .transparent = true, .opacity = 0.55, .depthWrite = false});
        auto m = make<Mesh>(puffGeo, mat);
        m->position.set(wh.hx, wh.hy - v.spec.wheelRadius + 0.14, wh.hz);
        SmokePuff sp;
        sp.mesh = m;
        sp.vel.set((rand01(rng_) - 0.5) * 1.4, 0.85 + rand01(rng_) * 0.9, (rand01(rng_) - 0.5) * 1.4);
        sp.life = 1.2 + rand01(rng_) * 0.7;
        sp.maxLife = sp.life;
        root->add(m);
        smoke_.push_back(std::move(sp));
      }
    }
  }
  for (auto it = smoke_.begin(); it != smoke_.end();) {
    it->life -= h;
    if (it->life <= 0.0) {
      root->remove(it->mesh);
      it = smoke_.erase(it);
      continue;
    }
    it->mesh->position.x += it->vel.x * h;
    it->mesh->position.y += it->vel.y * h;
    it->mesh->position.z += it->vel.z * h;
    const double age = 1.0 - it->life / std::max(0.05, it->maxLife);
    const double sc = 1.0 + age * 2.8;
    it->mesh->scale.set(sc, sc, sc);
    if (it->mesh->material) it->mesh->material->opacity = 0.55 * (1.0 - age);
    ++it;
  }
}

}  // namespace fs
