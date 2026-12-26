// LINK: engine world geo core platform
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Pan-Eurasian MacroWorld & Streaming Verification Suite (5 deg E .. 82.5 deg E, excluding Novosibirsk):
 *   1. Coordinate continuity, LCC round-trip & scale accuracy, 500 m floating-origin float32
 *      precision (< 1e-4 m), Novosibirsk exclusion (> 82.5 deg E), and OpenGL parity at
 *      5 deg E, Baunatal, Berlin, Warsaw, Moscow, Kazan, and Omsk.
 *   2. High-speed 200 km/h cross-border velocity lookahead prefetching (DE -> PL -> BY -> RU)
 *      and continent-wide city teleports with bounded active macro-cell counts.
 *   3. Strict O(1) LRU cache eviction (<= 300 MB budget) and graceful offline fallback &
 *      recovery for both MacroWorldManager and RegionTiles.
 *   4. Multi-country dry-run pack (6 HF shards + pan-Eurasian BBN1 backbone), live MapSource
 *      HTTP Range tile decoding, Region metadata parsing, and Baunatal -> Omsk routing.
 */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "geo/proj.h"
#include "platform/glhost.h"
#include "platform/json.h"
#include "platform/native/native.h"
#include "world/backbone.h"
#include "world/cover.h"
#include "spatial/grid.h"
#include "world/macroworld.h"
#include "world/mapsource.h"
#include "world/regions.h"
#include "spatial/regiontiles.h"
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

GridSet makeGridSet(const std::vector<std::pair<int, int>>& coords) {
  return GridSet::of(coords);
}

void writeSyntheticTile(const stdfs::path& outDir, int ix, int iz, double elev) {
  TileHeader h;
  h.v = 2;
  h.ix = ix;
  h.iz = iz;
  h.cx = gridStart(ix, TILE) + TILE * 0.5;
  h.cz = gridStart(iz, TILE) + TILE * 0.5;
  h.yBase = elev;
  h.size = TILE;
  h.terrainN = 5;
  h.terrainMin = elev - 5.0;
  h.terrainScale = 0.01;
  h.coverN = 16;
  const Bytes raw = packTile(h, {
                                    {"hgt", SectionArray(std::vector<uint16_t>(25, 500))},
                                    {"cov", SectionArray(std::vector<uint8_t>(256, static_cast<uint8_t>(COVER_GRASS)))},
                                });
  std::ofstream f(outDir / (tileKey(ix, iz) + ".fsb"), std::ios::binary);
  f.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
}

// ---------------------------------------------------------------------------
// 1. Coordinate Continuity, Float32 Floating-Origin Precision & GL Parity
// ---------------------------------------------------------------------------

