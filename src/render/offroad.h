// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 8): Mud / SnowRunner 3D Renderer v2 (100% Poly Haven PBR + CC0 3D Forest + Voxel Clipmap).
 *  - Dense near-field vertex-displaced clipmap mesh (`0..25 m` @ `15 cm`, ~36k tris, 1 draw call)
 *    displaced directly by `hardpanH + mudThickness`, seamlessly skirted/morphed into the outer
 *    `1.5 m` terrain with crisp finite-difference normals and directional chevron tire lug imprints;
 *  - Dynamic reflective rut puddle / water layer (`waterFill > 0.015 m`, 1 draw call) with darkened
 *    wet capillary mud rim, animated micro-ripples, and sky Fresnel specular reflection;
 *  - Real Poly Haven 1K/2K PBR diffuse + normal (`nor_gl`) + roughness (`rough`) maps
 *    (`forrest_ground_01`, `gravel_road`, `coast_land_rocks_01`, `moss_wood`, `grass_ground`) via
 *    `patch::Assets` / `AssetModels` (`phworld` / `look`) and local PBR cache;
 *  - Real CC0 3D European forest (`tree_conifer`, `tree_birch`, `tree_broadleaf`, `shrub_european`
 *    GLBs from `game_assets/`), GPU-instanced with scale/yaw variation and wrap-lit foliage;
 *  - 3D volumetric mud/snow clods (`InstancedMesh` pool of 224 irregular chunks flung tangentially
 *    off spinning tires with ballistic arc, 3D tumble, and ground splat) + fine mist/water spray;
 *  - Progressive per-wheel & lower-body mud/snow coating on the GLB off-road vehicle;
 *  - Dynamic 3D extruded Voronoi fractured river ice slabs (`12-22 cm` thick, crystalline pale-blue
 *    fractured sidewalls) driven by live rigid-body buoyancy, tilting, and river current drift.
 */
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "physics/offroad.h"

namespace fs {

class ExpVehicleRig;

class OffroadRenderer {
 public:
  const std::shared_ptr<Group> root = make<Group>();

  OffroadRenderer();
  ~OffroadRenderer();

  /** Optional local directory containing Poly Haven 1K/2K PBR maps (`*_diffuse_1k.jpg`, `*_nor_gl_1k.jpg`, `*_rough_1k.jpg`). */
  static void setPbrTextureDir(std::string dir);
  static const std::string& pbrTextureDir();

  /** Build PBR outer terrain, near-field 15 cm clipmap, rut puddles, water, Voronoi ice, CC0 forest, boulders, log bridges, clods & winch. */
  void build(OffroadSession& session);

  /** Update 15 cm clipmap, reflective rut puddles, Voronoi buoyant ice slabs, 3D clods, spray, checkpoints, and winch cable. */
  void update(OffroadSession& session, const Vehicle& v, const std::vector<OffroadSprayEvent>& spray, double dt, double now);

  /**
   * Build a 3D off-road vehicle model (`offroad_4x4`, `offroad_6x6`, `offroad_8x8`).
   * Loads the real Blender GLB from VehicleStream (with tinting and Y=0 ground alignment),
   * falling back to procedural geometry only when `proceduralOnly = true` or GLB is unavailable.
   */
  static std::shared_ptr<Group> buildRigVisual(const OffroadRigDef& rig, bool proceduralOnly = false);

  /** Apply progressive mud/snow coating (`0..1`) onto tires, wheels, and lower chassis of a rig visual. */
  static void applyRigCoating(Object3D& rigRoot, float wheelCoat, float bodyCoat, bool snowy);

  /** Prepare the live drivable off-road vehicle container (ExpVehicleRig + fallback) for gameplay. */
  std::shared_ptr<Group> attachRig(const OffroadRigDef& rig, bool allowGlb);

  /** Synchronize the live ExpVehicleRig each frame (4x4/6x6/8x8 wheels, steering, lighting, mud coating). */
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

  /** Current near-field clipmap triangle count (for telemetry & tests). */
  size_t clipmapTriangles() const { return clipmapTriCount_; }
  /** Current active 3D clod count (for telemetry & tests). */
  int activeClods() const { return clodLive_; }
  /** Current active 2D water wading wake / bow-foam count (for telemetry & tests). */
  int activeWakes() const { return wakeLive_; }
  /** Total live animatable roadside saplings built from `WinchAnchor::isSapling`. */
  int saplingVisualCount() const { return static_cast<int>(saplings_.size()); }
  /** Count of visually uprooted & tipped saplings with exposed root balls. */
  int uprootedSaplingVisuals() const;
  /** Count of placed Timber Loading Bay / Sawmill / Outpost delivery props. */
  int deliveryStationPropCount() const { return deliveryPropCount_; }

