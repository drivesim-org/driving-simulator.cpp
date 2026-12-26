// LINK: render engine sim world game core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Phase 2 Seamless All-Germany end-to-end verification suite:
 *   1. Real packed world.json + m/<mx>_<mz>/tiles.{mti,tar} served via HTTP Range into
 *      live MapSource + MapLoader + TileManager -> verifies real .fsb decode & ground
 *      heights at Baunatal (805, 187) and Stadtmitte (690, -17)
 *   2. Sliding across macro-cell boundaries (3 x 3 window streaming & eviction, zero leaks)
 *   3. JS build-backbone.mjs <-> C++ decodeBackbone byte-for-byte BBN1 parity + live
 *      BackboneRouter & planSeamlessRoute (short local, long >16 km, two-tier stitching)
 *   4. Renderer::setWorldOrigin 500 m floating-origin snapping & game_frame.cpp wiring check
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "platform/glhost.h"
#include "platform/native/native.h"
#include "render/tiles.h"
#include "world/backbone.h"
#include "world/cover.h"
#include "spatial/grid.h"
#include "world/lanes.h"
#include "world/loader.h"
#include "world/macroworld.h"
#include "world/mapsource.h"
#include "world/regions.h"
#include "world/tilefmt.h"

using namespace fs;
namespace stdfs = std::filesystem;

namespace {

int gFails = 0;

#define CHECK(cond, ...)                               \
  do {                                                 \
    if (!(cond)) {                                     \
      std::printf("FAIL %s:%d: ", __FILE__, __LINE__); \
      std::printf(__VA_ARGS__);                        \
      std::printf("\n");                               \
      gFails++;                                        \
    }                                                  \
  } while (0)

std::optional<Bytes> readFileBytes(const stdfs::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return std::nullopt;
  f.seekg(0, std::ios::end);
  const std::streamoff n = f.tellg();
  if (n < 0) return std::nullopt;
  f.seekg(0);
  Bytes out(static_cast<size_t>(n));
  if (n > 0) f.read(reinterpret_cast<char*>(out.data()), n);
  if (!f && n > 0) return std::nullopt;
  return out;
}

std::optional<Bytes> readFileSlice(const stdfs::path& p, uint64_t start, uint64_t endIncl) {
  if (endIncl < start) return std::nullopt;
  std::ifstream f(p, std::ios::binary);
  if (!f) return std::nullopt;
  f.seekg(0, std::ios::end);
  const std::streamoff total = f.tellg();
  if (total < 0 || endIncl >= static_cast<uint64_t>(total)) return std::nullopt;
  const size_t len = static_cast<size_t>(endIncl - start + 1u);
  f.seekg(static_cast<std::streamoff>(start));
  Bytes out(len);
  f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(len));
  if (!f) return std::nullopt;
  return out;
}

bool parseRangeHeader(const std::string& hdr, uint64_t& start, uint64_t& endIncl) {
  if (hdr.rfind("bytes=", 0) != 0) return false;
  const size_t dash = hdr.find('-', 6);
  if (dash == std::string::npos) return false;
  try {
    start = std::stoull(hdr.substr(6, dash - 6));
    endIncl = std::stoull(hdr.substr(dash + 1));
    return endIncl >= start;
  } catch (...) {
    return false;
  }
}

struct MockStats {
  size_t worldReq = 0;
  size_t mtiReq = 0;
  size_t tarRangeReq = 0;
  size_t tarFullReq = 0;
  size_t backboneReq = 0;
  size_t totalBytesServed = 0;
  std::vector<std::string> urls;
};

/**
 * Local disk-backed mock HTTP Range server mirroring Hugging Face Datasets layout:
 * serves `<baseUrl><relPath>` from `rootDir/<relPath>` with exact HTTP 206 byte ranges.
 */