void testEurasiaPrecisionAndFloatingOrigin() {
  CHECK(EURASIA_WEST_LIMIT_LON == 5.0 && EURASIA_EAST_LIMIT_LON == 82.5,
        "Eurasia domain limits are 5.0E .. 82.5E");
  CHECK(!isInsideEurasiaDomain(55.0084, 82.9357),
        "Novosibirsk city (55.0084N, 82.9357E) is strictly excluded from Eurasia domain");

  const WorldProjection lcc = WorldProjection::fromName("lcc_eurasia");
  struct CitySpec {
    const char* name;
    double lat;
    double lon;
    const char* iso;
  };
  const std::vector<CitySpec> cities = {
      {"WestDE_5E", 51.0000, 5.0000, "DE"},
      {"Baunatal", 51.2535, 9.4000, "DE"},
      {"Berlin", 52.5200, 13.4050, "DE"},
      {"Warsaw", 52.2297, 21.0122, "PL"},
      {"Vilnius", 54.6872, 25.2797, "LT"},
      {"Riga", 56.9496, 24.1052, "LV"},
      {"Tallinn", 59.4370, 24.7536, "EE"},
      {"Minsk", 53.9006, 27.5590, "BY"},
      {"Kyiv", 50.4501, 30.5234, "UA"},
      {"Moscow", 55.7558, 37.6173, "RU"},
      {"Kazan", 55.7961, 49.1064, "RU"},
      {"Yekaterinburg", 56.8389, 60.6057, "RU"},
      {"Omsk", 54.9885, 73.3242, "RU"},
      {"KochenevoWest", 55.0200, 82.2000, "RU"},
  };

  double maxRtErrM = 0.0;
  double maxF32ErrM = 0.0;
  double maxScalePct = 0.0;

  for (const auto& c : cities) {
    CHECK(isInsideEurasiaDomain(c.lat, c.lon), "%s lies inside Eurasia domain", c.name);
    const auto [wx, wz] = lcc.latLonToWorld(c.lat, c.lon);
    const auto [rlat, rlon] = lcc.worldToLatLon(wx, wz);
    const auto [bx, bz] = lcc.latLonToWorld(rlat, rlon);
    const double rtErr = std::hypot(bx - wx, bz - wz);
    maxRtErrM = std::max(maxRtErrM, rtErr);
    CHECK(rtErr < 1e-6, "%s round-trip error < 1e-6 m (got %.3e m)", c.name, rtErr);

    const double scaleErrPct = std::abs(lcc.scaleFactor(c.lat, c.lon) - 1.0) * 100.0;
    maxScalePct = std::max(maxScalePct, scaleErrPct);
    CHECK(scaleErrPct < 1.0, "%s conformal scale distortion < 1.0%% (got %.4f%%)", c.name, scaleErrPct);

    // 500 m floating-origin snapping guarantees sub-millimetre float32 GPU vertex precision
    // even at Omsk (> 4,100 km) and KochenevoWest (> 4,600 km from Baunatal).
    const double ox = std::floor(wx / 500.0) * 500.0;
    const double oz = std::floor(wz / 500.0) * 500.0;
    const float lx0 = static_cast<float>(wx - ox);
    const float lz0 = static_cast<float>(wz - oz);
    const float lx1 = static_cast<float>((wx + 0.01) - ox);
    const float lz1 = static_cast<float>((wz + 0.01) - oz);
    const double f32Err = std::max(std::abs(double(lx1 - lx0) - 0.01), std::abs(double(lz1 - lz0) - 0.01));
    maxF32ErrM = std::max(maxF32ErrM, f32Err);
    CHECK(f32Err < 1e-4, "%s 500 m floating-origin float32 jitter < 0.1 mm (got %.3e m)", c.name, f32Err);

    const int mx = macroIndex(wx);
    const int mz = macroIndex(wz);
    CHECK(mx >= -MACRO_ID_BIAS && mx < MACRO_ID_STRIDE - MACRO_ID_BIAS &&
              mz >= -MACRO_ID_BIAS && mz < MACRO_ID_STRIDE - MACRO_ID_BIAS,
          "%s cell (%d, %d) inside primary 512x512 pan-Eurasian frame", c.name, mx, mz);
    const int64_t gid = macroGlobalId(mx, mz, 12345u);
    int dmx = 0, dmz = 0;
    uint32_t dlid = 0;
    CHECK(decodeMacroGlobalId(gid, dmx, dmz, dlid) && dmx == mx && dmz == mz && dlid == 12345u,
          "%s 64-bit global ID round-trip", c.name);
  }

  // Continuous 5E -> 82.2E longitudinal sweep: verify strictly smooth world step lengths (zero jumps).
  double prevX = 0.0, prevZ = 0.0;
  for (int i = 0; i <= 100; i++) {
    const double t = static_cast<double>(i) / 100.0;
    const double lat = 51.0 + 4.0 * t;
    const double lon = 5.0 + (82.2 - 5.0) * t;
    const auto [wx, wz] = lcc.latLonToWorld(lat, lon);
    if (i > 0) {
      const double stepM = std::hypot(wx - prevX, wz - prevZ);
      CHECK(stepM > 40000.0 && stepM < 60000.0,
            "continuous sweep step %d smooth (%.1f m at lon=%.2fE)", i, stepM, lon);
    }
    prevX = wx;
    prevZ = wz;
  }

  // OpenGL Floating-Origin render parity across 5E, Baunatal, Berlin, Warsaw, Moscow, Kazan, Omsk.
  const int W = 160, H = 120;
  if (plat::gl::createContext("macroworld_eurasia_test", W, H)) {
    Renderer renderer;
    CHECK(renderer.init(), "Renderer::init() succeeded");
    renderer.setSize(W, H);

    auto renderAt = [&](double baseX, double baseZ) -> std::vector<uint8_t> {
      renderer.setWorldOrigin(baseX, baseZ);
      auto scene = make<Scene>();
      scene->background = Color(0x88b4dc);
      auto amb = ambientLight(Color(0xffffff), 0.35);
      auto sun = directionalLight(Color(0xfff4dc), 1.3);
      sun->position.set(baseX + 20.0, 32.0, baseZ + 18.0);
      sun->target->position.set(baseX, 0.0, baseZ);
      scene->add(amb, sun, sun->target);

      auto groundGeo = planeGeometry(50.0, 50.0);
      groundGeo->rotateX(-PI * 0.5);
      auto ground = make<Mesh>(groundGeo, lambert({.color = Color(0x7c8a72)}));
      ground->position.set(baseX, 0.0, baseZ);
      scene->add(ground);

      auto box = make<Mesh>(boxGeometry(3.0, 5.0, 3.0), phong({.color = Color(0xc85a3a)}));
      box->position.set(baseX - 2.0, 2.5, baseZ - 4.0);
      scene->add(box);

      auto cam = perspectiveCamera(50.0, static_cast<double>(W) / H, 0.2, 300.0);
      cam->position.set(baseX + 1.0, 6.5, baseZ + 15.0);
      cam->lookAt(baseX, 1.5, baseZ - 3.0);
      cam->updateMatrixWorld();

      renderer.render(*scene, *cam);
      std::vector<uint8_t> px(static_cast<size_t>(W * H * 4));
      renderer.readPixels(0, 0, W, H, px.data());
      return px;
    };

    const auto ref = renderAt(10.0, 10.0);
    for (const auto& [name, lat, lon] : std::vector<std::tuple<const char*, double, double>>{
             {"WestDE_5E", 51.0000, 5.0000},
             {"Baunatal", 51.2535, 9.4000},
             {"Berlin", 52.5200, 13.4050},
             {"Warsaw", 52.2297, 21.0122},
             {"Moscow", 55.7558, 37.6173},
             {"Kazan", 55.7961, 49.1064},
             {"Omsk", 54.9885, 73.3242},
         }) {
      const auto [wx, wz] = lcc.latLonToWorld(lat, lon);
      const auto img = renderAt(wx, wz);
      double sum = 0.0;
      const size_t n = img.size() / 4u;
      for (size_t i = 0; i < n; i++) {
        sum += (std::abs(int(ref[i * 4]) - int(img[i * 4])) +
                std::abs(int(ref[i * 4 + 1]) - int(img[i * 4 + 1])) +
                std::abs(int(ref[i * 4 + 2]) - int(img[i * 4 + 2]))) / 3.0;
      }
      const double meanDiff = sum / static_cast<double>(n);
      CHECK(meanDiff < 2.0, "%s GL floating-origin parity < 2.0/255 (got %.4f)", name, meanDiff);
    }
  }

  std::printf("[1/4] Eurasia Precision (5E..82.2E, excl. Novosibirsk) & Floating Origin: OK "
              "(maxRT=%.2e m, maxF32=%.2e m, maxScaleErr=%.3f%%)\n",
              maxRtErrM, maxF32ErrM, maxScalePct);
}

