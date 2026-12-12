// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/partcache.ts, src/world/tileversions.ts (the index and the versions of a tile) @ v1.7.7
/**
 * Developer-mode in-memory LRU cache (`PartCache`) and tile-version index (`PartIndex`,
 * `versionsOfTile`) for inspecting and hot-swapping `map-assets/N.tar` parts at runtime.
 *
 * Pipeline role & callers:
 * - Owned by `game/game.h` when developer map mode (`devMap`) is enabled in settings.
 * - Reads `map-assets/index.json` (TTL-cached, default 60 s) and downloads whole 20-100 MB
 *   part tars via pluggable `PartSource` strategies: `siteSource` (same-origin `map-assets/`),
 *   `repoSource` (`raw.githubusercontent.com`), or `pack` (`mapFetch` from local `MapPack`).
 *
 * Caching, deduplication & LRU eviction invariants:
 * - Single-flight deduplication (`loading_`): concurrent `part(n)` callers await the same
 *   shared `Task`, guaranteeing at most one HTTP download per part.
 * - Logical LRU clock (`clock_++`): avoids millisecond wall-clock ties when multiple tiles
 *   resolve within the same tick.
 * - Budget eviction (`keep()`): when `bytes_ > budgetMb * 1 MiB` and `held_.size() > 1`,
 *   evicts the least-recently-used part (never evicting the part just inserted).
 * - Uses `alive_` sentinel to guard async coroutines across destruction.
 */
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/task.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "world/mappart.h"

namespace fs {

/** The index of map-assets: what exists, what is newest, how each is stored. */
struct PartIndex {
  /** the newest part, whatever its type */
  int latest = 0;
  std::vector<PartEntry> files;
};
/** The index the game reads: nothing but the newest number and the files (none: not an index). */
std::optional<PartIndex> parseIndex(const Json& json);
/** Every tile key any part holds – where the HUD offers the version list. */
std::set<std::string> versionedTiles(const PartIndex& index);
/** The parts of one kind, oldest first; the newest of a kind (null: none). */
std::vector<const PartEntry*> ofKind(const PartIndex& index, const std::string& kind);
const PartEntry* latestOf(const PartIndex& index, const std::string& kind);
/** A version of a tile as the list shows it. */
struct TileVersion {
  int n = 0;
  std::string type;
  bool loaded = false;
  /** 'base' | 'modified N' | 'unstable N' | 'modified-latest-stable' | 'unstable-latest' */
  std::string label;
};
/**
 * The list a version of a tile is chosen from, in the order they are shown:
 * base first, then the modified ones, then the unstable ones, each class with
 * its newest last – and every part that holds this tile.  The one loaded now
 * (`loadedN`, 0: none) is marked.
 */
std::vector<TileVersion> versionsOfTile(const PartIndex& index, const std::string& tile, int loadedN);

/** The settings of the developer mode (game/settings.h devMap*). */
struct PartCacheOptions {
  /** 'site' | 'repo' | 'pack' – how to get a part's bytes */
  std::string fetch = "repo";
  /** the repository that holds map-assets (owner/repo), its branch, the folder of the parts – for 'repo' */
  std::string repo = "drivesim-org/driving-simulator.ts";
  std::string ref = "main";
  std::string dir = "map-assets";
  /** how much of the parts to keep in memory, in megabytes */
  double budgetMb = 256;
  /** called while a part downloads: its share (0 … 1), or -1 when the size is not known */
  std::function<void(double share)> onProgress;
  /** (the port's) a part's download ended, got or not – the bar goes */
  std::function<void()> onDone;
};

/** The bytes of a part (or of the index), none when they are not there. */
using PartSource = std::function<Task<std::optional<Bytes>>(std::string file)>;

/** The default: the parts beside the site (`base`: the site's address, ending in "/"). */
PartSource siteSource(std::string base, std::function<void(double)> onProgress = nullptr, std::function<Task<plat::Response>(plat::Request)> fetch = nullptr);
/** The parts of a repository, read from raw.githubusercontent.com (which a page on another origin may fetch). */
PartSource repoSource(std::string repo, std::string ref, std::string dir, std::function<void(double)> onProgress = nullptr, std::function<Task<plat::Response>(plat::Request)> fetch = nullptr);
/** The source the chosen method gives (`siteBase`: the site's address; the stored map pack answers through mapFetch). */
PartSource sourceFor(const std::string& method, const PartCacheOptions& opts, const std::string& siteBase);

/**
 * The parts in memory.  A tile is served by `tile(key)`: the part that holds
 * it (the newest that does, by the index) is fetched, unpacked on demand and
 * its tile decoded; when several parts hold it, `prefer` names the one to use.
 */
class PartCache {
 public:
  PartCache(PartCacheOptions opts, PartSource source);
  ~PartCache() { *alive_ = false; }
  PartCache(const PartCache&) = delete;
  PartCache& operator=(const PartCache&) = delete;

  /** The index of map-assets (fetched at most once every `ttlMs`); none when it never could be read. */
  Task<std::optional<PartIndex>> getIndex(double ttlMs = 60000);
  /** One part, fetched once and kept (null: not in the index, or not to be had). */
  Task<std::shared_ptr<MapPart>> part(int n);
  struct Got {
    int part = 0;
    Bytes bytes;
  };
  /** The tile `key` (its plain bytes), from the part `prefer` when that holds it, else the newest that does. */
  Task<std::optional<Got>> tile(std::string key, std::optional<int> prefer = std::nullopt);
  /** A map file that is not a tile (`w/50_49.json.gz`), from the part that holds it: the newest that declares it, or `prefer`. */
  Task<std::optional<Got>> mapFile(std::string path, std::optional<int> prefer = std::nullopt);
  /** The parts held now (for the settings' picture of the memory), in order. */
  std::vector<int> heldParts() const;
  /** The megabytes the held parts stand for. */
  double usedMb() const { return bytes_ / (1024.0 * 1024.0); }
  /** Drop every part (the memory, not the network). */
  void clear();
  const PartCacheOptions& options() const { return opts_; }

 private:
  struct Held {
    std::shared_ptr<MapPart> part;
    double usedAt = 0;
  };
  PartCacheOptions opts_;
  PartSource source_;
  std::map<int, Held> held_;
  std::optional<PartIndex> index_;
  double indexAt_ = 0;
  std::map<int, std::shared_ptr<Task<std::shared_ptr<MapPart>>>> loading_;
  double bytes_ = 0;
  /** (the eviction order: a counter, as Date.now() would tie within one millisecond) */
  double clock_ = 0;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  Task<std::shared_ptr<MapPart>> load(int n, std::string file);
  void keep(int n, std::shared_ptr<MapPart> part);
};

}  // namespace fs
