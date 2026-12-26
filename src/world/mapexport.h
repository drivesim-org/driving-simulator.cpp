// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0: Offline Map Region Exporter (POSIX ustar `.tar` archives compatible with
 * Desktop `fahrsim-sdl`, Android, and Browser `MapPack` / `importMapPack()` / `TarIndexer`).
 *
 * Pipeline role & callers:
 * - Invoked from the Full-Screen Map (`ui/bigmap.cpp`) when the user selects an offline
 *   bounding box and clicks "Download .tar for Desktop/Android".
 * - Packs a trimmed `map.json` (preserving projection/origin, annotating `meta.name`,
 *   filtering spawns to the bbox with a synthesized center fallback, and writing tight
 *   `tiles`/`chunks` GridBits), all overlapping 500 m `.fsb` tiles, overlapping 4 km
 *   road-network chunks `w/<cx>_<cz>.json.gz`, and optional transit/timetable files into
 *   a standard POSIX ustar `.tar` archive readable by `TarIndexer` and GNU/BSD `tar`.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/task.h"
#include "platform/plat.h"
#include "spatial/grid.h"
#include "world/loader.h"
#include "world/types.h"

namespace fs {

/**
 * Zero-dependency POSIX.1-1988 ustar TAR writer.
 * Produces 512-byte aligned headers with octal mode/size/mtime/checksum, `ustar\0` magic,
 * ustar `prefix/name` split (plus GNU `'L'` fallback for >255-byte paths), 512-byte zero-padded
 * file payloads, and the standard 1024-byte zero EOF trailer.
 */
class TarWriter {
 public:
  TarWriter() = default;

  /** Append a regular file entry to the archive. */
  void addFile(const std::string& path, const uint8_t* data, size_t size, uint64_t mtime = 0, uint32_t mode = 0644);
  void addFile(const std::string& path, const Bytes& data, uint64_t mtime = 0, uint32_t mode = 0644) {
    addFile(path, data.data(), data.size(), mtime, mode);
  }
  void addTextFile(const std::string& path, std::string_view text, uint64_t mtime = 0, uint32_t mode = 0644) {
    addFile(path, reinterpret_cast<const uint8_t*>(text.data()), text.size(), mtime, mode);
  }

  /** Number of regular files written so far. */
  size_t fileCount() const { return count_; }
  /** Current total archive byte size including the 1024-byte EOF trailer. */
  size_t byteSize() const { return buf_.size() + 1024u; }

  /** Append the 1024-byte zero EOF trailer and return the complete `.tar` buffer. */
  Bytes finish();

 private:
  void appendHeader(const std::string& rawPath, size_t size, char typeflag, uint64_t mtime, uint32_t mode);

  Bytes buf_;
  size_t count_ = 0;
  bool finished_ = false;
};

/** World-space axis-aligned bounding box in metres (x = east, z = south). */
struct RegionExportBounds {
  double minX = 0.0;
  double minZ = 0.0;
  double maxX = 0.0;
  double maxZ = 0.0;

  void normalize();
  bool valid() const;
  double widthM() const { return maxX > minX ? (maxX - minX) : 0.0; }
  double heightM() const { return maxZ > minZ ? (maxZ - minZ) : 0.0; }
  double areaKm2() const { return (widthM() * heightM()) / 1e6; }
  bool contains(double x, double z, double margin = 0.0) const {
    return x >= minX - margin && x <= maxX + margin && z >= minZ - margin && z <= maxZ + margin;
  }
};

/** User/caller specification for an offline `.tar` region export. */
struct RegionExportSpec {
  RegionExportBounds bounds;
  /** When true, derive `bounds` by projecting `(minLat, minLon)..(maxLat, maxLon)` through the map projection. */
  bool useLatLon = false;
  double minLat = 0.0;
  double minLon = 0.0;
  double maxLat = 0.0;
  double maxLon = 0.0;
  /** Optional human-readable region label (used in `map.json` `meta.name` and filename slug). */
  std::string label;
  /** Safety caps to protect browser/mobile RAM and download quotas (default 1024 tiles, 150 MiB). */
  size_t maxTiles = 1024;
  size_t maxBytes = 150u * 1024u * 1024u;
  /** Include overlapping 4 km road-network chunks `w/<cx>_<cz>.json.gz`. */
  bool includeChunks = true;
  /** Include optional region-level files (`timetable.json.gz`, `stops.json.gz`, `rails.json.gz`, etc.) when present. */
  bool includeExtras = true;
};

/** Pre-flight tile/chunk enumeration and size estimate for UI badges and guardrails. */
struct RegionExportEstimate {
  RegionExportBounds bounds;
  double areaKm2 = 0.0;
  std::vector<std::pair<int, int>> tiles;
  std::vector<std::pair<int, int>> chunks;
  size_t tileCount = 0;
  size_t chunkCount = 0;
  size_t estimatedBytes = 0;
  bool exceedsTileLimit = false;
  bool exceedsByteLimit = false;
  bool empty = true;

