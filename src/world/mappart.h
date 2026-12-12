// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/patchpart.ts, src/world/tileversions.ts, the net diff of src/game/app.ts @ v1.7.7
/**
 * Versioned map-part tar overlay system (`MapPart`, `PartFiles`, `partTileFetch`, `openMapPart`)
 * plus in-memory POSIX ustar codec (`writeTar`/`readTar`) and level-9 gzip helper (`gzipBytes`).
 *
 * Pipeline role & callers (12 source files + 15 tests):
 * - Produced by `editor/bake.h` and `tools/dev/fs_bake.cpp`; consumed during map loading by
 *   `world/loader.cpp`, developer-mode `world/partcache.h`, `world/sharedparts.cpp`,
 *   `game/app.cpp`, `game/game_editor.cpp`, `game/game_transit.cpp`, and `patch/mapcut.cpp`.
 *
 * Archive structure & overlay semantics:
 * - A part is a `.tar` holding:
 *   - Rebuilt tile entries keyed directly as `<ix>_<iz>` (raw or gzip-compressed `.fsb`),
 *   - Replaced map files under map-relative paths (`w/50_49.json.gz`, `net.bin.gz` as a
 *     structural-fingerprint `NetDiff`, `stops.json.gz`, etc.),
 *   - `manifest.json`: `{ "type": "modified"|"base"|"unstable", "tiles": {key: codec},
 *     "maps": {path: codec}, "bake": BakeInfo }`.
 * - `MapLoader::open()` selects one active part (`choosePart`: default newest `"modified"`,
 *   `?part=base` = none, `?part=unstable` = newest unstable, `?part=N` = exact part `N`)
 *   and wraps `MapFiles` in `PartFiles`, transparently applying `NetDiff` over the base
 *   `net.bin.gz` (falling back to base with a warning on fingerprint mismatch).
 */
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "world/loader.h"

namespace fs {

// --- tar ---------------------------------------------------------------------------------------------

/** One file of a tar as it is written. */
struct TarFile {
  std::string path;
  Bytes data;
};
/** Where a file lies in a tar's bytes. */
struct TarEntry {
  std::string path;
  size_t offset = 0;
  size_t size = 0;
};
/** A tar (ustar) of these files, in this order. */
Bytes writeTar(const std::vector<TarFile>& files);
/** The regular files of a tar, in their order (an entry that runs past the end ends the list). */
std::vector<TarEntry> readTar(const Bytes& tar);

/** gzip of some bytes (zlib; level 9 – the map's own files are stored so). */
Bytes gzipBytes(const Bytes& plain);

// --- the kinds and the index ---------------------------------------------------------------------------

/** 'base' | 'modified' | 'unstable' – an unknown or missing type is 'modified' (tileversions.ts parsePatchType) */
std::string parsePartType(const std::string& type);

/** One entry of a map's `parts` (an entry of map-assets/index.json `files`). */
struct PartEntry {
  int n = 0;
  std::string file;
  std::string type = "modified";
  std::string codec;
  std::vector<std::string> tiles;
  std::vector<std::string> maps;
  /** (fs_bake) what it was made of: its title, the patches baked into it */
  std::string title;
  std::vector<std::string> patches;
};
/** The entries of `parts` of a map's index (a JSON array), sorted by `n`; unusable entries left out. */
std::vector<PartEntry> parseParts(const Json& parts);
Json partEntryJson(const PartEntry& e);

/**
 * The part to load: `choice` '' or 'modified' – the newest of type modified (none: no part); 'base' – none;
 * 'unstable' – the newest unstable one; a number – the part of that number (none such: the default).
 */
const PartEntry* choosePart(const std::vector<PartEntry>& parts, const std::string& choice);
/** The choice of the game (`?part=` of the page; '' the default) – read by MapLoader::open. */
void setPartChoice(std::string choice);
const std::string& partChoice();

// --- a part --------------------------------------------------------------------------------------------

/** What fs_bake writes into a part's manifest beside 1.7.7's members (`bake`). */
struct BakeInfo {
  /** the build of the map it was baked on (meta.generated), the part it was baked over (0: the map's own files) */
  std::string generated;
  int over = 0;
  /** the patches baked into it (over all parts it holds), their titles */
  std::vector<std::string> patches;
  /**
   * the roads whose records the bake changed or made (their numbers): the game hands them to the route planner's
   * overlay as roads a patch changed (world/routeoverlay.h), and the roads that are gone, for it to shut
   */
  std::vector<int> edges;
  std::vector<int> gone;
  /** how many junctions and roads the map has with the part (MapLoader::mapNodes / mapEdges); 0: as the index says */
  int nodes = 0;
  int edgesCount = 0;
  /** whether the network's structure changed (then there is no net diff: the planner follows the loaded roads) */
  bool structure = false;
  /**
   * (2.4, N6 rails) how many stop places the map's own stops.json.gz has, where the part's has more (stops a patch put
   * in are numbered after them): the city buses' lines count on the map's (BusLines::fits); 0 – the same
   */
  int places = 0;
};
Json bakeInfoJson(const BakeInfo& b);
BakeInfo bakeInfoOf(const Json& j);

class MapPart {
 public:
  /** Read a part from its bytes (null when it is not a tar).  `n`, `name`: for messages. */
  static std::shared_ptr<MapPart> fromBytes(int n, std::string name, Bytes bytes);

