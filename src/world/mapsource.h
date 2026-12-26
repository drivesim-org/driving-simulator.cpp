// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Unified map asset source (`MapSource`) bridging regional tar-part streaming (`RegionTiles`)
 * and seamless continental 16 x 16 km macro-cell streaming (`MacroWorldManager`) + Tier-1
 * highway backbone (`BackboneGraph`, `world/backbone.h`).
 *
 * Pipeline role & callers:
 * - Owned by `game/app.h` to abstract over regional vs. seamless continental maps.
 * - Exposes a `TileManager::fetch` adapter (`tileFetcher()`), a 500 m `TileGrid` (`tileGrid()`),
 *   a `MapFiles` adapter (`mapFiles()`) that synthesizes `map.json` from a `MacroWorldManifest`
 *   and routes `w/<cx>_<cz>.json.gz` into `m/<mx>_<mz>/w/<cx>_<cz>.json.gz`, lazy single-flight
 *   loading of `backbone.bbn` (`loadBackbone()`), active `WorldProjection` (`geo/proj.h`), and
 *   border-crossing country lookup (`countryAt()`).
 *
 * Lifetime invariant:
 * - Holds a heap-allocated `alive_` boolean sentinel cleared in `~MapSource()`, captured by
 *   `MacroMapFiles`, `tileFetcher()`, `tileGrid()`, and `loadBackbone()` so asynchronous
 *   coroutines and closures return safely (`404` / `nullopt`) if `MapSource` is destroyed.
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "core/task.h"
#include "geo/proj.h"
#include "platform/plat.h"
#include "world/backbone.h"
#include "world/loader.h"
#include "world/macroworld.h"
#include "world/regions.h"
#include "spatial/regiontiles.h"

namespace fs {

class MapSource {
 public:
  using FetchFn = std::function<Task<plat::Response>(plat::Request)>;

  MapSource() = default;
  ~MapSource();
  MapSource(const MapSource&) = delete;
  MapSource& operator=(const MapSource&) = delete;

  /** Optional custom HTTP transport hook (used by tests and custom mirrors; defaults to plat::fetch). */
  FetchFn fetch;

  /** Install or replace the active seamless macro-world manager. */
  void setMacroWorld(std::unique_ptr<MacroWorldManager> mgr);
  MacroWorldManager* macroWorld() { return macroWorld_.get(); }
  const MacroWorldManager* macroWorld() const { return macroWorld_.get(); }
  bool isSeamless() const { return macroWorld_ != nullptr; }

  /** Attach an existing regional RegionTiles backend (non-seamless regional maps). */
  void setRegionTiles(std::shared_ptr<RegionTiles> tiles) { regionTiles_ = std::move(tiles); }
  const std::shared_ptr<RegionTiles>& regionTiles() const { return regionTiles_; }

  /**
   * Fetch and parse a seamless world.json manifest URL and activate MacroWorldManager.
   * Returns true on success; preserves existing state (false) on failure.
   */
  Task<bool> openSeamlessWorld(std::string worldJsonUrl);

  /** Resolve the world.json manifest URL for a seamless Region entry. */
  static std::string seamlessWorldUrlFor(const Region& region);

  /** Keep the 3 x 3 macro-cell window synced around camera world coordinates (camX, camZ). */
  void update(double camX, double camZ);

  /** Whether 500 m tile (ix, iz) is covered by the active macro-world or regional backend. */
  bool hasTile(int ix, int iz) const;

  /**
   * Resolve a 500 m tile by key ("ix_iz"):
   *   - Seamless macro-world: HTTP Range fetch against m/<mx>_<mz>/tiles.tar via MTI1 index.
   *   - Regional map: HTTP Range fetch via RegionTiles.
   *   - Unconfigured: HTTP 404.
   */
  Task<plat::Response> tile(std::string key);

  /** TileManager::fetch adapter resolving ".../tiles/<ix>_<iz>.fsb..." URLs via `tile(key)`. */
  std::function<Task<plat::Response>(std::string url)> tileFetcher();

  /** TileGrid descriptor backed by `hasTile(ix, iz)` in the shared GRID_OFFSET / 500 m frame. */
  TileGrid tileGrid() const;

  /**
   * MapFiles implementation backed by MacroWorldManager:
   *   - "map.json": synthesized MapIndexJson from MacroWorldManifest (meta, spawns, places, 4 km chunk grid).
   *   - "w/<cx>_<cz>.json.gz": routed to `m/<mx>_<mz>/w/<cx>_<cz>.json.gz`.
   *   - Other optional map assets: fetched under `<baseUrl><path>`.
   */
  std::shared_ptr<MapFiles> mapFiles();

  /** Lazily fetch and decode `backbone.bbn` declared by the seamless world manifest (cached). */
  Task<std::shared_ptr<const BackboneGraph>> loadBackbone();
  const std::shared_ptr<const BackboneGraph>& backbone() const { return backbone_; }
  void setBackbone(std::shared_ptr<const BackboneGraph> bb) { backbone_ = std::move(bb); }

  /** Active map projection ("utm32n" or "lcc_eurasia") and WGS84 conversion helpers. */
  WorldProjection projection() const;
  std::pair<double, double> latLonToWorld(double latDeg, double lonDeg) const;
  std::pair<double, double> worldToLatLon(double x, double z) const;

  /** ISO-2 country tag at world position (x, z) for cross-border traffic rules & signage. */
  std::string countryAt(double x, double z) const;

  /** Total payload bytes fetched by the active tile/macro-world backend. */
  double bytesFetched() const;

 private:
  Task<plat::Response> doFetch(plat::Request req);

  std::unique_ptr<MacroWorldManager> macroWorld_;
  std::shared_ptr<RegionTiles> regionTiles_;
  std::shared_ptr<const BackboneGraph> backbone_;
  Task<std::shared_ptr<const BackboneGraph>> backboneTask_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace fs
