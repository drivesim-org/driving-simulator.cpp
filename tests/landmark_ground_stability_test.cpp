// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Regression test for custom `groundMask` landmark physical ground override & vehicle
 * vertical stability:
 *
 *  1. Synthetic `groundMask` plaza over hidden OSM road/sidewalk (+12 cm kerb) + DEM pit
 *     (-28 cm drop) + overhead +3.40 m canopy roof:
 *     - Verifies `LandmarkRenderer::sampleGround` & `WorldGround::sample` replace masked
 *       OSM sidewalk ledges and DEM pits with the smooth custom GLB deck, ignore overhead
 *       canopies/signs (even at yRef = 1e4), support array `groundMask`, and revert cleanly
 *       outside `groundMask`.
 *     - Drives a real `Vehicle` (COMPACT_CAR_AUTOCLUTCH) at 50+ km/h diagonally across the
 *       plaza: proves the bug WOULD launch/tilt the car without `landmarkGround`, and stays
 *       rock-solid (`max|vy| < 0.08 m/s`, 0 airborne steps, `< 2 cm` height drift) WITH it.
 *  2. Optional real-map Baunatal ZOB verification (runs when local map + assets exist):
 *     - Drives a real `Vehicle` at 45-65 km/h across the ZOB Taxi bay line (z=-39.5),
 *       donut pad (z=-34.0), donut circle on the open cobblestone pad, and east bus corridor
 *       crossing the x=759 groundMask exit seam -> tracks position & asserts zero jumps.
 *     - Verifies `zob_west_bus_shelter` masks the stock FSB prism at (607..620, -32..-29).
 */
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "engine/engine.h"
#include "game/game.h"
#include "platform/dom.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/landmarks.h"
#include "render/tiles.h"
#include "render/vehiclestream.h"
#include "sim/ground.h"
#include "physics/vehicle/spec.h"
#include "physics/vehicle/vehicle.h"
#include "spatial/grid.h"
#include "world/tilefmt.h"
#include "world/world.h"

using namespace fs;

namespace {

int gFails = 0;
#define CHECK(cond, ...)                                                     \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d] %s: ", __FILE__, __LINE__, #cond); \
      std::fprintf(stderr, __VA_ARGS__);                                     \
      std::fprintf(stderr, "\n");                                            \
      gFails++;                                                              \
    }                                                                        \
  } while (0)

