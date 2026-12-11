// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 8): Mud / SnowRunner 3D Renderer (100% GLB + PBR environment).
 *  - Live deformable terrain (128x128) with world UVs, PBR texturing
 *    (mud, moss, gravel, granular snow, cracked river ice), normal map,
 *    and dynamic wet sheen boost (Fresnel + specular) inside carved ruts;
 *  - Outer taiga valley skirt extending to the horizon (no drop-off into void);
 *  - Animated river/bog water shader (Fresnel + dual-octave current ripples along
 *    flowX/flowZ, shoreline foam, and 3D ice floes on frozen_river);
 *  - Realistic 3D conifers (textured bark + multi-tier alpha foliage boughs
 *    with soft lighting, 2 draw calls via InstancedMesh), split mossy boulders,
 *    fallen logs, and a 3D corduroy log bridge over OffroadSurface::LogBridge cells;
 *  - Single-pass Points shader for mud, snow, and water spray;
 *  - Real Blender GLB off-road vehicles (offroad_4x4, offroad_6x6, offroad_8x8) via
 *    ExpVehicleRig (8 wheels + 2 steering axles, steering wheel, lights) with procedural fallback
 *    only while streaming or in primitive/low mode.
 */
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "sim/offroad.h"

namespace fs {

class ExpVehicleRig;

class OffroadRenderer {
 public:
  const std::shared_ptr<Group> root = make<Group>();

  OffroadRenderer();
  ~OffroadRenderer();

  /** Build PBR terrain, water, taiga forest, boulders, corduroy log bridge, checkpoints, and winch cable. */
  void build(OffroadSession& session);

  /** Update rutted mud/ice vertices, water shader, spray particles (Points), checkpoints, and winch cable. */
  void update(OffroadSession& session, const Vehicle& v, const std::vector<OffroadSprayEvent>& spray, double dt, double now);

  /**
   * Build a 3D off-road vehicle model (`offroad_4x4`, `offroad_6x6`, `offroad_8x8`).
   * By default loads the real Blender GLB from VehicleStream (with tinting and
   * Y=0 ground alignment), falling back to procedural geometry only when `proceduralOnly = true`
   * or the GLB is unavailable.
   */
  static std::shared_ptr<Group> buildRigVisual(const OffroadRigDef& rig, bool proceduralOnly = false);

  /** Prepare the live drivable off-road vehicle container (ExpVehicleRig + fallback) for gameplay. */
  std::shared_ptr<Group> attachRig(const OffroadRigDef& rig, bool allowGlb);

  /** Synchronize the live ExpVehicleRig each frame (4x4/6x6/8x8 wheels, steering, lighting). */
  void syncRig(const OffroadRigDef& rig, const Vehicle& v, bool allowGlb,
               bool braking = false, bool reverse = false,
               bool lowBeam = true, bool highBeam = false,
               bool blinkL = false, bool blinkR = false);

  /** Release the drivable off-road vehicle container. */
  void detachRig();

  /** Active ExpVehicleRig (or nullptr when the fallback is shown). */
  ExpVehicleRig* activeRig() const;

  /** Save and temporarily hide/detach driving-school CabinCrew (dual controls and instructor). */
  void stashCrewRoot(const std::shared_ptr<Group>& crewRoot, const Vector3& savedEye);
  void restoreCrewRoot(const std::shared_ptr<Group>& hostRoot, Vector3& outEye);
  bool hasSavedEye() const { return hasSavedEye_; }

  void clear();

 private:
  struct SpraySlot {
    double x = 0, y = 0, z = 0;
    double vx = 0, vy = 0, vz = 0;
    double age = 0, life = 0.7;
    double size0 = 0.16, size1 = 0.34;
    float r = 0.25f, g = 0.17f, b = 0.10f;
    float kind = 0.0f;  // 0 = mud clump, 1 = snow plume, 2 = water spray
  };

  void syncTerrainMesh(OffroadTerrain& terrain, bool full);
  void buildHorizonSkirt(const OffroadTerrain& terrain);
  void buildForestAndRocks(const OffroadTerrain& terrain);
  void buildLogBridges(const OffroadTerrain& terrain);
  void buildWater(const OffroadTerrain& terrain);
  void buildSprayPool();
  void updateSprayPool(const std::vector<OffroadSprayEvent>& events, double dt);

  GeometryPtr terrainGeo_;
  std::shared_ptr<Mesh> terrainMesh_;
  std::shared_ptr<Mesh> skirtMesh_;
  std::shared_ptr<Mesh> waterMesh_;
  UniformPtr uWaterTime_;
  UniformPtr uWaterFlow_;
  std::shared_ptr<InstancedMesh> iceFloesMesh_;
  std::vector<Matrix4> iceFloeBase_;
  std::vector<double> iceFloePhase_;
  std::shared_ptr<Group> propsGroup_;
  std::shared_ptr<Group> cpGroup_;
  std::shared_ptr<Mesh> winchCable_;
  std::shared_ptr<Mesh> winchRing_;

  // Unified mud/snow/water particle pool (1 draw call)
  static constexpr int MAX_SPRAY = 256;
  std::vector<SpraySlot> sprayPool_;
  int sprayLive_ = 0;
  int sprayNext_ = 0;
  GeometryPtr sprayGeo_;
  AttrPtr sprayPos_, spraySize_, sprayAlpha_, sprayCol_, sprayKind_;
  UniformPtr sprayViewH_;
  std::shared_ptr<Points> sprayPoints_;

  // Live Blender GLB off-road vehicle (ExpVehicleRig) + temporary fallback
  std::unique_ptr<ExpVehicleRig> rigExp_;
  std::shared_ptr<Group> rigGroup_;
  std::shared_ptr<Group> rigFallback_;
  std::string rigId_;
  bool rigLastAllowGlb_ = true;

  // Driving-school CabinCrew detached during off-road mode and saved driver eye point
  std::shared_ptr<Group> stashedCrew_;
  Vector3 savedEye_{};
  bool hasSavedEye_ = false;

  uint32_t rng_ = 0x7a16a001u;
};

}  // namespace fs
