// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 8): Mud / SnowRunner Off-Road Mode v2.
 *
 * Next-gen off-road voxel mud & dynamic river ice simulation built cleanly on `Vehicle` & `Ground`:
 *  - Off-road fleet (4x4 Expedition Scout, 6x6 Taiga Timber Truck, 8x8 Arctic Recovery Rig)
 *    with extensible `OffroadDriveLayout` ready for future tracked & articulated vehicles;
 *  - Layered Voxel Columns Deformation Engine (`256x256` active window @ `0.15 m` = `38.4x38.4 m`
 *    centered on the vehicle) backed by persistent sparse `16x16 m` world chunks (LRU cache so
 *    driving away and returning preserves every sculpted rut, berm, central ridge, and tread mark);
 *  - Volume-conserving dual-tire rut sculpting (outer sidewall berms + raised central crown ridge +
 *    forward bow wave + slip-dependent digging + shear compaction + dynamic rut puddle seepage);
 *  - Chassis belly-drag & high-centering physics against the central crown ridge;
 *  - Dynamic Voronoi fracturing 3D buoyant river ice slabs (`12-22 cm` thick) with Archimedes
 *    buoyancy, wheel-induced tipping/submersion, water damping, and river current drift;
 *  - Interactive steel winch attaching to roadside trees, boulders & posts;
 *  - 3 dedicated procedural locations (`mud_taiga`, `swamp_crossing`, `frozen_river`).
 */
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "sim/vehicle/types.h"
#include "sim/vehicle/vehicle.h"

namespace fs {

/** Extensible drivetrain architecture for current 4x4/6x6/8x8 and future tracked/articulated rigs. */
enum class OffroadDriveLayout { Wheeled4x4, Wheeled6x6, Wheeled8x8, Tracked, Articulated };

/** Cell material of the deformable off-road grid. */
enum class OffroadSurface : uint8_t {
  Dirt = 0,
  Mud = 1,
  DeepSwamp = 2,
  DeepSnow = 3,
  RiverBed = 4,
  ThinIce = 5,
  ThickIce = 6,
  LogBridge = 7,
};

struct OffroadRigDef {
  std::string id;       // 'offroad_4x4' | 'offroad_6x6' | 'offroad_8x8'
  std::string name;
  OffroadDriveLayout layout = OffroadDriveLayout::Wheeled4x4;
  int axles = 2;
  double winchForceN = 28000.0;
  double snorkelHeight = 1.65;
  int paintHex = 0x4b5c3e;
  VehicleSpec spec;
};

const std::vector<OffroadRigDef>& offroadRigs();
const OffroadRigDef* findOffroadRig(const std::string& id);
const std::vector<std::string>& offroadMaps();

struct WinchAnchor {
  double x = 0, y = 0, z = 0;
  std::string kind = "tree";  // 'tree' | 'boulder' | 'post' | 'wreck'
};

struct OffroadSprayEvent {
  double x = 0, y = 0, z = 0;
  double vx = 0, vy = 0, vz = 0;
  OffroadSurface surface = OffroadSurface::Mud;
  float wheelOmega = 0.0f;
  float sinkage = 0.0f;
  bool isClod = false;  // true = 3D volumetric mud/snow clod chunk; false = mist/water spray
};

/** Single 15 cm layered voxel column inside the active near-field deformation window. */
struct VoxelColumn {
  float hardpanH = 0.0f;       // Rigid sub-base elevation (m)
  float mudThickness = 0.0f;   // Soft deformable mud/clay/bog/snow thickness (m)
  float baseThickness = 0.0f;  // Baseline deformable thickness before sculpting (m)
  float waterFill = 0.0f;      // Pooled water depth inside carved rut (m)
  float compaction = 0.0f;     // 0..1 progressive shear hardening
  float treadStamp = 0.0f;     // 0..1 directional tire lug chevron imprint
  float treadAngle = 0.0f;     // Tire travel heading (rad)
  OffroadSurface surface = OffroadSurface::Dirt;
  uint8_t dirty = 0;           // Non-zero when sculpted/modified relative to procedural baseline

