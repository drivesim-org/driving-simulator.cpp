// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 7): Vehicle internals rig + BeamNG/Wreckfest-grade soft-body destruction:
 *  - Under-panel mechanical internals (front/rear crash beams, longitudinal chassis rails /
 *    лонжероны, radiator core + spinning electric fan, engine block & ancillaries, coolant &
 *    washer fluid reservoirs, 4 corner McPherson struts & lower A-arm wishbones) exposed when
 *    panels crumple or tear away;
 *  - Localized per-instance soft-body vertex crumpling on BOTH procedural CarExterior shells
 *    and experimental 3D Blender GLB bodies (safely clones shared BufferGeometries, caches
 *    rest-pose vertices for instant KeyT repair, adds metallic buckling creases & roof cave-in,
 *    and recomputes vertex normals for realistic crumpled highlights);
 *  - Detached tumbling rigid-body panels (bumpers, hood, fenders, doors, snapped wheels);
 *  - Shattered windscreen crack overlay + glass shard bursts, impact metal sparks, under-hood
 *    overheat steam/smoke plumes, and leaking coolant/oil fluid puddles!
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "sim/vehicle/health.h"

namespace fs {

class PlayerCar;
class VehicleModel;

class VehicleDamageRig {
 public:
  /** World-space FX group (tumbling detached parts, sparks, steam/smoke, glass shards, fluid puddles). */
  const std::shared_ptr<Group> worldGroup = make<Group>();

  VehicleDamageRig();
  ~VehicleDamageRig();
  VehicleDamageRig(const VehicleDamageRig&) = delete;
  VehicleDamageRig& operator=(const VehicleDamageRig&) = delete;

  /** Attach under-panel internals & windscreen crack overlay to `model` (called on vehicle spawn/change). */
  void attachTo(VehicleModel* model, double length = 4.68, double width = 1.76, double height = 1.46);

  /** Apply a localized impact: crumple vertices, spawn sparks/glass/detached panels & update internals. */
  void onImpact(const LocalImpact& imp, const VehicleHealth& health, const Vector3& carWorldPos, const Quaternion& carWorldQuat, const Vector3& carVel, int paintHex = 0xf4f4f0);

  /** Update spinning radiator fan, steam/smoke plumes, sparks, tumbling debris, puddles, and bent/detached wheels. */
  void step(const VehicleHealth& health, const Vector3& carWorldPos, const Quaternion& carWorldQuat, double dt, double now, const std::function<double(double, double)>& heightAt = nullptr);

  /** Restore pristine factory mesh vertices, clear debris/puddles/cracks, reattach wheels (called on KeyT repair!). */
  void repair();

  /** Diagnostic metrics for tests & Crash-Test telemetry. */
  size_t deformedMeshCount() const { return tracks_.size(); }
  size_t activeDebrisCount() const { return debris_.size(); }
  size_t activePuddleCount() const { return puddles_.size(); }
  double totalVertexDisplacement() const { return totalDisp_; }

 private:
  struct MeshTrack {
    std::weak_ptr<Mesh> mesh;
    GeometryPtr geom;
    AttrPtr restPos;
    AttrPtr restNor;
    Matrix4 toRoot;  // transform from mesh local space into VehicleModel::root local space
    Matrix4 fromRoot;
  };
  struct DebrisPiece {
    std::shared_ptr<Group> obj;
    Vector3 vel;
    Vector3 angVel;
    double radius = 0.25;
    double life = 18.0;
  };
  struct Particle {
    std::shared_ptr<Mesh> mesh;
    Vector3 vel;
    double life = 1.0;
    double maxLife = 1.0;
    bool gravity = true;
    double grow = 0.0;
  };

  void buildInternals();
  void captureDeformableMeshes();
  void spawnDebris(const std::string& partName, const Vector3& localPos, const Vector3& dims, int colorHex, const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse);
  void spawnWheelDebris(int corner, const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel);
  void spawnSparks(const Vector3& worldPt, const Vector3& worldNormal, int count);
  void spawnGlassShards(const Vector3& worldPt, const Vector3& carVel, int count);
  void spawnFluidPuddle(const Vector3& worldPt, int colorHex, double radius, double groundY);

  VehicleModel* target_ = nullptr;
  double length_ = 4.68;
  double width_ = 1.76;
  double height_ = 1.46;
  std::shared_ptr<Group> internals_;
  std::shared_ptr<Group> fanBlade_;
  std::shared_ptr<Mesh> crackOverlay_;
  MaterialPtr crackMat_;

  std::vector<MeshTrack> tracks_;
  std::vector<DebrisPiece> debris_;
  std::vector<Particle> particles_;
  std::vector<std::shared_ptr<Mesh>> puddles_;
  std::array<bool, 10> detachedFlags_{};  // 0:frontBumper, 1:rearBumper, 2:hood, 3:fenderL, 4:fenderR, 5:doorL, 6:doorR, 7..10? (wheels handled via detachedWheels_)
  std::array<bool, 4> detachedWheels_{false, false, false, false};
  double steamAccum_ = 0.0;
  double puddleAccum_ = 0.0;
  double totalDisp_ = 0.0;
  uint32_t rng_ = 0x51a7c0deu;
};

}  // namespace fs
