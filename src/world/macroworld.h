// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Seamless 16 x 16 km macro-cell world streamer for all-Germany coverage.
 *
 * Each macro-cell spans 16,000 x 16,000 m (32 x 32 = 1,024 tiles of 500 m,
 * 4 x 4 = 16 road chunks of 4,000 m).  Instead of fetching hundreds of
 * part indexes at startup, MacroWorldManager keeps only a 3 x 3 window of
 * active macro-cells around the camera, lazily fetching each cell's compact
 * binary "MTI1" tile index (<= 10.25 KB) and issuing HTTP Range requests
 * directly against Hugging Face Datasets (MAP_ASSETS_HF_URL) or any
 * manifest-specified baseUrl.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/task.h"
#include "geo/proj.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "spatial/grid.h"
#include "world/regions.h"
#include "world/types.h"

namespace fs {

/** Side length of one macro-cell in world metres. */
inline constexpr double MACRO_SIZE = 16000.0;
/** Number of 500 m tiles along each side of a macro-cell (32 x 32 = 1024). */
inline constexpr int MACRO_TILES = 32;
/** Number of 4 km road chunks along each side of a macro-cell (4 x 4 = 16). */
inline constexpr int MACRO_CHUNKS = 4;
/** Pan-Eurasian seamless streaming domain: Western Europe (5 deg E) through Western Siberia (<= 82.5 deg E, excluding Novosibirsk). */
inline constexpr double EURASIA_WEST_LIMIT_LON = 5.0;
inline constexpr double EURASIA_EAST_LIMIT_LON = 82.5;
/** Default streaming RAM budget for MacroWorldManager / RegionTiles LRU tile caches (256 MiB <= 300 MB). */
inline constexpr size_t DEFAULT_STREAMING_CACHE_BYTES = 256u * 1024u * 1024u;
inline constexpr size_t MAX_STREAMING_CACHE_BYTES = 300u * 1024u * 1024u;

/** Whether WGS84 (latDeg, lonDeg) lies inside the supported pan-Eurasian corridor west of Novosibirsk (<= 82.5 deg E). */
inline bool isInsideEurasiaDomain(double latDeg, double lonDeg) {
  return latDeg >= 35.0 && latDeg <= 72.0 && lonDeg >= -12.0 && lonDeg <= EURASIA_EAST_LIMIT_LON;
}

/** Signed floor division (always rounds towards -infinity so remainder is in [0, d)). */
inline int macroFloorDiv(int v, int d) {
  int q = v / d;
  int r = v % d;
  if (r < 0) q--;
  return q;
}

/** Macro-cell grid index for world coordinate `v` (metres) in the shared GRID_OFFSET frame. */
inline int macroIndex(double v) { return gridIndex(v, MACRO_SIZE); }

/** Lower (west or north) world boundary (metres) of macro-cell index `m`. */
inline double macroStart(int m) { return gridStart(m, MACRO_SIZE); }

/** Macro-cell coordinates (mx, mz) that contain 500 m tile (ix, iz). */
inline std::pair<int, int> macroOfTile(int ix, int iz) {
  return {macroFloorDiv(ix, MACRO_TILES), macroFloorDiv(iz, MACRO_TILES)};
}

/** Local tile index (tz * 32 + tx, in [0, 1023]) of tile (ix, iz) inside its macro-cell. */
inline uint16_t macroLocalTileIdx(int ix, int iz) {
  const int mx = macroFloorDiv(ix, MACRO_TILES);
  const int mz = macroFloorDiv(iz, MACRO_TILES);
  const int tx = ix - mx * MACRO_TILES;
  const int tz = iz - mz * MACRO_TILES;
  return static_cast<uint16_t>(tz * MACRO_TILES + tx);
}

/** Macro-cell coordinates (mx, mz) that contain 4 km road chunk (cx, cz). */
inline std::pair<int, int> macroOfChunk(int cx, int cz) {
  return {macroFloorDiv(cx, MACRO_CHUNKS), macroFloorDiv(cz, MACRO_CHUNKS)};
}

/** Canonical cell key string "mx_mz". */
std::string macroCellKey(int mx, int mz);

/** Parse a tile key "ix_iz" into signed tile coordinates; returns false on invalid input. */
bool parseTileKey(std::string_view key, int& ix, int& iz);

/**
 * Deterministic collision-free global ID encoding for macro-cell road elements
 * (nodes, edges, lanes, controllers), page-aligned to Sparse<T>::kPageSize (4096)
 * so evicting a macro-cell reclaims 100% of its Sparse<T> pages.
 *
 * Primary pan-Eurasian frame: mx, mz in [-256 .. +255] (8,192 x 8,192 km),
 * localId in [0 .. 65535]. Covers Lisbon -> Baunatal -> Berlin -> Warsaw ->
 * Minsk -> Moscow -> Kazan -> Yekaterinburg -> Omsk -> Novosibirsk west approach
 * (<= 82.5 deg E) collision-free inside [0 .. 2^34), well below JS MAX_SAFE_INTEGER.
 */
inline constexpr int MACRO_ID_BIAS = 256;
inline constexpr int MACRO_ID_STRIDE = 512;
inline constexpr unsigned MACRO_LOCAL_SHIFT = 16;
inline constexpr uint32_t MACRO_LOCAL_MASK = (uint32_t{1} << MACRO_LOCAL_SHIFT) - 1u;

int64_t macroGlobalId(int mx, int mz, uint32_t localId);
bool decodeMacroGlobalId(int64_t globalId, int& mx, int& mz, uint32_t& localId);

/** Multi-repository Hugging Face Datasets shard descriptor in world.json ("shards"). */
struct MacroShard {
  std::string id;
  std::string baseUrl;
  std::string country;
  GridSet cells;
  bool hasBounds = false;
  int minMx = 0;
  int maxMx = 0;
  int minMz = 0;
  int maxMz = 0;

