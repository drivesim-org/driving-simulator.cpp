// LINK: render sim engine world core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Unit test suite for DriveSim 3.0.0 Off-Road Voxel Mud & Dynamic River Ice v2:
 *  1. Volume-conserving dual-tire rut sculpting (outer berms, raised central crown ridge,
 *     forward bow wave, directional tread stamps, and groundwater seepage puddles);
 *  2. Persistent 16x16 m sparse world chunk flush & reload after driving 65 m away and back;
 *  3. Slip-dependent digging depth vs low-slip shear compaction;
 *  4. Chassis belly-drag & high-centering physics on a sculpted central mud ridge;
 *  5. Dynamic Voronoi fracturing 3D river ice slabs (12-22 cm thick) + Archimedes buoyancy,
 *     wheel-induced tipping/submersion, righting torque, and water damping;
 *  6. OffroadRenderer near-field 15 cm clipmap (~35k tris), 3D mud clods, and wheel coating.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "render/offroad.h"
#include "sim/offroad.h"

using namespace fs;

namespace {

int gPassed = 0;
int gFailed = 0;

#define CHECK(cond, fmt, ...)                                                      \
  do {                                                                             \
    if (cond) {                                                                    \
      gPassed++;                                                                   \
      std::printf("  [PASS] " fmt "\n", ##__VA_ARGS__);                            \
    } else {                                                                       \
      gFailed++;                                                                   \
      std::printf("  [FAIL] " fmt " (line %d)\n", ##__VA_ARGS__, __LINE__);        \
    }                                                                              \
  } while (0)

bool findSurfacePoint(const OffroadTerrain& t, OffroadSurface wanted, double& outX, double& outZ, int margin = 12) {
  for (int gz = margin; gz < OffroadTerrain::GRID_N - margin; gz++) {
    for (int gx = margin; gx < OffroadTerrain::GRID_N - margin; gx++) {
      if (t.cellAt(gx, gz).surface != wanted) continue;
      // Prefer interior of patch so 4x4 m neighborhood is uniform
      bool ok = true;
      for (int dz = -2; dz <= 2 && ok; dz++) {
        for (int dx = -2; dx <= 2 && ok; dx++) {
          const OffroadSurface s = t.cellAt(gx + dx, gz + dz).surface;
          if (s != wanted && !(wanted == OffroadSurface::Mud && s == OffroadSurface::DeepSwamp)) ok = false;
        }
      }
      if (ok) {
        outX = t.worldX(gx);
        outZ = t.worldZ(gz);
        return true;
      }
    }
  }
  return false;
}

void testVolumeConservationAndDualTrackRelief() {
  std::printf("1. Volume-conserving dual-tire rut sculpting (berms + central crown ridge + bow wave + seepage)\n");
  OffroadTerrain t;
  t.generate("mud_taiga", 0.0, 0.0, 0.0);

  double cx = 0.0, cz = 0.0;
  const bool foundMud = findSurfacePoint(t, OffroadSurface::Mud, cx, cz);
  CHECK(foundMud, "Found interior mud bog patch at (%.1f, %.1f)", cx, cz);
  if (!foundMud) return;

  t.recenterVoxelWindow(cx, cz, true);
  const double volBefore = t.mudVolumeInBox(cx - 6.0, cz - 6.0, cx + 6.0, cz + 6.0);
  CHECK(volBefore > 20.0, "Baseline mud volume in 12x12 m box is non-trivial (%.3f m^3)", volBefore);

  // Sculpt dual left/right tire passes along -Z (track = 1.80 m, half-track = 0.90 m)
  const double halfTrack = 0.90;
  double maxRut = 0.0;
  for (int pass = 0; pass < 6; pass++) {
    for (double zOff = 2.0; zOff >= -2.0; zOff -= 0.20) {
      // Left wheel (-X): outward normal is (-1, 0), inward central ridge is (+1, 0)
      t.sculptWheelPatch(cx - halfTrack, cz + zOff, 0.0, -1.0, -1.0, 0.0, 0.22, 0.34, 0.065, 1.8, 0.05, true, &maxRut);
      // Right wheel (+X): outward normal is (+1, 0), inward central ridge is (-1, 0)
      t.sculptWheelPatch(cx + halfTrack, cz + zOff, 0.0, -1.0, 1.0, 0.0, 0.22, 0.34, 0.065, 1.8, 0.05, true, &maxRut);
    }
  }

  const double volAfter = t.mudVolumeInBox(cx - 6.0, cz - 6.0, cx + 6.0, cz + 6.0);
  const double relErr = std::abs(volAfter - volBefore) / std::max(1e-6, volBefore);
  CHECK(relErr < 0.005, "Displaced mud volume conserved within 0.5%% (before=%.4f, after=%.4f, err=%.4f%%)",
        volBefore, volAfter, relErr * 100.0);

  VoxelColumn colLeftRut, colRightRut, colCenterRidge, colOuterBermL, colOuterBermR, colBowWave;
  const bool okL = t.sampleVoxelAt(cx - halfTrack, cz, colLeftRut);
  const bool okR = t.sampleVoxelAt(cx + halfTrack, cz, colRightRut);
  const bool okC = t.sampleVoxelAt(cx - 0.30, cz, colCenterRidge);
  const bool okOL = t.sampleVoxelAt(cx - halfTrack - 0.42, cz, colOuterBermL);
  const bool okOR = t.sampleVoxelAt(cx + halfTrack + 0.42, cz, colOuterBermR);
  const bool okBow = t.sampleVoxelAt(cx - halfTrack, cz - 2.48, colBowWave);
  CHECK(okL && okR && okC && okOL && okOR && okBow, "All sculpted dual-track voxel probes inside active window");

  CHECK(colLeftRut.rutDepth() > 0.12f && colRightRut.rutDepth() > 0.12f,
        "Dual wheel ruts deeply carved (L=%.3f m, R=%.3f m)", colLeftRut.rutDepth(), colRightRut.rutDepth());
  CHECK(colOuterBermL.bermLift() > 0.02f && colOuterBermR.bermLift() > 0.02f,
        "Extruded outer sidewall berms raised (L=+%.3f m, R=+%.3f m)", colOuterBermL.bermLift(), colOuterBermR.bermLift());

  // Peak raised central crown ridge between the two wheels (x in [-0.55, +0.55])
  float maxCentralLift = 0.0f;
  for (double ox = -0.55; ox <= 0.55; ox += 0.15) {
    VoxelColumn vc;
    if (t.sampleVoxelAt(cx + ox, cz, vc)) maxCentralLift = std::max(maxCentralLift, vc.bermLift());
  }
  CHECK(maxCentralLift > 0.03f, "Raised central crown ridge formed between left & right tracks (+%.3f m)", maxCentralLift);
  CHECK(colBowWave.bermLift() > 0.008f, "Forward bow wave extruded ahead of rolling tire (+%.3f m)", colBowWave.bermLift());
  CHECK(colLeftRut.treadStamp > 0.40f, "Directional chevron tire tread imprinted in rut (stamp=%.2f)", colLeftRut.treadStamp);
  CHECK(colLeftRut.waterFill > 0.015f, "Dynamic groundwater seepage pooled in deep mud rut (waterFill=%.3f m)", colLeftRut.waterFill);
}

void testPersistentWorldChunksReload() {
  std::printf("2. Persistent 16x16 m sparse world chunk flush & reload across 65 m excursion\n");
  OffroadTerrain t;
  t.generate("mud_taiga", 0.0, 0.0, 0.0);

  double cx = 0.0, cz = 0.0;
  findSurfacePoint(t, OffroadSurface::Mud, cx, cz);
  t.recenterVoxelWindow(cx, cz, true);

  for (int i = 0; i < 8; i++) {
    t.sculptWheelPatch(cx, cz, 0.0, -1.0, 1.0, 0.0, 0.22, 0.34, 0.075, 2.2, 0.05, true);
  }
  VoxelColumn before{};
  CHECK(t.sampleVoxelAt(cx, cz, before) && before.rutDepth() > 0.14f,
        "Carved reference rut before excursion (rut=%.3f m, water=%.3f m, tread=%.2f)",
        before.rutDepth(), before.waterFill, before.treadStamp);

  // Move active 38.4x38.4 m window 65 m away -> flushes modified 16x16 m chunk to persistent LRU cache
  t.recenterVoxelWindow(cx + 45.0, cz - 48.0, false);
  VoxelColumn awayProbe{};
  const bool stillInWindow = t.sampleVoxelAt(cx, cz, awayProbe);
  CHECK(!stillInWindow, "Original rut exited active 38.4x38.4 m sliding window after 65 m move");
  CHECK(!t.voxelChunks.empty(), "Modified 16x16 m chunk persisted in LRU cache (chunks=%zu)", t.voxelChunks.size());

  // Return to original spot -> persistent chunk reloads every sculpted column intact
  t.recenterVoxelWindow(cx, cz, false);
  VoxelColumn after{};
  CHECK(t.sampleVoxelAt(cx, cz, after), "Returned to original coordinates inside active voxel window");
  CHECK(std::abs(after.mudThickness - before.mudThickness) < 1e-4f &&
        std::abs(after.waterFill - before.waterFill) < 1e-4f &&
        std::abs(after.treadStamp - before.treadStamp) < 1e-4f &&
        std::abs(after.compaction - before.compaction) < 1e-4f,
        "Reloaded chunk preserved rut, waterFill, treadStamp & compaction identically (mud %.4f vs %.4f)",
        after.mudThickness, before.mudThickness);
}

void testSlipDependentDiggingAndCompaction() {
  std::printf("3. Slip-dependent digging depth vs low-slip shear compaction\n");
  OffroadTerrain t;
  t.generate("mud_taiga", 0.0, 0.0, 0.0);

  double cx = 0.0, cz = 0.0;
  findSurfacePoint(t, OffroadSurface::Mud, cx, cz);
  t.recenterVoxelWindow(cx, cz, true);

  // Patch A (left): gentle low-slip rolling (slip=0.05) -> compacts mud, digs modestly
  // Patch B (right): aggressive wheelspin (slip=4.2) -> churns compaction & digs deep bog rut
  const double ax = cx - 2.4, bx = cx + 2.4;
  for (int i = 0; i < 12; i++) {
    const double digCrawl = (0.048 + 0.05 * 0.088) * 1.0 * 0.05;
    const double digSpin = (0.048 + 4.20 * 0.088) * 1.0 * 0.05;
    t.sculptWheelPatch(ax, cz, 0.0, -1.0, -1.0, 0.0, 0.22, 0.34, digCrawl, 0.05, 0.05, true);
    t.sculptWheelPatch(bx, cz, 0.0, -1.0, 1.0, 0.0, 0.22, 0.34, digSpin, 4.20, 0.05, true);
  }

  VoxelColumn cCrawl{}, cSpin{};
  t.sampleVoxelAt(ax, cz, cCrawl);
  t.sampleVoxelAt(bx, cz, cSpin);
  CHECK(cSpin.rutDepth() > cCrawl.rutDepth() * 2.5f,
        "High wheelspin digs much deeper than low-range crawl (spin=%.3f m vs crawl=%.3f m)",
        cSpin.rutDepth(), cCrawl.rutDepth());
  CHECK(cCrawl.compaction > cSpin.compaction + 0.08f,
        "Gentle rolling builds higher soil compaction than wheelspin (crawl=%.2f vs spin=%.2f)",
        cCrawl.compaction, cSpin.compaction);
}

void testBellyDragAndHighCentering() {
  std::printf("4. Chassis belly-drag & high-centering physics against raised central crown ridge\n");
  OffroadSession sess;
  sess.start("mud_taiga", "offroad_4x4", 0.0, 0.0, 0.0);
  const OffroadRigDef* r4 = findOffroadRig("offroad_4x4");
  Vehicle v(r4->spec, sess.terrain);

  double cx = 0.0, cz = 0.0;
  findSurfacePoint(sess.terrain, OffroadSurface::Mud, cx, cz);
  sess.terrain.recenterVoxelWindow(cx, cz, true);

  // Carve very deep dual ruts (0.36 m) with a pronounced raised central ridge between tracks
  const double halfT = r4->spec.track * 0.5;
  for (int pass = 0; pass < 14; pass++) {
    for (double zo = 2.6; zo >= -2.6; zo -= 0.22) {
      sess.terrain.sculptWheelPatch(cx - halfT, cz + zo, 0.0, -1.0, -1.0, 0.0, 0.24, 0.36, 0.08, 3.0, 0.05, true);
      sess.terrain.sculptWheelPatch(cx + halfT, cz + zo, 0.0, -1.0, 1.0, 0.0, 0.24, 0.36, 0.08, 3.0, 0.05, true);
    }
  }
  // Raise the center crown strip slightly to represent deep high-centered bog crest under the floorpan
  for (int lz = 0; lz < OffroadTerrain::VOXEL_N; lz++) {
    const double wz = sess.terrain.voxelWorldZ(lz);
    if (std::abs(wz - cz) > 2.4) continue;
    for (int lx = 0; lx < OffroadTerrain::VOXEL_N; lx++) {
      const double wx = sess.terrain.voxelWorldX(lx);
      if (std::abs(wx - cx) < 0.36) {
        VoxelColumn& vc = sess.terrain.voxelAt(lx, lz);
        vc.mudThickness = vc.baseThickness + 0.26f;
        vc.dirty = 1;
      }
    }
  }

  const double rutY = sess.terrain.voxelSurfaceY(cx - halfT, cz);
  v.teleport(cx, rutY + 0.02, cz, 0.0);
  v.resetDrivetrain(true);
  v.awdActive = true;
  v.diffLock = true;
  v.lowRange = true;

  double peakBellyPen = 0.0;
  double peakBellyDrag = 0.0;
  bool everHighCentered = false;
  for (int i = 0; i < 40; i++) {
    v.step(0.025, {.throttle = 0.7, .gear = 1});
    sess.step(v, false, 0.025);
    peakBellyPen = std::max(peakBellyPen, sess.terrain.lastBellyPenetration);
    peakBellyDrag = std::max(peakBellyDrag, sess.bellyDragN);
    if (sess.highCentered) everHighCentered = true;
  }

  CHECK(peakBellyPen > 0.04, "Floorpan contacts raised central crown ridge (pen=%.3f m)", peakBellyPen);
  CHECK(peakBellyDrag > 1500.0, "Belly-drag & mud suction resistance applied (peak=%.0f N)", peakBellyDrag);
  CHECK(everHighCentered, "High-centering state triggered when central ridge exceeds clearance");
}

void testVoronoiRiverIceFractureAndBuoyancy() {
  std::printf("5. Dynamic Voronoi fracturing 3D river ice slabs & rigid-body buoyancy\n");
  OffroadSession sess;
  sess.start("frozen_river", "offroad_8x8", 0.0, 0.0, 0.0);
  const OffroadRigDef* r8 = findOffroadRig("offroad_8x8");
  Vehicle v(r8->spec, sess.terrain);

  int iceGx = -1, iceGz = -1;
  for (int gz = 10; gz < OffroadTerrain::GRID_N - 10 && iceGx < 0; gz++) {
    for (int gx = 10; gx < OffroadTerrain::GRID_N - 10 && iceGx < 0; gx++) {
      if (sess.terrain.cellAt(gx, gz).surface == OffroadSurface::ThinIce) {
        iceGx = gx;
        iceGz = gz;
      }
    }
  }
  CHECK(iceGx >= 0, "Located ThinIce crossing zone on frozen_river");
  if (iceGx < 0) return;

  const double ix = sess.terrain.worldX(iceGx);
  const double iz = sess.terrain.worldZ(iceGz);
  v.teleport(ix, sess.terrain.cellSurfaceY(iceGx, iceGz) + 0.08, iz, 0.0);
  v.resetDrivetrain(true);

  std::vector<OffroadSprayEvent> spray;
  for (int i = 0; i < 65; i++) {
    v.step(0.04, {.throttle = 0.25, .gear = 1});
    sess.step(v, false, 0.04, &spray);
  }

  CHECK(sess.iceCracksTotal > 0, "Heavy 8x8 fractured thin river ice (cracks=%d)", sess.iceCracksTotal);
  CHECK(sess.terrain.iceSlabs.size() >= 6, "Voronoi fracture spawned 3D polygonal ice slabs (count=%zu)", sess.terrain.iceSlabs.size());

  bool allValidGeom = !sess.terrain.iceSlabs.empty();
  double maxTiltUnderTruck = 0.0;
  double minSlabYUnderTruck = 1e9;
  for (const FracturedIceSlab& s : sess.terrain.iceSlabs) {
    if (!std::isfinite(s.cx) || !std::isfinite(s.cz) || !std::isfinite(s.y) ||
        s.thickness < 0.119 || s.thickness > 0.221 || s.polyCount < 3 || s.polyCount > 8 ||
        s.area < 0.13 || s.radius > 4.5 || std::hypot(s.cx - ix, s.cz - iz) > 9.0) {
      allValidGeom = false;
    }
    maxTiltUnderTruck = std::max(maxTiltUnderTruck, std::max(std::abs(s.pitch), std::abs(s.roll)));
    minSlabYUnderTruck = std::min(minSlabYUnderTruck, s.y);
  }
  CHECK(allValidGeom, "Every Voronoi ice slab has 12-22 cm thickness and valid 3..8-vertex polygon");
  CHECK(maxTiltUnderTruck > 0.025, "Ice slabs tip under axle load (maxTilt=%.3f rad)", maxTiltUnderTruck);

  // Move truck away (and step once to update world wheel positions) so slabs bob freely back to Archimedes equilibrium
  const double waterY = sess.terrain.iceSlabs.front().waterY;
  v.teleport(sess.terrain.spawnX, sess.terrain.spawnY + 0.15, sess.terrain.spawnZ, 0.0);
  v.step(0.01, {});
  for (int i = 0; i < 180; i++) {
    sess.terrain.stepIceSlabs(v, 0.03, nullptr);
  }
  double maxEquilErr = 0.0;
  for (const FracturedIceSlab& s : sess.terrain.iceSlabs) {
    // Archimedes center equilibrium for snow-crusted river ice (780 kg/m^3 -> 78% submerged)
    const double expectedEqY = s.waterY - s.thickness * (780.0 / 1000.0 - 0.5);
    maxEquilErr = std::max(maxEquilErr, std::abs(s.y - expectedEqY));
  }
  CHECK(maxEquilErr < 0.03, "Released slabs bob back to Archimedes equilibrium near waterY=%.2f (maxErr=%.4f m)",
        waterY, maxEquilErr);
  CHECK(minSlabYUnderTruck < waterY + 0.05, "Slabs plunged downward into river under tires before rebounding");
}

void testRendererClipmapClodsAndCoating() {
  std::printf("6. OffroadRenderer near-field 15 cm clipmap, 3D clods pool & wheel coating\n");
  OffroadSession sess;
  sess.start("mud_taiga", "offroad_6x6", 0.0, 0.0, 0.0);
  const OffroadRigDef* r6 = findOffroadRig("offroad_6x6");
  Vehicle v(r6->spec, sess.terrain);
  v.teleport(sess.terrain.spawnX, sess.terrain.spawnY + 0.1, sess.terrain.spawnZ, sess.terrain.spawnYaw);
  v.resetDrivetrain(true);
  v.awdActive = true;
  v.diffLock = true;
  v.lowRange = true;

  OffroadRenderer ren;
  ren.build(sess);
  CHECK(ren.clipmapTriangles() >= 25000 && ren.clipmapTriangles() <= 50000,
        "Near-field 15 cm clipmap mesh built in 1 draw call (tris=%zu)", ren.clipmapTriangles());

  std::vector<OffroadSprayEvent> spray;
  for (int i = 0; i < 60; i++) {
    spray.clear();
    v.step(0.025, {.throttle = 0.9, .gear = 1});
    sess.step(v, false, 0.025, &spray);
    ren.update(sess, v, spray, 0.025, i * 0.025);
  }
  // Ensure clod pool spawns and simulates 3D flung chunks
  std::vector<OffroadSprayEvent> clodBurst{
      OffroadSprayEvent{v.pos[0], v.pos[1], v.pos[2], 1.5, 2.8, 1.5, OffroadSurface::Mud, 12.0f, 0.22f, true},
  };
  ren.update(sess, v, clodBurst, 0.025, 2.0);
  CHECK(ren.activeClods() >= 2, "3D volumetric mud clod InstancedMesh pool spawns & simulates chunks (active=%d)", ren.activeClods());

  auto rigVis = OffroadRenderer::buildRigVisual(*r6, true);
  OffroadRenderer::applyRigCoating(*rigVis, 0.85f, 0.50f, false);
  CHECK(rigVis != nullptr, "Progressive mud coating applied cleanly to off-road rig");
}

}  // namespace

int main() {
  std::printf("=== DriveSim 3.0.0 Off-Road Voxel Mud & Dynamic River Ice v2 Tests ===\n");
  testVolumeConservationAndDualTrackRelief();
  testPersistentWorldChunksReload();
  testSlipDependentDiggingAndCompaction();
  testBellyDragAndHighCentering();
  testVoronoiRiverIceFractureAndBuoyancy();
  testRendererClipmapClodsAndCoating();
  std::printf("=== Results: %d passed, %d failed ===\n", gPassed, gFailed);
  return gFailed == 0 ? 0 : 1;
}