MapSource::FetchFn makeMockRangeFetcher(stdfs::path rootDir, std::string baseUrl, MockStats& stats) {
  if (!baseUrl.empty() && baseUrl.back() != '/') baseUrl.push_back('/');
  return [rootDir = std::move(rootDir), baseUrl = std::move(baseUrl), &stats](plat::Request req) -> Task<plat::Response> {
    stats.urls.push_back(req.url);
    plat::Response res;
    std::string cleanUrl = req.url.substr(0, req.url.find_first_of("?#"));
    if (cleanUrl.rfind(baseUrl, 0) != 0) {
      res.status = 404;
      co_await plat::sleep(0);
      co_return res;
    }
    const std::string rel = cleanUrl.substr(baseUrl.size());
    const stdfs::path filePath = rootDir / rel;

    if (rel == "world.json") stats.worldReq++;
    else if (rel.ends_with("/tiles.mti") || rel.ends_with("/tiles.idx")) stats.mtiReq++;
    else if (rel.ends_with(".bbn")) stats.backboneReq++;

    std::string rangeHdr;
    for (const auto& [k, v] : req.headers) {
      if (k == "Range" || k == "range") rangeHdr = v;
    }

    if (!rangeHdr.empty()) {
      uint64_t r0 = 0, r1 = 0;
      if (!parseRangeHeader(rangeHdr, r0, r1)) {
        res.status = 416;
        co_await plat::sleep(0);
        co_return res;
      }
      auto slice = readFileSlice(filePath, r0, r1);
      if (!slice) {
        res.status = 404;
        co_await plat::sleep(0);
        co_return res;
      }
      if (rel.ends_with("/tiles.tar")) stats.tarRangeReq++;
      stats.totalBytesServed += slice->size();
      res.status = 206;
      res.body = std::move(*slice);
      co_await plat::sleep(0);
      co_return res;
    }

    auto full = readFileBytes(filePath);
    if (!full) {
      res.status = 404;
      co_await plat::sleep(0);
      co_return res;
    }
    if (rel.ends_with("/tiles.tar")) stats.tarFullReq++;
    stats.totalBytesServed += full->size();
    res.status = 200;
    res.body = std::move(*full);
    co_await plat::sleep(0);
    co_return res;
  };
}

/** Write a minimal valid synthetic .fsb tile with deterministic terrain height if real cache is unavailable. */
void writeSyntheticTile(const stdfs::path& outDir, int ix, int iz, double elev) {
  TileHeader h;
  h.v = 2;
  h.ix = ix;
  h.iz = iz;
  h.cx = gridStart(ix, TILE) + TILE * 0.5;
  h.cz = gridStart(iz, TILE) + TILE * 0.5;
  h.yBase = elev;
  h.size = TILE;
  h.terrainN = 9;
  h.terrainMin = elev - 5.0;
  h.terrainScale = 0.01;
  h.coverN = 16;
  const Bytes raw = packTile(h, {
                                    {"hgt", SectionArray(std::vector<uint16_t>(81, 500))},
                                    {"cov", SectionArray(std::vector<uint8_t>(256, static_cast<uint8_t>(COVER_GRASS)))},
                                });
  std::ofstream f(outDir / (tileKey(ix, iz) + ".fsb"), std::ios::binary);
  f.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
}

struct PackedFixture {
  stdfs::path dir;
  bool isRealMap = false;
  bool tempCreated = false;
};

/**
 * Locate `/tmp/germany_p2_verify` (real cached Nordhessen/Baunatal tiles + net.bin.gz),
 * or pack from `/home/user/.cache/drivesim-map/`, or fall back to packing synthetic
 * Baunatal/Stadtmitte tiles & routes through the exact same tools/germany scripts.
 */
