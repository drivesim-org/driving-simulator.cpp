// SPDX-License-Identifier: AGPL-3.0-only
// LINK: world geo core platform
/**
 * 3.0.0: Offline Map Region Exporter (`world/mapexport.h`) unit & round-trip test suite:
 *  - POSIX ustar `TarWriter`: 512-byte header alignment, octal mode/size/mtime/checksum,
 *    `ustar\0` magic, long-path prefix/GNU 'L' handling, 1024-byte EOF trailer, and
 *    streaming verification through `TarIndexer` across arbitrary chunk sizes;
 *  - `estimateRegionExport()`: world-space & WGS84 lat/lon bbox tile/chunk enumeration,
 *    exact area (km^2), byte estimation, empty selection & 150 MiB / tile cap guardrails;
 *  - Full round-trip: `exportMapRegionTar()` -> `importMapPack()` -> `openMapPack()` ->
 *    verify `map.json` parses via `parseMapIndexJson()`, spawns filtered to bbox (and
 *    synthesized center spawn when none fall inside), `timetable.json.gz` preserved,
 *    every exported tile matches original bytes 100%, and clean mid-export cancellation.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "geo/utm.h"
#include "platform/native/native.h"
#include "spatial/grid.h"
#include "world/mapexport.h"
#include "spatial/mappack.h"
#include "core/tarindex.h"
#include "world/worldjson.h"

using namespace fs;

namespace {

Bytes bytesOf(const std::string& s) { return Bytes(s.begin(), s.end()); }

void testTarWriterAndChecksum() {
  TarWriter w;
  const Bytes smallData = bytesOf("hello offline");
  Bytes exact512(512);
  for (size_t i = 0; i < exact512.size(); i++) exact512[i] = static_cast<uint8_t>((i * 7 + 3) & 0xff);
  Bytes multiBlock(1307);
  for (size_t i = 0; i < multiBlock.size(); i++) multiBlock[i] = static_cast<uint8_t>((i * 13 + 1) & 0xff);
  const std::string ustarLongPath = "tiles/subregion/" + std::string(60, 'a') + "/" + std::string(55, 'b') + ".fsb";
  const Bytes ustarLongData = bytesOf("ustar-prefix-payload");
  const std::string gnuLongPath = "tiles/" + std::string(260, 'z') + ".fsb";
  const Bytes gnuLongData = bytesOf("gnu-longlink-payload");

  const uint64_t ts = 1765574400ULL;
  w.addTextFile("map.json", R"({"version":2})", ts);
  w.addFile("empty.bin", Bytes{}, ts);
  w.addFile("small.txt", smallData, ts);
  w.addFile("exact512.bin", exact512, ts);
  w.addFile("tiles/400_400.fsb", multiBlock, ts);
  w.addFile(ustarLongPath, ustarLongData, ts);
  w.addFile(gnuLongPath, gnuLongData, ts);
  assert(w.fileCount() == 7);

  const Bytes tar = w.finish();
  assert(tar.size() % 512 == 0);
  assert(tar.size() >= 1024);
  // Last 1024 bytes must be all zeros (POSIX two-block EOF trailer)
  for (size_t i = tar.size() - 1024; i < tar.size(); i++) assert(tar[i] == 0);

  // Verify first header block manually: ustar\0 magic, version "00", unsigned checksum
  assert(std::memcmp(tar.data() + 257, "ustar\0", 6) == 0);
  assert(tar[263] == '0' && tar[264] == '0');
  assert(tar[156] == '0');
  uint32_t expectedSum = 0;
  for (size_t i = 0; i < 512; i++) expectedSum += (i >= 148 && i < 156) ? 32u : static_cast<uint32_t>(tar[i]);
  uint32_t storedSum = 0;
  for (size_t i = 148; i < 154; i++) {
    assert(tar[i] >= '0' && tar[i] <= '7');
    storedSum = storedSum * 8u + static_cast<uint32_t>(tar[i] - '0');
  }
  assert(storedSum == expectedSum);

  // Stream through TarIndexer with tricky chunk sizes (1, 511, 513, whole)
  const std::map<std::string, Bytes> want = {
      {"map.json", bytesOf(R"({"version":2})")},
      {"empty.bin", Bytes{}},
      {"small.txt", smallData},
      {"exact512.bin", exact512},
      {"tiles/400_400.fsb", multiBlock},
      {ustarLongPath, ustarLongData},
      {gnuLongPath, gnuLongData},
  };
  for (const size_t chunkSz : {size_t(1), size_t(511), size_t(513), tar.size()}) {
    std::map<std::string, TarIndexEntry> found;
    TarIndexer ix([&found](const TarIndexEntry& e) { found[e.path] = e; });
    for (size_t i = 0; i < tar.size(); i += chunkSz) {
      const size_t n = std::min(chunkSz, tar.size() - i);
      ix.push(tar.data() + i, n);
    }
    ix.finish();
    assert(ix.ended);
    assert(found.size() == want.size());
    for (const auto& [path, data] : want) {
      assert(found.count(path) == 1);
      const TarIndexEntry& e = found.at(path);
      assert(e.size == static_cast<double>(data.size()));
      const size_t off = static_cast<size_t>(e.offset);
      assert(off + data.size() <= tar.size());
      const Bytes slice(tar.begin() + static_cast<long>(off), tar.begin() + static_cast<long>(off + data.size()));
      assert(slice == data);
    }
  }
  std::puts("  [PASS] TarWriter ustar headers, checksums, alignment & TarIndexer streaming");
}

RegionExportSource makeMockSource(std::map<std::string, Bytes>& outTilePayloads, Bytes& outTimetable) {
  RegionExportSource src;
  src.meta.name = "Nordhessen Test";
  src.meta.generated = "2026-12-12T10:00:00Z";
  src.meta.minX = 0.0;
  src.meta.maxX = 3000.0;
  src.meta.minZ = 0.0;
  src.meta.maxZ = 3000.0;
  src.meta.tileSize = TILE;
  src.meta.originE = WORLD_ORIGIN_E;
  src.meta.originN = WORLD_ORIGIN_N;
  src.mapNodes = 1234;
  src.mapEdges = 2345;

  // 6x6 tiles covering [0..3000] x [0..3000] (ix, iz in [400..405])
  std::vector<std::pair<int, int>> allTiles;
  for (int iz = 400; iz <= 405; iz++) {
    for (int ix = 400; ix <= 405; ix++) {
      allTiles.emplace_back(ix, iz);
      const std::string key = std::to_string(ix) + "_" + std::to_string(iz);
      Bytes payload(1024 + static_cast<size_t>((ix - 400) * 137 + (iz - 400) * 91));
      for (size_t k = 0; k < payload.size(); k++) {
        payload[k] = static_cast<uint8_t>((ix * 31 + iz * 17 + static_cast<int>(k)) & 0xff);
      }
      outTilePayloads[key] = std::move(payload);
    }
  }
  auto tileSet = std::make_shared<GridSet>(GridSet::of(allTiles));
  src.tileGrid.x0 = -GRID_OFFSET;
  src.tileGrid.z0 = -GRID_OFFSET;
  src.tileGrid.size = TILE;
  src.tileGrid.has = [tileSet](int ix, int iz) { return tileSet->has(ix, iz); };
  src.chunkGrid = GridSet::of({{50, 50}});

  // Spawns: 2 inside [500..2000] x [500..1500], 2 outside
  src.spawns = {
      SpawnJson{.name = "Inside A", .x = 750.0, .z = 750.0, .yaw = 0.5, .kind = "street"},
      SpawnJson{.name = "Inside B", .x = 1800.0, .z = 1200.0, .yaw = -1.2, .kind = "parking"},
      SpawnJson{.name = "Outside West", .x = 120.0, .z = 750.0, .yaw = 0.0, .kind = "street"},
      SpawnJson{.name = "Outside South", .x = 1000.0, .z = 2800.0, .yaw = 0.0, .kind = "street"},
  };
  src.places = {
      PlaceJson{.name = "CenterTown", .kind = "town", .x = 1100.0, .z = 900.0},
      PlaceJson{.name = "FarVillage", .kind = "village", .x = 2950.0, .z = 2950.0},
  };

  outTimetable = bytesOf(R"({"version":2,"stops":["Baunatal"],"lines":[]})");

  src.tileBytesEstimate = [&outTilePayloads](const std::string& key) -> std::optional<size_t> {
    const auto it = outTilePayloads.find(key);
    return it != outTilePayloads.end() ? std::optional<size_t>(it->second.size()) : std::nullopt;
  };
  src.fetchTile = [&outTilePayloads](std::string key) -> Task<std::optional<Bytes>> {
    co_await plat::sleep(0);
    const auto it = outTilePayloads.find(key);
    if (it == outTilePayloads.end()) co_return std::nullopt;
    co_return it->second;
  };
  src.fetchMapFile = [&outTimetable](std::string path) -> Task<std::optional<Bytes>> {
    co_await plat::sleep(0);
    if (path == "w/50_50.json.gz") co_return bytesOf(R"({"v":1,"nodes":[],"edges":[],"signals":[]})");
    if (path == "timetable.json.gz") co_return outTimetable;
    co_return std::nullopt;
  };
  return src;
}

void testEstimateAndGuardrails() {
  std::map<std::string, Bytes> payloads;
  Bytes timetable;
  const RegionExportSource src = makeMockSource(payloads, timetable);

  // 1.5 km x 1.0 km sub-bbox -> exact 3 x 2 = 6 tiles (ix in 401..403, iz in 401..402)
  RegionExportSpec spec;
  spec.bounds = {500.0, 500.0, 2000.0, 1500.0};
  const RegionExportEstimate est = estimateRegionExport(src, spec);
  assert(est.ok());
  assert(std::abs(est.areaKm2 - 1.5) < 1e-6);
  assert(est.tileCount == 6);
  assert(est.chunkCount == 1);
  assert(est.estimatedBytes > 0);

  // Lat/lon bbox projection round-trip check
  const auto [lat0, lon0] = worldToLatLon(500.0, 1500.0);
  const auto [lat1, lon1] = worldToLatLon(2000.0, 500.0);
  RegionExportSpec llSpec;
  llSpec.useLatLon = true;
  llSpec.minLat = std::min(lat0, lat1);
  llSpec.maxLat = std::max(lat0, lat1);
  llSpec.minLon = std::min(lon0, lon1);
  llSpec.maxLon = std::max(lon0, lon1);
  const RegionExportEstimate llEst = estimateRegionExport(src, llSpec);
  assert(llEst.ok() && llEst.tileCount >= 6);

  // Empty selection outside map
  RegionExportSpec emptySpec;
  emptySpec.bounds = {50000.0, 50000.0, 52000.0, 52000.0};
  const RegionExportEstimate emptyEst = estimateRegionExport(src, emptySpec);
  assert(emptyEst.empty && !emptyEst.ok());

  // Safety caps (maxTiles & maxBytes)
  RegionExportSpec cappedTiles = spec;
  cappedTiles.maxTiles = 4;
  assert(estimateRegionExport(src, cappedTiles).exceedsTileLimit);
  assert(!estimateRegionExport(src, cappedTiles).ok());

  RegionExportSpec cappedBytes = spec;
  cappedBytes.maxBytes = 1024;
  assert(estimateRegionExport(src, cappedBytes).exceedsByteLimit);
  assert(!estimateRegionExport(src, cappedBytes).ok());

  std::puts("  [PASS] estimateRegionExport() tile enumeration, lat/lon projection & safety caps");
}

void testFullRoundTripWithMapPack() {
  std::map<std::string, Bytes> payloads;
  Bytes timetable;
  const RegionExportSource src = makeMockSource(payloads, timetable);

  RegionExportSpec spec;
  spec.bounds = {500.0, 500.0, 2000.0, 1500.0};
  spec.label = "Baunatal Mitte";

  size_t lastDone = 0;
  size_t progressCalls = 0;
  RegionExportStats stats;
  const Bytes tar = plat::native::wait(exportMapRegionTar(
      src, spec,
      [&](size_t done, size_t total, size_t bytes) {
        assert(done >= lastDone && done <= total);
        lastDone = done;
        progressCalls++;
        (void)bytes;
      },
      nullptr, &stats));

  assert(!tar.empty());
  assert(stats.tilesWritten == 6);
  assert(stats.chunksWritten == 1);
  assert(stats.extrasWritten == 1);
  assert(progressCalls >= 6);
  assert(stats.filename == "drivesim-offline-nordhessen-test-baunatal-mitte.tar");

  // Import exported .tar directly through Desktop/Android MapPack pipeline!
  plat::native::filesToPick = {{stats.filename, tar}};
  std::vector<plat::ChosenFile> picked = plat::native::wait(plat::pickFiles("", false, 0, ""));
  assert(picked.size() == 1);
  const PackInfo info = plat::native::wait(importMapPack(picked, nullptr));
  assert(info.files >= 9);  // map.json + 6 tiles + 1 chunk + timetable.json.gz
  assert(info.map.has_value() && info.map->find("Baunatal Mitte") != std::string::npos);

  std::shared_ptr<MapPack> pack = plat::native::wait(openMapPack(info.id));
  assert(pack != nullptr);
  assert(pack->has("map.json"));
  assert(pack->has("w/50_50.json.gz"));
  assert(pack->has("timetable.json.gz"));

  // Parse trimmed map.json and verify metadata, filtered spawns, and exact tile GridBits
  std::optional<Bytes> mj = plat::native::wait(pack->file("map.json"));
  assert(mj.has_value());
  MapIndexJson idx;
  assert(parseMapIndexJson(std::string_view(reinterpret_cast<const char*>(mj->data()), mj->size()), idx));
  assert(idx.meta.name == "Nordhessen Test (Baunatal Mitte)");
  assert(idx.meta.originE == WORLD_ORIGIN_E && idx.meta.originN == WORLD_ORIGIN_N);
  assert(idx.meta.minX == 500.0 && idx.meta.maxX == 2000.0 && idx.meta.minZ == 500.0 && idx.meta.maxZ == 1500.0);
  assert(idx.spawns.size() == 2);
  assert(idx.spawns[0].name == "Inside A" && idx.spawns[1].name == "Inside B");
  assert(idx.places.size() == 1 && idx.places[0].name == "CenterTown");

  const GridSet exportedTiles = GridSet::from(idx.tiles);
  assert(exportedTiles.count() == 6);
  assert(!exportedTiles.has(400, 400));
  for (int iz = 401; iz <= 402; iz++) {
    for (int ix = 401; ix <= 403; ix++) {
      assert(exportedTiles.has(ix, iz));
      const std::string key = std::to_string(ix) + "_" + std::to_string(iz);
      const std::optional<Bytes> got = plat::native::wait(pack->file("tiles/" + key + ".fsb"));
      assert(got.has_value());
      assert(*got == payloads.at(key));
    }
  }

  // Verify timetable.json.gz round-trips cleanly (stored gzipped, inflates back to exact bytes)
  const std::optional<Bytes> ttStored = plat::native::wait(pack->file("timetable.json.gz"));
  assert(ttStored.has_value());
  const Bytes ttPlain = plat::isGzip(*ttStored) ? plat::gunzip(*ttStored) : *ttStored;
  assert(ttPlain == timetable);

  plat::native::wait(removeMapPack(info.id));
  std::puts("  [PASS] Full exportMapRegionTar() -> importMapPack() -> openMapPack() 100% byte-identical round-trip");
}

void testCenterSpawnSynthesisAndCancel() {
  std::map<std::string, Bytes> payloads;
  Bytes timetable;
  RegionExportSource src = makeMockSource(payloads, timetable);
  // Select a bbox containing ZERO stock spawns ([2000..3000] x [2000..3000])
  RegionExportSpec spec;
  spec.bounds = {2000.0, 2000.0, 3000.0, 3000.0};
  spec.label = "SouthEast";

  // 1) Without snapper -> synthesized center spawn at (2500, 2500)
  {
    const Bytes tar = plat::native::wait(exportMapRegionTar(src, spec));
    assert(!tar.empty());
    plat::native::filesToPick = {{"se.tar", tar}};
    const PackInfo info = plat::native::wait(importMapPack(plat::native::wait(plat::pickFiles("", false, 0, "")), nullptr));
    std::shared_ptr<MapPack> pack = plat::native::wait(openMapPack(info.id));
    std::optional<Bytes> mj = plat::native::wait(pack->file("map.json"));
    MapIndexJson idx;
    assert(mj && parseMapIndexJson(std::string_view(reinterpret_cast<const char*>(mj->data()), mj->size()), idx));
    assert(idx.spawns.size() == 1);
    assert(std::abs(idx.spawns[0].x - 2500.0) < 1e-6 && std::abs(idx.spawns[0].z - 2500.0) < 1e-6);
    plat::native::wait(removeMapPack(info.id));
  }

  // 2) With road snapper -> uses snapped road spawn inside bbox
  {
    src.snapCenterSpawn = [](double x, double z) -> std::optional<SpawnJson> {
      return SpawnJson{.name = "Snapped Road", .x = x + 18.0, .z = z - 12.0, .yaw = 1.1, .kind = "street"};
    };
    const Bytes tar = plat::native::wait(exportMapRegionTar(src, spec));
    assert(!tar.empty());
    plat::native::filesToPick = {{"se2.tar", tar}};
    const PackInfo info = plat::native::wait(importMapPack(plat::native::wait(plat::pickFiles("", false, 0, "")), nullptr));
    std::shared_ptr<MapPack> pack = plat::native::wait(openMapPack(info.id));
    std::optional<Bytes> mj = plat::native::wait(pack->file("map.json"));
    MapIndexJson idx;
    assert(mj && parseMapIndexJson(std::string_view(reinterpret_cast<const char*>(mj->data()), mj->size()), idx));
    assert(idx.spawns.size() == 1 && idx.spawns[0].name == "Snapped Road");
    plat::native::wait(removeMapPack(info.id));
  }

  // 3) Cancellation mid-export returns empty Bytes and sets stats.cancelled
  {
    auto cancel = std::make_shared<bool>(false);
    RegionExportStats st;
    const Bytes tar = plat::native::wait(exportMapRegionTar(
        src, spec, [cancel](size_t, size_t, size_t) { *cancel = true; }, cancel, &st));
    assert(tar.empty() && st.cancelled);
  }
  std::puts("  [PASS] Synthesized center spawn fallback & mid-export cancellation");
}

}  // namespace

int main() {
  testTarWriterAndChecksum();
  testEstimateAndGuardrails();
  testFullRoundTripWithMapPack();
  testCenterSpawnSynthesisAndCancel();
  std::puts("mapexport_test: ok");
  return 0;
}