/** Build a valid minimal glTF 2.0 binary (GLB) containing a ground deck + overhead canopy + sign cap. */
Bytes makeSyntheticPlazaGlb() {
  // 3 horizontal quads (12 vertices, 18 indices):
  //  - Quad 0: 120 m x 40 m smooth paved plaza at y = +0.28 m
  //  - Quad 1: 20 m x 10 m overhead shelter canopy at y = +3.40 m (must be ignored!)
  //  - Quad 2: tiny 0.04 m x 0.04 m pole cap at y = +1.50 m (must be ignored!)
  const std::vector<float> pos = {
      // Plaza deck (y = 0.28)
      -60.0f, 0.28f, -20.0f,
      +60.0f, 0.28f, -20.0f,
      +60.0f, 0.28f, +20.0f,
      -60.0f, 0.28f, +20.0f,
      // Overhead canopy roof (y = 3.40)
      -10.0f, 3.40f, -5.0f,
      +10.0f, 3.40f, -5.0f,
      +10.0f, 3.40f, +5.0f,
      -10.0f, 3.40f, +5.0f,
      // Tiny pole cap (y = 1.50, area = 0.0016 m^2)
      -0.02f, 1.50f, -0.02f,
      +0.02f, 1.50f, -0.02f,
      +0.02f, 1.50f, +0.02f,
      -0.02f, 1.50f, +0.02f,
  };
  const std::vector<uint16_t> idx = {
      0, 2, 1, 0, 3, 2,
      4, 6, 5, 4, 7, 6,
      8, 10, 9, 8, 11, 10,
  };

  Bytes bin;
  const size_t posBytes = pos.size() * sizeof(float);
  const size_t idxBytes = idx.size() * sizeof(uint16_t);
  bin.resize(posBytes + idxBytes);
  std::memcpy(bin.data(), pos.data(), posBytes);
  std::memcpy(bin.data() + posBytes, idx.data(), idxBytes);
  while (bin.size() % 4 != 0) bin.push_back(0);

  const std::string json =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
      R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],)"
      R"("buffers":[{"byteLength":)" + std::to_string(bin.size()) +
      R"(}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":)" + std::to_string(posBytes) +
      R"(,"target":34962},{"buffer":0,"byteOffset":)" + std::to_string(posBytes) +
      R"(,"byteLength":)" + std::to_string(idxBytes) +
      R"(,"target":34963}],"accessors":[{"bufferView":0,"componentType":5126,"count":12,"type":"VEC3","min":[-60,0.28,-20],"max":[60,3.4,20]},)"
      R"({"bufferView":1,"componentType":5123,"count":18,"type":"SCALAR"}]})";

  std::string jsonPad = json;
  while (jsonPad.size() % 4 != 0) jsonPad.push_back(' ');

  const uint32_t totalLen = static_cast<uint32_t>(12 + 8 + jsonPad.size() + 8 + bin.size());
  Bytes glb;
  glb.reserve(totalLen);
  auto pushU32 = [&](uint32_t v) {
    glb.push_back(static_cast<uint8_t>(v & 0xFF));
    glb.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    glb.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    glb.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
  };
  pushU32(0x46546C67u);  // "glTF"
  pushU32(2u);
  pushU32(totalLen);
  pushU32(static_cast<uint32_t>(jsonPad.size()));
  pushU32(0x4E4F534Au);  // "JSON"
  glb.insert(glb.end(), jsonPad.begin(), jsonPad.end());
  pushU32(static_cast<uint32_t>(bin.size()));
  pushU32(0x004E4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  return glb;
}

class FlatTileTerrain : public TerrainSource {
 public:
  explicit FlatTileTerrain(TileManager& t) : tiles(t) {}
  double heightAt(double x, double z) override { return tiles.heightAt(x, z); }
  int coverAt(double x, double z) override { return tiles.coverAt(x, z); }
  TileManager& tiles;
};

struct StabilityStats {
  double maxAbsVy = 0.0;
  double maxSpeedKmh = 0.0;
  double maxAirGap = 0.0;
  double maxSink = 0.0;
  double minUpright = 1.0;
  double peakVyX = 0.0, peakVyZ = 0.0;
  double firstAirX = 0.0, firstAirZ = 0.0;
  int airborneSteps = 0;
  int totalSteps = 0;
};

StabilityStats trackVehicleStability(Vehicle& veh, Ground& ground, double sx, double sz, double yaw,
                                     double steer, double throttle, double durSec,
                                     std::function<double(double, double)> refSurfaceY) {
  GroundSample gs;
  ground.sample(sx, sz, 1e4, gs);
  veh.teleport(sx, gs.y, sz, yaw);
  veh.resetDrivetrain(true);
  veh.gear = 1;

  DriverInput ctl{};
  ctl.throttle = throttle;
  ctl.steer = steer;
  ctl.gear = 1;

  StabilityStats st;
  const double dt = 1.0 / 60.0;
  double prevRefY = NAN;
  double smoothSlopeVy = 0.0;
  st.totalSteps = static_cast<int>(durSec * 60.0);
  for (int i = 0; i < st.totalSteps; i++) {
    // Simple automatic upshift so high-speed driving reaches 55+ km/h cleanly.
    if (veh.rpm > 5400.0 && veh.gear < static_cast<int>(veh.spec.gearRatios.size())) veh.gear++;
    ctl.gear = veh.gear;
    veh.step(dt, ctl);

    st.maxSpeedKmh = std::max(st.maxSpeedKmh, std::abs(veh.speed) * 3.6);
    if (i < 15) continue;  // Skip initial teleport settling frames.

    // Measure vertical velocity relative to smooth macro slope (using 0.5 s low-pass slope so tiny 3 cm crosswalk ripples don't amplify by 1/dt)
    const double curRefY = refSurfaceY(veh.pos[0], veh.pos[2]);
    if (std::isfinite(curRefY) && std::isfinite(prevRefY)) {
      const double instSlopeVy = std::clamp((curRefY - prevRefY) / dt, -0.6, 0.6);
      smoothSlopeVy += (instSlopeVy - smoothSlopeVy) * 0.15;
    }
    prevRefY = curRefY;
    const double relVy = veh.vel[1] - smoothSlopeVy;
    if (std::abs(relVy) > st.maxAbsVy) {
      st.maxAbsVy = std::abs(relVy);
      st.peakVyX = veh.pos[0];
      st.peakVyZ = veh.pos[2];
    }
    st.minUpright = std::min(st.minUpright, veh.upright);

    int contacts = 0;
    for (int w = 0; w < 4; w++)
      if (veh.wheels[w].contact) contacts++;
    if (contacts < 4) {
      if (st.airborneSteps == 0) { st.firstAirX = veh.pos[0]; st.firstAirZ = veh.pos[2]; }
      st.airborneSteps++;
    }

    if (std::isfinite(curRefY)) {
      const double hAbove = (veh.pos[1] - veh.spec.cgHeight) - curRefY;
      st.maxAirGap = std::max(st.maxAirGap, hAbove);
      st.maxSink = std::min(st.maxSink, hAbove);
    }
  }
  return st;
}