// ---------------------------------------------------------------------------
// 2. High-Speed 200 km/h Cross-Border Streaming & Multi-City Teleports
// ---------------------------------------------------------------------------

void testHighSpeedBorderStreamingAndTeleports() {
  const WorldProjection lcc = WorldProjection::fromName("lcc_eurasia");

  // Build an artificial DE -> PL border corridor (mx = 35..44, mz = 3) plus major city cells.
  std::vector<std::pair<int, int>> deCells, plCells, ruWestCells, ruSibCells, allCells;
  for (int mx = 35; mx <= 39; mx++) {
    for (int mz = 2; mz <= 4; mz++) deCells.emplace_back(mx, mz);
  }
  for (int mx = 40; mx <= 44; mx++) {
    for (int mz = 2; mz <= 4; mz++) plCells.emplace_back(mx, mz);
  }

  struct TeleportTarget {
    const char* name;
    double lat;
    double lon;
    const char* iso;
    const char* shardUrl;
  };
  const std::string urlDe = "https://huggingface.co/datasets/drivesim/map-assets/resolve/main/";
  const std::string urlPl = "https://huggingface.co/datasets/drivesim/world-pl/resolve/main/";
  const std::string urlRuW = "https://huggingface.co/datasets/drivesim/world-ru-west/resolve/main/";
  const std::string urlRuS = "https://huggingface.co/datasets/drivesim/world-ru-ural-siberia/resolve/main/";

  const std::vector<TeleportTarget> targets = {
      {"WestDE_5E", 51.0000, 5.0000, "DE", urlDe.c_str()},
      {"Baunatal", 51.2535, 9.4000, "DE", urlDe.c_str()},
      {"Berlin", 52.5200, 13.4050, "DE", urlDe.c_str()},
      {"Warsaw", 52.2297, 21.0122, "PL", urlPl.c_str()},
      {"Moscow", 55.7558, 37.6173, "RU", urlRuW.c_str()},
      {"Kazan", 55.7961, 49.1064, "RU", urlRuW.c_str()},
      {"Omsk", 54.9885, 73.3242, "RU", urlRuS.c_str()},
  };

  for (const auto& t : targets) {
    const auto [wx, wz] = lcc.latLonToWorld(t.lat, t.lon);
    const int mx = macroIndex(wx);
    const int mz = macroIndex(wz);
    if (std::string(t.shardUrl) == urlDe) deCells.emplace_back(mx, mz);
    else if (std::string(t.shardUrl) == urlPl) plCells.emplace_back(mx, mz);
    else if (std::string(t.shardUrl) == urlRuW) ruWestCells.emplace_back(mx, mz);
    else ruSibCells.emplace_back(mx, mz);
  }

  for (const auto& v : {deCells, plCells, ruWestCells, ruSibCells}) {
    allCells.insert(allCells.end(), v.begin(), v.end());
  }

  MacroWorldManifest manifest;
  manifest.version = 2;
  manifest.name = "Eurasia Streaming Test";
  manifest.projection = "lcc_eurasia";
  manifest.defaultCountry = "DE";
  manifest.baseUrl = urlDe;
  manifest.tileIndex = "tiles.mti";
  manifest.backbone = "";
  manifest.cells = makeGridSet(allCells);
  manifest.shards = {
      MacroShard{"world-de", urlDe, "DE", makeGridSet(deCells)},
      MacroShard{"world-pl", urlPl, "PL", makeGridSet(plCells)},
      MacroShard{"world-ru-west", urlRuW, "RU", makeGridSet(ruWestCells)},
      MacroShard{"world-ru-ural-siberia", urlRuS, "RU", makeGridSet(ruSibCells)},
  };

  // Pre-build a minimal MTI1 index with every localIdx mapped to [512, 1536) (1024 B tile payload).
  std::vector<MacroTileRecord> recs;
  recs.reserve(MACRO_TILES * MACRO_TILES);
  for (uint16_t i = 0; i < MACRO_TILES * MACRO_TILES; i++) {
    recs.push_back(MacroTileRecord{i, 512u, 1024u});
  }
  const Bytes mtiBytes = encodeMacroTileIndex(recs);
  const Bytes tileBody(1024u, 0x5Au);

  MacroWorldManager mgr(manifest);
  mgr.maxActiveCells = 18u;
  std::vector<std::string> fetchedUrls;
  mgr.fetch = [&](plat::Request req) -> Task<plat::Response> {
    fetchedUrls.push_back(req.url);
    plat::Response res;
    if (req.url.ends_with("/tiles.mti")) {
      res.status = 200;
      res.body = mtiBytes;
    } else if (req.url.ends_with("/tiles.tar")) {
      res.status = 206;
      res.body = tileBody;
    } else {
      res.status = 404;
    }
    co_await plat::sleep(0);
    co_return res;
  };

  // Drive east at 200 km/h (55.56 m/s) inside DE cell (38, 3) approaching DE|PL border at mx=40.
  const double borderZ = macroStart(3) + MACRO_SIZE * 0.5;
  const double deApproachX = macroStart(38) + MACRO_SIZE * 0.5;
  mgr.update(deApproachX, borderZ, 55.56, 0.0);
  plat::native::wait(plat::sleep(5));

  // Lookahead at 200 km/h (360 s = 20 km -> +2 cells ahead) must have prefetched Polish cell (40, 3)
  // BEFORE the vehicle even entered cell (39, 3) or crossed into Poland!
  CHECK(mgr.countryAt(deApproachX, borderZ) == "DE", "vehicle starts in DE");
  CHECK(mgr.isCellReady(40, 3), "200 km/h velocity lookahead prefetched Polish border cell (40, 3) ahead of crossing");
  bool hitPlShardAhead = false;
  for (const auto& u : fetchedUrls) {
    if (u.rfind(urlPl, 0) == 0 && u.find("/m/40_3/tiles.mti") != std::string::npos) hitPlShardAhead = true;
  }
  CHECK(hitPlShardAhead, "ahead border prefetch routed directly to drivesim/world-pl shard");

  // Continue driving east at 200 km/h across DE -> PL (mx = 38 -> 43) and verify trailing DE cells evict cleanly.
  for (int step = 0; step <= 40; step++) {
    const double x = deApproachX + step * 2000.0;  // 80 km total drive across border
    mgr.update(x, borderZ, 55.56, 0.0);
    plat::native::wait(plat::sleep(1));
    CHECK(mgr.activeCellCount() <= mgr.maxActiveCells,
          "activeCellCount %zu <= maxActiveCells %zu during 200 km/h drive", mgr.activeCellCount(), mgr.maxActiveCells);
  }
  const double plEndX = macroStart(43) + MACRO_SIZE * 0.5;
  CHECK(mgr.countryAt(plEndX, borderZ) == "PL", "crossed smoothly into PL");
  CHECK(!mgr.isCellActive(35, 3) && !mgr.isCellActive(36, 3), "trailing DE cells evicted after crossing border");
  CHECK(mgr.evictedCells > 0, "evictedCells > 0 after 80 km border drive (got %zu)", mgr.evictedCells);

  // Instant continent-wide teleports: Baunatal -> Berlin -> Warsaw -> Moscow -> Kazan -> Omsk -> WestDE_5E.
  for (const auto& t : targets) {
    fetchedUrls.clear();
    const auto [wx, wz] = lcc.latLonToWorld(t.lat, t.lon);
    mgr.update(wx, wz, 0.0, 0.0);
    plat::native::wait(plat::sleep(5));
    const int ix = gridIndex(wx, TILE);
    const int iz = gridIndex(wz, TILE);
    const plat::Response r = plat::native::wait(mgr.fetchTile(tileKey(ix, iz)));
    CHECK(r.ok() && r.body.size() == 1024u, "teleport to %s fetched tile cleanly (status=%d)", t.name, r.status);
    CHECK(mgr.countryAt(wx, wz) == t.iso, "teleport %s countryAt == %s", t.name, t.iso);
    CHECK(mgr.activeCellCount() <= mgr.maxActiveCells, "teleport %s respects maxActiveCells", t.name);
    bool routedRightShard = false;
    for (const auto& u : fetchedUrls) {
      if (u.rfind(t.shardUrl, 0) == 0 && u.ends_with("/tiles.tar")) routedRightShard = true;
    }
    CHECK(routedRightShard, "teleport %s Range tile fetch routed to shard %s", t.name, t.shardUrl);
  }

  std::printf("[2/4] 200 km/h Border Lookahead & Continent-Wide Teleports: OK (evictedCells=%zu, active=%zu)\n",
              mgr.evictedCells, mgr.activeCellCount());
}

