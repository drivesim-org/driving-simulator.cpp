// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 8): Mud / SnowRunner 3D Renderer.
 *  - Live deformable terrain mesh (dynamic vertices + vertex colors updating mud ruts,
 *    snow trenches, displaced berms, and fractured ice sheets in real time);
 *  - Animated translucent river water & cracking ice visual plates;
 *  - Roadside pine trees, boulders, corduroy log bridge, and glowing checkpoint beacons;
 *  - Taut 3D steel winch cable & anchor highlight ring;
 *  - Dynamic mud clods, snow plumes & river splash spray particles;
 *  - Off-road 4×4 / 6×6 / 8×8 expedition rig visual overlay (snorkel, roof rack, winch bumper,
 *    mud tires, extra rear axles on 6×6/8×8).
 */
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "sim/offroad.h"

namespace fs {

class OffroadRenderer {
 public:
  const std::shared_ptr<Group> root = make<Group>();

  OffroadRenderer();
  ~OffroadRenderer();

  /** Build the deformable terrain mesh, water plane, trees/boulders, checkpoints & winch cable for `session`. */
  void build(OffroadSession& session);

  /** Sync dirty terrain rut/ice vertices, winch cable geometry, water ripples, checkpoint beacons & spray particles. */
  void update(OffroadSession& session, const Vehicle& v, const std::vector<OffroadSprayEvent>& spray, double dt, double now);

  /** Build a dedicated 3D off-road expedition vehicle mesh group (4x4 / 6x6 / 8x8) mounted on a holder. */
  static std::shared_ptr<Group> buildRigVisual(const OffroadRigDef& rig);

  void clear();

 private:
  struct SprayParticle {
    std::shared_ptr<Mesh> mesh;
    Vector3 vel;
    double life = 0.8;
  };

  void syncTerrainMesh(OffroadTerrain& terrain, bool full);

  GeometryPtr terrainGeo_;
  std::shared_ptr<Mesh> terrainMesh_;
  std::shared_ptr<Mesh> waterMesh_;
  std::shared_ptr<Group> propsGroup_;
  std::shared_ptr<Group> cpGroup_;
  std::shared_ptr<Mesh> winchCable_;
  std::shared_ptr<Mesh> winchRing_;
  std::vector<SprayParticle> spray_;
  uint32_t rng_ = 0x7a16a001u;
};

}  // namespace fs
