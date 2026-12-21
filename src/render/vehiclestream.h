// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.7.0: Asynchronous progressive LOD streamer and template cache for experimental 3D vehicles,
 * trailers, machinery, realistic European humans, and live drivetrain cutaways.
 *
 * Design:
 *  - Zero startup blocking: callers show the existing procedural vehicle/pedestrian until the
 *    lightweight LOD2 silhouette arrives, then seamlessly upgrade LOD2 -> LOD1 -> LOD0 as needed.
 *  - Shared GPU geometry & textures: each (id, lod) is parsed and built once into a template
 *    `gltf::BuiltHierarchy`, then shallow-cloned per instance via `gltf::cloneHierarchy` (cloning
 *    only recolorable materials such as Paint, Top, Bottom, Hair, Skin, UmbrellaCanopy).
 *  - Persistent offline caching through `plat::blobs()` (IndexedDB on web, local store natively)
 *    plus automatic local `game_assets/` discovery on native builds and tests.
 *  - Realistic car-paint, chrome and metal shading using `skinmat::make` with `allowNoMap = true`.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "engine/gltf.h"

namespace fs {

/** Detail tier for progressive 3D models: 0 = full detail, 1 = medium distance, 2 = far silhouette. */
enum class ModelLod : int { Full = 0, Mid = 1, Far = 2 };

struct LoadedTemplate {
  std::string id;
  ModelLod lod = ModelLod::Far;
  gltf::BuiltHierarchy built;
  std::array<double, 6> box{0, 0, 0, 0, 0, 0};
  size_t triangles = 0;
  size_t estimatedBytes = 0;
  uint64_t lastUsedTick = 0;
};

/** The vehicles' own material factory (GGX PBR via skinmat, glass and lamps kept plain) – for parts built beside a
 *  vehicle model that must look like it (a swapped steering wheel). */
gltf::MaterialMaker vehicleMaterialMaker(const std::shared_ptr<const gltf::HierarchyModel>& model);

class VehicleStream {
 public:
  static VehicleStream& get();

  /** Base URL for remote GLB fetches (default: GitHub Pages game_assets pack). */
  void setBaseUrl(std::string url);
  const std::string& baseUrl() const { return baseUrl_; }

  /** Local filesystem directory checked before network on native builds (empty = auto-detect). */
  void setLocalDir(std::string dir);
  const std::string& localDir() const { return localDir_; }

  /** Monotonic revision incremented whenever any model LOD finishes loading; O(1) dirty check for callers. */
  uint64_t version() const { return version_; }

  /**
   * Request `id` at `wanted` detail and return the best template currently in memory (or nullptr if none yet).
   * When `wanted` is finer than what is cached, asynchronously fetches the missing LOD tier(s) without blocking.
   */
  const LoadedTemplate* request(const std::string& id, ModelLod wanted);

  /**
   * Instantiate a shallow clone of the best loaded LOD for `id`, cloning only materials matching `cloneMat`.
   * Writes the actually returned LOD into `outLod` (if non-null) and returns an empty BuiltHierarchy if not loaded yet.
   */
  gltf::BuiltHierarchy instantiate(const std::string& id, ModelLod wanted,
                                   const std::function<bool(const std::string& matName)>& cloneMat = nullptr,
                                   ModelLod* outLod = nullptr, std::array<double, 6>* outBox = nullptr);

  /** True if `(id, lod)` permanently failed (missing file / corrupt GLB) so we do not hammer the network. */
  bool failed(const std::string& id, ModelLod lod) const;

  /** Synchronous injection helper for unit tests or pre-bundled GLB bytes. */
  bool registerBytes(const std::string& id, ModelLod lod, const Bytes& glb, std::string* why = nullptr);

  /** Clear cached templates and failure state (for tests). */
  void clear();

  /** Configure LRU template cache memory limit (bytes; default ~160 MB to protect WASM from OOM). */
  void setMaxCacheBytes(size_t maxBytes);
  size_t maxCacheBytes() const { return maxCacheBytes_; }
  size_t cacheBytes() const { return cacheBytes_; }
  /** Check whether template `(id, lod)` is currently resident in the LRU cache. */
  bool hasCached(const std::string& id, ModelLod lod) const;
  int inflightCount() const { return inflight_; }
  size_t loadingCount() const { return loading_.size(); }
  /** Pin the player's primary asset so LRU eviction does not unload its detail on cache overflow. */
  void setPinnedAsset(const std::string& id);

  /** Pick the desired LOD tier from camera distance (metres) and whether this is the player's own vehicle. */
  static ModelLod pickLod(double distanceMetres, bool isPlayer);
  /** 3.0.0: Set LOD simplification bias (0 = full detail on Ultra/No Mercy, 1 = strongly simplified on High). */
  static void setLodBias(int bias);
  static int lodBias();

  /** Material predicate helper for vehicle paint / livery recoloring. */
  static bool isVehicleRecolorMaterial(const std::string& name);

  /** Material predicate helper for human body/clothing/umbrella recoloring. */
  static bool isHumanRecolorMaterial(const std::string& name);

  /** Material predicate helper for drivetrain active-gear / combustion glow highlights. */
  static bool isDrivetrainHighlightMaterial(const std::string& name);

  /** Map a game car model id (`passat3bg`, `golf4`, ...) to its GLB asset id. */
  static std::string carAssetId(std::string_view carModelId);

  /** Map a game `VehicleDef::model` (`truck`, `bus`, `tram`, ...) to its GLB asset id. */
  static std::string fleetAssetId(std::string_view modelKind, std::string_view carBody = {});

 private:
  VehicleStream();

  struct Key {
    std::string id;
    int lod = 2;
    bool operator==(const Key& o) const { return lod == o.lod && id == o.id; }
  };
  struct KeyHash {
    size_t operator()(const Key& k) const { return std::hash<std::string>{}(k.id) ^ (static_cast<size_t>(k.lod) * 2654435761u); }
  };

  std::string fileNameFor(const std::string& id, ModelLod lod) const;
  bool tryLoadLocalSync(const std::string& id, ModelLod lod);
  void enqueueLoad(const std::string& id, ModelLod lod, bool highPriority = false);
  void pumpQueue();
  Task<void> loadAsync(std::string id, ModelLod lod);
  bool parseAndStore(const std::string& id, ModelLod lod, const Bytes& bytes, std::string* why = nullptr);
  void evictIfNeeded(const Key& keepKey);

  struct QueueEntry {
    Key key;
    bool highPriority = false;
  };

  std::string baseUrl_;
  std::string localDir_;
  uint64_t version_ = 1;
  uint64_t lruClock_ = 0;
  size_t cacheBytes_ = 0;
  size_t maxCacheBytes_ = 160u * 1024u * 1024u;
  std::string pinnedAssetId_;
  int inflight_ = 0;
  static constexpr int MAX_INFLIGHT = 4;

  std::unordered_map<Key, std::unique_ptr<LoadedTemplate>, KeyHash> cache_;
  std::unordered_set<Key, KeyHash> loading_;
  std::unordered_set<Key, KeyHash> failed_;
  std::unordered_map<Key, int, KeyHash> failCounts_;
  std::unordered_map<Key, double, KeyHash> nextRetryMs_;
  std::vector<QueueEntry> queue_;
};

}  // namespace fs
