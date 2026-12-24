// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.1.2: On-Device Offline Map Areas Manager (Google Maps / CoMaps-grade offline storage).
 *
 * Capabilities:
 *  - Estimates per-layer storage breakdown (3D map tiles & routing chunks, transit/timetables,
 *    and selectable satellite/aerial imagery detail tiers: Off / Standard / Detailed / HD).
 *  - Downloads & saves selected bounding boxes directly into persistent device storage
 *    (`plat::blobs()` via `importMapPackFromTarBytes` + `"offline-aerial/<aerialKey>"` tiles),
 *    so saved areas work immediately offline without manual file pickers.
 *  - Hooks into `AerialCache` (`setOfflineAerialLookup`) to serve cached DOP20 orthophotos and
 *    Sentinel-2 imagery with zero network traffic.
 *  - Persists a rich Saved Areas catalog (`fahrsim.offlineAreas.v1`) supporting view-on-map,
 *    one-tap offline activation, in-place refresh/update, instant offline `.tar` export, and
 *    reference-counted deletion that never evicts tiles shared by overlapping saved areas.
 */
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "platform/plat.h"
#include "reality/aerial.h"
#include "world/mapexport.h"

namespace fs {

inline constexpr const char* OFFLINE_AREAS_KEY = "fahrsim.offlineAreas.v1";
inline constexpr const char* OFFLINE_AERIAL_PREFIX = "offline-aerial/";

/** Selectable satellite/aerial imagery cache detail level for an Offline Map Area. */
enum OfflineSatTier : int {
  OFFLINE_SAT_OFF = 0,
  OFFLINE_SAT_STANDARD = 1,
  OFFLINE_SAT_DETAILED = 2,
  OFFLINE_SAT_HD = 3,
};

/** User-configured options for estimating or saving an Offline Map Area. */
struct OfflineAreaOptions {
  std::string name;
  RegionExportBounds bounds;
  /** Include 3D `.fsb` tiles, 4 km routing/road chunks (`w/<cx>_<cz>.json.gz`), addresses, and `map.json`. */
  bool includeMapAndRouting = true;
  /** Include transit timetables, stops, and rail tracks when present. */
  bool includeTransit = true;
  /** Satellite imagery tier (0 = Off, 1 = Standard, 2 = Detailed, 3 = HD). */
  int satTier = OFFLINE_SAT_STANDARD;
  /** Safety cap on satellite tiles cached per area (protects mobile storage & WMS servers). */
  size_t maxSatTiles = 360;
  /** Safety cap on 500 m map tiles per area. */
  size_t maxMapTiles = 1600;
  /** Safety cap on total bytes per area (default 300 MiB). */
  size_t maxTotalBytes = 300u * 1024u * 1024u;
};

/** Live pre-flight size breakdown for an Offline Map Area selection. */
struct OfflineAreaEstimate {
  RegionExportEstimate mapEst;
  double areaKm2 = 0.0;
  size_t mapTileCount = 0;
  size_t chunkCount = 0;
  size_t mapBytes = 0;
  size_t transitBytes = 0;
  size_t satTileCount = 0;
  size_t satBytes = 0;
  size_t totalBytes = 0;
  bool satCapped = false;
  bool exceedsLimit = false;
  bool empty = true;

  bool ok() const { return !empty && !exceedsLimit; }
};

/** Persistent catalog entry describing one downloaded Offline Map Area stored on this device. */
struct SavedOfflineArea {
  std::string id;
  std::string name;
  std::string mapName;
  /** Associated on-device `MapPack` id in `plat::blobs()` (empty if satellite-only). */
  std::string packId;
  RegionExportBounds bounds;
  double areaKm2 = 0.0;
  size_t totalBytes = 0;
  size_t mapBytes = 0;
  size_t satBytes = 0;
  size_t mapTileCount = 0;
  size_t chunkCount = 0;
  size_t satTileCount = 0;
  bool includeMapAndRouting = true;
  bool includeTransit = true;
  int satTier = OFFLINE_SAT_OFF;
  std::string savedAtIso;
  std::string updatedAtIso;
  /** Exact `aerialKey(tile)` entries cached for this area (reference-counted on delete/update). */
  std::vector<std::string> satKeys;
};

/** Result returned by `downloadAndSaveOfflineArea()`. */
struct OfflineAreaSaveResult {
  bool ok = false;
  bool cancelled = false;
  std::string error;
  SavedOfflineArea area;
  /** Optional `.tar` archive bytes produced during the map stage (empty if satellite-only). */
  Bytes tarArchive;
};

/** Progress callback: `stage` is `"map"` | `"store"` | `"sat"`, plus item counters and accumulated bytes. */
using OfflineAreaProgressFn = std::function<void(const std::string& stage, size_t done, size_t total, size_t bytes)>;

/** Optional injectable satellite tile fetcher for deterministic tests (default: anonymous HTTP fetch). */
using OfflineAreaSatFetchFn = std::function<Task<std::optional<Bytes>>(const AerialTile& tile, const std::string& url)>;

/** Collect the ordered coarse-to-fine list of Sentinel-2 & DOP20 aerial tiles covering `bounds` for `satTier`. */
std::vector<AerialTile> collectOfflineSatTiles(const RegionExportSource& src, const RegionExportBounds& bounds,
                                               int satTier, size_t maxTiles = 360, bool* wasCapped = nullptr);

/** Compute per-layer byte breakdown and safety-cap checks for an Offline Map Area selection. */
OfflineAreaEstimate estimateOfflineArea(const RegionExportSource& src, const OfflineAreaOptions& opt);

/** Suggest a friendly human-readable default area name from nearby/contained map places. */
std::string suggestOfflineAreaName(const RegionExportSource& src, const RegionExportBounds& bounds);

/** Load / save the on-device catalog of Saved Offline Areas (`localStorage`). */
std::vector<SavedOfflineArea> loadOfflineAreas();
void saveOfflineAreas(const std::vector<SavedOfflineArea>& areas);

/** Total bytes stored across all Saved Offline Areas. */
size_t totalOfflineAreasBytes(const std::vector<SavedOfflineArea>& areas);

/** Look up raw encoded JPEG/PNG bytes of a cached offline satellite tile by `aerialKey(t)`. */
Task<std::optional<Bytes>> lookupOfflineAerialTile(std::string key);

/** Register `lookupOfflineAerialTile` with `AerialCache` (idempotent). */
void installOfflineAerialCacheHook();

/**
 * Download selected layers (3D map + routing + transit `.tar` stored directly into `MapPack`,
 * plus optional satellite imagery tiles cached in `plat::blobs()`), and register or update the
 * Saved Offline Area catalog entry.
 */
Task<OfflineAreaSaveResult> downloadAndSaveOfflineArea(const RegionExportSource& src, const OfflineAreaOptions& opt,
                                                       OfflineAreaProgressFn progress = nullptr,
                                                       std::shared_ptr<bool> cancelled = nullptr,
                                                       const std::string& replaceAreaId = "",
                                                       OfflineAreaSatFetchFn fetchSat = nullptr);

/**
 * Delete a Saved Offline Area from the catalog, removing its on-device `MapPack` and any cached
 * satellite tiles that are not referenced by another remaining Saved Offline Area.
 */
Task<bool> deleteOfflineArea(std::string areaId);

/**
 * Export a portable POSIX `.tar` archive directly from an already-saved Offline Map Area's
 * on-device `MapPack` blobs (works 100% offline with zero network requests).
 */
Task<Bytes> exportSavedOfflineAreaTar(const SavedOfflineArea& area);

}  // namespace fs