  bool ok() const { return !empty && !exceedsTileLimit && !exceedsByteLimit; }
};

/** Telemetry and diagnostics populated by `exportMapRegionTar()`. */
struct RegionExportStats {
  size_t tilesRequested = 0;
  size_t tilesWritten = 0;
  size_t chunksWritten = 0;
  size_t extrasWritten = 0;
  size_t totalBytes = 0;
  bool cancelled = false;
  std::string filename;
  std::string error;
};

/** Backend adapter connecting `exportMapRegionTar()` to any active map source or mock test store. */
struct RegionExportSource {
  WorldMetaJson meta;
  std::vector<PlaceJson> places;
  std::vector<SpawnJson> spawns;
  std::optional<YardJson> yard;
  int mapNodes = 0;
  int mapEdges = 0;
  TileGrid tileGrid;
  std::optional<GridSet> chunkGrid;
  /** Optional projection callback for `spec.useLatLon` (defaults to UTM32N `fs::latLonToWorld`). */
  std::function<std::pair<double, double>(double latDeg, double lonDeg)> latLonToWorld;
  /** Optional road snapper used to synthesize a drivable center spawn when no stock spawn lies inside the bbox. */
  std::function<std::optional<SpawnJson>(double x, double z)> snapCenterSpawn;
  /** Optional exact byte-size lookup for tile `"ix_iz"` (e.g., from `RegionTiles`). */
  std::function<std::optional<size_t>(const std::string& key)> tileBytesEstimate;
  /** Fetch raw bytes of 500 m tile `"ix_iz"` (returns nullopt if absent). */
  std::function<Task<std::optional<Bytes>>(std::string key)> fetchTile;
  /** Fetch bytes of a map-relative file (e.g., `"w/50_50.json.gz"`, `"timetable.json.gz"`). */
  std::function<Task<std::optional<Bytes>>(std::string path)> fetchMapFile;
};

using ExportProgressFn = std::function<void(size_t done, size_t total, size_t bytes)>;

/** Compute overlapping tiles/chunks, area in km^2, estimated `.tar` size, and safety-cap status. */
RegionExportEstimate estimateRegionExport(const RegionExportSource& src, const RegionExportSpec& spec);

/** Build a clean download filename `"drivesim-offline-<slug>.tar"`. */
std::string exportTarFilename(const std::string& mapName, const std::string& label = "");

/**
 * Fetch tiles, chunks, and optional transit files within `spec` and pack a complete offline
 * `.tar` archive (`map.json` + `tiles/<key>.fsb` + `w/<key>.json.gz` + optional `timetable.json.gz`, etc.)
 * directly importable by `importMapPack()` on Desktop and Android.
 *
 * Returns empty `Bytes` on cancellation or validation/fetch failure (with reason in `stats->error`).
 */
Task<Bytes> exportMapRegionTar(const RegionExportSource& src, const RegionExportSpec& spec, ExportProgressFn progress = nullptr,
                               std::shared_ptr<bool> cancelled = nullptr, RegionExportStats* stats = nullptr);

}  // namespace fs
