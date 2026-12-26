// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/loader.ts @ v1.7.7
/**
 * Asynchronous map loader (`MapLoader`) and file-system abstraction (`MapFiles`) bridging
 * monolithic `world.json` maps and streamed 4 km chunk maps (`map.json` + `w/<cx>_<cz>.json.gz`).
 *
 * Pipeline role & callers (30 source files + 20 tests):
 * - Opened once per map session by `game/app.h`, `editor/editor.h`, `editor/bake.h`,
 *   `patch/mapcut.cpp`, and CLI tools (`tools/dev/maptool.cpp`, `world_dump.cpp`).
 * - Feeds live chunks into `World` (`world/world.h`) and broadcasts `MapListener` callbacks
 *   (`added`/`removed`) so `LaneGraph`, `Signals`, `Traffic`, `Rules`, and `TileManager`
 *   stay synchronized with the active road window.
 * - Exposes cached single-flight async loaders (`Task<std::shared_ptr<const T>>`) for
 *   region-wide assets: `net.bin.gz` (`NetData`), `rails.json.gz`, `stops.json.gz`,
 *   `far.bin.gz`, `lines.json.gz`, `timetable.json.gz`, and `air.json.gz`.
 *
 * Streaming & frame-budget invariants:
 * - Chunks within `loadRadius` (default 3.2 km) are fetched nearest-first (max 3 in-flight
 *   concurrently) with exponential retry backoff (`1.5 s * 2^(n-1)`, max 4 attempts).
 * - Incoming chunks are sliced into small work portions (`EDGE_BATCH = 40` edges, then
 *   `NODE_BATCH = 12` nodes) and ingested within `budgetMs` (default 4 ms/frame) so arriving
 *   4 km chunks never cause visible frame hitches.
 * - Chunks beyond `keepRadius` (default 7.0 km) are evicted at most one per frame when the
 *   ingestion queue is idle, preserving smooth frame pacing.
 */
#pragma once

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/task.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "spatial/grid.h"
#include "world/netfile.h"
#include "world/types.h"
#include "world/world.h"
#include "world/worldjson.h"

namespace fs {

class MapPart;

/** How the files of a map folder are read. */
class MapFiles {
 public:
  virtual ~MapFiles() = default;
  /** a file of the folder as bytes (gunzipped if it is gzipped), or null if it is not there */
  virtual Task<std::optional<Bytes>> bytes(std::string path) = 0;
};

/** Which tiles a map has, and where they lie. */
struct TileGrid {
  /** the corner of tile (0, 0) and the side of a tile */
  double x0 = 0;
  double z0 = 0;
  double size = 0;
  std::function<bool(int ix, int iz)> has;
};

struct MapListener {
  /** roads and whole junctions that were added to the world */
  std::function<void(const WorldChange& change)> added;
  /** roads and junctions that have just been taken out of the world – they still hold what they held */
  std::function<void(const WorldChange& change)> removed;
};

/** The text of a file as `new TextDecoder().decode(buf)` hands it on: without a byte order mark at its start. */
std::string_view jsonTextOf(const Bytes& buf);

/**
 * A JSON file of a map folder read into a record (anything fromJson knows), or null if it is
 * not there.  Throws std::runtime_error if it is there but is not JSON.
 */
template <class T>
Task<std::optional<T>> readJson(std::shared_ptr<MapFiles> files, std::string path) {
  std::optional<Bytes> buf = co_await files->bytes(path);
  if (!buf) co_return std::nullopt;
  T out{};
  if (!jsonParse(jsonTextOf(*buf), out)) throw std::runtime_error(path + " is not JSON");
  co_return out;
}

/**
 * Runtime map session coordinator owning `World` and streaming 4 km road-network chunks
 * (`w/<cx>_<cz>.json.gz`) around the player or camera.
 *
 * Inherits `std::enable_shared_from_this` so detached async chunk fetches (`fetchChunk`) and
 * cached asset tasks keep the loader alive until completion.
 */
class MapLoader : public std::enable_shared_from_this<MapLoader> {
 public:
  World& world;
  const TileGrid tiles;
  /** does the road network come in chunks? */
  const bool pieces;
  /**
   * Which build of the map this is (from the time it was made): part of the
   * address of every other file of the map, so that a browser never mixes
   * files it kept from an older map with those of a newer one.
   */
  const std::string version;
  /** the network is kept loaded within this distance (m) of the place of interest, and dropped beyond the other */
  double loadRadius = 3200;
  double keepRadius = 7000;