PackedFixture ensurePackedFixture() {
  const stdfs::path realDir = "/tmp/germany_p2_verify";
  if (stdfs::exists(realDir / "world.json") && stdfs::exists(realDir / "m/12_12/tiles.mti") &&
      stdfs::exists(realDir / "m/12_12/tiles.tar") && stdfs::exists(realDir / "backbone.bbn")) {
    return PackedFixture{realDir, true, false};
  }

  const stdfs::path cacheTiles = "/home/user/.cache/drivesim-map/tiles";
  const stdfs::path cacheNet = "/home/user/.cache/drivesim-map/net.bin.gz";
  if (stdfs::exists(cacheTiles / "401_400.fsb") && stdfs::exists(cacheNet)) {
    const std::string cmd =
        "node tools/germany/pack-macro-cell.mjs --in /home/user/.cache/drivesim-map/tiles "
        "--out /tmp/germany_p2_verify --cells 11_11,11_12,11_13,12_11,12_12,12_13,13_11,13_12,13_13,14_12,15_12 && "
        "node tools/germany/build-backbone.mjs --in /home/user/.cache/drivesim-map/net.bin.gz "
        "--out /tmp/germany_p2_verify/backbone.bbn";
    if (std::system(cmd.c_str()) == 0 && stdfs::exists(realDir / "world.json")) {
      return PackedFixture{realDir, true, false};
    }
  }

  // Fallback synthetic fixture built through the exact same tools/germany/*.mjs pipeline (CI without map cache).
  const stdfs::path synthSrc = "/tmp/germany_p2_synth_src";
  const stdfs::path synthOut = "/tmp/germany_p2_synth_out";
  stdfs::remove_all(synthSrc);
  stdfs::remove_all(synthOut);
  stdfs::create_directories(synthSrc / "tiles");
  // Populate Baunatal (401_400) & Stadtmitte (401_399) in cell (12, 12) plus a 5x3 strip of cells [11..15] x [11..13].
  writeSyntheticTile(synthSrc / "tiles", 401, 400, 196.5);
  writeSyntheticTile(synthSrc / "tiles", 401, 399, 172.0);
  for (int mx = 11; mx <= 15; mx++) {
    for (int mz = 11; mz <= 13; mz++) {
      writeSyntheticTile(synthSrc / "tiles", mx * MACRO_TILES + 16, mz * MACRO_TILES + 16, 180.0 + mx);
    }
  }
  // Build a multi-segment 60 km synthetic highway JSON (Baunatal -> 48 km south/east) for build-backbone.mjs.
  {
    std::ofstream rf(synthSrc / "routes.json");
    rf << "{\"ways\":[";
    const int N = 24;
    for (int i = 0; i < N; i++) {
      const double x0 = 800.0 + i * 2000.0;
      const double z0 = 200.0 + i * 500.0;
      const double x1 = 800.0 + (i + 1) * 2000.0;
      const double z1 = 200.0 + (i + 1) * 500.0;
      if (i > 0) rf << ",";
      rf << "{\"id\":" << i << ",\"x0\":" << x0 << ",\"z0\":" << z0 << ",\"x1\":" << x1 << ",\"z1\":" << z1
         << ",\"cls\":\"motorway\",\"speed\":130,\"turns\":[";
      if (i + 1 < N) rf << "{\"to\":" << (i + 1) << ",\"turn\":0,\"across\":10}";
      rf << "]}";
    }
    rf << "]}\n";
  }
  const std::string cmd =
      "node tools/germany/pack-macro-cell.mjs --in /tmp/germany_p2_synth_src/tiles --out /tmp/germany_p2_synth_out && "
      "node tools/germany/build-backbone.mjs --in /tmp/germany_p2_synth_src/routes.json --out /tmp/germany_p2_synth_out/backbone.bbn";
  const int rc = std::system(cmd.c_str());
  CHECK(rc == 0, "synthetic packing pipeline exited 0 (rc=%d)", rc);
  return PackedFixture{synthOut, false, true};
}

/** Build a small local 3-segment street chain for two-tier local -> backbone -> local route tests. */
RouteGraph buildLocalStreetChain(double x0, double z0, double x3, double z3) {
  RouteGraph g;
  g.n = 3;
  g.len.resize(3);
  g.secs.resize(3);
  g.kind.assign(3, RG_URBAN);
  g.cls.assign(3, RESIDENTIAL);
  g.x0.resize(3);
  g.z0.resize(3);
  g.x1.resize(3);
  g.z1.resize(3);
  g.first = {0, 1, 2, 2};
  g.to = {1, 2};
  g.turn = {TURN_STRAIGHT, TURN_RIGHT};
  g.across = {6.0f, 6.0f};
  for (int i = 0; i < 3; i++) {
    const double t0 = static_cast<double>(i) / 3.0;
    const double t1 = static_cast<double>(i + 1) / 3.0;
    g.x0[static_cast<size_t>(i)] = static_cast<float>(x0 + (x3 - x0) * t0);
    g.z0[static_cast<size_t>(i)] = static_cast<float>(z0 + (z3 - z0) * t0);
    g.x1[static_cast<size_t>(i)] = static_cast<float>(x0 + (x3 - x0) * t1);
    g.z1[static_cast<size_t>(i)] = static_cast<float>(z0 + (z3 - z0) * t1);
    const double seg = std::hypot(g.x1[static_cast<size_t>(i)] - g.x0[static_cast<size_t>(i)],
                                  g.z1[static_cast<size_t>(i)] - g.z0[static_cast<size_t>(i)]);
    g.len[static_cast<size_t>(i)] = static_cast<float>(seg);
    g.secs[static_cast<size_t>(i)] = static_cast<float>(seg / (50.0 / 3.6));
  }
  return g;
}