  void clear();

 private:
  struct SpraySlot {
    double x = 0, y = 0, z = 0;
    double vx = 0, vy = 0, vz = 0;
    double age = 0, life = 0.7;
    double size0 = 0.16, size1 = 0.34;
    float r = 0.25f, g = 0.17f, b = 0.10f;
    float kind = 0.0f;  // 0 = mud spray, 1 = snow plume, 2 = water splash
  };

  struct ClodSlot {
    double x = 0, y = 0, z = 0;
    double vx = 0, vy = 0, vz = 0;
    double rx = 0, ry = 0, rz = 0;
    double vrx = 0, vry = 0, vrz = 0;
    double sx = 0.06, sy = 0.05, sz = 0.07;
    double age = 0.0, life = 1.4;
    bool splatted = false;
    Color tint{0.35, 0.24, 0.14};
  };

  struct ClipVertex {
    int dx = 0;
    int dz = 0;
    float morph = 0.0f;  // 0 = pure 15 cm voxel, 1 = smoothly morphed into outer coarse 1.5 m terrain
  };

  struct CoatedMat {
    MaterialPtr mat;
    Color baseColor{1, 1, 1};
    double baseShininess = 24.0;
    bool isTire = false;
  };

  struct SaplingVisual {
    size_t anchorIndex = 0;
    std::shared_ptr<Group> pivot;
    std::shared_ptr<Mesh> rootBall;
    double baseX = 0.0, baseY = 0.0, baseZ = 0.0;
    double baseYaw = 0.0;
    double height = 4.2;
    double pullDirX = 0.0, pullDirZ = 1.0;
    double fallProgress = 0.0;  // 0 = standing/bending, 1 = tipped onto mud with exposed root ball
  };

  struct WakeSlot {
    double x = 0.0, y = 0.0, z = 0.0;
    double dirX = 0.0, dirZ = -1.0;
    double age = 0.0, life = 1.4;
    double r0 = 0.55, r1 = 2.60;
    float kind = 0.0f;  // 0 = concentric tire ripple ring, 1 = directional V-wake bow foam
    float intensity = 1.0f;
  };

  void syncTerrainMesh(OffroadTerrain& terrain, bool full);
  void buildClipmap(OffroadTerrain& terrain);
  void syncClipmap(OffroadTerrain& terrain, double focusX, double focusZ, bool force);
  void buildHorizonSkirt(const OffroadTerrain& terrain);
  void buildForestAndRocks(const OffroadTerrain& terrain);
  void buildDeliveryStations(const OffroadTerrain& terrain);
  void buildLogBridges(const OffroadTerrain& terrain);
  void buildWater(const OffroadTerrain& terrain);
  void buildWakePool(bool snowy);
  void updateWakePool(const OffroadSession& session, const Vehicle& v, double dt, double now);
  void buildWinchVisuals();
  void updateWinchVisuals(const OffroadSession& session, const Vehicle& v, double now);
  void updateSaplings(const OffroadSession& session, const Vehicle& v, double dt, double now);
  void buildFracturedIce(double waterY);
  void syncFracturedIce(OffroadTerrain& terrain);
  void buildClodPool(bool snowy);
  void updateClodPool(const OffroadTerrain& terrain, const std::vector<OffroadSprayEvent>& events, double dt);
  void buildSprayPool();
  void updateSprayPool(const std::vector<OffroadSprayEvent>& events, double dt);
  void updateRigCoating(float wheelCoat, float bodyCoat, bool snowy);

  // Outer 1.5 m terrain + horizon skirt
  GeometryPtr terrainGeo_;
  std::shared_ptr<Mesh> terrainMesh_;
  UniformPtr uClipCenter_;
  UniformPtr uClipInnerR_;
  std::shared_ptr<Mesh> skirtMesh_;