  float surfaceY() const { return hardpanH + mudThickness; }
  float rutDepth() const { return baseThickness > mudThickness ? (baseThickness - mudThickness) : 0.0f; }
  float bermLift() const { return mudThickness > baseThickness ? (mudThickness - baseThickness) : 0.0f; }
};

/** Compact persistent cell stored inside sparse 16x16 m world chunks. */
struct VoxelChunkCell {
  float mudThickness = 0.0f;
  float waterFill = 0.0f;
  float compaction = 0.0f;
  float treadStamp = 0.0f;
  float treadAngle = 0.0f;
  uint8_t modified = 0;
};

/** Persistent ~16x16 m sparse world chunk preserving every sculpted rut in an LRU cache. */
struct VoxelChunk {
  int cx = 0;
  int cz = 0;
  uint64_t lastUsedTick = 0;
  std::vector<VoxelChunkCell> cells;
};

/** Dynamically fractured 3D Voronoi/radial polygonal river ice slab with rigid-body buoyancy. */
struct FracturedIceSlab {
  uint32_t id = 0;
  double cx = 0.0, cz = 0.0;        // Current world XZ center
  double anchorX = 0.0, anchorZ = 0.0;  // Original fracture pocket center (bounds drift)
  double y = 0.0;                   // Center elevation (m)
  double vy = 0.0;                  // Vertical velocity (m/s)
  double vx = 0.0, vz = 0.0;        // Horizontal drift velocity (m/s)
  double pitch = 0.0, roll = 0.0, yaw = 0.0;
  double vPitch = 0.0, vRoll = 0.0, vYaw = 0.0;
  double thickness = 0.16;          // 0.12 .. 0.22 m thick extruded ice slab
  double radius = 0.90;             // Bounding polygon radius (m)
  double area = 1.80;               // Polygon planform area (m^2)
  double waterY = -0.18;            // Local river water surface elevation (m)
  float flowX = 0.0f, flowZ = 0.0f; // Local river current vector (m/s)
  std::array<std::array<float, 2>, 8> poly{};  // Local CCW convex Voronoi polygon vertices (XZ)
  int polyCount = 6;
  bool submerged = false;
  double age = 0.0;
};

/**
 * Deformable terrain engine combining:
 *  - Coarse outer valley heightfield (`GRID_N x GRID_N` @ `CELL_M = 1.5 m`),
 *  - Sliding `256x256` active Layered Voxel Column grid (`0.15 m` = `38.4 x 38.4 m`) backed by
 *    persistent sparse `16x16 m` world chunks (`CHUNK_CELLS = 107`, `16.05 m`),
 *  - Dynamic Voronoi fractured 3D buoyant ice slabs on `frozen_river`.
 *
 * Implements `Ground` directly so `Vehicle` drives natively on high-resolution 15 cm mud ruts,
 * raised central ridges, extruded side berms, bog suction zones, and cracking river ice.
 */
class OffroadTerrain : public Ground {
 public:
  static constexpr int GRID_N = 128;
  static constexpr double CELL_M = 1.5;

  static constexpr int VOXEL_N = 256;
  static constexpr double VOXEL_CELL_M = 0.15;
  static constexpr int CHUNK_CELLS = 107;  // 107 * 0.15 m = 16.05 m (~16x16 m world chunk)
  static constexpr size_t MAX_CACHED_CHUNKS = 64;
  static constexpr size_t MAX_ICE_SLABS = 72;

  struct Cell {
    float baseH = 0.0f;
    float rutDepth = 0.0f;      // 0 .. 0.68 m coarse rut summary
    float bermH = 0.0f;         // 0 .. 0.28 m coarse berm summary
    float waterY = -10.0f;      // water surface elevation (> baseH means submerged)
    float iceIntegrity = 1.0f;  // 1 = intact, < 0.25 = shattered/plunged
    float flowX = 0.0f;
    float flowZ = 0.0f;
    OffroadSurface surface = OffroadSurface::Dirt;
  };

