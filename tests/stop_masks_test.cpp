// SPDX-License-Identifier: AGPL-3.0-only
// LINK: render engine world sim game core platform geo
/**
 * Stop furniture masks (`stopMasks` / `clearStops` -> TransitScene::skipStopFurniture) and
 * stop seat placement (`render/transit.cpp`, `render/stopmodels.cpp`):
 *  - Unmasked stops keep their procedural shelter/bench and seat positions strictly match
 *    the bench/shelter geometry behind the kerb (>= 1.0 m from the carriageway edge, back
 *    side of the bench, not in front towards the curb).
 *  - Masked stops suppress native procedural furniture (shelter, bench, sign, bin, lamp,
 *    tactile paving) while keeping waiting spots; waiting passengers NEVER get sit=true
 *    when no procedural bench/shelter seat exists.
 *  - LandmarkRenderer::setTransit wires `stopMasks` into TransitScene::skipStopFurniture
 *    when a landmark is active and clears it on deactivation.
 *  - Real landmarks.json regression: ZOB stopMasks cover ZOB stop spots and THA signMasks
 *    cover the spurious Z267 posts (MZ-41 west & MZ-46 east).
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "core/geom.h"
#include "engine/engine.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "render/landmarks.h"
#include "render/stopmodels.h"
#include "render/tiles.h"
#include "render/transit.h"
#include "sim/signals.h"
#include "tests/town.h"
#include "spatial/grid.h"
#include "world/stops.h"
#include "world/tilefmt.h"
#include "world/types.h"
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

struct StopSetup {
  Town town = makeTown([] {
    TownOptions o;
    o.pavement = 2.2;
    return o;
  }());
  StopsJson json;
  std::unique_ptr<Stops> stops;
  std::unique_ptr<TransitScene> transit;
  const Edge* street = nullptr;

  StopSetup() {
    json.v = 1;
    json.towns = {"Town"};
    // 0 = bench-only stop, 1 = shelter+bench stop (both on the south kerb of street (1,1)->(2,1))
    json.places = {{"BenchOnly", 0, STOP_FLAG_BUS, 130, 103.5}, {"ShelterStop", 0, STOP_FLAG_BUS, 170, 103.5}};
    json.poles = {{0, 130, 103.5, STOP_FLAG_BUS | STOP_FLAG_BENCH},
                  {1, 170, 103.5, STOP_FLAG_BUS | STOP_FLAG_SHELTER | STOP_FLAG_BENCH | STOP_FLAG_TACTILE | STOP_FLAG_LIT}};
    stops = std::make_unique<Stops>(json);
    street = town.world->edges[town.street(1, 1, 2, 1)];
    transit = std::make_unique<TransitScene>(*town.world, [](double, double, double) { return 100.0; });
    transit->setStops(stops.get());
  }

  void runFrames(int n, double t0 = 0.0) {
    SignalSystem signals(town.world->signals);
    for (int i = 0; i < n; i++)
      transit->update(150, 100, t0 + i / 30.0, 1.0 / 30.0, signals, {});
  }

  const TransitScene::BuiltStop* findBuilt(const std::string& name) const {
    static std::vector<TransitScene::BuiltStop> cache;
    cache = transit->built();
    for (const auto& b : cache)
      if (b.name == name) return &b;
    return nullptr;
  }

  const TransitScene::BuiltStop* findBuilt(const std::string& name, std::vector<TransitScene::BuiltStop>& cache) const {
    cache = transit->built();
    for (const auto& b : cache)
      if (b.name == name) return &b;
    return nullptr;
  }

  bool hasModel(const TransitScene::BuiltStop& b, const std::string& name) const {
    return std::find(b.models.begin(), b.models.end(), name) != b.models.end();
  }
  bool hasModelPrefix(const TransitScene::BuiltStop& b, const std::string& prefix) const {
    for (const std::string& m : b.models)
      if (m.rfind(prefix, 0) == 0) return true;
    return false;
  }
  bool modelPos(const TransitScene::BuiltStop& b, const std::string& name, double& x, double& z) const {
    for (size_t i = 0; i < b.models.size(); i++) {
      if (b.models[i] == name) {
        x = b.at[i][0];
        z = b.at[i][2];
        return true;
      }
    }
    return false;
  }
};

void testUnmaskedSeatGeometry() {
  std::printf("1. Unmasked stops: seat positions match bench/shelter geometry behind the kerb\n");
  StopSetup s;
  s.runFrames(20);
  std::vector<TransitScene::BuiltStop> built;
  const auto* benchStop = s.findBuilt("BenchOnly", built);
  const auto* shelterStop = s.findBuilt("ShelterStop", built);
  CHECK(benchStop != nullptr && shelterStop != nullptr, "both stops built (%s)",
        benchStop ? "ok" : "BenchOnly missing");
  if (!benchStop || !shelterStop) return;

  CHECK(s.hasModel(*benchStop, "bench") && !s.hasModel(*benchStop, "shelter"), "BenchOnly has bench, not shelter");
  CHECK(s.hasModel(*shelterStop, "shelter"), "ShelterStop has shelter");

  double bx = 0, bz = 0, sx = 0, sz = 0;
  CHECK(s.modelPos(*benchStop, "bench", bx, bz), "bench model position found");
  CHECK(s.modelPos(*shelterStop, "shelter", sx, sz), "shelter model position found");
  PolyProjection pb, ps;
  projectOnPolyline(s.street->pl, bx, bz, pb);
  projectOnPolyline(s.street->pl, sx, sz, ps);
  const double half = s.street->width * 0.5;
  CHECK(std::abs(pb.off) >= half + 1.0, "bench itself stands >= 1.0 m behind kerb (%.2f m off, kerb %.2f)", pb.off, half);
  CHECK(std::abs(ps.off) >= half + 1.0, "shelter stands >= 1.0 m behind kerb (%.2f m off, kerb %.2f)", ps.off, half);

  // Seed several waiting passengers via join() so at least some take a bench/shelter seat.
  int joined = 0;
  for (int look = 0; look < 80 && joined < 8; look++) {
    if (hash01(look + 11) >= 0.45) continue;
    // joining right at each stop's waiting spots triggers immediate seating on arrival
    const double px = joined < 4 ? 130.0 : 170.0;
    if (s.transit->join(px, 100.0, 104.2, look)) joined++;
  }
  CHECK(joined >= 2, "seeded waiting passengers via join (got %d)", joined);
  s.runFrames(30, 2.0);

  std::vector<std::pair<double, double>> sits;
  for (const PersonPose& p : s.transit->waiting())
    if (p.sit.value_or(false)) sits.emplace_back(p.x, p.z);
  CHECK(!sits.empty(), "at least one waiting passenger sits on the bench/shelter (%zu sitters)", sits.size());

  // Expected seat coordinates in world space (street runs +x at z=100, stop faces north: yaw=0).
  const std::vector<std::array<double, 2>> bSeats = benchSeats();
  const std::vector<std::array<double, 2>> shSeats = shelterSeats(3.6);
  std::vector<std::pair<double, double>> expected;
  for (const auto& bs : bSeats) expected.emplace_back(bx + bs[0], bz + bs[1]);
  for (const auto& ss : shSeats) expected.emplace_back(sx + ss[0], sz + ss[1]);

  const auto nearestExpected = [&](double x, double z) {
    double best = 1e9;
    for (const auto& [ex, ez] : expected) best = std::min(best, std::hypot(x - ex, z - ez));
    return best;
  };
  for (const auto& [px, pz] : sits) {
    PolyProjection pp;
    projectOnPolyline(s.street->pl, px, pz, pp);
    CHECK(std::abs(pp.off) >= half + 1.0, "sitting passenger stands >= 1.0 m behind kerb (off=%.2f, kerb=%.2f)", pp.off, half);
    CHECK(nearestExpected(px, pz) < 0.35, "sitting passenger at (%.2f, %.2f) matches a seat on the BACK side of bench/shelter (err=%.3f)", px, pz,
          nearestExpected(px, pz));
  }
  // Catch the old sign bug explicitly: a bench-only sitter must be on +z (back) side, not -z (towards curb/street).
  bool sawBenchSitter = false;
  for (const auto& [px, pz] : sits) {
    if (std::abs(px - 130.0) > 10.0) continue;
    sawBenchSitter = true;
    CHECK(pz > bz + 0.02, "bench sitter at z=%.3f is behind bench centre z=%.3f (back side +0.11, not front -0.11)", pz, bz);
    CHECK(pz < bz + 0.25, "bench sitter at z=%.3f sits on bench slats (not floating behind bench)", pz);
  }
  bool sawShelterSitter = false;
  for (const auto& [px, pz] : sits) {
    if (std::abs(px - 170.0) > 10.0) continue;
    sawShelterSitter = true;
    CHECK(pz > sz + 0.25 && pz < sz + 0.85, "shelter sitter at z=%.3f sits on shelter bench (shelter z=%.3f, back +0.535)", pz, sz);
  }
  CHECK(sawBenchSitter || sawShelterSitter, "at least one sitter verified against expected bench frame");
}

void testMaskedStopNoFurnitureNoCurbSitters() {
  std::printf("2. Masked stops: procedural shelter/bench suppressed, passengers stand (never sit in air/curb)\n");
  StopSetup s;
  // Suppress procedural furniture at both stops.
  s.transit->skipStopFurniture = [](double x, double z) { return x > 100.0 && x < 220.0 && z > 95.0 && z < 115.0; };
  s.transit->rebuildStops();
  s.runFrames(20);

  std::vector<TransitScene::BuiltStop> built;
  const auto* a = s.findBuilt("BenchOnly", built);
  const auto* b = s.findBuilt("ShelterStop", built);
  CHECK(built.size() == 2 && a && b, "both masked stops still built (%zu)", built.size());
  if (!a || !b) return;
  for (const auto* st : {a, b}) {
    CHECK(!s.hasModel(*st, "bench"), "%s: proc bench suppressed", st->name.c_str());
    CHECK(!s.hasModel(*st, "shelter"), "%s: proc shelter suppressed", st->name.c_str());
    CHECK(!s.hasModelPrefix(*st, "stop sign"), "%s: proc stop sign suppressed", st->name.c_str());
    CHECK(!s.hasModel(*st, "bin") && !s.hasModel(*st, "stop lamp") && !s.hasModel(*st, "stop tactile paving"),
          "%s: all other proc furniture suppressed", st->name.c_str());
  }
  CHECK(a->id != b->id, "stop ids present");

  // Join passengers at the masked stops and let them settle.
  int joined = 0;
  for (int look = 0; look < 40 && joined < 6; look++) {
    const double px = joined % 2 == 0 ? 130.0 : 171.0;
    if (s.transit->join(px, 100.0, 104.2, look)) joined++;
  }
  CHECK(joined >= 2, "joined passengers at masked stops (got %d)", joined);
  s.runFrames(30, 3.0);

  int waiting = 0, sitters = 0;
  for (const PersonPose& p : s.transit->waiting()) {
    if (p.walk >= 0) continue;  // still walking
    waiting++;
    if (p.sit.value_or(false)) sitters++;
  }
  CHECK(waiting >= 2, "passengers waiting at masked stops remain present (%d)", waiting);
  CHECK(sitters == 0, "ZERO masked-stop passengers have sit=true (got %d)", sitters);
  CHECK(s.transit->peopleAt(a->id) + s.transit->peopleAt(b->id) >= 2, "peopleAt reports waiting passengers at masked stops");

  // Masked custom-hub stops must never leave waiting spots / pedestrians on the carriageway
  // (the old behavior placed them at the masked bay/road center).
  for (const PersonPose& p : s.transit->waiting()) {
    PolyProjection pp;
    projectOnPolyline(s.street->pl, p.x, p.z, pp);
    const double kerb = s.street->width * 0.5;
    CHECK(std::abs(pp.off) >= kerb - 0.25, "masked-stop waiter stands off the carriageway (off=%.2f, kerb=%.2f, x=%.2f, z=%.2f)", pp.off, kerb, p.x, p.z);
  }
}

void testTransitionFromSeatedToMasked() {
  std::printf("3. Turning on stop mask after sitters exist rebuilds stops with no seated curb NPCs\n");
  StopSetup s;
  s.runFrames(20);
  int joined = 0;
  for (int look = 0; look < 80 && joined < 8; look++) {
    if (hash01(look + 11) >= 0.45) continue;
    const double px = joined < 4 ? 130.0 : 171.0;
    if (s.transit->join(px, 100.0, 104.2, look)) joined++;
  }
  s.runFrames(30, 1.0);
  int sitsBefore = 0;
  for (const PersonPose& p : s.transit->waiting())
    if (p.sit.value_or(false)) sitsBefore++;
  CHECK(sitsBefore > 0, "unmasked stop has seated waiters before masking (%d)", sitsBefore);

  // Mask only the shelter stop; rebuild stops and run frames.
  s.transit->skipStopFurniture = [](double x, double z) { return x > 150.0 && z > 95.0 && z < 115.0; };
  s.transit->rebuildStops();
  s.runFrames(20, 5.0);
  std::vector<TransitScene::BuiltStop> built;
  const auto* masked = s.findBuilt("ShelterStop", built);
  const auto* unmasked = s.findBuilt("BenchOnly", built);
  CHECK(masked && unmasked, "both stops rebuilt");
  if (masked) CHECK(!s.hasModel(*masked, "shelter") && !s.hasModel(*masked, "bench"), "ShelterStop furniture gone after masking");
  if (unmasked) CHECK(s.hasModel(*unmasked, "bench"), "BenchOnly keeps its bench outside mask");

  // Join at masked stop, wait, assert no one near masked stop sits.
  for (int k = 0; k < 30; k++) s.transit->join(171.0, 100.0, 104.2, 1000 + k);
  s.runFrames(30, 6.0);
  int maskedSitters = 0, maskedWaiters = 0;
  for (const PersonPose& p : s.transit->waiting()) {
    if (p.x < 150.0) continue;
    if (p.walk >= 0) continue;
    maskedWaiters++;
    if (p.sit.value_or(false)) maskedSitters++;
  }
  CHECK(maskedWaiters > 0, "waiters present at masked stop after transition (%d)", maskedWaiters);
  CHECK(maskedSitters == 0, "no seated NPC at masked stop after transition (%d)", maskedSitters);
}

void testLandmarkStopMasksIntegration() {
  std::printf("4. LandmarkRenderer stopMasks -> TransitScene::skipStopFurniture wiring\n");
  // Minimal loaded tile at [0..500] x [0..500] y = 100 for placing the landmark.
  TileGrid grid;
  grid.x0 = -GRID_OFFSET;
  grid.z0 = -GRID_OFFSET;
  grid.size = TILE;
  grid.has = [](int, int) { return false; };
  TileManager tiles(grid, "http://test/map/");
  const int ix = gridIndex(150.0, TILE), iz = gridIndex(100.0, TILE);
  TileHeader h;
  h.v = 2;
  h.ix = ix;
  h.iz = iz;
  h.cx = gridStart(ix, TILE) + TILE * 0.5;
  h.cz = gridStart(iz, TILE) + TILE * 0.5;
  h.yBase = 100.0;
  h.size = TILE;
  h.terrainN = 2;
  h.terrainMin = 100.0;
  h.terrainScale = 0.01;
  h.coverN = 1;
  auto tile = std::make_unique<LoadedTile>();
  tile->key = tileKey(ix, iz);
  tile->header = h;
  tile->group = make<Group>();
  tile->heights.assign(4, 100.0f);
  tiles.tiles[tile->key] = std::move(tile);

  World world{WorldJson{}};
  TransitScene transit(world, [](double, double, double) { return 100.0; });
  const std::string manifest = R"JSON({
    "version": 1,
    "buildings": [
      {
        "id": "hub_test",
        "glb": "crate.glb",
        "x": 140.0,
        "z": 105.0,
        "radius": 240.0,
        "stopMasks": [ { "minX": 120.0, "maxX": 160.0, "minZ": 95.0, "maxZ": 115.0 } ]
      }
    ]
  })JSON";
  LandmarkRenderer lr;
  lr.setTransit(&transit);
  CHECK(lr.setManifestJson(manifest, ""), "hub manifest parsed");
  CHECK(lr.buildings().size() == 1 && lr.buildings()[0].stopMasks.size() == 1, "stopMasks parsed on building");
  lr.update(140.0, 105.0, tiles, true, 1.0);
  Bytes glb;
  std::FILE* f = std::fopen("tests/fixtures/assets/crate.glb", "rb");
  if (f) {
    int c;
    while ((c = std::fgetc(f)) != EOF) glb.push_back(static_cast<uint8_t>(c));
    std::fclose(f);
  }
  CHECK(!glb.empty(), "crate.glb fixture loaded");
  CHECK(lr.registerBuildingGlb("hub_test", glb, &tiles), "registered hub glb");
  lr.update(140.0, 105.0, tiles, true, 1.0);
  CHECK(lr.isBuildingReady("hub_test"), "hub landmark placed and active");
  CHECK(static_cast<bool>(transit.skipStopFurniture), "skipStopFurniture installed by LandmarkRenderer");
  if (transit.skipStopFurniture) {
    CHECK(transit.skipStopFurniture(140.0, 105.0), "skipStopFurniture true inside stopMasks box");
    CHECK(!transit.skipStopFurniture(170.0, 103.5), "skipStopFurniture false outside stopMasks box");
  }
  // Deactivate landmarks: stop furniture predicate cleared.
  lr.update(140.0, 105.0, tiles, false, 1.0);
  CHECK(!transit.skipStopFurniture, "skipStopFurniture cleared when landmarks deactivate");
}

void testRealLandmarksJsonMasks() {
  std::printf("5. Real landmarks.json: ZOB stopMasks & THA Z267 signMasks coverage\n");
  const char* path = "/home/user/Documents/driving-simulator.blend/docs/game_assets/landmarks.json";
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::printf("  (skipped: %s not found)\n", path);
    return;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  LandmarkRenderer lr;
  CHECK(lr.setManifestJson(ss.str(), "/home/user/Documents/driving-simulator.blend/docs/game_assets/"), "real landmarks.json parsed");
  const auto* zob = static_cast<const LandmarkBuildingDef*>(nullptr);
  const auto* thaEast = static_cast<const LandmarkBuildingDef*>(nullptr);
  const auto* thaWest = static_cast<const LandmarkBuildingDef*>(nullptr);
  for (const auto& b : lr.buildings()) {
    if (b.id == "zob_plaza_ground") zob = &b;
    if (b.id == "bz_z7_tha_streetscape") thaEast = &b;
    if (b.id == "bz_z7_tha_west_11_29") thaWest = &b;
  }
  CHECK(zob != nullptr, "zob_plaza_ground present");
  if (zob) {
    bool coversZobStop = false;
    for (const auto& m : zob->stopMasks)
      if (m.contains(641.9, -6.7) && m.contains(672.5, -8.0)) coversZobStop = true;
    CHECK(coversZobStop, "zob_plaza_ground stopMasks cover ZOB Stadtmitte stop spots");
  }
  CHECK(thaEast != nullptr, "bz_z7_tha_streetscape present");
  if (thaEast) {
    bool coversEast267 = false;
    for (const auto& m : thaEast->signMasks) {
      if (std::find(m.codes.begin(), m.codes.end(), "267") == m.codes.end()) continue;
      if (m.box.contains(909.42, 169.24) && m.box.contains(909.30, 162.55) &&
          m.box.contains(943.91, 170.64) && m.box.contains(944.31, 176.73) &&
          m.box.contains(958.18, 167.98) && m.box.contains(957.20, 157.92))
        coversEast267 = true;
    }
    CHECK(coversEast267, "bz_z7_tha_streetscape signMasks codes=[267] cover all MZ-46 east spurious Z267 posts");
  }
  CHECK(thaWest != nullptr, "bz_z7_tha_west_11_29 present");
  if (thaWest) {
    bool coversWest267 = false;
    for (const auto& m : thaWest->signMasks) {
      if (std::find(m.codes.begin(), m.codes.end(), "267") == m.codes.end()) continue;
      if (m.box.contains(616.13, 208.33) && m.box.contains(649.97, 197.68)) coversWest267 = true;
    }
    CHECK(coversWest267, "bz_z7_tha_west_11_29 signMasks codes=[267] cover MZ-41 west spurious Z267 posts");
  }
}

}  // namespace

int main() {
  testUnmaskedSeatGeometry();
  testMaskedStopNoFurnitureNoCurbSitters();
  testTransitionFromSeatedToMasked();
  testLandmarkStopMasksIntegration();
  testRealLandmarksJsonMasks();
  if (gFails) {
    std::printf("stop_masks_test: %d failure(s)\n", gFails);
    return 1;
  }
  std::puts("stop_masks_test: ok");
  return 0;
}
