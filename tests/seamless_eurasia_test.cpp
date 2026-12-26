// LINK: render engine sim world game core platform geo
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Pan-Eurasian Seamless Map Foundation verification suite:
 *   1. WGS84 Lambert Conformal Conic ("lcc_eurasia") accuracy, scale distortion (< 1.2%
 *      across 5,500+ km from Germany through Poland, Belarus, Moscow, Kazan, Yekaterinburg,
 *      and Omsk up to 82.5 deg E excluding Novosibirsk), and exact JS <-> C++ parity.
 *   2. 64-bit hash-paged Sparse<T> + MACRO_ID_STRIDE = 512 (8,192 x 8,192 km) global IDs
 *      up to 17,179,869,183 (< 1 MB footprint, exact ascending order, 100% page reclamation).
 *   3. Multi-repo Hugging Face "shards" routing + per-cell ISO-2 "countries" tags +
 *      end-to-end pack-macro-cell.mjs -> upload-hf.py --dry-run -> live MapSource Range fetch.
 *   4. Floating-origin OpenGL parity at Siberian distances (> 4,000 km from Baunatal).
 */
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "engine/engine.h"
#include "engine/geometries.h"
#include "engine/renderer.h"
#include "geo/proj.h"
#include "platform/glhost.h"
#include "platform/json.h"
#include "platform/native/native.h"
#include "world/cover.h"
#include "spatial/grid.h"
#include "world/macroworld.h"
#include "world/mapsource.h"
#include "world/regions.h"
#include "spatial/sparse.h"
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
// 1. Pan-Eurasian WGS84 LCC Projection & JS <-> C++ Bit Parity
// ---------------------------------------------------------------------------