void testSyntheticGroundMaskStability() {
  std::printf("1. Synthetic groundMask plaza over hidden OSM sidewalk cliffs & DEM pits\n");

  // Tile covering [-250..+250] x [-250..+250] at flat DEM y = 200.00 m
  TileHeader th;
  th.cx = 0.0;
  th.cz = 0.0;
  th.size = 500.0;
  th.yBase = 200.0;
  th.terrainN = 11;
  th.terrainMin = 200.0;
  th.terrainScale = 0.04;
  th.coverN = 2;
  std::vector<uint16_t> hgt(static_cast<size_t>(th.terrainN * th.terrainN), 0);
  SectionList secs;
  secs.emplace_back("hgt", SectionData(SectionArray(std::move(hgt))));
  secs.emplace_back("cov", SectionData(SectionArray(std::vector<uint8_t>(4, 0))));
  const Bytes tileBytes = packTile(th, secs);

  TileGrid grid;
  grid.x0 = -250.0;
  grid.z0 = -250.0;
  grid.size = 500.0;
  grid.has = [](int x, int z) { return x == 0 && z == 0; };
  TileManager tiles(grid, "http://test/map/");
  tiles.fetch = [tileBytes](std::string) -> Task<plat::Response> {
    plat::Response r;
    r.status = 200;
    r.body = tileBytes;
    co_return r;
  };
  tiles.update(0.0, 0.0);
  for (int i = 0; i < 40 && !tiles.tiles.count("0_0"); i++) plat::native::wait(plat::sleep(5));
  CHECK(std::abs(tiles.heightAt(0.0, 0.0) - 200.0) < 1e-4, "synthetic DEM tile loaded at 200.0 m");

  // World with an OSM road at z = 0 (width = 6 m, sidewalks 3 m each side -> kerb +0.12 m at |z| in [3..6])
  // sitting at y = 200.28 m (+0.28 m above DEM, matching Baunatal ZOB road vs DEM!).
  WorldJson wj;
  NodeJson n0, n1;
  n0.x = -120.0;
  n0.y = 200.28;
  n0.z = 0.0;
  n1.x = +120.0;
  n1.y = 200.28;
  n1.z = 0.0;
  wj.nodes = {n0, n1};
  EdgeJson ej;
  ej.a = 0;
  ej.b = 1;
  ej.c = RESIDENTIAL;
  ej.s = SURF_ASPHALT;
  ej.w = 6.0;
  ej.sl = 3.0;
  ej.sr = 3.0;
  ej.p = {-120.0, 200.28, 0.0, +120.0, 200.28, 0.0};
  wj.edges.push_back(std::move(ej));
  World world(wj);
  FlatTileTerrain terr(tiles);
  WorldGround rawGround(world, terr);

  // Confirm rawGround exhibits the exact +0.12 m sidewalk ledge & -0.40 m cliff to DEM!
  GroundSample gsRoad, gsSidewalk, gsPit;
  rawGround.sample(0.0, 0.0, 201.0, gsRoad);
  rawGround.sample(0.0, 4.5, 201.0, gsSidewalk);
  rawGround.sample(0.0, 8.0, 201.0, gsPit);
  CHECK(std::abs(gsRoad.y - 200.28) < 0.01, "OSM road carriageway at 200.28 (got %.3f)", gsRoad.y);
  CHECK(std::abs(gsSidewalk.y - 200.40) < 0.01, "OSM hidden sidewalk ledge at 200.40 (got %.3f)", gsSidewalk.y);
  CHECK(std::abs(gsPit.y - 200.00) < 0.01, "OSM off-road DEM pit at 200.00 (got %.3f)", gsPit.y);

  // Register synthetic groundMask landmark using ARRAY groundMask syntax (also tests array parsing!).
  LandmarkRenderer lr;
  const std::string manifest = R"JSON({
    "version": 1,
    "buildings": [
      {
        "id": "synthetic_plaza_ground",
        "glb": "synthetic_plaza.glb",
        "x": 0.0,
        "z": 0.0,
        "yOffset": 0.0,
        "yawDeg": 0.0,
        "scale": 1.0,
        "radius": 240.0,
        "groundMask": [{ "minX": -58.0, "maxX": 58.0, "minZ": -18.0, "maxZ": 18.0 }]
      }
    ]
  })JSON";
  CHECK(lr.setManifestJson(manifest, ""), "synthetic plaza manifest parsed cleanly");
  CHECK(lr.buildings().size() == 1 && lr.buildings()[0].groundMasks.size() == 1,
        "array groundMask parsed cleanly (count=%zu)", lr.buildings().empty() ? 0 : lr.buildings()[0].groundMasks.size());
  CHECK(lr.registerBuildingGlb("synthetic_plaza_ground", makeSyntheticPlazaGlb(), &tiles),
        "synthetic plaza GLB registered");
  lr.update(0.0, 0.0, tiles, true, 1.0);
  CHECK(lr.isBuildingReady("synthetic_plaza_ground"), "synthetic plaza placed and visible");
  CHECK(lr.inGroundMask(0.0, 4.5) && !lr.inGroundMask(90.0, 4.5), "inGroundMask classifies inside vs outside");

  WorldGround fixedGround(world, terr);
  fixedGround.landmarkGround = [&](double x, double z, double yRef, double baseY, GroundSample& out) {
    LandmarkRenderer::GroundHit lh;
    if (!lr.sampleGround(x, z, yRef, baseY, lh)) return false;
    out.y = lh.y;
    out.nx = lh.nx;
    out.ny = lh.ny;
    out.nz = lh.nz;
    return true;
  };

  // Inside groundMask: EVERY point (carriageway, hidden sidewalk, DEM pit, under canopy, under pole cap) is 200.28 m!
  for (double z : {-12.0, -8.0, -4.5, 0.0, 4.5, 8.0, 12.0}) {
    GroundSample gsWheel, gsHigh;
    fixedGround.sample(0.0, z, 200.61, gsWheel);
    fixedGround.sample(0.0, z, 1e4, gsHigh);
    CHECK(std::abs(gsWheel.y - 200.28) < 1e-3,
          "fixedGround wheel sample at z=%.1f must be 200.28 (got %.4f)", z, gsWheel.y);
    CHECK(std::abs(gsHigh.y - 200.28) < 1e-3,
          "fixedGround yRef=1e4 sample at z=%.1f must ignore +3.4m canopy (got %.4f)", z, gsHigh.y);
    CHECK(gsWheel.ny > 0.999, "flat plaza normal must be vertical (got ny=%.4f)", gsWheel.ny);
    CHECK(fixedGround.hard(0.0, z, 200.61), "custom plaza must report hard()==true for skidmarks");
  }

  // Outside groundMask: seamlessly falls back to OSM road/sidewalk/DEM
  GroundSample gsOutSw, gsOutDem;
  fixedGround.sample(90.0, 4.5, 201.0, gsOutSw);
  fixedGround.sample(90.0, 10.0, 201.0, gsOutDem);
  CHECK(std::abs(gsOutSw.y - 200.40) < 0.01 && std::abs(gsOutDem.y - 200.00) < 0.01,
        "outside groundMask reverts to OSM/DEM (sw=%.3f dem=%.3f)", gsOutSw.y, gsOutDem.y);

  // Contrast real Vehicle physics at 55+ km/h crossing the hidden sidewalk cliff + DEM pit diagonally:
  VehicleSpec spec = COMPACT_CAR_AUTOCLUTCH;
  Vehicle rawVeh(spec, rawGround);
  Vehicle fixedVeh(spec, fixedGround);

  // Drive diagonally from (-48, -10) -> (+48, +10): heading roughly East-South-East
  const double diagYaw = std::atan2(-1.0, -0.22);  // fwd = (-sin yaw, -cos yaw) = (+X, +Z)
  const auto rawStats = trackVehicleStability(rawVeh, rawGround, -48.0, -10.0, diagYaw, 0.0, 0.75, 4.5,
                                              [](double, double) { return 200.28; });
  const auto fixedStats = trackVehicleStability(fixedVeh, fixedGround, -48.0, -10.0, diagYaw, 0.0, 0.75, 4.5,
                                                [](double, double) { return 200.28; });

  std::printf("  [BEFORE rawGround ] spd=%.1f km/h | max|vy|=%.2f m/s | air=%d/%d | hAbove=[%+.3f,%+.3f]m | upright=%.4f\n",
              rawStats.maxSpeedKmh, rawStats.maxAbsVy, rawStats.airborneSteps, rawStats.totalSteps,
              rawStats.maxSink, rawStats.maxAirGap, rawStats.minUpright);
  std::printf("  [AFTER  fixedGnd  ] spd=%.1f km/h | max|vy|=%.2f m/s | air=%d/%d | hAbove=[%+.3f,%+.3f]m | upright=%.4f\n",
              fixedStats.maxSpeedKmh, fixedStats.maxAbsVy, fixedStats.airborneSteps, fixedStats.totalSteps,
              fixedStats.maxSink, fixedStats.maxAirGap, fixedStats.minUpright);

  // Verify the bug genuinely triggers without our fix
  CHECK(rawStats.maxAbsVy > 0.50 || rawStats.airborneSteps > 0 || std::abs(rawStats.maxSink) > 0.15,
        "control check: rawGround must exhibit the hidden sidewalk/pit jump bug");

  // Verify rock-solid stability with our fix!
  CHECK(fixedStats.maxSpeedKmh > 45.0, "test car reached highway/plaza speed (got %.1f km/h)", fixedStats.maxSpeedKmh);
  CHECK(fixedStats.maxAbsVy < 0.08, "fixedGround car max|vy| < 0.08 m/s (got %.3f)", fixedStats.maxAbsVy);
  CHECK(fixedStats.airborneSteps == 0, "fixedGround car never went airborne (got %d steps)", fixedStats.airborneSteps);
  CHECK(std::abs(fixedStats.maxAirGap) < 0.025 && std::abs(fixedStats.maxSink) < 0.025,
        "fixedGround car stayed flush on deck (hAbove=[%+.4f,%+.4f])", fixedStats.maxSink, fixedStats.maxAirGap);
  CHECK(fixedStats.minUpright > 0.998, "fixedGround car stayed upright (minUpright=%.5f)", fixedStats.minUpright);
}