  double originX = 0.0;
  double originY = 0.0;
  double originZ = 0.0;
  std::string mapId = "mud_taiga";
  std::vector<Cell> cells;
  std::vector<WinchAnchor> anchors;
  std::vector<std::array<double, 3>> checkpoints;
  double spawnX = 0.0, spawnY = 0.0, spawnZ = 0.0, spawnYaw = 0.0;

  // Coarse terrain dirty rectangle
  bool meshDirty = true;
  int dirtyX0 = 0, dirtyZ0 = 0, dirtyX1 = GRID_N - 1, dirtyZ1 = GRID_N - 1;

  // Active 256x256 sliding high-resolution voxel column grid (15 cm)
  int voxelOriginIx = 0;
  int voxelOriginIz = 0;
  bool voxelReady = false;
  bool voxelDirty = true;
  bool voxelFullDirty = true;
  uint64_t voxelWindowVersion = 0;
  int voxelDirtyX0 = 0, voxelDirtyZ0 = 0, voxelDirtyX1 = VOXEL_N - 1, voxelDirtyZ1 = VOXEL_N - 1;
  std::vector<VoxelColumn> voxelCols;
  std::unordered_map<int64_t, VoxelChunk> voxelChunks;

  // Dynamic Voronoi fractured 3D river ice slabs
  std::vector<FracturedIceSlab> iceSlabs;
  bool iceSlabsDirty = false;

  // Live belly-drag & high-centering telemetry from last step
  double lastBellyPenetration = 0.0;
  double lastBellyDragN = 0.0;
  bool lastHighCentered = false;
  std::array<float, 4> lastWheelSinkage{0.0f, 0.0f, 0.0f, 0.0f};
  std::array<float, 4> lastWheelMudCoat{0.0f, 0.0f, 0.0f, 0.0f};
  float lastBodyMudCoat = 0.0f;

  OffroadTerrain();

  /** Generate one of the 3 procedural off-road maps centered around `(ox, oy, oz)`. */
  void generate(const std::string& map, double ox, double oy, double oz);

  void sample(double x, double z, double yRef, GroundSample& out) override;

  /** Effective visual/physical surface height at coarse grid cell `(gx, gz)`. */
  double cellSurfaceY(int gx, int gz) const;
  /** Bilinearly interpolated coarse terrain surface height at world `(x, z)`. */
  double coarseSurfaceY(double x, double z) const;
  bool inGrid(double x, double z, int& gx, int& gz) const;
  const Cell& cellAt(int gx, int gz) const { return cells[static_cast<size_t>(gz) * GRID_N + static_cast<size_t>(gx)]; }
  Cell& cellAt(int gx, int gz) { return cells[static_cast<size_t>(gz) * GRID_N + static_cast<size_t>(gx)]; }

  // High-resolution 15 cm voxel accessors
  void recenterVoxelWindow(double wx, double wz, bool force = false);
  void flushActiveVoxelsToChunks();
  bool inVoxelGrid(double wx, double wz, int& lx, int& lz) const;
  bool inVoxelGlobal(int ix, int iz, int& lx, int& lz) const;
  const VoxelColumn& voxelAt(int lx, int lz) const { return voxelCols[static_cast<size_t>(lz) * VOXEL_N + static_cast<size_t>(lx)]; }
  VoxelColumn& voxelAt(int lx, int lz) { return voxelCols[static_cast<size_t>(lz) * VOXEL_N + static_cast<size_t>(lx)]; }
  double voxelWorldX(int lx) const { return static_cast<double>(voxelOriginIx + lx) * VOXEL_CELL_M; }
  double voxelWorldZ(int lz) const { return static_cast<double>(voxelOriginIz + lz) * VOXEL_CELL_M; }
  /** Sample high-res voxel column at world `(wx, wz)`; returns false if outside active window. */
  bool sampleVoxelAt(double wx, double wz, VoxelColumn& out) const;
  /** Bilinearly interpolated voxel surface height at world `(wx, wz)` (falls back to coarse terrain). */
  double voxelSurfaceY(double wx, double wz) const;
  /** Compute total deformable mud volume (m^3) within world box `[x0, x1] x [z0, z1]` inside active grid. */
  double mudVolumeInBox(double x0, double z0, double x1, double z1) const;