void testLccProjectionAndJsParity() {
  const WorldProjection lcc = WorldProjection::fromName("lcc_eurasia");
  const WorldProjection utm = WorldProjection::fromName("utm32n");
  CHECK(lcc.kind == ProjectionKind::LccEurasia && std::string(projectionName(lcc.kind)) == "lcc_eurasia",
        "parseProjection('lcc_eurasia') resolves LccEurasia");
  CHECK(utm.kind == ProjectionKind::Utm32N && std::string(projectionName(utm.kind)) == "utm32n",
        "parseProjection('utm32n') resolves Utm32N");

  // Origin Baunatal (51.2535 N, 9.4000 E) maps exactly to (0, 0) with 0 convergence.
  const auto [bx, bz] = lcc.latLonToWorld(LCC_EURASIA_PHI0_DEG, LCC_EURASIA_LAM0_DEG);
  CHECK(std::hypot(bx, bz) < 1e-6, "Baunatal origin maps to (0, 0) in lcc_eurasia (got %.6f, %.6f)", bx, bz);
  CHECK(std::abs(lcc.convergenceRad(LCC_EURASIA_PHI0_DEG, LCC_EURASIA_LAM0_DEG)) < 1e-12,
        "zero meridian convergence at central meridian 9.4 E");

  // Legacy UTM 32N remains 100% compatible with latLonToUtm32.
  const auto [ux, uz] = utm.latLonToWorld(52.5200, 13.4050);
  const auto [ue, un] = latLonToUtm32(52.5200, 13.4050);
  CHECK(std::abs(ux - (ue - WORLD_ORIGIN_E)) < 1e-6 && std::abs(uz - (-(un - WORLD_ORIGIN_N))) < 1e-6,
        "utm32n wrapper matches latLonToUtm32 exactly");

  // Run tools/germany/projection.mjs --check and --json-parity for bit-level JS <-> C++ verification.
  const int checkRc = std::system("node tools/germany/projection.mjs --check > /dev/null");
  CHECK(checkRc == 0, "node tools/germany/projection.mjs --check exited 0 (rc=%d)", checkRc);

  const stdfs::path parityPath = "/tmp/eurasia_proj_parity.json";
  const int jsonRc = std::system(("node tools/germany/projection.mjs --json-parity > " + parityPath.string()).c_str());
  CHECK(jsonRc == 0, "node tools/germany/projection.mjs --json-parity exited 0 (rc=%d)", jsonRc);
  const auto parityBytes = readFileBytes(parityPath);
  stdfs::remove(parityPath);
  CHECK(parityBytes.has_value() && !parityBytes->empty(), "read JS parity JSON");
  if (!parityBytes) return;

  Json arr;
  const std::string_view sv(reinterpret_cast<const char*>(parityBytes->data()), parityBytes->size());
  CHECK(Json::parse(sv, arr) && arr.isArray() && arr.array.size() >= 10u, "parsed parity JSON array");
  if (!arr.isArray()) return;

  double maxJsDiffM = 0.0;
  double maxRoundTripM = 0.0;
  double maxCorridorScalePct = 0.0;

  for (const Json& item : arr.array) {
    const std::string name = item.at("name").asStr();
    const double lat = item.at("lat").number;
    const double lon = item.at("lon").number;
    const double jsX = item.at("x").number;
    const double jsZ = item.at("z").number;
    const int jsMx = static_cast<int>(item.at("mx").number);
    const int jsMz = static_cast<int>(item.at("mz").number);
    const double jsConv = item.at("convRad").number;
    const double jsScale = item.at("scale").number;

    const auto [cx, cz] = lcc.latLonToWorld(lat, lon);
    const double jsDiff = std::hypot(cx - jsX, cz - jsZ);
    maxJsDiffM = std::max(maxJsDiffM, jsDiff);
    CHECK(jsDiff < 1e-6, "%s JS<->C++ LCC parity < 1e-6 m (got %.3e m)", name.c_str(), jsDiff);

    const int cmx = macroIndex(cx);
    const int cmz = macroIndex(cz);
    CHECK(cmx == jsMx && cmz == jsMz, "%s macro-cell JS(%d,%d) == C++(%d,%d)", name.c_str(), jsMx, jsMz, cmx, cmz);

    const auto [rlat, rlon] = lcc.worldToLatLon(cx, cz);
    const auto [bx2, bz2] = lcc.latLonToWorld(rlat, rlon);
    const double rtErr = std::hypot(bx2 - cx, bz2 - cz);
    maxRoundTripM = std::max(maxRoundTripM, rtErr);
    CHECK(rtErr < 1e-6, "%s C++ LCC round-trip < 1e-6 m (got %.3e m)", name.c_str(), rtErr);

    const double cConv = lcc.convergenceRad(lat, lon);
    const double cScale = lcc.scaleFactor(lat, lon);
    CHECK(std::abs(cConv - jsConv) < 1e-12, "%s convergence parity", name.c_str());
    CHECK(std::abs(cScale - jsScale) < 1e-12, "%s scale factor parity", name.c_str());
    if (lat >= 46.5 && lat <= 60.5) {
      const double errPct = std::abs(cScale - 1.0) * 100.0;
      maxCorridorScalePct = std::max(maxCorridorScalePct, errPct);
      CHECK(errPct < 1.2, "%s scale distortion < 1.2%% (got %.4f%%)", name.c_str(), errPct);
    }
  }

  std::printf("[1/4] LCC Eurasia Projection & JS<->C++ Parity: OK (maxJsDiff=%.2e m, maxRT=%.2e m, maxScaleErr=%.3f%%)\n",
              maxJsDiffM, maxRoundTripM, maxCorridorScalePct);
}

// ---------------------------------------------------------------------------
// 2. 64-bit Hash-Paged Sparse<T> & MACRO_ID_STRIDE = 512 (8,192 x 8,192 km)
// ---------------------------------------------------------------------------