  bool contains(int mx, int mz) const {
    if (cells.w > 0 && cells.h > 0) return cells.has(mx, mz);
    if (hasBounds) return mx >= minMx && mx <= maxMx && mz >= minMz && mz <= maxMz;
    return false;
  }
};

/** Lightweight seamless Germany / pan-Eurasia manifest parsed from world.json. */
struct MacroWorldManifest {
  int version = 1;
  std::string name;
  /** Coordinate projection identifier: "utm32n" (legacy Germany) or "lcc_eurasia" (pan-Eurasia). */
  std::string projection = "utm32n";
  /** Default ISO-3166-1 alpha-2 country code for traffic rules / signage ("DE", "PL", "BY", "RU", ...). */
  std::string defaultCountry = "DE";
  std::string baseUrl = MAP_ASSETS_HF_URL;
  /** Per-cell MTI1 index filename ("tiles.mti" or legacy "tiles.idx"). */
  std::string tileIndex = "tiles.idx";
  GridSet cells;
  std::string backbone = "backbone.bbn";
  /** Optional multi-repo dataset shards routing macro-cells to regional Hugging Face repos. */
  std::vector<MacroShard> shards;
  /** Optional per-cell ISO-2 country overrides keyed by "mx_mz". */
  std::unordered_map<std::string, std::string> cellCountries;
  std::vector<PlaceJson> majorPlaces;
  std::vector<SpawnJson> spawns;
  WorldMetaJson meta;

  WorldProjection worldProjection() const {
    const double oe = (meta.originE != 0.0 || meta.originN != 0.0) ? meta.originE : WORLD_ORIGIN_E;
    const double on = (meta.originE != 0.0 || meta.originN != 0.0) ? meta.originN : WORLD_ORIGIN_N;
    return WorldProjection::fromName(projection, oe, on);
  }
};

/** Parse a MacroWorldManifest from JSON (returns std::nullopt if invalid). */
std::optional<MacroWorldManifest> parseMacroWorldManifest(const Json& json);
std::optional<MacroWorldManifest> parseMacroWorldManifestText(std::string_view text);

/** One tile entry inside a macro-cell's "MTI1" binary index (10 bytes on disk). */
struct MacroTileRecord {
  /** tz * 32 + tx (0..1023) */
  uint16_t localIdx = 0;
  /** byte offset inside m/<mx>_<mz>/tiles.tar */
  uint32_t offset = 0;
  /** byte length of the gzipped .fsb tile entry inside tiles.tar */
  uint32_t size = 0;
};

/** Decoded "MTI1" macro-cell tile index with O(log N) binary lookup. */
struct MacroTileIndex {
  std::vector<MacroTileRecord> records;

