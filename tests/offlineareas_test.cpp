// SPDX-License-Identifier: AGPL-3.0-only
// LINK: game world reality geo core platform
/**
 * 3.1.2: On-Device Offline Map Areas Manager (`game/offlineareas.h`) & AerialCache offline lookup tests:
 *  - Per-layer & satellite-tier estimation (`estimateOfflineArea`) and automatic area naming (`suggestOfflineAreaName`);
 *  - Full on-device save (`downloadAndSaveOfflineArea`) storing MapPack + offline satellite tiles into `plat::blobs()`;
 *  - Instant 100%-offline `.tar` export (`exportSavedOfflineAreaTar`) from saved blobs;
 *  - `AerialCache` serving cached offline satellite tiles via `lookupOfflineAerialTile` with ZERO network fetches;
 *  - Reference-counted deletion (`deleteOfflineArea`) preserving shared satellite tiles for overlapping saved areas.
 */
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "game/offlineareas.h"
#include "geo/utm.h"
#include "platform/native/native.h"
#include "reality/aerial.h"
#include "spatial/grid.h"
#include "world/mapexport.h"
#include "spatial/mappack.h"

using namespace fs;

namespace {

int failures = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    failures++;
  }
}

Bytes validPng2x2() {
  return Bytes{
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
      0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
      0x08, 0x06, 0x00, 0x00, 0x00, 0x72, 0xb6, 0x0d, 0x24, 0x00, 0x00, 0x00,
      0x11, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x10, 0xe9, 0xb9, 0xf3,
      0x1f, 0x84, 0x19, 0x60, 0x0c, 0x00, 0x53, 0x3c, 0x09, 0xed, 0x82, 0x5f,
      0x6f, 0x5f, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42,
      0x60, 0x82,
  };
}

Bytes bytesOf(const std::string& s) { return Bytes(s.begin(), s.end()); }

RegionExportSource makeSource(std::map<std::string, Bytes>& tilePayloads) {
  RegionExportSource src;
  src.meta.name = "Nordhessen";
  src.meta.generated = "2026-12-24T04:00:00Z";
  src.meta.minX = 0.0;
  src.meta.maxX = 4000.0;
  src.meta.minZ = 0.0;
  src.meta.maxZ = 4000.0;
  src.meta.tileSize = TILE;
  src.meta.originE = WORLD_ORIGIN_E;
  src.meta.originN = WORLD_ORIGIN_N;
  src.mapNodes = 500;
  src.mapEdges = 900;

  std::vector<std::pair<int, int>> allTiles;
  for (int iz = 400; iz <= 407; ++iz) {
    for (int ix = 400; ix <= 407; ++ix) {
      allTiles.emplace_back(ix, iz);
      const std::string key = std::to_string(ix) + "_" + std::to_string(iz);
      Bytes p(1200, static_cast<uint8_t>((ix + iz) & 0xff));
      tilePayloads[key] = std::move(p);
    }
  }
  auto tileSet = std::make_shared<GridSet>(GridSet::of(allTiles));
  src.tileGrid.x0 = -GRID_OFFSET;
  src.tileGrid.z0 = -GRID_OFFSET;
  src.tileGrid.size = TILE;
  src.tileGrid.has = [tileSet](int ix, int iz) { return tileSet->has(ix, iz); };
  src.chunkGrid = GridSet::of({{50, 50}});
  SpawnJson s1;
  s1.name = "Altenbauna";
  s1.x = 1200.0;
  s1.z = 1200.0;
  s1.kind = "street";
  SpawnJson s2;
  s2.name = "Kirchbauna";
  s2.x = 2600.0;
  s2.z = 2600.0;
  s2.kind = "street";
  src.spawns = {s1, s2};
  src.places = {
      PlaceJson{.name = "Baunatal", .kind = "town", .x = 1200.0, .z = 1200.0},
      PlaceJson{.name = "Hertingshausen", .kind = "village", .x = 2700.0, .z = 2700.0},
  };
  src.tileBytesEstimate = [&tilePayloads](const std::string& key) -> std::optional<size_t> {
    const auto it = tilePayloads.find(key);
    return it != tilePayloads.end() ? std::optional<size_t>(it->second.size()) : std::nullopt;
  };
  src.fetchTile = [&tilePayloads](std::string key) -> Task<std::optional<Bytes>> {
    const auto it = tilePayloads.find(key);
    if (it == tilePayloads.end()) co_return std::nullopt;
    co_return it->second;
  };
  src.fetchMapFile = [](std::string path) -> Task<std::optional<Bytes>> {
    if (path == "timetable.json.gz") co_return bytesOf(R"({"lines":[]})");
    if (path == "w/50_50.json.gz") co_return bytesOf(R"({"nodes":[]})");
    co_return std::nullopt;
  };
  return src;
}