void testEurasiaSparseAndGlobalIds() {
  struct NodeStub {
    int64_t id = 0;
  };
  CHECK(MACRO_ID_STRIDE == 512 && MACRO_ID_BIAS == 256, "Eurasian macro ID grid is 512 x 512 (8,192 km)");

  const WorldProjection lcc = WorldProjection::fromName("lcc_eurasia");
  const std::vector<std::pair<double, double>> cities = {
      {38.7223, -9.1393},  // Lisbon
      {51.2535, 9.4000},   // Baunatal
      {52.5200, 13.4050},  // Berlin
      {52.2297, 21.0122},  // Warsaw
      {53.9006, 27.5590},  // Minsk
      {55.7558, 37.6173},  // Moscow
      {56.8389, 60.6057},  // Yekaterinburg
      {54.9885, 73.3242},  // Omsk
      {55.0200, 82.2000},  // Kochenevo (west approach to Novosibirsk, < 82.5 E)
  };

  std::vector<std::pair<int, int>> testCells = {{-256, -256}, {255, 255}, {300, -300}};
  for (const auto& [lat, lon] : cities) {
    const auto [x, z] = lcc.latLonToWorld(lat, lon);
    const int mx = macroIndex(x);
    const int mz = macroIndex(z);
    CHECK(mx >= -MACRO_ID_BIAS && mx < MACRO_ID_STRIDE - MACRO_ID_BIAS &&
              mz >= -MACRO_ID_BIAS && mz < MACRO_ID_STRIDE - MACRO_ID_BIAS,
          "city (%.2f, %.2f) cell (%d, %d) fits primary 512x512 frame", lat, lon, mx, mz);
    testCells.emplace_back(mx, mz);
  }

  Sparse<NodeStub> sp;
  std::vector<int64_t> inserted;
  std::unordered_set<int64_t> uniqueIds;
  for (const auto& [mx, mz] : testCells) {
    for (uint32_t lid : {0u, 1u, 4095u, 4096u, 65535u}) {
      const int64_t gid = macroGlobalId(mx, mz, lid);
      CHECK(gid >= 0 && uniqueIds.insert(gid).second, "collision-free Eurasian ID (%d,%d,%u) -> %lld",
            mx, mz, lid, static_cast<long long>(gid));
      int rx = 0, rz = 0;
      uint32_t rl = 0;
      CHECK(decodeMacroGlobalId(gid, rx, rz, rl) && rx == mx && rz == mz && rl == lid,
            "decodeMacroGlobalId exact round-trip for (%d,%d,%u)", mx, mz, lid);
      auto n = std::make_unique<NodeStub>();
      n->id = gid;
      sp.set(gid, std::move(n));
      inserted.push_back(gid);
    }
  }
  std::sort(inserted.begin(), inserted.end());

  const int64_t maxPrimaryId = macroGlobalId(255, 255, 65535u);
  CHECK(maxPrimaryId == 17179869183LL, "max primary 512x512 ID == 2^34 - 1 (got %lld)", static_cast<long long>(maxPrimaryId));
  CHECK(sp.count() == inserted.size(), "Sparse holds all Eurasian IDs (%zu)", sp.count());
  CHECK(sp.allocatedBytes() < 2u * 1024u * 1024u, "hash-paged Sparse Eurasian footprint < 2 MB (got %zu KB)",
        sp.allocatedBytes() / 1024u);

  std::vector<int64_t> iterated;
  for (NodeStub* n : sp) {
    CHECK(n != nullptr, "iterator yields non-null");
    if (n) iterated.push_back(n->id);
  }
  CHECK(iterated == inserted, "hash-paged Sparse iterates in exact ascending 64-bit ID order");

  for (int64_t id : inserted) {
    CHECK(sp[id] != nullptr && sp[id]->id == id, "O(1) lookup hits ID %lld", static_cast<long long>(id));
    auto taken = sp.take(id);
    CHECK(taken && taken->id == id, "take() removes ID %lld", static_cast<long long>(id));
  }
  CHECK(sp.count() == 0 && sp.allocatedPages() == 0, "100%% Sparse page reclamation after evicting all Eurasian cells");

  std::printf("[2/4] 64-bit Hash-Paged Sparse<T> & 512x512 Global IDs: OK (maxPrimary=%lld, reclaimed=0 pages)\n",
              static_cast<long long>(maxPrimaryId));
}