  const MacroTileRecord* find(uint16_t localIdx) const;
  const MacroTileRecord* findLocal(int tx, int tz) const;
  size_t size() const { return records.size(); }
  bool empty() const { return records.empty(); }
};

/**
 * Encode records into compact "MTI1" binary format:
 *   4B magic "MTI1" + u16 count + u16 reserved (0) + count * {u16 localIdx, u32 offset, u32 size}.
 * Records are sorted ascending by localIdx before encoding.
 */
Bytes encodeMacroTileIndex(const std::vector<MacroTileRecord>& records);

/** Decode an "MTI1" binary buffer; returns std::nullopt if truncated or corrupt. */
std::optional<MacroTileIndex> decodeMacroTileIndex(const Bytes& bytes);

/**
 * Streams a 3 x 3 window of 16 x 16 km macro-cells around the camera and resolves
 * individual 500 m tile requests into HTTP Range fetches against each cell's tiles.tar.
 */
class MacroWorldManager {
 public:
  struct TileLocation {
    int mx = 0;
    int mz = 0;
    uint16_t localIdx = 0;
    uint32_t offset = 0;
    uint32_t size = 0;
    std::string tarUrl;
    std::string rangeHeader;
  };

  using FetchFn = std::function<Task<plat::Response>(plat::Request)>;
  using OfflineFallbackFn = std::function<Task<std::optional<Bytes>>(std::string tileKey)>;

  explicit MacroWorldManager(MacroWorldManifest manifest);
  ~MacroWorldManager();
  MacroWorldManager(const MacroWorldManager&) = delete;
  MacroWorldManager& operator=(const MacroWorldManager&) = delete;

  /** Active cell window half-extent in macro-cells (default 1 -> 3 x 3 window). */
  int loadRadius = 1;
  /** Eviction radius in macro-cells (default 2 -> evict beyond 2 cells / > 24 km). */
  int evictRadius = 2;
  /** Hard LRU cap on tracked macro-cell index states (prevents leaks across teleports). */
  size_t maxActiveCells = 25u;
  /** Strict streaming RAM budget for LRU tile cache + active cell indexes (default 256 MiB <= 300 MB). */
  size_t maxCacheBytes = DEFAULT_STREAMING_CACHE_BYTES;
  /** Base retry cooldown (ms) after a transient offline / network error before retrying a macro-cell. */
  double offlineRetryBaseMs = 2000.0;
  /** Maximum retry cooldown (ms) for offline backoff. */
  double offlineRetryMaxMs = 30000.0;
  /** Custom HTTP transport hook (defaults to plat::fetch when unset). */
  FetchFn fetch;
  /** Optional offline tile fallback hook invoked when HTTP fetch fails (status 0 or 5xx) and LRU misses. */
  OfflineFallbackFn offlineFallback;
  /** Total payload bytes fetched via tiles.mti/idx and Range tile requests. */
  double bytesFetched = 0.0;
  /** LRU cache & resilience telemetry counters. */
  size_t cacheHits = 0;
  size_t cacheMisses = 0;
  size_t evictedTiles = 0;
  size_t evictedCells = 0;
  size_t offlineFallbacks = 0;

  const MacroWorldManifest& manifest() const { return manifest_; }
  const std::string& baseUrl() const { return manifest_.baseUrl; }
  WorldProjection projection() const { return manifest_.worldProjection(); }

  /** Resolve the Hugging Face dataset shard and base URL owning macro-cell (mx, mz). */
  const MacroShard* shardForCell(int mx, int mz) const;
  const std::string& baseUrlForCell(int mx, int mz) const;

  /** ISO-2 country tag ("DE", "PL", "CZ", "BY", "UA", "RU", ...) for a macro-cell or world point. */
  std::string countryOfCell(int mx, int mz) const;
  std::string countryAt(double x, double z) const;

  /** Asset URL builders targeting `<shardOrBaseUrl>m/<mx>_<mz>/...`. */
  std::string cellPrefix(int mx, int mz) const;
  std::string tileIndexUrl(int mx, int mz) const;
  std::string tileTarUrl(int mx, int mz) const;
  std::string farUrl(int mx, int mz) const;
  std::string chunkUrl(int cx, int cz) const;
  std::string metaUrl(int mx, int mz) const;
  std::string backboneUrl() const;