template <class T>
T awaitSync(Task<T> task) {
  return plat::native::wait(std::move(task));
}

}  // namespace

int main() {
  plat::localStorage().removeItem(OFFLINE_AREAS_KEY);
  setOfflineAerialLookup(nullptr);

  std::map<std::string, Bytes> tilePayloads;
  const RegionExportSource src = makeSource(tilePayloads);

  // 1. Estimate per-layer & satellite-tier breakdown + automatic area naming
  {
    RegionExportBounds b{500.0, 500.0, 2000.0, 2000.0};
    check(suggestOfflineAreaName(src, b) == "Baunatal", "suggestOfflineAreaName selects primary town inside box");

    OfflineAreaOptions optOff;
    optOff.bounds = b;
    optOff.includeMapAndRouting = true;
    optOff.includeTransit = true;
    optOff.satTier = OFFLINE_SAT_OFF;
    const OfflineAreaEstimate estOff = estimateOfflineArea(src, optOff);
    check(estOff.ok() && estOff.mapTileCount > 0 && estOff.mapBytes > 0 && estOff.transitBytes > 0 && estOff.satTileCount == 0,
          "estimateOfflineArea computes map + transit bytes with zero satellite when satTier == Off");

    OfflineAreaOptions optStd = optOff;
    optStd.satTier = OFFLINE_SAT_STANDARD;
    const OfflineAreaEstimate estStd = estimateOfflineArea(src, optStd);

    OfflineAreaOptions optDet = optOff;
    optDet.satTier = OFFLINE_SAT_DETAILED;
    const OfflineAreaEstimate estDet = estimateOfflineArea(src, optDet);

    OfflineAreaOptions optHd = optOff;
    optHd.satTier = OFFLINE_SAT_HD;
    const OfflineAreaEstimate estHd = estimateOfflineArea(src, optHd);

    check(estStd.satTileCount > 0 && estStd.satBytes > 0, "Standard satellite tier enumerates coarse Sentinel-2 & DOP tiles");
    check(estDet.satTileCount > estStd.satTileCount && estDet.totalBytes > estStd.totalBytes,
          "Detailed satellite tier adds medium-detail orthophoto tiles");
    check(estHd.satTileCount >= estDet.satTileCount && estHd.totalBytes >= estDet.totalBytes,
          "HD satellite tier includes finest detail tiles");
  }

  // 2. Full on-device Save + MapPack open + Offline .tar export + AerialCache zero-network hit
  {
    const Bytes mockPng = validPng2x2();
    int satFetches = 0;
    OfflineAreaSatFetchFn mockSatFetch = [&](const AerialTile&, const std::string&) -> Task<std::optional<Bytes>> {
      satFetches++;
      co_return mockPng;
    };

    OfflineAreaOptions optA;
    optA.name = "Baunatal Center";
    optA.bounds = RegionExportBounds{500.0, 500.0, 1500.0, 1500.0};
    optA.includeMapAndRouting = true;
    optA.includeTransit = true;
    optA.satTier = OFFLINE_SAT_STANDARD;
    optA.maxSatTiles = 16;

    std::vector<std::string> stages;
    const OfflineAreaSaveResult resA = awaitSync(downloadAndSaveOfflineArea(
        src, optA,
        [&](const std::string& stg, size_t, size_t, size_t) {
          if (stages.empty() || stages.back() != stg) stages.push_back(stg);
        },
        nullptr, "", mockSatFetch));
    check(resA.ok && !resA.cancelled, "downloadAndSaveOfflineArea saves Area A cleanly");
    check(!resA.area.packId.empty() && resA.area.mapTileCount > 0 && resA.area.satTileCount > 0 && satFetches > 0,
          "Saved Offline Area stores both on-device MapPack and cached satellite tiles");
    check(loadOfflineAreas().size() == 1, "Saved Offline Area catalog persists 1 area");

    // Verify stored MapPack opens directly from device blobs and contains map.json
    const std::shared_ptr<MapPack> pack = awaitSync(openMapPack(resA.area.packId));
    check(pack != nullptr && pack->has("map.json"), "On-device MapPack saved by Offline Areas opens immediately");

    // Verify 100%-offline `.tar` export reads straight from device blobs
    const Bytes offlineTar = awaitSync(exportSavedOfflineAreaTar(resA.area));
    check(offlineTar.size() == resA.area.mapBytes && offlineTar.size() >= 1024,
          "exportSavedOfflineAreaTar reconstructs portable .tar directly from stored blobs");

    // Verify AerialCache hits offline satellite blob cache with ZERO network calls!
    const std::vector<AerialTile> satTiles = collectOfflineSatTiles(src, optA.bounds, OFFLINE_SAT_STANDARD, 16);
    check(!satTiles.empty(), "collectOfflineSatTiles returns tiles for Area A");
    if (!satTiles.empty()) {
      AerialTile sampleTile = satTiles.front();
      sampleTile.png = true;  // test PNG decoding path matching validPng2x2
      // Store sampleTile under its exact png key too so decodeImage receives PNG mime
      const std::string sampleKey = aerialKey(sampleTile);
      (void)awaitSync(plat::blobs().put(std::string(OFFLINE_AERIAL_PREFIX) + sampleKey, mockPng));

      int networkCalls = 0;
      int loadCallbacks = 0;
      AerialCache cache([&] { loadCallbacks++; });
      cache.load = [&](std::string) -> Task<Image> {
        networkCalls++;
        co_return Image{};
      };
      (void)cache.get(sampleTile);
      for (int i = 0; i < 1000 && cache.loadingNow() > 0; ++i) {
        plat::native::drain();
        if (cache.loadingNow() > 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      plat::native::drain();
      const Image* img = cache.peek(sampleTile);
      check(networkCalls == 0 && img != nullptr && img->width == 2 && img->height == 2 && loadCallbacks >= 1,
            "AerialCache serves cached offline satellite tiles with ZERO network calls");
    }

    // 3. Overlapping Area B shares satellite tiles; deleting Area A preserves shared tiles for Area B!
    OfflineAreaOptions optB = optA;
    optB.name = "Baunatal South";
    optB.bounds = RegionExportBounds{1000.0, 1000.0, 2000.0, 2000.0};
    const int fetchesBeforeB = satFetches;
    const OfflineAreaSaveResult resB = awaitSync(downloadAndSaveOfflineArea(src, optB, nullptr, nullptr, "", mockSatFetch));
    check(resB.ok && loadOfflineAreas().size() == 2, "Overlapping Area B saves cleanly alongside Area A");
    check(satFetches - fetchesBeforeB < static_cast<int>(resB.area.satTileCount),
          "Overlapping Area B reuses already-cached satellite tiles without re-downloading them");

    std::string sharedKey;
    for (const std::string& ka : resA.area.satKeys) {
      for (const std::string& kb : resB.area.satKeys) {
        if (ka == kb) {
          sharedKey = ka;
          break;
        }
      }
      if (!sharedKey.empty()) break;
    }
    check(!sharedKey.empty(), "Overlapping areas A and B share at least one satellite tile key");

    const bool delA = awaitSync(deleteOfflineArea(resA.area.id));
    check(delA && loadOfflineAreas().size() == 1, "deleteOfflineArea removes Area A from catalog");
    check(awaitSync(openMapPack(resA.area.packId)) == nullptr, "Deleting Area A deletes its MapPack");
    check(awaitSync(openMapPack(resB.area.packId)) != nullptr, "Deleting Area A preserves Area B's MapPack");
    if (!sharedKey.empty()) {
      const std::optional<Bytes> sharedBlob = awaitSync(lookupOfflineAerialTile(sharedKey));
      check(sharedBlob.has_value() && !sharedBlob->empty(),
            "Deleting Area A preserves shared satellite tiles still referenced by Area B");
    }

    const bool delB = awaitSync(deleteOfflineArea(resB.area.id));
    check(delB && loadOfflineAreas().empty(), "Deleting Area B empties catalog");
    if (!sharedKey.empty()) {
      const std::optional<Bytes> purgedBlob = awaitSync(lookupOfflineAerialTile(sharedKey));
      check(!purgedBlob.has_value(), "Deleting final referencing Area B cleanly purges cached satellite tile");
    }
  }

  setOfflineAerialLookup(nullptr);
  if (failures) {
    std::fprintf(stderr, "offlineareas_test: %d failed\n", failures);
    return 1;
  }
  std::printf("offlineareas_test: ok\n");
  return 0;
}