  static Task<std::shared_ptr<MapLoader>> open(std::shared_ptr<MapFiles> files, WorldOptions opts = {});

  void listen(MapListener l);

  /**
   * 2.2: a chunk of the road network as it was read, before the world takes it – the editor's patches change
   * it here (patch/apply.h PatchSet::applyNet; `key`: "42_50").  Set before the first chunk is asked for.
   */
  std::function<void(const std::string& key, WorldChunkJson& chunk)> patchChunk;
  /**
   * 2.2: change roads and junctions that are loaded (World::replaceBegin / replaceEnd) and tell the listeners –
   * first what went, then what came, as when a piece of the map is dropped and another added.  Returns what came.
   */
  WorldChange edit(const WorldChunkJson& put, const std::vector<int>& dropEdges = {});
  /** 2.2: the patches the map's index lists (map.json "patches"), in their order */
  const std::vector<MapPatchJson>& listedPatches() const { return world.json.patches; }
  /** 2.2 (lane A, R2): how many junctions and roads the whole map has (map.json `nodes`, `edges`; a map in one piece: its lists) – a patch's new ones are numbered after them */
  int mapNodes = 0;
  int mapEdges = 0;
  /**
   * (2.5, lane nm – G2) a map made from nothing (map.json `"base": "empty"`, world/newmap.h): its counts are exact even
   * when they are 0 – a patch's first road is road 0
   */
  bool emptyBase = false;
  /** (2.4, lane x) how many roads and junctions a map patched after its build may have beyond what its map.json counts */
  static constexpr int PATCHED_MAP_MARGIN = 4096;
  /** 2.2: a file of the map folder as bytes (gunzipped if it is gzipped), or null if it is not there */
  Task<std::optional<Bytes>> file(std::string path) { return files_->bytes(std::move(path)); }
  // --- 2.3 (T1): the map's part ---
  /**
   * the part of the map's index (map.json "parts", world/mappart.h) whose files are read in place of the map's own –
   * by default the newest of type modified; null: none
   */
  std::shared_ptr<const MapPart> part;
  /** the files as the loader reads them (with the part over them, if there is one) */
  const std::shared_ptr<MapFiles>& files() const { return files_; }
  /** 3.0.0: 4 km road-network chunk occupancy grid (empty for monolithic world.json maps). */
  const std::optional<GridSet>& chunkGrid() const { return chunks_; }
  // --- 2.3 (T1): end ---

  /** The share of the pieces of the network within `radius` of a place that are there (0 … 1: for a progress bar). */
  double progress(double x, double z) { return progress(x, z, loadRadius); }
  double progress(double x, double z, double radius);

  /** Is the road network within `radius` of the place all there? */
  bool ready(double x, double z) { return ready(x, z, loadRadius); }
  bool ready(double x, double z, double radius);

  /** Live diagnostic snapshot for chunks around `(x, z)` within `radius` (for loading screen telemetry & stall reports). */
  struct ChunkDiag {
    int total = 0;
    int ready = 0;
    int fetching = 0;
    int ingesting = 0;
    int failed = 0;
    int gaveUp = 0;
    int workBatches = 0;
    std::string chipDetail;
    std::vector<std::string> pendingLines;
  };
  ChunkDiag diagnostics(double x, double z, double radius) const;

  /** Clear failure backoff and attempt counts so failed/timed-out road chunks retry immediately. */
  void retry();

  /** True while parsed road-chunk batches still await ingestion into `World`. */
  bool hasPendingWork() const { return !work_.empty() || !pending_.empty(); }
  /** Number of road-chunk network fetches currently in flight. */
  size_t inflightCount() const { return fetching_.size(); }

  /**
   * Keep the road network around (x, z) loaded: asks for the chunks that are
   * missing, adds what has arrived (for `budgetMs` at most) and drops what
   * lies far away.  To be called every frame; does nothing for a map in one piece.
   */
  void update(double x, double z, double budgetMs = 4);

  /** Load the network within `radius` of a place and wait for it (tools, tests, and the game before a drive begins). */
  Task<void> loadAround(double x, double z) { return loadAround(x, z, loadRadius); }
  Task<void> loadAround(double x, double z, double radius);