  /** Whether the manifest declares macro-cell (mx, mz) as available. */
  bool hasCell(int mx, int mz) const { return manifest_.cells.has(mx, mz); }

  /**
   * Update the active macro-cell window around world position (camX, camZ):
   * evicts cells beyond `evictRadius`, enforces the `maxActiveCells` LRU cap, and
   * starts lazy tiles.mti/idx fetches ONLY for cells inside the `(2*loadRadius+1)^2` window.
   */
  void update(double camX, double camZ);

  /**
   * Velocity-aware high-speed streaming update (e.g. crossing country/shard borders at 200 km/h):
   * prefetches 1-2 cells ahead along (velX, velZ) when speed >= 25 m/s (90 km/h) so border
   * crossings never stall while keeping memory strictly bounded by `maxCacheBytes` and `maxActiveCells`.
   */
  void update(double camX, double camZ, double velX, double velZ);

  /** Lazily fetch and decode `m/<mx>_<mz>/tiles.mti` (or `tiles.idx`) if not already loaded. */
  Task<bool> ensureCell(int mx, int mz);

  /** Inspect currently tracked/loaded cells (for diagnostics and tests). */
  bool isCellActive(int mx, int mz) const;
  bool isCellReady(int mx, int mz) const;
  bool isCellMissing(int mx, int mz) const;
  bool isCellOffline(int mx, int mz) const;
  size_t activeCellCount() const { return cells_.size(); }
  size_t readyCellCount() const;
  std::vector<std::pair<int, int>> activeCells() const;

  /** Clear offline retry cooldowns immediately (e.g. when network connectivity is restored). */
  void clearOfflineFailures();

  /** Bounded LRU tile cache inspection and management (always enforces <= maxCacheBytes). */
  size_t cachedTileCount() const { return tileCacheMap_.size(); }
  size_t cachedTileBytes() const { return cachedTileBytes_; }
  size_t cellIndexBytes() const;
  size_t totalMemoryBytes() const { return cachedTileBytes_ + cellIndexBytes(); }
  bool hasCachedTile(const std::string& tileKey) const { return tileCacheMap_.count(tileKey) > 0; }
  void pruneCache();
  void clearCache();

  /** Fetch the raw bytes of the Tier-1 backbone file declared in the manifest (`backboneUrl()`). */
  Task<std::optional<Bytes>> fetchBackboneBytes();
  /** Issue a fetch through this manager's configured transport hook (`fetch` or `plat::fetch`). */
  Task<plat::Response> fetchRaw(plat::Request req);

  /** Resolve a tile key ("ix_iz") or coordinates (ix, iz) against already-loaded cell indexes. */
  std::optional<TileLocation> locateTile(int ix, int iz) const;
  std::optional<TileLocation> locateTile(std::string_view tileKey) const;

  /**
   * Fetch one 500 m tile ("ix_iz") via HTTP Range directly from `<baseUrl>m/<mx>_<mz>/tiles.tar`,
   * lazily loading `tiles.idx` for its macro-cell first if needed.
   */
  Task<plat::Response> fetchTile(std::string tileKey);

 private:
  struct CellState {
    enum class Status { Loading, Ready, Missing, Offline };
    int mx = 0;
    int mz = 0;
    Status status = Status::Loading;
    MacroTileIndex index;
    Task<bool> loadTask;
    uint64_t lastTouch = 0;
    int failCount = 0;
    double retryAfterMs = 0.0;
  };

  struct CachedTile {
    std::string key;
    Bytes data;
  };

  Task<plat::Response> doFetch(plat::Request req);
  Task<plat::Response> fetchOfflineOrError(std::string tileKey, int errStatus);
  Task<bool> loadCellIndex(int mx, int mz, std::string key);
  void touchCell(CellState& st);
  void enforceCellCap(int protectMx, int protectMz, bool hasProtect);
  void cacheTileInsert(const std::string& tileKey, const Bytes& data);

  MacroWorldManifest manifest_;
  std::unordered_map<std::string, CellState> cells_;
  uint64_t lruClock_ = 0;
  std::list<CachedTile> tileCacheLru_;
  std::unordered_map<std::string, std::list<CachedTile>::iterator> tileCacheMap_;
  size_t cachedTileBytes_ = 0;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace fs