void testRealBaunatalZobStability() {
  const std::string mapDir = "/home/user/driving-simulator/public/map/";
  const std::string assetsDir = "/home/user/Documents/driving-simulator.blend/docs/game_assets";
  if (!std::filesystem::exists(mapDir + "map.json") || !std::filesystem::exists(assetsDir + "/landmarks.json")) {
    std::printf("2. Real Baunatal ZOB test skipped (local map/assets not present)\n");
    return;
  }
  std::printf("2. Real Baunatal ZOB high-speed Vehicle stability & west-island prism mask check\n");

  VehicleStream::get().setLocalDir(assetsDir);
  plat::native::mount(plat::locationBase() + "map/", mapDir);
  plat::native::setViewport(320, 180, 1);
  plat::native::setLanguages({"en"});
  if (!plat::gl::createContext("landmark_ground_stability_test", 320, 180)) {
    std::printf("  (OpenGL ES context unavailable; skipping real-map check)\n");
    return;
  }

  plat::native::manualClock(true, plat::dateMs());
  Game game(dom::el("canvas"), dom::el("div"));
  game.settings.quality = "ultra";
  plat::native::wait(game.boot(URLSearchParams("?start=free&vehicle=car&traffic=0")));
  game.looping = false;
  double now = plat::nowMs();
  for (int i = 0; i < 4000 && game.state != "drive"; i++) {
    plat::native::pump();
    plat::native::advance(1000.0 / 30.0);
    now += 1000.0 / 30.0;
    game.frame(now);
  }
  CHECK(game.state == "drive", "Game booted into drive state");
  game.app.tiles->viewRadius = 320.0;
  if (game.landmarks) {
    game.landmarks->setMaxActive(80);
    game.landmarks->setMaxMemoryBytes(1024ull * 1024 * 1024);
  }
  for (int i = 0; i < 120; i++) {
    plat::native::pump();
    game.app.tiles->update(660.0, -35.0);
    if (game.landmarks) game.landmarks->update(660.0, -35.0, *game.app.tiles, true, 1.0);
    if (i >= 40 && game.landmarks && game.landmarks->stats().inflightFetches == 0 &&
        game.landmarks->isBuildingReady("zob_plaza_ground") && game.landmarks->isBuildingReady("zob_west_bus_shelter")) {
      break;
    }
  }
  CHECK(game.landmarks && game.landmarks->isBuildingReady("zob_plaza_ground"), "zob_plaza_ground loaded");
  CHECK(game.landmarks && game.landmarks->isBuildingReady("zob_west_bus_shelter"), "zob_west_bus_shelter loaded");

  // 2a. Verify smoothness of WorldGround over ZOB donut pad (no 0.12 m sidewalk or 0.48 m DEM cliffs!)
  double maxStepDonut = 0.0;
  double prevY = NAN;
  for (double z = -42.0; z <= -24.0; z += 0.5) {
    GroundSample gs;
    game.driveGround().sample(659.5, z, 210.5, gs);
    if (std::isfinite(prevY)) maxStepDonut = std::max(maxStepDonut, std::abs(gs.y - prevY));
    prevY = gs.y;
  }
  CHECK(maxStepDonut < 0.03, "ZOB donut cross-section max 0.5m step < 0.03m (got %.4f m)", maxStepDonut);

  // Verify seamless exit transition across x = 759 groundMask boundary
  double maxStepCorridor = 0.0;
  double maxStepX = 0.0;
  prevY = NAN;
  for (double x = 648.0; x <= 765.0; x += 0.5) {
    GroundSample gs;
    game.driveGround().sample(x, -27.8, 210.5, gs);
    if (std::isfinite(prevY)) {
      const double d = std::abs(gs.y - prevY);
      if (d > maxStepCorridor) { maxStepCorridor = d; maxStepX = x; }
    }
    prevY = gs.y;
  }
  std::printf("  [CORRIDOR] max 0.5m step = %.4f m at x=%.1f\n", maxStepCorridor, maxStepX);
  CHECK(maxStepCorridor < 0.045, "ZOB corridor + groundMask exit seam max 0.5m step < 0.045m (got %.4f m at x=%.1f)", maxStepCorridor, maxStepX);

  // 2b. High-speed real Vehicle stability tracking across all 4 ZOB routes (including screenshots 1 & 2!)
  VehicleSpec spec = COMPACT_CAR_AUTOCLUTCH;
  Vehicle veh(spec, game.driveGround());
  auto refSurf = [&](double x, double z) {
    GroundSample gs;
    game.driveGround().sample(x, z, game.groundHeight(x, z) + 0.5, gs);
    return gs.y;
  };

  struct Route { const char* name; double sx, sz, yaw, steer, thr, dur; };
  const Route routes[] = {
      {"ZOB_TAXI_BAY_Z-39.5", 608.0, -39.5, -1.5708, 0.0, 0.65, 3.8},
      {"ZOB_DONUT_PAD_Z-34",  636.0, -34.0, -1.5708, 0.0, 0.60, 3.2},
      {"ZOB_EAST_CORRIDOR",   665.0, -27.8, -1.5708, 0.0, 0.70, 5.2},  // Crosses x=759 groundMask exit!
      {"ZOB_DONUT_CIRCLE",    657.0, -38.5, -1.5708, +0.62, 0.48, 4.5},
  };
  for (const Route& r : routes) {
    const auto st = trackVehicleStability(veh, game.driveGround(), r.sx, r.sz, r.yaw, r.steer, r.thr, r.dur, refSurf);
    std::printf("  [%s] spd=%.1f km/h | max|relVy|=%.2f m/s@(%.1f,%.1f) | air=%d/%d@(%.1f,%.1f) | hAbove=[%+.3f,%+.3f]m | upright=%.4f\n",
                r.name, st.maxSpeedKmh, st.maxAbsVy, st.peakVyX, st.peakVyZ, st.airborneSteps, st.totalSteps,
                st.firstAirX, st.firstAirZ, st.maxSink, st.maxAirGap, st.minUpright);
    CHECK(st.maxSpeedKmh > 25.0, "%s drove at speed (got %.1f km/h)", r.name, st.maxSpeedKmh);
    CHECK(st.maxAbsVy < 0.35, "%s max|relVy| < 0.35 m/s (got %.3f)", r.name, st.maxAbsVy);
    CHECK(st.airborneSteps == 0, "%s zero airborne steps (got %d)", r.name, st.airborneSteps);
    CHECK(st.maxAirGap < 0.05 && st.maxSink > -0.05, "%s stayed flush (hAbove=[%+.3f,%+.3f])",
          r.name, st.maxSink, st.maxAirGap);
    CHECK(st.minUpright > 0.99, "%s stayed upright (minUpright=%.4f)", r.name, st.minUpright);
  }

  // 2c. Verify stock FSB prism artifact at west island [606.8..619.7, -32.3..-28.8] is 100% masked!
  int unmaskedPrismTris = 0;
  for (const auto& [tkey, tilePtr] : game.app.tiles->tiles) {
    if (!tilePtr || !tilePtr->group) continue;
    for (const ObjectPtr& ch : tilePtr->group->children) {
      if (!ch || ch->name != "bldg" || ch->type != ObjectType::Mesh) continue;
      auto& m = static_cast<Mesh&>(*ch);
      if (!m.geometry) continue;
      const BufferAttribute* pos = m.geometry->positionRaw();
      const AttrPtr idx = m.geometry->index;
      if (!pos || !idx) continue;
      for (size_t k = 0; k + 2 < idx->count(); k += 3) {
        const size_t i0 = static_cast<size_t>(idx->at(k));
        const size_t i1 = static_cast<size_t>(idx->at(k + 1));
        const size_t i2 = static_cast<size_t>(idx->at(k + 2));
        const double cx = (pos->getX(i0) + pos->getX(i1) + pos->getX(i2)) / 3.0;
        const double cy = (pos->getY(i0) + pos->getY(i1) + pos->getY(i2)) / 3.0;
        const double cz = (pos->getZ(i0) + pos->getZ(i1) + pos->getZ(i2)) / 3.0;
        if (cx >= 606.0 && cx <= 620.5 && cz >= -33.0 && cz <= -28.0 && cy > 210.8) {
          unmaskedPrismTris++;
        }
      }
    }
  }
  CHECK(unmaskedPrismTris == 0,
        "west island stock FSB prism [606..620, -33..-28] must be 100%% masked (found %d tris)", unmaskedPrismTris);
}

}  // namespace

int main() {
  testSyntheticGroundMaskStability();
  testRealBaunatalZobStability();
  if (gFails > 0) {
    std::fprintf(stderr, "FAILED: %d check(s)\n", gFails);
    return 1;
  }
  std::printf("OK: all landmark ground override & car stability checks passed!\n");
  return 0;
}