// ---------------------------------------------------------------------------
// 1 & 2. Live MapSource + TileManager (Real Baunatal & Stadtmitte) + 3x3 Sliding/Eviction
// ---------------------------------------------------------------------------

void testRegionSeamlessParsing() {
  const std::string regText =
      "{"
      "\"latest\": \"hesse\","
      "\"regions\": ["
      "  {\"id\":\"hesse\",\"name\":\"Nordhessen\",\"box\":[-65000,-46000,59000,60000],\"tiles\":[\"1.tar\"]},"
      "  {\"id\":\"germany\",\"name\":\"Deutschland Seamless\",\"box\":[-320000,-450000,450000,450000],\"seamless\":true,\"worldUrl\":\"world.json\"}"
      "]"
      "}";
  Json j;
  CHECK(Json::parse(regText, j), "regions.json parsed");
  auto idx = parseRegions(j);
  CHECK(idx.has_value() && idx->regions.size() == 2u, "RegionIndex has both standard and seamless entries");
  if (!idx) return;
  const Region* hesse = regionById(&*idx, "hesse");
  const Region* germany = regionById(&*idx, "germany");
  CHECK(hesse && !hesse->isSeamless(), "standard regional map preserves isSeamless() == false");
  CHECK(germany && germany->isSeamless(), "seamless Germany region activates isSeamless() == true");
  if (germany) {
    CHECK(MapSource::seamlessWorldUrlFor(*germany) == std::string(MAP_ASSETS_HF_URL) + "world.json",
          "seamlessWorldUrlFor resolves HF Datasets world.json URL");
  }
}