  int n = 0;
  std::string name;
  std::string type = "modified";
  /** the manifest as it was read (null: none) */
  Json manifest;
  BakeInfo bake;

  /** the tile keys it holds, the map files it holds (their path in the map) */
  const std::vector<std::string>& tiles() const { return tiles_; }
  const std::vector<std::string>& maps() const { return maps_; }
  bool hasTile(const std::string& key) const;
  bool hasMap(const std::string& path) const;
  /** A file of it decoded (a tile by its key, a map file by its path): null when it does not hold it or cannot decode it. */
  std::optional<Bytes> file(const std::string& path) const;
  /** … as stored, with its codec ('identity', 'gzip' …) */
  std::optional<Bytes> stored(const std::string& path, std::string* codec = nullptr) const;
  /** how many bytes the part takes */
  size_t byteLength() const { return bytes_.size(); }

 private:
  Bytes bytes_;
  std::map<std::string, TarEntry> entries_;
  std::map<std::string, std::string> codecs_;
  std::vector<std::string> tiles_, maps_;
};

/** The path of a tile's file in a map folder ("tiles/412_398.fsb") and back ('' when it is none). */
std::string tilePath(const std::string& key);
std::string tileKeyOfPath(const std::string& path);

/**
 * The files of a map with a part over them: what the part holds comes from it, the rest from `base`.  The net
 * (`net.bin.gz`) of a part is a diff: read over the map's own net and handed on as a whole net (a diff made
 * against another network is not applied – the map's net is handed on, with a warning).
 */
class PartFiles : public MapFiles {
 public:
  PartFiles(std::shared_ptr<MapFiles> base, std::shared_ptr<const MapPart> part) : base_(std::move(base)), part_(std::move(part)) {}
  Task<std::optional<Bytes>> bytes(std::string path) override;
  const std::shared_ptr<MapFiles>& base() const { return base_; }
  const std::shared_ptr<const MapPart>& part() const { return part_; }

 private:
  std::shared_ptr<MapFiles> base_;
  std::shared_ptr<const MapPart> part_;
};

/**
 * A tile fetch (TileManager::fetch) that answers from the part for the tiles it holds, else asks `next` (null: the
 * network – plat::fetch).
 */
std::function<Task<plat::Response>(std::string url)> partTileFetch(std::shared_ptr<const MapPart> part, std::function<Task<plat::Response>(std::string url)> next);

/**
 * The part a map's index chooses (`index`: map.json as JSON; `choice` as choosePart), read through `files` –
 * null when it lists none, the choice is none, or it cannot be read (with a warning: the map is used without it).
 */
Task<std::shared_ptr<MapPart>> openMapPart(std::shared_ptr<MapFiles> files, Json index, std::string choice);

}  // namespace fs
