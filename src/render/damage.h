// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 7): Under-hood mechanics and realistic soft-body deformation (BeamNG / Wreckfest):
 *  - Internal structural frame (front/rear crash beams, frame rails, radiator +
 *    spinning electric fan, McPherson struts and lower control arms; for procedural cars —
 *    engine block and reservoirs; for GLBs with their own Engine_* — no duplicate boxes or z-fighting);
 *  - Local soft-body vertex crumpling on procedural and Blender GLB bodies tracking
 *    `expRig->buildId()`, with automatic recapture on LOD switches and damage reapplication,
 *    plus scraped paint and bare-metal vertex colors when deformation > 0.04 m;
 *  - Real detachment of crumpled GLB panels (`hood`, `door_fl`, `door_fr`, `door_rl`, `door_rr`, `trunk`)
 *    and wheels via `cloneDetachedPart()` / `setPartDetached()` / `setWheelDamage()`;
 *  - Upgraded VFX: additive velocity-stretched sparks, soft textured
 *    steam/smoke clouds (billboard Sprite), organic glossy coolant/oil puddles, and `addFluidSpill()`.
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "sim/vehicle/health.h"

namespace fs {

class ExpVehicleRig;
class PlayerCar;
class VehicleModel;

class VehicleDamageRig {
 public:
  /** World-space VFX container (detached parts, sparks, steam/smoke, glass shards, puddles). */
  const std::shared_ptr<Group> worldGroup = make<Group>();

  VehicleDamageRig();
  ~VehicleDamageRig();
  VehicleDamageRig(const VehicleDamageRig&) = delete;
  VehicleDamageRig& operator=(const VehicleDamageRig&) = delete;

  /** Attach the structural frame and glass crack layer to the vehicle model `model`. */
  void attachTo(VehicleModel* model, double length = 4.68, double width = 1.76, double height = 1.46);

  /** Attach directly to an arbitrary group and `ExpVehicleRig` (e.g., an oncoming crash-test vehicle). */
  void attachToGroup(const std::shared_ptr<Group>& rootGroup, ExpVehicleRig* expRig = nullptr,
                     double length = 4.68, double width = 1.76, double height = 1.46);

  /** Apply a local impact: crumple mesh, scrape paint, emit sparks/glass, and detach panels/wheels. */
  void onImpact(const LocalImpact& imp, const VehicleHealth& health, const Vector3& carWorldPos,
                const Quaternion& carWorldQuat, const Vector3& carVel, int paintHex = 0xf4f4f0);

  /** Simulation step: fan, steam/smoke, sparks, debris, puddles, wheel sync, and GLB LOD switches. */
  void step(const VehicleHealth& health, const Vector3& carWorldPos, const Quaternion& carWorldQuat,
            double dt, double now, const std::function<double(double, double)>& heightAt = nullptr);

  /** Instant fluid spill (splashes + organic glossy puddles), e.g. when hitting crash-test barrels. */
  void addFluidSpill(const Vector3& worldPt, int colorHex = 0x1e6040, double radius = 0.0, double groundY = -1e9);

  /** Full restoration of geometry, paint, detached panels, and wheels (triggered by key T). */
  void repair();

  /** Diagnostic metrics for tests and crash-test telemetry. */
  size_t deformedMeshCount() const { return tracks_.size(); }
  size_t activeDebrisCount() const { return debris_.size(); }
  size_t activePuddleCount() const { return puddles_.size(); }
  double totalVertexDisplacement() const { return totalDisp_; }

 private:
  enum class ParticleKind { Spark, Glass, Smoke, Splash };

  struct MeshTrack {
    std::weak_ptr<Mesh> mesh;
    GeometryPtr geom;
    AttrPtr restPos;
    AttrPtr restNor;
    AttrPtr restCol;
    bool hadOrigColor = false;
    bool scuffReady = false;
    bool allowScuff = true;
    MaterialPtr origMat;
    std::vector<MaterialPtr> origMats;
    Matrix4 toRoot;    // transform from mesh-local space to vehicle-root local space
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
    ObjectPtr obj;
    MaterialPtr mat;
    ParticleKind kind = ParticleKind::Spark;
    Vector3 vel;
    double life = 1.0;
    double maxLife = 1.0;
    double baseScale = 1.0;
    double grow = 0.0;
    double baseOpacity = 1.0;
    double spin = 0.0;
    bool gravity = true;
  };

  ExpVehicleRig* resolveExpRig() const;
  void syncTargetRig();
  void clearTracks();
  void buildInternals();
  void captureDeformableMeshes();
  void applyDeformation(const LocalImpact& imp);
  bool tryDetachGlbPart(const std::string& glbPart, const Vector3& fallbackLocalPos, const Vector3& carPos,
                        const Quaternion& carQuat, const Vector3& carVel, double impulse);
  void spawnDebris(const std::string& partName, const Vector3& localPos, const Vector3& dims, int colorHex,
                   const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse);
  void spawnTrimFragments(const std::string& tag, const Vector3& localPos, int colorHex, int count,
                          const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel, double impulse);
  void spawnWheelDebris(int corner, const Vector3& carPos, const Quaternion& carQuat, const Vector3& carVel);
  void spawnSparks(const Vector3& worldPt, const Vector3& worldNormal, int count);
  void spawnGlassShards(const Vector3& worldPt, const Vector3& carVel, int count);
  void spawnFluidSplash(const Vector3& worldPt, int colorHex, int count);
  void spawnFluidPuddle(const Vector3& worldPt, int colorHex, double radius, double groundY);

  VehicleModel* target_ = nullptr;
  std::weak_ptr<Group> targetRoot_;
  ExpVehicleRig* explicitExpRig_ = nullptr;
  uint64_t lastExpBuildId_ = 0;
  bool lastExpActive_ = false;
  bool hasGlbEngine_ = false;

  double length_ = 4.68;
  double width_ = 1.76;
  double height_ = 1.46;
  double zFront_ = -2.34;
  double zRear_ = 2.34;

  std::shared_ptr<Group> internals_;
  std::shared_ptr<Group> fanBlade_;
  std::shared_ptr<Mesh> crackOverlay_;
  MaterialPtr crackMat_;

  std::vector<MeshTrack> tracks_;
  std::vector<LocalImpact> impactHistory_;
  std::vector<DebrisPiece> debris_;
  std::vector<Particle> particles_;
  std::vector<std::shared_ptr<Mesh>> puddles_;
  // 0:frontBumper, 1:rearBumper, 2:hood, 3:fenderL, 4:fenderR, 5:doorFL, 6:doorFR, 7:trunk, 8:doorRL, 9:doorRR
  std::array<bool, 10> detachedFlags_{};
  std::array<bool, 4> detachedWheels_{false, false, false, false};
  double steamAccum_ = 0.0;
  double puddleAccum_ = 0.0;
  double totalDisp_ = 0.0;
  uint32_t rng_ = 0x51a7c0deu;
};

}  // namespace fs