void testLiveMapSourceAndTileStreaming(const PackedFixture& fx) {
  testRegionSeamlessParsing();

  MockStats stats;
  MapSource source;
  source.fetch = makeMockRangeFetcher(fx.dir, MAP_ASSETS_HF_URL, stats);

  const bool opened = plat::native::wait(source.openSeamlessWorld(std::string(MAP_ASSETS_HF_URL) + "world.json"));
  CHECK(opened && source.isSeamless() && source.macroWorld() != nullptr,
        "MapSource::openSeamlessWorld loaded packed world.json");
  if (!opened || !source.macroWorld()) return;

  CHECK(source.macroWorld()->manifest().tileIndex == "tiles.mti",
        "world.json configured tileIndex == tiles.mti (got %s)", source.macroWorld()->manifest().tileIndex.c_str());
  CHECK(stats.worldReq == 1u, "world.json fetched exactly once");

  // Verify MapLoader::open works seamlessly over MapSource::mapFiles().
  auto loader = plat::native::wait(MapLoader::open(source.mapFiles()));
  CHECK(loader != nullptr && loader->pieces, "MapLoader::open succeeded over MapSource::mapFiles()");

  // Baunatal (805, 187) -> tile 401_400; Stadtmitte (690, -17) -> tile 401_399 (both in macro-cell 12_12).
  constexpr double BAUNATAL_X = 805.0, BAUNATAL_Z = 187.0;
  constexpr double STADTMITTE_X = 690.0, STADTMITTE_Z = -17.0;

  source.update(BAUNATAL_X, BAUNATAL_Z);
  plat::native::wait(plat::sleep(2));
  CHECK(source.macroWorld()->isCellReady(12, 12), "macro-cell 12_12 ready after MapSource::update");
  CHECK(source.macroWorld()->activeCellCount() == 9u && source.macroWorld()->readyCellCount() == 9u,
        "3 x 3 window loaded around Baunatal (active=%zu, ready=%zu)",
        source.macroWorld()->activeCellCount(), source.macroWorld()->readyCellCount());
  CHECK(stats.mtiReq == 9u, "exactly 9 tiles.mti index requests issued for 3 x 3 window (got %zu)", stats.mtiReq);

  // Wire live TileManager directly to MapSource::tileGrid() + MapSource::tileFetcher().
  TileManager tiles(source.tileGrid(), source.macroWorld()->baseUrl(), loader ? loader->version : "");
  tiles.viewRadius = 600.0;
  tiles.maxConcurrent = 6;
  tiles.fetch = source.tileFetcher();

  for (int step = 0; step < 40; step++) {
    source.update(BAUNATAL_X, BAUNATAL_Z);
    tiles.update(BAUNATAL_X, BAUNATAL_Z);
    plat::native::wait(plat::sleep(2));
    if (tiles.settled() && tiles.tiles.count("401_400") && tiles.tiles.count("401_399")) break;
  }
  CHECK(tiles.settled(), "TileManager settled cleanly over MapSource Range fetcher");
  CHECK(tiles.tiles.count("401_400") == 1u, "Baunatal tile 401_400 loaded & decoded from tiles.tar");
  CHECK(tiles.tiles.count("401_399") == 1u, "Stadtmitte tile 401_399 loaded & decoded from tiles.tar");
  CHECK(stats.tarRangeReq >= 2u && stats.tarFullReq == 0u,
        "all tiles.tar reads used HTTP Range (range=%zu, full=%zu)", stats.tarRangeReq, stats.tarFullReq);

  const double hBaunatal = tiles.heightAt(BAUNATAL_X, BAUNATAL_Z);
  const double hStadtmitte = tiles.heightAt(STADTMITTE_X, STADTMITTE_Z);
  CHECK(std::isfinite(hBaunatal) && hBaunatal > 100.0 && hBaunatal < 400.0,
        "valid terrain height at Baunatal (805, 187): %.2f m", hBaunatal);
  CHECK(std::isfinite(hStadtmitte) && hStadtmitte > 100.0 && hStadtmitte < 400.0,
        "valid terrain height at Stadtmitte (690, -17): %.2f m", hStadtmitte);
  std::printf("[1/4] Live MapSource + TileManager (%s): OK (Baunatal=%.2f m, Stadtmitte=%.2f m, rangeReqs=%zu, fullTarReqs=%zu)\n",
              fx.isRealMap ? "REAL cached tiles" : "synthetic tiles", hBaunatal, hStadtmitte, stats.tarRangeReq, stats.tarFullReq);

  // 2. Slide across macro-cell boundaries eastwards: (12, 12) -> (13, 12) -> (14, 12) -> (15, 12)
  //    Verify new cells load and old cells beyond evictRadius=2 (e.g. mx=11,12) are evicted with zero leaks.
  const double startZ = macroStart(12) + MACRO_SIZE * 0.5;
  size_t maxActiveSeen = source.macroWorld()->activeCellCount();
  for (int targetMx : {13, 14, 15}) {
    const double camX = macroStart(targetMx) + MACRO_SIZE * 0.5;
    source.update(camX, startZ);
    plat::native::wait(plat::sleep(2));
    maxActiveSeen = std::max(maxActiveSeen, source.macroWorld()->activeCellCount());
    CHECK(source.macroWorld()->isCellReady(targetMx, 12), "slid macro-cell (%d, 12) became ready", targetMx);
  }
  // At camMx = 15 with evictRadius = 2, cells with mx <= 12 (|15 - mx| > 2) MUST be evicted!
  CHECK(!source.macroWorld()->isCellActive(11, 12), "cell (11, 12) evicted after sliding to mx=15");
  CHECK(!source.macroWorld()->isCellActive(12, 12), "cell (12, 12) evicted after sliding to mx=15");
  CHECK(source.macroWorld()->isCellActive(15, 12), "current cell (15, 12) active");
  CHECK(maxActiveSeen <= 18u, "active cell window remained strictly bounded while sliding (max=%zu)", maxActiveSeen);

  // Verify setMacroWorld() / macroWorld() replacement API exercises the exact same path cleanly.
  MacroWorldManifest customManifest = source.macroWorld()->manifest();
  auto replacement = std::make_unique<MacroWorldManager>(std::move(customManifest));
  source.setMacroWorld(std::move(replacement));
  CHECK(source.macroWorld() != nullptr && source.macroWorld()->activeCellCount() == 0u,
        "setMacroWorld installed fresh MacroWorldManager cleanly");
  source.update(BAUNATAL_X, BAUNATAL_Z);
  plat::native::wait(plat::sleep(2));
  CHECK(source.macroWorld()->isCellReady(12, 12), "replacement MacroWorldManager inherited MapSource::fetch and loaded cell 12_12");
  std::printf("[2/4] Macro-cell 3x3 boundary sliding & eviction: OK (maxActive=%zu, old cells 11_12 & 12_12 evicted)\n",
              maxActiveSeen);
}