// ---------------------------------------------------------------------------
// 3. Strict O(1) LRU Eviction (<= 300 MB Budget) & Offline Resilience
// ---------------------------------------------------------------------------

void testLruBudgetAndOfflineResilience() {
  // Verify default streaming cache budgets stay strictly <= 300 MB.
  CHECK(DEFAULT_STREAMING_CACHE_BYTES <= MAX_STREAMING_CACHE_BYTES &&
            MAX_STREAMING_CACHE_BYTES == 300u * 1024u * 1024u,
        "Default streaming budget (%zu MiB) <= 300 MB cap",
        DEFAULT_STREAMING_CACHE_BYTES / (1024u * 1024u));

  MacroWorldManifest manifest;
  manifest.version = 2;
  manifest.projection = "lcc_eurasia";
  manifest.baseUrl = "https://example.invalid/eurasia/";
  manifest.tileIndex = "tiles.mti";
  manifest.backbone = "";
  manifest.cells = makeGridSet({{12, 12}, {13, 12}});

  constexpr uint32_t TILE_BYTES = 48u * 1024u;
  std::vector<MacroTileRecord> recs;
  for (uint16_t i = 0; i < 64u; i++) {
    recs.push_back(MacroTileRecord{i, 512u + i * TILE_BYTES, TILE_BYTES});
  }
  const Bytes mtiBytes = encodeMacroTileIndex(recs);

  MacroWorldManager mgr(manifest);
  CHECK(mgr.maxCacheBytes <= MAX_STREAMING_CACHE_BYTES, "MacroWorldManager default maxCacheBytes <= 300 MB");
  // Set tight 320 KB budget to exercise heavy eviction determinism cleanly.
  mgr.maxCacheBytes = 320u * 1024u;

  bool networkOffline = false;
  int httpStatusWhenOffline = 0;
  int networkCalls = 0;
  mgr.fetch = [&](plat::Request req) -> Task<plat::Response> {
    networkCalls++;
    plat::Response res;
    if (networkOffline) {
      res.status = httpStatusWhenOffline;
      co_await plat::sleep(0);
      co_return res;
    }
    if (req.url.ends_with("/tiles.mti")) {
      res.status = 200;
      res.body = mtiBytes;
    } else if (req.url.ends_with("/tiles.tar")) {
      res.status = 206;
      res.body.assign(TILE_BYTES, 0x33u);
    } else {
      res.status = 404;
    }
    co_await plat::sleep(0);
    co_return res;
  };

  // Stream 24 tiles (24 * 48 KB = 1,152 KB > 3.6x budget) and assert strict RAM bound on every fetch!
  const int baseIx = 12 * MACRO_TILES;
  const int baseIz = 12 * MACRO_TILES;
  for (int i = 0; i < 24; i++) {
    const plat::Response r = plat::native::wait(mgr.fetchTile(tileKey(baseIx + i, baseIz)));
    CHECK(r.ok() && r.body.size() == TILE_BYTES, "tile %d fetched ok", i);
    CHECK(mgr.totalMemoryBytes() <= mgr.maxCacheBytes,
          "after tile %d: totalMemoryBytes (%zu) <= maxCacheBytes (%zu)",
          i, mgr.totalMemoryBytes(), mgr.maxCacheBytes);
  }
  CHECK(mgr.evictedTiles >= 16u, "LRU evicted old tiles cleanly (evicted=%zu)", mgr.evictedTiles);
  CHECK(!mgr.hasCachedTile(tileKey(baseIx, baseIz)), "oldest cold tile evicted");
  CHECK(mgr.hasCachedTile(tileKey(baseIx + 23, baseIz)), "newest hot tile resident");

  // Re-fetch hot tile -> must be an O(1) LRU cache hit with ZERO network calls!
  const int callsBeforeHit = networkCalls;
  const plat::Response hitResp = plat::native::wait(mgr.fetchTile(tileKey(baseIx + 23, baseIz)));
  CHECK(hitResp.ok() && networkCalls == callsBeforeHit && mgr.cacheHits == 1u,
        "LRU cache hit served with zero network calls (hits=%zu)", mgr.cacheHits);

  // Drop network completely (offline status 0): cached tile STILL works with zero network traffic!
  networkOffline = true;
  httpStatusWhenOffline = 0;
  const int callsBeforeOfflineHit = networkCalls;
  const plat::Response offHit = plat::native::wait(mgr.fetchTile(tileKey(baseIx + 23, baseIz)));
  CHECK(offHit.ok() && offHit.body.size() == TILE_BYTES && networkCalls == callsBeforeOfflineHit,
        "offline cached tile served instantaneously");

  // Request uncached tile in unloaded cell (13, 12) while offline with NO fallback -> graceful failure,
  // cell marked Status::Offline (NOT permanent Status::Missing!).
  const int cell13Ix = 13 * MACRO_TILES;
  const plat::Response offMiss = plat::native::wait(mgr.fetchTile(tileKey(cell13Ix, baseIz)));
  CHECK(!offMiss.ok() && mgr.isCellOffline(13, 12) && !mgr.isCellMissing(13, 12),
        "offline cell marked transient Offline, not permanent Missing");

  // Wire offlineFallback hook and fetch another uncached tile while offline (503) -> served via fallback!
  httpStatusWhenOffline = 503;
  mgr.offlineFallback = [&](std::string tk) -> Task<std::optional<Bytes>> {
    co_await plat::sleep(0);
    if (tk == tileKey(baseIx + 1, baseIz)) {
      co_return Bytes(128u, 0x77u);
    }
    co_return std::nullopt;
  };
  const plat::Response fbResp = plat::native::wait(mgr.fetchTile(tileKey(baseIx + 1, baseIz)));
  CHECK(fbResp.ok() && fbResp.body.size() == 128u && mgr.offlineFallbacks == 1u,
        "offlineFallback served uncached tile gracefully while offline");
  CHECK(mgr.hasCachedTile(tileKey(baseIx + 1, baseIz)), "fallback tile cached in LRU");

  // Restore network + clearOfflineFailures() -> cell (13, 12) recovers to Ready seamlessly!
  networkOffline = false;
  mgr.clearOfflineFailures();
  const plat::Response recovered = plat::native::wait(mgr.fetchTile(tileKey(cell13Ix, baseIz)));
  CHECK(recovered.ok() && mgr.isCellReady(13, 12) && !mgr.isCellOffline(13, 12),
        "cell (13, 12) recovered cleanly after network restored");

  // Also test RegionTiles bounded LRU cache + offline fallback.
  RegionTiles rtiles("https://example.invalid/parts/", "https://example.invalid/assets/");
  CHECK(rtiles.maxCacheBytes <= MAX_STREAMING_CACHE_BYTES, "RegionTiles default maxCacheBytes <= 300 MB");
  rtiles.maxCacheBytes = 128u * 1024u;
  bool rtOffline = false;
  int rtNetCalls = 0;
  rtiles.transport = [&](plat::Request req) -> Task<plat::Response> {
    rtNetCalls++;
    plat::Response res;
    if (rtOffline) {
      res.status = 0;
      co_await plat::sleep(0);
      co_return res;
    }
    if (req.url.ends_with(".json")) {
      std::string idxJson = "{\"file\":\"01.tar\",\"tiles\":{";
      for (int i = 0; i < 8; i++) {
        if (i > 0) idxJson += ",";
        idxJson += "\"" + std::to_string(i) + "_0\":[" + std::to_string(512 + i * 40960) + ",40960]";
      }
      idxJson += "}}";
      res.status = 200;
      res.body.assign(idxJson.begin(), idxJson.end());
    } else {
      res.status = 206;
      res.body.assign(40960u, 0x42u);
    }
    co_await plat::sleep(0);
    co_return res;
  };
  rtiles.offlineFallback = [&](std::string tk) -> Task<std::optional<Bytes>> {
    co_await plat::sleep(0);
    if (tk == "0_0") co_return Bytes(64u, 0x99u);
    co_return std::nullopt;
  };
  const bool rtOpened = plat::native::wait(rtiles.open({"01.tar"}));
  CHECK(rtOpened && rtiles.count() == 8u, "RegionTiles opened 8-tile part index");
  for (int i = 0; i < 6; i++) {
    const plat::Response rr = plat::native::wait(rtiles.fetch(std::to_string(i) + "_0"));
    CHECK(rr.ok() && rtiles.cachedTileBytes() <= rtiles.maxCacheBytes,
          "RegionTiles tile %d ok & cachedTileBytes (%zu) <= maxCacheBytes (%zu)",
          i, rtiles.cachedTileBytes(), rtiles.maxCacheBytes);
  }
  CHECK(rtiles.evictedTiles >= 3u, "RegionTiles evicted old tiles under tight budget");
  rtOffline = true;
  const int callsBeforeRtOff = rtNetCalls;
  const plat::Response rtCachedOff = plat::native::wait(rtiles.fetch("5_0"));
  CHECK(rtCachedOff.ok() && rtNetCalls == callsBeforeRtOff && rtiles.cacheHits >= 1u,
        "RegionTiles offline hit served from LRU");
  const plat::Response rtFbOff = plat::native::wait(rtiles.fetch("0_0"));
  CHECK(rtFbOff.ok() && rtFbOff.body.size() == 64u && rtiles.offlineFallbacks == 1u,
        "RegionTiles offlineFallback served evicted tile while offline");

  std::printf("[3/4] LRU Cache Budget (<= 300 MB) & Offline Resilience: OK "
              "(macroEvicted=%zu, rtEvicted=%zu, fallbacks=%zu+%zu)\n",
              mgr.evictedTiles, rtiles.evictedTiles, mgr.offlineFallbacks, rtiles.offlineFallbacks);
}