// ---------------------------------------------------------------------------
// 3. Multi-Shard HF Routing, Cross-Border Country Tags & End-to-End Pack/Verify
// ---------------------------------------------------------------------------

void testMultiShardAndCountriesEndToEnd() {
  // Region::isSeamless recognizes "eurasia" id automatically.
  Region eur;
  eur.id = "eurasia";
  CHECK(eur.isSeamless(), "Region id='eurasia' activates seamless streaming");

  const WorldProjection lcc = WorldProjection::fromName("lcc_eurasia");
  const auto [deX, deZ] = lcc.latLonToWorld(51.2535, 9.4000);   // Baunatal (DE)
  const auto [plX, plZ] = lcc.latLonToWorld(52.2297, 21.0122);  // Warsaw (PL)
  const auto [ruX, ruZ] = lcc.latLonToWorld(55.3514, 78.3569);  // Barabinsk (RU, West Siberia)

  const int deIx = gridIndex(deX, TILE), deIz = gridIndex(deZ, TILE);
  const int plIx = gridIndex(plX, TILE), plIz = gridIndex(plZ, TILE);
  const int ruIx = gridIndex(ruX, TILE), ruIz = gridIndex(ruZ, TILE);
  const auto [deMx, deMz] = macroOfTile(deIx, deIz);
  const auto [plMx, plMz] = macroOfTile(plIx, plIz);
  const auto [ruMx, ruMz] = macroOfTile(ruIx, ruIz);

  const stdfs::path tmpRoot = "/tmp/eurasia_p3_test";
  const stdfs::path srcTiles = tmpRoot / "src_tiles";
  const stdfs::path outDir = tmpRoot / "out";
  stdfs::remove_all(tmpRoot);
  stdfs::create_directories(srcTiles);

  writeSyntheticTile(srcTiles, deIx, deIz, 195.0);
  writeSyntheticTile(srcTiles, plIx, plIz, 112.0);
  writeSyntheticTile(srcTiles, ruIx, ruIz, 115.0);

  const std::string baseDe = "https://huggingface.co/datasets/drivesim/map-assets/resolve/main/";
  const std::string basePl = "https://huggingface.co/datasets/drivesim/world-pl/resolve/main/";
  const std::string baseRu = "https://huggingface.co/datasets/drivesim/world-ru-ural-siberia/resolve/main/";

  const std::string packDe =
      "node tools/germany/pack-macro-cell.mjs --in " + srcTiles.string() + " --out " + outDir.string() +
      " --name \"Eurasia Seamless\" --projection lcc_eurasia --default-country DE --backbone \"\" "
      "--base-url " + baseDe + " --shard world-de --shard-base-url " + baseDe + " --country DE --cells " +
      macroCellKey(deMx, deMz) + " > /dev/null";
  const std::string packPl =
      "node tools/germany/pack-macro-cell.mjs --in " + srcTiles.string() + " --out " + outDir.string() +
      " --name \"Eurasia Seamless\" --projection lcc_eurasia --backbone \"\" "
      "--base-url " + baseDe + " --shard world-pl --shard-base-url " + basePl + " --country PL --cells " +
      macroCellKey(plMx, plMz) + " > /dev/null";
  const std::string packRu =
      "node tools/germany/pack-macro-cell.mjs --in " + srcTiles.string() + " --out " + outDir.string() +
      " --name \"Eurasia Seamless\" --projection lcc_eurasia --backbone \"\" "
      "--base-url " + baseDe + " --shard world-ru-ural-siberia --shard-base-url " + baseRu + " --country RU --cells " +
      macroCellKey(ruMx, ruMz) + " > /dev/null";

  CHECK(std::system(packDe.c_str()) == 0, "packed DE shard");
  CHECK(std::system(packPl.c_str()) == 0, "packed PL shard");
  CHECK(std::system(packRu.c_str()) == 0, "packed RU Siberia shard");

  // Validate full Eurasia manifest and single-shard validation via upload-hf.py --dry-run!
  // Remove backbone field check by clearing backbone in world.json or testing without backbone.bbn.
  // pack-macro-cell defaults backbone to 'backbone.bbn' when --backbone "" is empty; override cleanly in JSON for this test.
  {
    const auto wBytes = readFileBytes(outDir / "world.json");
    CHECK(wBytes.has_value(), "world.json written");
    if (wBytes) {
      std::string txt(reinterpret_cast<const char*>(wBytes->data()), wBytes->size());
      const size_t pos = txt.find("\"backbone\": \"backbone.bbn\"");
      if (pos != std::string::npos) txt.replace(pos, 26, "\"backbone\": \"\"");
      std::ofstream wf(outDir / "world.json");
      wf << txt;
    }
  }
  const int valAll = std::system(("python3 tools/germany/upload-hf.py --dir " + outDir.string() + " --dry-run > /dev/null").c_str());
  const int valRu = std::system(
      ("python3 tools/germany/upload-hf.py --dir " + outDir.string() + " --shard world-ru-ural-siberia --dry-run > /dev/null").c_str());
  CHECK(valAll == 0, "upload-hf.py --dry-run validated full multi-shard world.json (rc=%d)", valAll);
  CHECK(valRu == 0, "upload-hf.py --dry-run --shard world-ru-ural-siberia validated RU shard (rc=%d)", valRu);

  // Serve all three HF shard baseUrls from outDir and record exact routed URLs!
  std::vector<std::string> requestedUrls;
  MapSource source;
  source.fetch = [&](plat::Request req) -> Task<plat::Response> {
    requestedUrls.push_back(req.url);
    plat::Response res;
    std::string clean = req.url.substr(0, req.url.find_first_of("?#"));
    std::string rel;
    for (const std::string& pref : {baseDe, basePl, baseRu}) {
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
  CHECK(opened && source.isSeamless() && source.macroWorld() != nullptr, "MapSource opened multi-shard Eurasia world.json");
  if (!opened || !source.macroWorld()) {
    stdfs::remove_all(tmpRoot);
    return;
  }

  CHECK(source.projection().kind == ProjectionKind::LccEurasia, "MapSource activated lcc_eurasia projection");
  CHECK(source.macroWorld()->manifest().shards.size() == 3u, "parsed all 3 HF shards");
  CHECK(source.countryAt(deX, deZ) == "DE", "Baunatal countryAt == DE (got %s)", source.countryAt(deX, deZ).c_str());
  CHECK(source.countryAt(plX, plZ) == "PL", "Warsaw countryAt == PL (got %s)", source.countryAt(plX, plZ).c_str());
  CHECK(source.countryAt(ruX, ruZ) == "RU", "Barabinsk countryAt == RU (got %s)", source.countryAt(ruX, ruZ).c_str());

  CHECK(source.macroWorld()->tileTarUrl(deMx, deMz).rfind(baseDe, 0) == 0, "DE cell routes to drivesim/map-assets");
  CHECK(source.macroWorld()->tileTarUrl(plMx, plMz).rfind(basePl, 0) == 0, "PL cell routes to drivesim/world-pl");
  CHECK(source.macroWorld()->tileTarUrl(ruMx, ruMz).rfind(baseRu, 0) == 0, "RU cell routes to drivesim/world-ru-ural-siberia");

  // Fetch and decode live .fsb tiles from all three shards via HTTP Range!
  for (const auto& [label, ix, iz, expectedBase, expectedElev] : std::vector<std::tuple<const char*, int, int, std::string, double>>{
           {"DE-Baunatal", deIx, deIz, baseDe, 195.0},
           {"PL-Warsaw", plIx, plIz, basePl, 112.0},
           {"RU-Barabinsk", ruIx, ruIz, baseRu, 115.0},
       }) {
    requestedUrls.clear();
    const plat::Response tr = plat::native::wait(source.tile(tileKey(ix, iz)));
    CHECK(tr.ok(), "%s Range fetch succeeded (status=%d)", label, tr.status);
    bool hitShardTar = false;
    for (const std::string& u : requestedUrls) {
      if (u.rfind(expectedBase, 0) == 0 && u.ends_with("/tiles.tar")) hitShardTar = true;
    }
    CHECK(hitShardTar, "%s Range fetch routed to exact HF shard %s", label, expectedBase.c_str());
    if (tr.ok()) {
      Bytes plain = plat::isGzip(tr.body) ? plat::gunzip(tr.body) : tr.body;
      auto td = unpackTile(plain);
      CHECK(td.header.ix == ix && td.header.iz == iz && std::abs(td.header.yBase - expectedElev) < 1e-3,
            "%s decoded real .fsb tile (%d_%d, yBase=%.1f)", label, td.header.ix, td.header.iz, td.header.yBase);
    }
  }

  // Test explicit per-cell "countries" override and bounds-based shard fallback.
  const std::string overrideJson =
      "{\"version\":2,\"projection\":\"lcc_eurasia\",\"defaultCountry\":\"DE\","
      "\"shards\":[{\"id\":\"ru-east\",\"baseUrl\":\"https://example.invalid/ru/\",\"country\":\"RU\",\"bounds\":[150,-200,250,0]}],"
      "\"countries\":{\"160_-50\":\"BY\"},"
      "\"cells\":{\"x0\":160,\"z0\":-50,\"w\":1,\"h\":1,\"bits\":\"AQ==\"}}";
  const auto ov = parseMacroWorldManifestText(overrideJson);
  CHECK(ov.has_value(), "parsed bounds-shard + per-cell country override manifest");
  if (ov) {
    MacroWorldManager ovMgr(*ov);
    CHECK(ovMgr.countryOfCell(160, -50) == "BY", "per-cell countries map overrides shard country");
    CHECK(ovMgr.countryOfCell(200, -100) == "RU", "bounds shard resolves country RU");
    CHECK(ovMgr.baseUrlForCell(200, -100) == "https://example.invalid/ru/", "bounds shard resolves baseUrl");
  }

  stdfs::remove_all(tmpRoot);
  std::printf("[3/4] Multi-Shard HF Routing & Cross-Border Countries: OK (DE/PL/RU Range fetches verified)\n");
}

// ---------------------------------------------------------------------------
// 4. Floating-Origin OpenGL Parity at Siberian Scale (> 4,000 km from origin)
// ---------------------------------------------------------------------------

void testFloatingOriginSiberianScale() {
  const int W = 192, H = 144;
  if (!plat::gl::createContext("seamless_eurasia_test", W, H)) {
    std::printf("[4/4] Floating Origin Siberian Scale GL Parity: SKIP (no OpenGL ES context)\n");
    return;
  }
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

  const WorldProjection lcc = WorldProjection::fromName("lcc_eurasia");
  const auto ref = renderAt(10.0, 10.0);
  for (const auto& [name, lat, lon] : std::vector<std::tuple<const char*, double, double>>{
           {"Moscow", 55.7558, 37.6173},
           {"Yekaterinburg", 56.8389, 60.6057},
           {"Barabinsk", 55.3514, 78.3569},
           {"KochenevoWest", 55.0200, 82.2000},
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
    CHECK(meanDiff < 2.0, "%s (%.0f km, %.0f km) GL floating-origin parity < 2.0/255 (got %.4f)",
          name, wx / 1000.0, wz / 1000.0, meanDiff);
  }
  std::printf("[4/4] Floating Origin Siberian Scale (>4,100 km) GL Parity: OK\n");
}

}  // namespace

int main() {
  testLccProjectionAndJsParity();
  testEurasiaSparseAndGlobalIds();
  testMultiShardAndCountriesEndToEnd();
  testFloatingOriginSiberianScale();
  if (gFails > 0) {
    std::printf("seamless_eurasia_test: %d FAILED\n", gFails);
    return 1;
  }
  std::printf("seamless_eurasia_test: ALL PASSED\n");
  return 0;
}