  // Dense near-field 15 cm vertex-displaced clipmap (1 draw call) + dynamic rut puddle layer (1 draw call)
  static constexpr int CLIP_RAD = 76;  // 152x152 disk @ 0.15 m = 22.8 m diameter (~36k tris)
  std::vector<ClipVertex> clipVerts_;
  std::vector<int> clipGridToVert_;  // (2*CLIP_RAD+1)^2 -> vertex index or -1
  std::vector<uint32_t> clipBaseQuads_;  // 4 vertex indices per quad inside disk
  GeometryPtr clipGeo_;
  std::shared_ptr<Mesh> clipMesh_;
  size_t clipmapTriCount_ = 0;
  int clipCenterIx_ = 0;
  int clipCenterIz_ = 0;
  bool clipCenterInit_ = false;
  uint64_t clipSeenWindowVer_ = 0;

  GeometryPtr rutPuddleGeo_;
  std::shared_ptr<Mesh> rutPuddleMesh_;
  AttrPtr puddlePos_;
  AttrPtr puddleFill_;
  std::vector<uint32_t> puddleIdxBuf_;
  UniformPtr uPuddleTime_;

  // River / bog water + dynamic 3D extruded Voronoi fractured ice slabs
  std::shared_ptr<Mesh> waterMesh_;
  UniformPtr uWaterTime_;
  UniformPtr uWaterFlow_;
  UniformPtr uIceWaterY_;
  GeometryPtr fracturedIceGeo_;
  std::shared_ptr<Mesh> fracturedIceMesh_;
  std::shared_ptr<InstancedMesh> iceFloesMesh_;
  std::vector<Matrix4> iceFloeBase_;
  std::vector<double> iceFloePhase_;

  std::shared_ptr<Group> propsGroup_;
  std::shared_ptr<Group> saplingGroup_;
  std::vector<SaplingVisual> saplings_;
  std::shared_ptr<Group> stationGroup_;
  int deliveryPropCount_ = 0;
  std::shared_ptr<Group> cpGroup_;

  // Multi-segment 3D catenary steel winch cable + active choker ring + reachable target preview ring
  static constexpr int WINCH_SEGS = 16;
  static constexpr int WINCH_SIDES = 6;
  GeometryPtr winchCableGeo_;
  std::shared_ptr<Mesh> winchCable_;
  std::shared_ptr<Mesh> winchRing_;
  MaterialPtr winchRingMat_;
  std::shared_ptr<Mesh> winchPreviewRing_;
  std::shared_ptr<Mesh> winchHookMarker_;

  // Dynamic 2D water wading V-wake bow waves & concentric tire ripple rings (1 draw call)
  static constexpr int MAX_WAKES = 96;
  std::vector<WakeSlot> wakePool_;
  int wakeLive_ = 0;
  int wakeNext_ = 0;
  double wakeSpawnAccum_ = 0.0;
  GeometryPtr wakeGeo_;
  std::shared_ptr<Mesh> wakeMesh_;
  UniformPtr uWakeTime_;

  // 3D volumetric flung mud/snow clod pool (1 draw call, InstancedMesh)
  static constexpr int MAX_CLODS = 224;
  std::vector<ClodSlot> clodPool_;
  int clodLive_ = 0;
  int clodNext_ = 0;
  std::shared_ptr<InstancedMesh> clodMesh_;

  // Fine mist/water/snow spray pool (1 draw call, Points)
  static constexpr int MAX_SPRAY = 256;
  std::vector<SpraySlot> sprayPool_;
  int sprayLive_ = 0;
  int sprayNext_ = 0;
  GeometryPtr sprayGeo_;
  AttrPtr sprayPos_, spraySize_, sprayAlpha_, sprayCol_, sprayKind_;
  UniformPtr sprayViewH_;
  std::shared_ptr<Points> sprayPoints_;

  // Live Blender GLB off-road vehicle (ExpVehicleRig) + temporary fallback + progressive coating
  std::unique_ptr<ExpVehicleRig> rigExp_;
  std::shared_ptr<Group> rigGroup_;
  std::shared_ptr<Group> rigFallback_;
  std::string rigId_;
  bool rigLastAllowGlb_ = true;
  uint64_t coatedBuildId_ = 0;
  std::vector<CoatedMat> rigCoatedMats_;
  float lastWheelCoat_ = 0.0f;
  float lastBodyCoat_ = 0.0f;
  bool lastCoatSnowy_ = false;
  double lastChassisTwistRad_ = 0.0;
  double lastTireSquish_ = 0.0;

  // Driving-school CabinCrew detached during off-road mode and saved driver eye point
  std::shared_ptr<Group> stashedCrew_;
  Vector3 savedEye_{};
  bool hasSavedEye_ = false;

  uint32_t rng_ = 0x7a16a001u;
};

}  // namespace fs