// ---------------------------------------------------------------------------
// 4. Multi-Country Dry-Run Pack (6 Shards) + Pan-Eurasian BBN1 Routing
// ---------------------------------------------------------------------------

void testMultiCountryPackAndBackbone() {
  // Region metadata parsing for "eurasia".
  Json regDoc;
  const std::string regJson =
      "{\"regions\":[{\"id\":\"eurasia\",\"name\":\"Eurasia Seamless\","
      "\"box\":[-400000,-2700000,4000000,1200000],\"projection\":\"lcc_eurasia\","
      "\"country\":\"DE\",\"worldUrl\":\"world.json\",\"tiles\":[]}]}";
  CHECK(Json::parse(regJson, regDoc), "parsed eurasia regions.json snippet");
  const auto regIndex = parseRegions(regDoc);
  CHECK(regIndex.has_value() && regIndex->regions.size() == 1u, "parseRegions accepted eurasia region");
  if (regIndex && !regIndex->regions.empty()) {
    const Region& r = regIndex->regions[0];
    CHECK(r.seamless && r.isSeamless() && r.projection == "lcc_eurasia" && r.country == "DE",
          "Region eurasia parsed seamless=true, projection=lcc_eurasia, country=DE");
  }

  // End-to-end multi-country pack-macro-cell.mjs + build-backbone.mjs + upload-hf.py --dry-run!
  const WorldProjection lcc = WorldProjection::fromName("lcc_eurasia");
  const stdfs::path tmpRoot = "/tmp/macroworld_eurasia_test_pack";
  const stdfs::path srcTiles = tmpRoot / "src_tiles";
  const stdfs::path outDir = tmpRoot / "out";
  stdfs::remove_all(tmpRoot);
  stdfs::create_directories(srcTiles);
  stdfs::create_directories(outDir);

  struct PackSample {
    const char* name;
    double lat;
    double lon;
    const char* iso;
    const char* shardId;
    const char* baseUrl;
    double elev;
  };
  const std::string baseDe = "https://huggingface.co/datasets/drivesim/map-assets/resolve/main/";
  const std::string basePl = "https://huggingface.co/datasets/drivesim/world-pl/resolve/main/";
  const std::string baseBalt = "https://huggingface.co/datasets/drivesim/world-baltics/resolve/main/";
  const std::string baseByUa = "https://huggingface.co/datasets/drivesim/world-by-ua/resolve/main/";
  const std::string baseRuW = "https://huggingface.co/datasets/drivesim/world-ru-west/resolve/main/";
  const std::string baseRuS = "https://huggingface.co/datasets/drivesim/world-ru-ural-siberia/resolve/main/";

  const std::vector<PackSample> samples = {
      {"WestDE_5E", 51.0000, 5.0000, "DE", "world-de", baseDe.c_str(), 45.0},
      {"Baunatal", 51.2535, 9.4000, "DE", "world-de", baseDe.c_str(), 195.0},
      {"Berlin", 52.5200, 13.4050, "DE", "world-de", baseDe.c_str(), 36.0},
      {"Warsaw", 52.2297, 21.0122, "PL", "world-pl", basePl.c_str(), 112.0},
      {"Vilnius", 54.6872, 25.2797, "LT", "world-baltics", baseBalt.c_str(), 124.0},
      {"Riga", 56.9496, 24.1052, "LV", "world-baltics", baseBalt.c_str(), 12.0},
      {"Minsk", 53.9006, 27.5590, "BY", "world-by-ua", baseByUa.c_str(), 220.0},
      {"Kyiv", 50.4501, 30.5234, "UA", "world-by-ua", baseByUa.c_str(), 179.0},
      {"Moscow", 55.7558, 37.6173, "RU", "world-ru-west", baseRuW.c_str(), 156.0},
      {"Kazan", 55.7961, 49.1064, "RU", "world-ru-west", baseRuW.c_str(), 78.0},
      {"Omsk", 54.9885, 73.3242, "RU", "world-ru-ural-siberia", baseRuS.c_str(), 87.0},
  };

  for (const auto& s : samples) {
    const auto [wx, wz] = lcc.latLonToWorld(s.lat, s.lon);
    writeSyntheticTile(srcTiles, gridIndex(wx, TILE), gridIndex(wz, TILE), s.elev);
  }
  // Also write a Novosibirsk tile (> 82.5E) into srcTiles to verify automatic exclusion by pack-macro-cell.mjs!
  const auto [nskX, nskZ] = lcc.latLonToWorld(55.0084, 82.9357);
  const int nskIx = gridIndex(nskX, TILE), nskIz = gridIndex(nskZ, TILE);
  const auto [nskMx, nskMz] = macroOfTile(nskIx, nskIz);
  writeSyntheticTile(srcTiles, nskIx, nskIz, 150.0);

  for (const auto& s : samples) {
    const auto [wx, wz] = lcc.latLonToWorld(s.lat, s.lon);
    const auto [mx, mz] = macroOfTile(gridIndex(wx, TILE), gridIndex(wz, TILE));
    std::string cellList = macroCellKey(mx, mz);
    if (std::string(s.name) == "Omsk") {
      cellList += "," + macroCellKey(nskMx, nskMz);  // Novosibirsk must be filtered out automatically!
    }
    const std::string cmd =
        "node tools/germany/pack-macro-cell.mjs --in " + srcTiles.string() + " --out " + outDir.string() +
        " --name \"Eurasia Seamless\" --projection lcc_eurasia --default-country DE --base-url " + baseDe +
        " --shard " + s.shardId + " --shard-base-url " + s.baseUrl + " --country " + s.iso +
        " --cells " + cellList + " > /dev/null";
    CHECK(std::system(cmd.c_str()) == 0, "packed %s into shard %s", s.name, s.shardId);
  }

  // Build pan-Eurasian corridor backbone.bbn (including a Novosibirsk point to verify cutoff exclusion).
  const stdfs::path corrFile = tmpRoot / "corridors.json";
  {
    std::ofstream cf(corrFile);
    cf << R"({
      "projection": "lcc_eurasia",
      "corridors": [
        {
          "name": "E30-Trans-Eurasia",
          "cls": "motorway",
          "speed": 120,
          "points": [
            {"lat": 51.0000, "lon": 5.0000},
            {"lat": 51.2535, "lon": 9.4000},
            {"lat": 52.5200, "lon": 13.4050},
            {"lat": 52.2297, "lon": 21.0122},
            {"lat": 53.9006, "lon": 27.5590},
            {"lat": 55.7558, "lon": 37.6173},
            {"lat": 55.7961, "lon": 49.1064},
            {"lat": 56.8389, "lon": 60.6057},
            {"lat": 54.9885, "lon": 73.3242},
            {"lat": 55.0200, "lon": 82.2000},
            {"lat": 55.0084, "lon": 82.9357}
          ]
        },
        {
          "name": "E67-Via-Baltica",
          "cls": "trunk",
          "speed": 100,
          "points": [
            {"lat": 52.2297, "lon": 21.0122},
            {"lat": 54.6872, "lon": 25.2797},
            {"lat": 56.9496, "lon": 24.1052}
          ]
        }
      ]
    })";
  }
  const std::string bbCmd =
      "node tools/germany/build-backbone.mjs --in " + corrFile.string() +
      " --out " + (outDir / "backbone.bbn").string() + " --projection lcc_eurasia --portal-snap 25 > /dev/null";
  CHECK(std::system(bbCmd.c_str()) == 0, "built pan-Eurasian BBN1 backbone");

  // Validate full 6-shard dataset via upload-hf.py --dry-run (never pushes!).
  const int hfRc = std::system(
      ("python3 tools/germany/upload-hf.py --dir " + outDir.string() + " --dry-run > /dev/null").c_str());
  CHECK(hfRc == 0, "upload-hf.py --dry-run validated 6-shard Eurasia dataset + backbone (rc=%d)", hfRc);

  // Serve all 6 shard URLs into live MapSource + decode tiles + run Baunatal -> Omsk BackboneRouter!
  MapSource source;
  source.fetch = [&](plat::Request req) -> Task<plat::Response> {
    plat::Response res;
    const std::string clean = req.url.substr(0, req.url.find_first_of("?#"));
    std::string rel;
    for (const std::string& pref : {baseDe, basePl, baseBalt, baseByUa, baseRuW, baseRuS}) {
      if (clean.rfind(pref, 0) == 0) {
        rel = clean.substr(pref.size());
        break;
      }
    }
    if (rel.empty()) {
      res.status = 404;
      co_await plat::sleep(0);
      co_return res;
    }
    const stdfs::path fp = outDir / rel;
    std::string rangeHdr;
    for (const auto& [k, v] : req.headers) {
      if (k == "Range" || k == "range") rangeHdr = v;
    }
    if (!rangeHdr.empty()) {
      uint64_t r0 = 0, r1 = 0;
      if (parseRangeHeader(rangeHdr, r0, r1)) {
        if (auto sl = readFileSlice(fp, r0, r1)) {
          res.status = 206;
          res.body = std::move(*sl);
          co_await plat::sleep(0);
          co_return res;
        }
      }
      res.status = 404;
      co_await plat::sleep(0);
      co_return res;
    }
    if (auto full = readFileBytes(fp)) {
      res.status = 200;
      res.body = std::move(*full);
    } else {
      res.status = 404;
    }
    co_await plat::sleep(0);
    co_return res;
  };

  const bool opened = plat::native::wait(source.openSeamlessWorld(baseDe + "world.json"));
  CHECK(opened && source.isSeamless() && source.macroWorld() != nullptr, "MapSource opened 6-shard Eurasia world");
  if (opened && source.macroWorld()) {
    CHECK(!source.macroWorld()->hasCell(nskMx, nskMz), "Novosibirsk cell excluded from live MacroWorldManifest");
    CHECK(source.macroWorld()->manifest().shards.size() == 6u, "all 6 regional HF shards loaded");

    for (const auto& s : samples) {
      const auto [wx, wz] = lcc.latLonToWorld(s.lat, s.lon);
      CHECK(source.countryAt(wx, wz) == s.iso, "%s countryAt == %s (got %s)",
            s.name, s.iso, source.countryAt(wx, wz).c_str());
      const int ix = gridIndex(wx, TILE), iz = gridIndex(wz, TILE);
      const plat::Response tr = plat::native::wait(source.tile(tileKey(ix, iz)));
      CHECK(tr.ok(), "%s live Range tile fetch ok", s.name);
      if (tr.ok()) {
        const Bytes plain = plat::isGzip(tr.body) ? plat::gunzip(tr.body) : tr.body;
        const auto td = unpackTile(plain);
        CHECK(td.header.ix == ix && td.header.iz == iz && std::abs(td.header.yBase - s.elev) < 1e-3,
              "%s decoded real .fsb tile (elev=%.1f)", s.name, td.header.yBase);
      }
    }

    // Load real pan-Eurasian BBN1 backbone into BackboneRouter and route Baunatal -> Omsk!
    const auto bbBytes = plat::native::wait(source.macroWorld()->fetchBackboneBytes());
    CHECK(bbBytes.has_value() && !bbBytes->empty(), "fetched pan-Eurasian backbone.bbn");
    if (bbBytes) {
      const auto bb = decodeBackbone(*bbBytes);
      CHECK(bb.has_value() && bb->graph.n > 500, "decoded pan-Eurasian BBN1 graph (%d ways)",
            bb ? bb->graph.n : 0);
      if (bb) {
        // Verify no way in backbone extends east of 82.5E (Novosibirsk excluded).
        for (int i = 0; i < bb->graph.n; i++) {
          const auto [la1, lo1] = lcc.worldToLatLon(bb->graph.x1[i], bb->graph.z1[i]);
          (void)la1;
          CHECK(lo1 <= EURASIA_EAST_LIMIT_LON + 1e-3, "backbone way %d end lon %.3fE <= 82.5E", i, lo1);
        }

        BackboneRouter router;
        router.prepare(static_cast<size_t>(bb->graph.n));
        const auto [bauX, bauZ] = lcc.latLonToWorld(51.2535, 9.4000);
        const auto [omskX, omskZ] = lcc.latLonToWorld(54.9885, 73.3242);
        const auto t0 = std::chrono::steady_clock::now();
        const auto route = planSeamlessRoute(nullptr, -1, bauX, bauZ, nullptr, -1, omskX, omskZ, &*bb, router);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        CHECK(route.has_value() && route->usedBackbone && route->totalMetres > 3800000.0 && route->totalMetres < 5000000.0,
              "Baunatal -> Omsk pan-Eurasian BBN1 route found (%.1f km in %.2f ms)",
              route ? route->totalMetres / 1000.0 : 0.0, ms);

        // Also route cross-corridor Baunatal -> Riga (via stitched Warsaw junction!).
        const auto [rigaX, rigaZ] = lcc.latLonToWorld(56.9496, 24.1052);
        const auto balticRoute = planSeamlessRoute(nullptr, -1, bauX, bauZ, nullptr, -1, rigaX, rigaZ, &*bb, router);
        CHECK(balticRoute.has_value() && balticRoute->usedBackbone && balticRoute->totalMetres > 1100000.0,
              "Baunatal -> Riga Via Baltica stitched route found (%.1f km)",
              balticRoute ? balticRoute->totalMetres / 1000.0 : 0.0);
      }
    }
  }

  stdfs::remove_all(tmpRoot);
  std::printf("[4/4] 6-Shard Multi-Country Pack + BBN1 Routing: OK\n");
}

}  // namespace

int main() {
  testEurasiaPrecisionAndFloatingOrigin();
  testHighSpeedBorderStreamingAndTeleports();
  testLruBudgetAndOfflineResilience();
  testMultiCountryPackAndBackbone();
  if (gFails > 0) {
    std::printf("macroworld_eurasia_test: %d FAILED\n", gFails);
    return 1;
  }
  std::printf("macroworld_eurasia_test: ALL PASSED\n");
  return 0;
}
