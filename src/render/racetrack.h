// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0 (Pillar 9): 3D Nürburgring GP + Nordschleife circuit renderer (100% GLB + PBR environment):
 *  - Separate UV-mapped PBR track layers: racing asphalt with rubbered-in racing line
 *    and braking zones, Caracciola-Karussell banked concrete slabs with expansion joints,
 *    gravel traps, and 3D beveled red-and-white kerbs;
 *  - Corrugated W-beam ARMCO steel guardrails on galvanized posts every 4 m,
 *    red-and-white tire barriers at key corners, and 150 m / 100 m / 50 m braking boards;
 *  - Continuous Eifel mountain terrain to the horizon and dense instanced forest (380+ conifer
 *    and broadleaf 3D trees in 4 draw calls via InstancedMesh);
 *  - Architectural start complex: NÜRBURGRING truss gantry with 5 hooded F1 start light pods,
 *    tiered covered grandstand with spectator rows, 8-bay pit building, and glass race-control tower;
 *  - AI rivals using real Blender GLBs (passat3bg, golf4, bora, e39, a4) with dynamic LOD
 *    and full 3D orientation following banking roll and longitudinal grade;
 *  - Single-pass soft textured tire-drift smoke (Points).
 */
#pragma once

#include <memory>
#include <vector>

#include "engine/engine.h"
#include "render/car.h"
#include "sim/racing.h"

namespace fs {

class RaceTrackRenderer {
 public:
  const std::shared_ptr<Group> root = make<Group>();

  RaceTrackRenderer();
  ~RaceTrackRenderer();

  /** Optional native Poly Haven cache directory override for real 1K/2K PBR track & Eifel terrain textures. */
  static void setPolyHavenDir(const std::string& dir);

  /** Build the 3D Nürburgring circuit, Eifel hills and forest, grandstand, pit lane, gantry, and AI cars. */
  void build(const RacingSession& session);

  /** Update start lights, 3D transforms/GLB/LOD for AI rivals, and textured drift smoke. */
  void update(const RacingSession& session, const Vehicle& v, double dt, double now);

  void clear();

 private:
  struct SmokeSlot {
    double x = 0, y = 0, z = 0;
    double vx = 0, vy = 0, vz = 0;
    double age = 0.0;
    double life = 1.4;
    double size0 = 0.55;
    double size1 = 2.4;
    double rot = 0.0;
    double rotVel = 0.0;
  };

  void buildTrackLayers(const NuerburgringTrack& track);
  void buildBarriersAndMarkers(const NuerburgringTrack& track);
  void buildEifelTerrainAndForest(const NuerburgringTrack& track);
  void buildStartComplex(const NuerburgringTrack& track);
  void buildSmokePool();
  void updateSmokePool(const RacingSession& session, const Vehicle& v, double dt);

  // Store both upper and lower LEDs for each of the 5 start light pods
  std::vector<std::vector<MaterialPtr>> startLightMats_;
  std::vector<std::unique_ptr<CarExterior>> botCars_;

  static constexpr int MAX_SMOKE = 180;
  std::vector<SmokeSlot> smokePool_;
  int smokeLive_ = 0;
  int smokeNext_ = 0;
  GeometryPtr smokeGeo_;
  AttrPtr smokePos_, smokeSize_, smokeAlpha_, smokeRot_;
  UniformPtr smokeViewH_;
  std::shared_ptr<Points> smokePoints_;
  double smokeAccum_ = 0.0;
  uint32_t rng_ = 0x99b32026u;
};

}  // namespace fs
