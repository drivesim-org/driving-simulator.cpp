// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 8): Mud / SnowRunner Off-Road Mode ("Гряземесиво").
 *
 * Extensible off-road simulation engine built cleanly on top of `Vehicle` & `Ground`:
 *  - Off-road fleet (4×4 Expedition Scout, 6×6 Taiga Timber Truck, 8×8 Arctic Recovery Rig)
 *    with extensible `OffroadDriveLayout` ready for future tracked & articulated vehicles;
 *  - Deformable heightfield/voxel-rut terrain (`OffroadTerrain : public Ground`):
 *    live wheel sinkage, persistent mud/snow ruts & displaced berms, bog suction drag,
 *    cracking river ice under axle load, rushing river current & water buoyancy;
 *  - Interactive winch system attaching taut steel cable to nearby trees, boulders & posts;
 *  - 3 dedicated procedural locations (`mud_taiga`, `swamp_crossing`, `frozen_river`) with
 *    checkpoint / cargo-delivery / recovery progression.
 */
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "sim/vehicle/types.h"
#include "sim/vehicle/vehicle.h"

namespace fs {

/** Extensible drivetrain architecture for current 4×4/6×6/8×8 and future tracked/articulated rigs. */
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
};

/**
 * Deformable heightfield-rut ground grid (`GRID_N × GRID_N` cells, `CELL_M` metres each).
 * Implements `Ground` directly so `Vehicle` drives natively on carved mud/snow ruts,
 * bog suction zones, cracking river ice, and submerged riverbeds.
 */
class OffroadTerrain : public Ground {
 public:
  static constexpr int GRID_N = 128;
  static constexpr double CELL_M = 1.5;

  struct Cell {
    float baseH = 0.0f;
    float rutDepth = 0.0f;      // 0 .. 0.68 m carved wheel rut
    float bermH = 0.0f;         // 0 .. 0.24 m displaced mud/snow ridge beside rut
    float waterY = -10.0f;      // water surface elevation (> baseH means submerged)
    float iceIntegrity = 1.0f;  // 1 = intact, < 0.25 = shattered/plunged!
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

  // Dirty rectangle for ultra-fast partial vertex buffer updates
  bool meshDirty = true;
  int dirtyX0 = 0, dirtyZ0 = 0, dirtyX1 = GRID_N - 1, dirtyZ1 = GRID_N - 1;

  OffroadTerrain();

  /** Generate one of the 3 procedural off-road maps centered around `(ox, oy, oz)`. */
  void generate(const std::string& map, double ox, double oy, double oz);

  void sample(double x, double z, double yRef, GroundSample& out) override;

  /** Effective visual/physical surface height at grid cell `(gx, gz)`. */
  double cellSurfaceY(int gx, int gz) const;
  bool inGrid(double x, double z, int& gx, int& gz) const;
  const Cell& cellAt(int gx, int gz) const { return cells[static_cast<size_t>(gz) * GRID_N + static_cast<size_t>(gx)]; }
  Cell& cellAt(int gx, int gz) { return cells[static_cast<size_t>(gz) * GRID_N + static_cast<size_t>(gx)]; }

  /** Carve ruts, crack thin ice, apply bog suction & river buoyancy/current to `v`. */
  void stepVehicleInteraction(Vehicle& v, double dt, double& outMaxRut, double& outWaterDepth, OffroadSurface& outDominantSurf, int& outIceCracks,
                              std::vector<OffroadSprayEvent>* outSpray = nullptr);

  double worldX(int gx) const { return originX + (static_cast<double>(gx) - GRID_N * 0.5) * CELL_M; }
  double worldZ(int gz) const { return originZ + (static_cast<double>(gz) - GRID_N * 0.5) * CELL_M; }

 private:
  void markDirty(int gx, int gz);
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

  void start(const std::string& mapId, const std::string& rig, double ox, double oy, double oz);
  void stop();

  /** Attach winch to the best forward anchor point within range (or detach if attached). Returns true if now attached. */
  bool toggleWinch(const Vehicle& v);

  /** Step deformable terrain, winch pull force, and checkpoint progression. */
  void step(Vehicle& v, bool winchPull, double dt, std::vector<OffroadSprayEvent>* outSpray = nullptr);

  /** Live MudRunner-style HUD status line (`AWD · DIFF · LOW · WINCH · Mud · CP 1/3`). */
  std::string statusLine(const Vehicle& v) const;
};

}  // namespace fs