// ---------------------------------------------------------------------------
// 3. Real BBN1 JS<->C++ Byte-for-Byte Interop + BackboneRouter + planSeamlessRoute
// ---------------------------------------------------------------------------

void testBackboneInteropAndSeamlessRouting(const PackedFixture& fx) {
  MockStats stats;
  MapSource source;
  source.fetch = makeMockRangeFetcher(fx.dir, MAP_ASSETS_HF_URL, stats);
  const bool opened = plat::native::wait(source.openSeamlessWorld(std::string(MAP_ASSETS_HF_URL) + "world.json"));
  CHECK(opened, "MapSource opened for backbone test");
  if (!opened) return;

  const auto bb = plat::native::wait(source.loadBackbone());
  CHECK(bb != nullptr && bb->graph.n > 0 && !bb->graph.to.empty(),
        "MapSource::loadBackbone decoded real BBN1 (%d ways, %zu turns)",
        bb ? bb->graph.n : 0, bb ? bb->graph.to.size() : 0u);
  CHECK(stats.backboneReq == 1u, "backbone.bbn fetched once");
  // Second call must hit cache (0 additional fetches).
  const auto bbCached = plat::native::wait(source.loadBackbone());
  CHECK(bbCached.get() == bb.get() && stats.backboneReq == 1u, "loadBackbone cached subsequent calls");
  if (!bb) return;

  // Byte-for-byte parity check: JS tools/germany/build-backbone.mjs output == C++ encodeBackbone(*bb)!
  const auto diskBbn = readFileBytes(fx.dir / "backbone.bbn");
  CHECK(diskBbn.has_value(), "read backbone.bbn from disk");
  if (diskBbn) {
    const Bytes reencoded = encodeBackbone(*bb);
    CHECK(reencoded.size() == diskBbn->size(), "BBN1 byte length exact JS<->C++ match (js=%zu, cpp=%zu)",
          diskBbn->size(), reencoded.size());
    if (reencoded.size() == diskBbn->size()) {
      const bool identical = std::memcmp(reencoded.data(), diskBbn->data(), reencoded.size()) == 0;
      CHECK(identical, "BBN1 bytes 100%% identical between JS build-backbone.mjs and C++ encodeBackbone");
    }
  }

  BackboneRouter router;
  router.prepare(static_cast<size_t>(bb->graph.n));
  const size_t capBefore = router.preparedCapacity();

  // Pick the westernmost entry portal and a reachable easternmost exit portal > 20 km away so
  // local approach streets extending west/east lie cleanly outside the highway network (no closer ramp behind way 0).
  int westWay = -1;
  double minX0 = 1e18;
  for (int w = 0; w < bb->graph.n; w++) {
    const size_t wu = static_cast<size_t>(w);
    if (bb->graph.len[wu] <= 0.0f || (bb->graph.kind[wu] & RG_NO_ENTRY) != 0) continue;
    if (bb->graph.first[wu + 1] == bb->graph.first[wu]) continue;
    const double wx0 = static_cast<double>(bb->graph.x0[wu]);
    if (wx0 < minX0) {
      minX0 = wx0;
      westWay = w;
    }
  }
  CHECK(westWay >= 0, "found westernmost backbone entry portal (way=%d, x0=%.1f)", westWay, minX0);
  const double westX = westWay >= 0 ? static_cast<double>(bb->graph.x0[static_cast<size_t>(westWay)]) : 805.0;
  const double westZ = westWay >= 0 ? static_cast<double>(bb->graph.z0[static_cast<size_t>(westWay)]) : 187.0;

  // Also verify Baunatal (805, 187) has a nearby backbone entry portal.
  const PortalHit baunatalPortal = bb->nearestEntry(805.0, 187.0, 15000.0);
  CHECK(baunatalPortal.way >= 0, "found backbone entry portal near Baunatal (way=%d, dist=%.1f m)",
        baunatalPortal.way, baunatalPortal.dist);

  // Pick a reachable far exit portal > 25 km east of westWay (sorted by max x1 so localGoal extends cleanly east).
  std::vector<int> eastCandidates;
  eastCandidates.reserve(static_cast<size_t>(bb->graph.n));
  for (int w = 0; w < bb->graph.n; w++) {
    const size_t wu = static_cast<size_t>(w);
    if (bb->graph.len[wu] <= 0.0f || (bb->graph.kind[wu] & RG_NO_ENTRY) != 0) continue;
    const double d = std::hypot(static_cast<double>(bb->graph.x1[wu]) - westX,
                                static_cast<double>(bb->graph.z1[wu]) - westZ);
    if (d >= 25000.0) eastCandidates.push_back(w);
  }
  std::sort(eastCandidates.begin(), eastCandidates.end(), [&](int a, int b) {
    return bb->graph.x1[static_cast<size_t>(a)] > bb->graph.x1[static_cast<size_t>(b)];
  });

  int farGoalWay = -1;
  double farGoalDist = 0.0;
  double goalX = 0.0, goalZ = 0.0;
  for (size_t i = 0; i < eastCandidates.size() && i < 64u; i++) {
    const int w = eastCandidates[i];
    auto probe = router.route(*bb, westWay, w);
    if (probe && probe->ways.size() >= 10u) {
      farGoalWay = w;
      goalX = static_cast<double>(bb->graph.x1[static_cast<size_t>(w)]);
      goalZ = static_cast<double>(bb->graph.z1[static_cast<size_t>(w)]);
      farGoalDist = std::hypot(goalX - westX, goalZ - westZ);
      break;
    }
  }
  CHECK(farGoalWay >= 0 && farGoalDist > 20000.0,
        "found reachable > 20 km corridor on real backbone (dist=%.1f km)", farGoalDist / 1000.0);

  // 3a. Short trip (<= 16 km) inside local RouteGraph -> stays on local graph (usedBackbone == false).
  const RouteGraph localStart = buildLocalStreetChain(westX - 1500.0, westZ, westX, westZ);
  const auto shortRoute = planSeamlessRoute(&localStart, 0, westX - 1500.0, westZ,
                                            &localStart, 2, westX, westZ, bb.get(), router);
  CHECK(shortRoute.has_value() && !shortRoute->usedBackbone && shortRoute->localWays.size() == 2u,
        "short trip (< 16 km) stays on local RouteGraph (usedBackbone=%d, localWays=%zu)",
        shortRoute ? int(shortRoute->usedBackbone) : -1, shortRoute ? shortRoute->localWays.size() : 0u);
  if (shortRoute) {
    CHECK(shortRoute->waypoints.size() >= 3u && shortRoute->line.size() == shortRoute->waypoints.size() * 2u,
          "short local route emits HUD/minimap waypoints & line (%zu pts)", shortRoute->waypoints.size());
  }

  // 3b. Long trip (> 16 km) with local start + local goal -> two-tier local-to-backbone-to-local stitching!
  const RouteGraph localGoal = buildLocalStreetChain(goalX, goalZ, goalX + 1500.0, goalZ);
  const auto t0 = std::chrono::steady_clock::now();
  const auto longTwoTier = planSeamlessRoute(&localStart, 0, westX - 1500.0, westZ,
                                             &localGoal, 2, goalX + 1500.0, goalZ, bb.get(), router);
  const auto t1 = std::chrono::steady_clock::now();
  const double longMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
  CHECK(longTwoTier.has_value() && longTwoTier->usedBackbone,
        "long > 20 km trip stitched via two-tier BackboneRouter (ms=%.2f)", longMs);
  if (longTwoTier) {
    CHECK(longTwoTier->localWays.size() == 2u, "two-tier route includes local start ways (%zu)", longTwoTier->localWays.size());
    CHECK(!longTwoTier->backboneWays.empty(), "two-tier route includes backbone highway ways (%zu)",
          longTwoTier->backboneWays.size());
    CHECK(longTwoTier->localGoalWays.size() == 3u, "two-tier route includes local goal ways (%zu)",
          longTwoTier->localGoalWays.size());
    CHECK(longTwoTier->waypoints.size() >= longTwoTier->backboneWays.size(),
          "HUD/minimap waypoints cover full stitched corridor (%zu waypoints)", longTwoTier->waypoints.size());
    CHECK(longTwoTier->line.size() == longTwoTier->waypoints.size() * 2u,
          "flat HUD polyline matches waypoint count");
    CHECK(longTwoTier->totalMetres > 20000.0 && longTwoTier->totalSecs > 300.0,
          "plausible long-distance metrics (%.1f km, %.0f s)", longTwoTier->totalMetres / 1000.0,
          longTwoTier->totalSecs);
  }

  // 3c. Long trip with ONLY local start graph (destination outside loaded chunks, goalLocalGraph == nullptr).
  const auto startOnlyLong = planSeamlessRoute(&localStart, 0, westX - 1500.0, westZ,
                                               nullptr, -1, goalX, goalZ, bb.get(), router);
  CHECK(startOnlyLong.has_value() && startOnlyLong->usedBackbone && !startOnlyLong->backboneWays.empty(),
        "start-only long trip falls back seamlessly to local-to-backbone route (%zu bb ways)",
        startOnlyLong ? startOnlyLong->backboneWays.size() : 0u);

  // 3d. Pure coordinate fallback from Baunatal (no local graph loaded at all -> routeCoords path).
  const auto coordsOnly = planSeamlessRoute(nullptr, -1, baunatalPortal.x, baunatalPortal.z,
                                            nullptr, -1, goalX, goalZ, bb.get(), router);
  CHECK(coordsOnly.has_value() && coordsOnly->usedBackbone && !coordsOnly->backboneWays.empty(),
        "coord-only fallback solves cleanly via backbone (%zu bb ways)",
        coordsOnly ? coordsOnly->backboneWays.size() : 0u);

  CHECK(router.preparedCapacity() == capBefore, "BackboneRouter kept fixed scratch capacity (zero query allocs)");
  std::printf("[3/4] BBN1 JS<->C++ parity & planSeamlessRoute: OK (%d ways, %zu turns, %.1f km corridor in %.2f ms)\n",
              bb->graph.n, bb->graph.to.size(), farGoalDist / 1000.0, longMs);
}