  /** Load the whole network (small maps, tools). */
  Task<void> loadAll();

  /** A JSON file of the map folder (gzipped or not), or null if it is not there. */
  template <class T>
  Task<std::optional<T>> json(std::string path) {
    return readJson<T>(files_, std::move(path));
  }

  /** Every road of the map in a few numbers (for routes and the big map) – null for a map in one piece. */
  const Task<std::shared_ptr<const NetData>>& net();
  /** 2.0: forget a read of the network that failed, so that net() reads it anew */
  void forgetNet() { netData_ = Task<std::shared_ptr<const NetData>>(); }

  /** The tracks trams and trains run on. */
  const Task<std::shared_ptr<const std::vector<RailJson>>>& rails();

  /** The stops of the region – null for a map without them (one built before version 1.2.0, a test map). */
  const Task<std::shared_ptr<const StopsJson>>& stops();

  /** The far view of the region: its ground on a coarse grid (far.bin.gz, inflated) – null for a map without it. */
  const Task<std::shared_ptr<const Bytes>>& far();

  /** The lines of the trams – null for a map without them. */
  const Task<std::shared_ptr<const LinesJson>>& lines();

  /** The timetables of the trams (timetable.json.gz) – null for a map without them. */
  const Task<std::shared_ptr<const TimetableJson>>& timetable();

  /** The airfields of the region – null for a map without them. */
  const Task<std::shared_ptr<const AirJson>>& air();

  /** (made by `open`) */
  MapLoader(std::shared_ptr<MapFiles> files, std::unique_ptr<World> world, TileGrid tiles, std::optional<GridSet> chunks);
  MapLoader(const MapLoader&) = delete;
  MapLoader& operator=(const MapLoader&) = delete;

 private:
  struct Failed {
    int n = 0;
    double at = 0;
    std::string lastError;
  };
  struct Work {
    std::string key;
    WorldChunkJson part;
  };

  std::unique_ptr<World> world_;
  std::shared_ptr<MapFiles> files_;
  std::optional<GridSet> chunks_;
  /** the junctions of each chunk that is loaded or being added (in the order they came: the first that lies far away is dropped first) */
  std::vector<std::pair<std::string, std::vector<int>>> loaded_;
  std::unordered_set<std::string> fetching_;
  std::unordered_map<std::string, double> fetchingSince_;
  /** chunks that could not be fetched: how often it was tried, when last, and the last failure reason */
  std::unordered_map<std::string, Failed> failed_;
  /** what has arrived and waits to be added, in small portions */
  std::deque<Work> work_;
  std::unordered_map<std::string, int> pending_;
  std::unordered_map<std::string, int> pendingTotal_;
  std::vector<MapListener> listeners_;
  Task<std::shared_ptr<const NetData>> netData_;
  Task<std::shared_ptr<const std::vector<RailJson>>> railData_;
  Task<std::shared_ptr<const StopsJson>> stopData_;
  Task<std::shared_ptr<const AirJson>> airData_;
  Task<std::shared_ptr<const TimetableJson>> timetableData_;
  Task<std::shared_ptr<const Bytes>> farData_;
  Task<std::shared_ptr<const LinesJson>> lineData_;

  bool isLoaded(const std::string& key) const;
  /** The chunks that reach into the circle of `radius` around (x, z): their keys. */
  std::vector<std::string> around(double x, double z, double radius) const;
  /** A chunk that was tried often enough: the game goes on without it. */
  bool gaveUp(const std::string& key) const;
  /** May a chunk be asked for (again)?  After a failure only after a while – a connection on the road comes and goes. */
  bool mayFetch(const std::string& key) const;
  Task<void> fetchChunk(std::string key);
  /** Add what has arrived, for at most `budgetMs` (at least one portion). */
  void addWork(double budgetMs);

  Task<std::shared_ptr<const NetData>> readNet();
  Task<std::shared_ptr<const std::vector<RailJson>>> readRails();
  Task<std::shared_ptr<const Bytes>> readFar();
  /** a JSON file the map may be without: null if it is not there or cannot be read */
  template <class T>
  Task<std::shared_ptr<const T>> readOptional(std::string path);
};

}  // namespace fs