  /** Sculpt a single wheel pass with strict volume conservation (berms + central crown + bow wave). */
  double sculptWheelPatch(double wx, double wz, double fwdX, double fwdZ, double sideOutX, double sideOutZ,
                          double tireHalfW, double tireHalfL, double digAmount, double slip, double dt,
                          bool allowWaterSeepage, double* outMaxRut = nullptr);

  /** Fracture thin/overloaded ice around `(wx, wz)` into 3D interlocking Voronoi polygonal ice slabs. */
  int fractureIceZone(double wx, double wz, double radius = 3.6);
  /** Step rigid-body buoyancy, tilt, water damping, and vehicle interaction for all fractured ice slabs. */
  void stepIceSlabs(Vehicle& v, double dt, std::vector<OffroadSprayEvent>* outSpray = nullptr);

  /** Carve 15 cm voxel ruts, evaluate belly-drag, crack/simulate river ice, apply bog suction & buoyancy. */
  void stepVehicleInteraction(Vehicle& v, double dt, double& outMaxRut, double& outWaterDepth, OffroadSurface& outDominantSurf, int& outIceCracks,
                              std::vector<OffroadSprayEvent>* outSpray = nullptr);

  double worldX(int gx) const { return originX + (static_cast<double>(gx) - GRID_N * 0.5) * CELL_M; }
  double worldZ(int gz) const { return originZ + (static_cast<double>(gz) - GRID_N * 0.5) * CELL_M; }
  /** Trail centerline local X offset at local Z `zl` (for smooth continuous visual & prop placement). */
  double trailCenterX(double zl) const;
  /** Smooth continuous `[0, 1]` organic mud-track weight at world `(wx, wz)` (eliminates coarse grid seams). */
  float trailMudWeight(double wx, double wz) const;

 private:
  void markDirty(int gx, int gz);
  void markVoxelDirty(int lx, int lz);
  void generateBaselineColumn(int ix, int iz, VoxelColumn& out) const;
  void saveColumnToChunk(int ix, int iz, const VoxelColumn& col);
  void applyChunkOverlay(int ix, int iz, VoxelColumn& col);
  void evictOldChunks();
  double seepageTableY(double wx, double wz, const VoxelColumn& col, double coarseWaterY) const;
  void applyBellyDrag(Vehicle& v, double dt);

  std::vector<VoxelColumn> voxelScratch_;
  uint64_t chunkClock_ = 1;
  uint32_t nextSlabId_ = 1;
};

struct WinchState {
  bool attached = false;
  WinchAnchor anchor;
  double cableLength = 0.0;
  double maxRange = 26.0;
  double maxForceN = 32000.0;
  double currentTensionN = 0.0;
};

/** Complete playable Off-Road session controller (terrain + winch + checkpoints + telemetry). */
class OffroadSession {
 public:
  bool active = false;
  std::string rigId = "offroad_4x4";
  OffroadTerrain terrain;
  WinchState winch;
  size_t nextCheckpoint = 0;
  bool missionComplete = false;
  double maxRutDepth = 0.0;
  double currentWaterDepth = 0.0;
  OffroadSurface dominantSurface = OffroadSurface::Dirt;
  int iceCracksTotal = 0;
  double bellyDragN = 0.0;
  bool highCentered = false;
  std::array<float, 4> wheelCoating{0.0f, 0.0f, 0.0f, 0.0f};
  float bodyCoating = 0.0f;

  void start(const std::string& mapId, const std::string& rig, double ox, double oy, double oz);
  void stop();

  /** Attach winch to the best forward anchor point within range (or detach if attached). Returns true if now attached. */
  bool toggleWinch(const Vehicle& v);

  /** Step deformable voxel terrain, buoyant ice slabs, winch pull force, and checkpoint progression. */
  void step(Vehicle& v, bool winchPull, double dt, std::vector<OffroadSprayEvent>* outSpray = nullptr);

  /** Live MudRunner-style HUD status line (`AWD · DIFF · LOW · WINCH · Mud · CP 1/3`). */
  std::string statusLine(const Vehicle& v) const;
};

}  // namespace fs