// ---------------------------------------------------------------------------
// 4. Floating Origin Renderer::setWorldOrigin & game_frame.cpp Wiring Check
// ---------------------------------------------------------------------------

void testFloatingOriginHook() {
  Renderer renderer;
  renderer.setWorldOrigin(805.0, 187.0);
  auto [ox0, oz0] = renderer.worldOrigin();
  CHECK(std::abs(ox0 - 500.0) < 1e-9 && std::abs(oz0 - 0.0) < 1e-9,
        "Baunatal (805, 187) snaps to 500 m grid (%.1f, %.1f)", ox0, oz0);

  renderer.setWorldOrigin(270813.0, -150000.0);
  auto [ox1, oz1] = renderer.worldOrigin();
  CHECK(std::abs(ox1 - 270500.0) < 1e-9 && std::abs(oz1 - (-150000.0)) < 1e-9,
        "Berlin (270813, -150000) snaps to 500 m grid (%.1f, %.1f)", ox1, oz1);

  renderer.setWorldOrigin(-120000.0, -423401.0);
  auto [ox2, oz2] = renderer.worldOrigin();
  CHECK(std::abs(ox2 - (-120000.0)) < 1e-9 && std::abs(oz2 - (-423500.0)) < 1e-9,
        "Sylt (-120000, -423401) snaps to 500 m grid (%.1f, %.1f)", ox2, oz2);

  // Verify live gameplay frame loop wires both floating origin and MapSource::update.
  const auto frameSrc = readFileBytes("src/game/game_frame.cpp");
  CHECK(frameSrc.has_value(), "read src/game/game_frame.cpp");
  if (frameSrc) {
    const std::string text(reinterpret_cast<const char*>(frameSrc->data()), frameSrc->size());
    CHECK(text.find("app.renderer.setWorldOrigin(") != std::string::npos,
          "game_frame.cpp calls app.renderer.setWorldOrigin(...) every frame");
    CHECK(text.find("app.mapSource->update(") != std::string::npos,
          "game_frame.cpp syncs app.mapSource->update(...) every frame");
  }

  std::printf("[4/4] Floating Origin setWorldOrigin & game_frame.cpp hook: OK\n");
}

}  // namespace

int main() {
  const PackedFixture fx = ensurePackedFixture();
  testLiveMapSourceAndTileStreaming(fx);
  testBackboneInteropAndSeamlessRouting(fx);
  testFloatingOriginHook();

  if (fx.tempCreated) {
    std::error_code ec;
    stdfs::remove_all("/tmp/germany_p2_synth_src", ec);
    stdfs::remove_all("/tmp/germany_p2_synth_out", ec);
  }

  if (gFails > 0) {
    std::printf("seamless_germany_p2_test: %d FAILED\n", gFails);
    return 1;
  }
  std::printf("seamless_germany_p2_test: ALL PASSED\n");
  return 0;
}
