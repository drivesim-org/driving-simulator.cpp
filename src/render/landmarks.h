// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0: Data-driven, LRU-streamed 3D Landmark & Street-Detail renderer (`LandmarkRenderer`).
 *
 * Replaces stock LoD2 map buildings with custom high-detail glTF 2.0 (.glb) landmarks on High /
 * Ultra / No Mercy presets without z-fighting, without blocking startup, and within a strict
 * active-count and VRAM budget.  Also generates crisp ground-conformed German street details
 * (`zigzag299` StVO Zeichen 299 no-parking markings and `tactileRamp` DIN 32984 dropped-kerb
 * tactile slabs + flush concrete gutter stones).
 *
 * Stock `"bldg"` and `"fdet"` triangles inside each landmark's `mask` AABB are hidden ONLY
 * after the replacement GLB has finished streaming and snapped onto terrain, and are restored
 * automatically when the landmark is evicted or landmarks are disabled.
 */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/task.h"
#include "engine/engine.h"
#include "platform/plat.h"
#include "world/tilefmt.h"

namespace fs {

namespace gltf {
struct Model;
}

struct LoadedTile;
class TileManager;
class PropRenderer;
class SignRenderer;
class TransitScene;

/** World-space XZ (and optional Y) axis-aligned bounding box used to mask stock tile geometry. */
/**
 * Where a hand-made landmark really has something standing (walls, roofs – what rises well above its ground), as a
 * grid over its mask box.  A mask box is drawn generously round a model; the model often fills only part of it (a
 * round square with five groups of houses in a box of 285 m x 320 m).  The baked houses under the box are taken out
 * only where the model stands, a house's width round it – not whole blocks beside it, left as bare ground.
 */
struct LandmarkCover {
  double x0 = 0, z0 = 0, cell = 5;
  int nx = 0, nz = 0;
  std::vector<uint8_t> on;
  bool at(double x, double z) const {
    const int cx = static_cast<int>(std::floor((x - x0) / cell)), cz = static_cast<int>(std::floor((z - z0) / cell));
    if (cx < 0 || cz < 0 || cx >= nx || cz >= nz) return false;
    return on[static_cast<size_t>(cz) * static_cast<size_t>(nx) + static_cast<size_t>(cx)] != 0;
  }
};

struct LandmarkMaskBox {
  /** (a building mask of a placed landmark: only where its model stands – see LandmarkCover; none: the whole box) */
  std::shared_ptr<const LandmarkCover> cover;
  double minX = 0.0;
  double maxX = 0.0;
  double minZ = 0.0;
  double maxZ = 0.0;
  bool hasY = false;
  double minY = -1.0e9;
  double maxY = 1.0e9;
  /** When true on collisionBoxes, minY/maxY are relative to the placed landmark's base elevation (terrain + yOffset). */
  bool relativeY = false;
  /** Optional world-space oriented bounding box (OBB) for rotated `collisionBoxes` (zero road protrusion). */
  bool isObb = false;
  double obbCx = 0.0;
  double obbCz = 0.0;
  double obbHalfL = 0.0;
  double obbHalfW = 0.0;
  double obbYawDeg = 0.0;

  bool valid() const { return maxX > minX && maxZ > minZ && (!hasY || maxY > minY); }
  bool contains(double x, double z) const { return x >= minX && x <= maxX && z >= minZ && z <= maxZ && (!cover || cover->at(x, z)); }
  bool contains3D(double x, double y, double z) const {
    return contains(x, z) && (!hasY || (y >= minY && y <= maxY));
  }
  bool overlaps(double x0, double z0, double x1, double z1) const {
    return valid() && !(maxX < x0 || minX > x1 || maxZ < z0 || minZ > z1);
  }
  bool operator==(const LandmarkMaskBox&) const = default;
};

/** Declarative world-space drivable deck/ramp triangle (`drivableDecks` in landmarks.json). */
struct LandmarkDrivableTri {
  double ax = 0.0, ay = 0.0, az = 0.0;
  double bx = 0.0, by = 0.0, bz = 0.0;
  double cx = 0.0, cy = 0.0, cz = 0.0;
  /** Surface kind enum (`SURF_ASPHALT=0`, `SURF_CONCRETE=1`, `SURF_PAVING=2`). */
  int surface = 0;
};

/** Manifest entry describing one streamable 3D landmark building. */
/** Sign-post mask box: suppress whole posts inside the box, or strip selected base sign codes when `codes` is non-empty. */
struct LandmarkSignMask {
  LandmarkMaskBox box;
  /** Base sign codes to strip (before `:`); empty: suppress the entire sign post inside the box. */
  std::vector<std::string> codes;
  bool operator==(const LandmarkSignMask&) const = default;
};

struct LandmarkBuildingDef {
  std::string id;
  std::string glb;
  double x = 0.0;
  double z = 0.0;
  double yOffset = 0.0;
  double yawDeg = 0.0;
  double scale = 1.0;
  double radius = 240.0;
  bool hasGroundAnchor = false;
  double groundAnchorX = 0.0;
  double groundAnchorZ = 0.0;
  LandmarkMaskBox mask;
  /** Optional array of surgical XZ boxes overriding single `mask` when a landmark spans spaced monuments without blanking intermediate stock buildings. */
  std::vector<LandmarkMaskBox> masks;
  /** Optional XZ box masking stock OSM ground & mark meshes when this landmark supplies its own custom ground/plaza deck. */
  LandmarkMaskBox groundMask;
  /** Optional list of XZ boxes masking stock OSM ground & mark meshes (supports both object and array `groundMask` in JSON). */
  std::vector<LandmarkMaskBox> groundMasks;
  /** Optional XZ boxes suppressing duplicate stock OSM trees inside custom plazas, turning islands, or forecourts. */
  std::vector<LandmarkMaskBox> clearTrees;
  /** Optional XZ boxes suppressing procedural TransitScene stop shelters, poles, and platforms inside custom transit hubs. */
  std::vector<LandmarkMaskBox> clearStops;
  /** Optional aliases for `clearStops` (`stopMask`/`stopMasks`) suppressing native stop furniture inside custom stops/hubs. */
  std::vector<LandmarkMaskBox> stopMasks;
  /** Optional sign-post masks (`signMask`/`signMasks`): whole-post suppression or selective base-code stripping. */
  std::optional<LandmarkSignMask> signMask;
  std::vector<LandmarkSignMask> signMasks;
  /** Optional 3D (XZ + optional minY/maxY) boxes suppressing stock `"struct"` geometry (e.g. procedural bridge piers under custom viaducts). */
  std::vector<LandmarkMaskBox> clearStruct;
  /** Optional world-space drivable deck/ramp triangles (multi-level garages). Works with or without `groundMask`. */
  std::vector<LandmarkDrivableTri> drivableDecks;
  /** Optional 3D vertical-bounded collision boxes (world XZ, world Y or baseY-relative minY/maxY) replacing stock building collision. */
  std::vector<LandmarkMaskBox> collisionBoxes;
  /** True when this landmark supplies its own collision boxes or drivable decks (suppresses stock FSB building footprint rings inside `mask`/`masks`). */
  bool hasOwnCollision() const { return !collisionBoxes.empty() || !drivableDecks.empty(); }
};

/** Night-time architectural lighting role assigned to a landmark GLB material. */
enum class LandmarkNightKind {
  None,              ///< Opaque wall, roof, frame, spandrel, canopy, road, or garage door (strictly 0 glow)
  WindowAtlasDE,     ///< Baunatal 8-cell WindowAtlasDE (pixel-exact glass panes only; spandrel & garage strictly 0)
  WindowAtlas4x2DE,  ///< Zero-margin 4x2 THA7WindowAtlasDE (pixel-exact 8-cell glass-only panes; PVC/Rollladen 0)
  EntranceDoorDE,    ///< Separated EntranceDoorAtlasDE (frosted door glass inset & sidelight softly lit; frame 0)
  ShopfrontsAtlasDE, ///< Baunatal 4-cell ShopfrontsAtlasDE (glazed shop displays only; stone/fascia 0)
  EntranceDetailsDE, ///< TH7 EntranceDetailsAtlas (door_no5 frosted panes softly lit; plaques/steps/mailboxes 0)
  ArchWindowGlass,   ///< Solid glazed facade window materials (ReflectiveGlass*, BN_Glass_Win, W*_Glass, etc.)
  SubtleDarkGlass,   ///< Tinted/dark glass (vertical upper-floor ribbon windows only; roof skylights & cellars 0)
  StaticEmissive,    ///< Pre-baked GLB lamps / under-canopy LEDs / lit shop foyers scaled down in daytime
};

/** Classify a landmark material by name and glTF properties for strict glass-only night lighting. */
LandmarkNightKind classifyLandmarkNightMaterial(const std::string& name, bool hasBaseTex, bool hasEmissive,
                                                bool isBlend, double roughness, double metallic);

/** Smooth dusk-to-night intensity [0..1] from solar elevation in degrees (0 in daytime, 1 at dusk/night). */
double landmarkNightFactor(double sunElevationDeg);

/**
 * Evaluate the pixel-exact transparent glass mask [0..1] for a UV coordinate (glTF top-left v in [0..1])
 * on WindowAtlasDE, plus optional pane class (0=none, 1=residential, 2=bath, 3=stairwell, 4=entranceDoor).
 * Guarantees strictly 0.0 on garage doors, lower stairwell spandrel panels (Bruestung), Rollladen slats,
 * outer frames, sills, and mullions.
 */
double windowAtlasGlassMask(double u, double v, int* cellKindOut = nullptr);

/** Manifest entry describing a crisp ground-conformed street decal (`zigzag299` or `tactileRamp`). */
struct LandmarkDecalDef {
  std::string id;
  std::string kind;  // "zigzag299" | "tactileRamp"
  // zigzag299 fields
  double x0 = 0.0;
  double z0 = 0.0;
  double x1 = 0.0;
  double z1 = 0.0;
  int cycles = 4;
  // tactileRamp fields
  double x = 0.0;
  double z = 0.0;
  double yawDeg = 0.0;
  double length = 2.2;
  // Shared fields
  double width = 1.8;
  double radius = 200.0;
};

class LandmarkRenderer {
 public:
  /** Scene root containing all active streamed landmark buildings and street decals. */
  const std::shared_ptr<Group> group = make<Group>();

  /** Runtime diagnostics and streaming budget snapshot. */
  struct Stats {
    size_t manifestBuildings = 0;
    size_t manifestDecals = 0;
    size_t loadedBuildings = 0;
    size_t visibleBuildings = 0;
    size_t loadedTrees = 0;
    size_t inflightFetches = 0;
    size_t pendingParses = 0;
    size_t parsesThisFrame = 0;
    size_t loadedDecals = 0;
    size_t maskedTiles = 0;
    size_t estimatedBytes = 0;
  };

  /** Physical ground-surface sample from a custom landmark deck (`groundMask` or multi-level `drivableDecks`). */
  struct GroundHit {
    double y = 0.0;
    double nx = 0.0;
    double ny = 1.0;
    double nz = 0.0;
    /** Surface kind enum (`SURF_ASPHALT=0`, `SURF_CONCRETE=1`, `SURF_PAVING=2`); -1 for legacy plaza default. */
    int surface = -1;
  };

  /** World-space collision primitives collected from active placed landmarks' `collisionBoxes`. */
  struct CollisionPrims {
    /** x1, z1, x2, z2, y0, y1 per vertical-bounded wall segment. */
    std::vector<double> tallWalls;
    /** x, z, radius, y0, y1 per vertical-bounded post. */
    std::vector<double> tallPosts;
    /** x1, z1, x2, z2, y(ignored, NaN) per infinite-height 2D segment. */
    std::vector<float> segments;
  };

  static constexpr int MAX_CONCURRENT_FETCHES = 4;
  /** Raised active-slot cap: Baunatal has ~100 custom buildings plus nearby shared-GLB trees. */
  static constexpr size_t DEFAULT_MAX_ACTIVE = 650;
  /** Raised estimated GPU/memory cap (1.5 GiB) fitting inside the 3.5 GiB WASM32 heap ceiling. */
  static constexpr size_t DEFAULT_MAX_BYTES = 1536ull * 1024ull * 1024ull;
  /** Maximum GLB templates parsed/installed per frame in interactive driving mode. */
  static constexpr size_t DEFAULT_MAX_PARSES_PER_FRAME = 1;
  /** Raw downloaded GLB bodies buffered awaiting a parse slot (prevents fetch bursts eating RAM). */
  static constexpr size_t MAX_PENDING_BODIES = 6;
  /** Cheap template-cache clones queued awaiting installation. */
  static constexpr size_t MAX_PENDING_INSTALLS = 8;
  /** Strict per-frame update budget: 4.5 ms on WASM (main thread), 6.0 ms natively. */
  static constexpr double WASM_FRAME_BUDGET_MS = 4.5;
  static constexpr double NATIVE_FRAME_BUDGET_MS = 6.0;
#ifdef __EMSCRIPTEN__
  static constexpr double DEFAULT_FRAME_BUDGET_MS = WASM_FRAME_BUDGET_MS;
#else
  static constexpr double DEFAULT_FRAME_BUDGET_MS = NATIVE_FRAME_BUDGET_MS;
#endif
  /** Emscripten WASM32 memory flags raised in CMakeLists.txt (256 MiB initial, 3.5 GiB maximum). */
  static constexpr size_t WASM_INITIAL_MEMORY_BYTES = 256ull * 1024ull * 1024ull;
  static constexpr size_t WASM_MAX_MEMORY_BYTES = 3584ull * 1024ull * 1024ull;
  /** On overflow, LRU evicts down to (max - max/EVICT_HYSTERESIS_DIV) to prevent eviction/reload thrash. */
  static constexpr size_t EVICT_HYSTERESIS_DIV = 8;

  LandmarkRenderer();
  ~LandmarkRenderer();
  LandmarkRenderer(const LandmarkRenderer&) = delete;
  LandmarkRenderer& operator=(const LandmarkRenderer&) = delete;

  /**
   * Override the manifest directly from JSON text (for unit tests and staged previews).
   * If `baseUrl` is empty, GLB paths resolve relative to `plat::locationBase() + "game_assets/"`.
   * Invalid JSON fails silently and returns false.
   */
  bool setManifestJson(const std::string& json, const std::string& baseUrl = "");

  /** Inject pre-loaded GLB bytes synchronously for a manifest building (useful for tests/previews). */
  bool registerBuildingGlb(const std::string& id, const Bytes& glb, TileManager* tiles = nullptr);

  /** Configure LRU eviction caps (default: 650 active slots, 1536 MiB estimated memory). */
  void setMaxActive(size_t maxBuildings) { maxActive_ = maxBuildings; }
  void setMaxMemoryBytes(size_t maxBytes) { maxBytes_ = maxBytes; }
  size_t maxActive() const { return maxActive_; }
  size_t maxMemoryBytes() const { return maxBytes_; }

  /** Toggle interactive driving mode (time-budgeted staggered parse/install). Default off for QA settle. */
  void setInteractive(bool on) { interactive_ = on; }
  bool interactive() const { return interactive_; }
  void setFrameBudgetMs(double ms) { frameBudgetMs_ = ms > 0.0 ? ms : 0.0; }
  double frameBudgetMs() const { return frameBudgetMs_; }
  void setMaxParsesPerFrame(size_t n) { maxParsesPerFrame_ = n > 0 ? n : 1; }
  size_t maxParsesPerFrame() const { return maxParsesPerFrame_; }

  /** Predictive look-ahead distance (m) from velocity (m/s): clamp(speed * 8 s, 120 m, 450 m); 0 when stationary. */
  static double lookAheadMeters(double vx, double vz);
  /** Minimum XZ distance from (px,pz) to the camera->look-ahead-anchor corridor segment. */
  static double corridorDistance(double camX, double camZ, double px, double pz, double vx, double vz);
  /** True when a landmark lies within its radius of the camera->anchor path corridor. */
  static bool inPrefetchCorridor(double camX, double camZ, double px, double pz, double radius, double radiusScale,
                                 double vx, double vz);
  /** Streaming priority score (lower = earlier). Custom buildings always outrank trees. */
  static double prefetchPriority(double camX, double camZ, double px, double pz, double radius, double radiusScale,
                                 double vx, double vz, bool isTree);

  /** Optional surface-elevation sampler (e.g. `Game::groundHeight`) so road decals sit cleanly above raised carriageways. */
  void setSurfaceHeight(std::function<double(double, double)> fn) { surfaceHeight_ = std::move(fn); }
  /** Optional PropRenderer reference so active landmark `clearTrees` boxes suppress duplicate stock OSM trees cleanly. */
  void setProps(PropRenderer* props) { props_ = props; masksDirty_ = true; }
  /** Optional TransitScene reference so active landmark `clearStops`/`stopMasks` boxes suppress overlapping procedural stop furniture cleanly. */
  void setTransit(TransitScene* transit) { transit_ = transit; masksDirty_ = true; }
  /**
   * Chain this landmark renderer's active `signMask`/`signMasks` onto a SignRenderer's `editPost`.
   * Any previously installed `editPost` (e.g. `LevelCrossings::editPost`) is preserved and runs first.
   */
  void attachSignRenderer(SignRenderer& signs);
  /** Apply active landmark sign masks to one tile post; returns nullopt when the whole post is suppressed. */
  std::optional<SignPost> filterSignPost(const SignPost& p) const;

  /** Toggle visibility for the editor's "buildings" layer toggle without discarding cached landmarks. */
  void setLayerVisible(bool on);
  bool layerVisible() const { return layerVisible_; }
  /** Temporarily hide non-building micro-detail landmark layers during planar water reflection passes. */
  void setReflectionMode(bool on, bool aggressive = false);

  /**
   * Update shared dusk/night lighting uniforms for all streamed 3D landmarks in O(1) per frame.
   *  - `nightFactor`: 0.0 (daytime, zero window glow) .. 1.0 (full dusk/night realistic window illumination).
   */
  void setNight(double nightFactor, const Vector3& sunDir = Vector3(0.4, 0.7, 0.3),
                const Color& zenith = Color(0x0a1020), const Color& horizon = Color(0x1a2030));
  double nightFactor() const { return nightFactor_; }

  /**
   * Per-frame streaming, placement, LRU eviction, decal update, and tile masking update.
   *  - `active`: true only when graphics tier allows landmarks (`effectivePolyHavenTier >= Simplified`).
   *  - `radiusScale`: distance multiplier (`0.85` on High/Simplified, `1.0` on Ultra/No Mercy).
   *  - `vx`, `vz`: player/vehicle world velocity (m/s) for predictive directional prefetch.
   *  - `budgeted`: explicit driving-mode override (default: `interactive_`); false preserves unlimited QA settle.
   */
  void update(double camX, double camZ, TileManager& tiles, bool active, double radiusScale = 1.0,
              double vx = 0.0, double vz = 0.0, std::optional<bool> budgeted = std::nullopt);

  /** Notify the renderer when a map tile loads or unloads so masks and terrain-snapped decals stay in sync. */
  void onTile(TileManager& tiles, const std::string& key, bool loaded);

  /** Unmask all tiles and dispose all loaded GPU landmark/decal resources. */
  void clear(TileManager* tiles = nullptr);

  /** True when `(x, z)` falls inside an active visible landmark's `groundMask`. */
  bool inGroundMask(double x, double z) const;

  /**
   * Sample the physical driveable surface of an active landmark at `(x, z)`.
   * Multi-level `drivableDecks` / `FS_DRIVABLE*` surfaces are queried first with strict `yRef`
   * floor selection (`y_surf <= yRef + 1.15`, picking the highest eligible deck), followed by
   * legacy `groundMask` plaza decks. Returns false outside active decks (caller falls back to
   * OSM street / terrain).
   */
  bool sampleGround(double x, double z, double yRef, double baseTerrainY, GroundHit& out) const;

  /** Collect world-space 3D collision primitives from all active placed landmarks' `collisionBoxes`. */
  void collectCollisions(CollisionPrims& out) const;
  /** True when `(x, z)` lies inside a `mask`/`masks` box of an active landmark supplying its own collision/decks. */
  bool inCollisionReplacement(double x, double z) const;
  /** Increments whenever active landmark collision boxes or collision-replacement masks change. */
  uint64_t collisionRevision() const { return collisionRev_; }
  /** Number of active multi-level drivable deck triangles currently built (diagnostics/tests). */
  size_t drivableDeckTriangleCount() const;

  Stats stats() const;
  const std::vector<LandmarkBuildingDef>& buildings() const { return buildingDefs_; }
  const std::vector<LandmarkDecalDef>& decals() const { return decalDefs_; }
  bool isBuildingReady(const std::string& id) const;
  bool isManifestRequested() const { return manifestAsked_; }
  bool isManifestLoaded() const { return manifestLoaded_; }

 private:
  struct MaskState {
    std::vector<LandmarkMaskBox> boxes;
    std::vector<LandmarkMaskBox> groundBoxes;
    std::vector<LandmarkMaskBox> treeBoxes;
    std::vector<LandmarkMaskBox> stopBoxes;
    std::vector<LandmarkMaskBox> structBoxes;
    std::vector<LandmarkSignMask> signBoxes;
    /** `mask`/`masks` boxes of landmarks supplying their own 3D collision/decks (suppresses stock FSB building rings). */
    std::vector<LandmarkMaskBox> replacementBoxes;
    uint64_t boxesHash = 0;
    uint64_t groundHash = 0;
    uint64_t structHash = 0;
    /** Coarse spatial grid over `boxes` (50 m cells) so per-triangle MaskHook queries do not scan hundreds of boxes. */
    double gridMinX = 0.0, gridMinZ = 0.0;
    int gridNx = 0, gridNz = 0;
    std::vector<std::vector<uint32_t>> gridCells;
    void rebuildGrid() {
      gridCells.clear();
      gridNx = gridNz = 0;
      if (boxes.empty()) return;
      double minX = 1e30, maxX = -1e30, minZ = 1e30, maxZ = -1e30;
      for (const LandmarkMaskBox& b : boxes) {
        if (!b.valid()) continue;
        minX = std::min(minX, b.minX); maxX = std::max(maxX, b.maxX);
        minZ = std::min(minZ, b.minZ); maxZ = std::max(maxZ, b.maxZ);
      }
      if (minX > maxX) return;
      constexpr double CELL = 50.0;
      gridMinX = minX; gridMinZ = minZ;
      gridNx = std::max(1, static_cast<int>(std::ceil((maxX - minX) / CELL)));
      gridNz = std::max(1, static_cast<int>(std::ceil((maxZ - minZ) / CELL)));
      if (static_cast<size_t>(gridNx) * static_cast<size_t>(gridNz) > 2000000u) return;
      gridCells.resize(static_cast<size_t>(gridNx) * static_cast<size_t>(gridNz));
      for (size_t i = 0; i < boxes.size(); i++) {
        const LandmarkMaskBox& b = boxes[i];
        if (!b.valid()) continue;
        const int x0 = std::clamp(static_cast<int>(std::floor((b.minX - gridMinX) / CELL)), 0, gridNx - 1);
        const int x1 = std::clamp(static_cast<int>(std::floor((b.maxX - gridMinX) / CELL)), 0, gridNx - 1);
        const int z0 = std::clamp(static_cast<int>(std::floor((b.minZ - gridMinZ) / CELL)), 0, gridNz - 1);
        const int z1 = std::clamp(static_cast<int>(std::floor((b.maxZ - gridMinZ) / CELL)), 0, gridNz - 1);
        for (int gz = z0; gz <= z1; gz++) {
          for (int gx = x0; gx <= x1; gx++) {
            gridCells[static_cast<size_t>(gz) * static_cast<size_t>(gridNx) + static_cast<size_t>(gx)].push_back(static_cast<uint32_t>(i));
          }
        }
      }
    }
    bool contains(double x, double z) const {
      if (!gridCells.empty()) {
        constexpr double CELL = 50.0;
        const int cx = static_cast<int>(std::floor((x - gridMinX) / CELL));
        const int cz = static_cast<int>(std::floor((z - gridMinZ) / CELL));
        if (cx < 0 || cz < 0 || cx >= gridNx || cz >= gridNz) return false;
        const auto& bucket = gridCells[static_cast<size_t>(cz) * static_cast<size_t>(gridNx) + static_cast<size_t>(cx)];
        for (uint32_t idx : bucket) {
          if (idx < boxes.size() && boxes[idx].contains(x, z)) return true;
        }
        return false;
      }
      for (const LandmarkMaskBox& b : boxes)
        if (b.contains(x, z)) return true;
      return false;
    }
    bool containsGround(double x, double z) const {
      for (const LandmarkMaskBox& b : groundBoxes)
        if (b.contains(x, z)) return true;
      return false;
    }
    bool containsTree(double x, double z) const {
      for (const LandmarkMaskBox& b : treeBoxes)
        if (b.contains(x, z)) return true;
      return false;
    }
    bool containsStop(double x, double z) const {
      for (const LandmarkMaskBox& b : stopBoxes)
        if (b.contains(x, z)) return true;
      return false;
    }
    bool containsStruct(double x, double y, double z) const {
      for (const LandmarkMaskBox& b : structBoxes)
        if (b.contains3D(x, y, z)) return true;
      return false;
    }
    bool containsReplacement(double x, double z) const {
      for (const LandmarkMaskBox& b : replacementBoxes)
        if (b.contains(x, z)) return true;
      return false;
    }
  };
  struct MaskHook;
  struct DetailMaskHook;
  struct GroundSurface;
  struct DrivableDeckSurface;

  /** Parsed-once GLB template so shared tree/prop GLBs reuse geometry, materials and textures. */
  struct TemplateData {
    struct InstancedPart {
      GeometryPtr geo;
      MaterialPtr mat;
      Matrix4 localMatrix;
      bool castShadow = false;
      bool receiveShadow = true;
      std::string name;
    };
    std::string key;
    ObjectPtr prototype;
    std::vector<InstancedPart> parts;
    std::shared_ptr<std::vector<TexturePtr>> pbrMaps;
    std::array<double, 6> localBox{0, 0, 0, 0, 0, 0};
    std::vector<LandmarkDrivableTri> drivableTris;
    std::vector<LandmarkDrivableTri> autoDrivableTris;
    std::vector<LandmarkMaskBox> colliderBoxes;
    /** Auto-extracted local-space vertical obstacle wall segments `{x0, z0, x1, z1, y0, y1}` for GLBs lacking explicit colliders. */
    std::vector<std::array<double, 6>> autoColliderWalls;
    /** Auto-extracted local-space narrow vertical posts/bollards `{x, z, r, y0, y1}` for GLBs lacking explicit colliders. */
    std::vector<std::array<double, 5>> autoColliderPosts;
    size_t baseBytes = 0;
    size_t imageFallbackBytes = 0;
    bool isFoliageHeavy = false;
    /** LRU clock for strongly cached parsed GLB templates. */
    mutable uint64_t lastUsedTick = 0;
  };

  /** Downloaded GLB bytes waiting to be parsed under the per-frame time budget (shared by URL waiters). */
  struct PendingBody {
    Bytes bytes;
    std::string glbKey;
    std::vector<size_t> waiters;
    std::shared_ptr<const TemplateData> tmpl;
    uint64_t gen = 0;
    bool isTree = false;
    double px = 0.0;
    double pz = 0.0;
    double radius = 0.0;
  };

  /** Pure-CPU GLB parse output produced on a ThreadPool worker (geometry, normals, colliders). */
  struct PreparedGlb {
    std::shared_ptr<gltf::Model> model;
    std::vector<GeometryPtr> geos;
    std::vector<LandmarkDrivableTri> drivableTris;
    std::vector<LandmarkDrivableTri> autoDrivableTris;
    std::vector<LandmarkMaskBox> colliderBoxes;
    std::vector<std::array<double, 6>> autoColliderWalls;
    std::vector<std::array<double, 5>> autoColliderPosts;
    size_t imageFallbackBytes = 0;
  };

  /** Background GLB parse job; material creation and scene installation stay on the main thread. */
  struct AsyncParseJob {
    std::string glbKey;
    std::vector<size_t> waiters;
    LandmarkBuildingDef seedDef;
    uint64_t gen = 0;
    bool isTree = false;
    double px = 0.0;
    double pz = 0.0;
    double radius = 0.0;
    std::shared_ptr<std::atomic<bool>> cancel;
    std::future<std::shared_ptr<PreparedGlb>> future;
  };

  static constexpr size_t MAX_ASYNC_PARSES = 2;

  /** Cheap template clone waiting to be installed into a landmark slot. */
  struct PendingInstall {
    size_t index = 0;
    uint64_t gen = 0;
    bool isTree = false;
    double px = 0.0;
    double pz = 0.0;
    double radius = 0.0;
    std::shared_ptr<const TemplateData> tmpl;
  };

  /** Incremental LandmarkCover rasterization state for huge-mask landmarks (prevents main-thread spikes). */
  struct CoverBatch {
    size_t slotIndex = 0;
    std::weak_ptr<Group> of;
    std::vector<LandmarkMaskBox> boxes;
    std::vector<std::shared_ptr<const LandmarkCover>> covers;
    std::vector<std::array<double, 7>> tris;
    /** Incremental triangle collection state (keeps giant landmark collection within frame budget). */
    std::vector<ObjectPtr> meshNodes;
    size_t meshIdx = 0;
    size_t triIdx = 0;
    double minY = 1e18;
    bool floorReady = false;
    double floorY = 0.0;
    size_t next = 0;
    bool ready = false;
  };


  struct BuildingSlot {
    LandmarkBuildingDef def;
    std::shared_ptr<Group> node;
    std::shared_ptr<std::vector<TexturePtr>> pbrMaps;
    std::array<double, 6> localBox{0, 0, 0, 0, 0, 0};
    /** World-space base elevation (`groundY + def.yOffset`) from the most recent placement. */
    double placedBaseY = 0.0;
    /** Drivable triangles extracted from `FS_DRIVABLE*` GLB nodes/meshes (in landmark model space). */
    std::vector<LandmarkDrivableTri> glbDrivableTris;
    /** Auto-extracted drivable curb/sidewalk/median/plaza top triangles (in landmark model space). */
    std::vector<LandmarkDrivableTri> glbAutoDrivableTris;
    /** Local-space collision boxes extracted from `FS_COLLIDER*` GLB nodes/meshes (minX..maxZ, minY..maxY). */
    std::vector<LandmarkMaskBox> glbColliderBoxes;
    /** Auto-extracted local-space solid obstacle walls `{x0, z0, x1, z1, y0, y1}` for GLBs without explicit colliders. */
    std::vector<std::array<double, 6>> glbAutoColliderWalls;
    /** Auto-extracted local-space narrow obstacle posts `{x, z, r, y0, y1}` for GLBs without explicit colliders. */
    std::vector<std::array<double, 5>> glbAutoColliderPosts;
    size_t estimatedBytes = 0;
    size_t lastEstimatedBytes = 0;
    uint64_t lastUsedTick = 0;
    bool loading = false;
    bool loaded = false;
    bool placed = false;
    bool failed = false;
    int failCount = 0;
    double nextRetryMs = 0.0;
    /** True for lightweight shared-GLB tree entries (fetched/evicted after custom buildings). */
    bool isTree = false;
    /** True when rendered via batched InstancedMesh (`treeBatches_`) instead of a per-slot cloned Group node. */
    bool isInstancedTree = false;
    /** True while work is queued in `pendingBodies_` or `pendingInstalls_`. */
    bool pendingParse = false;
    /** Saved visibility across temporary planar water reflection passes. */
    bool savedReflVisible = true;
    /** Parsed-once template backing shared geometry/materials (keeps cache entry alive while slot lives). */
    std::shared_ptr<const TemplateData> tmpl;
    /** where the model stands, one grid per mask box of `def` – measured once it is placed (for the node it was measured on) */
    std::vector<std::shared_ptr<const LandmarkCover>> covers;
    std::weak_ptr<Group> coversOf;
    /** True while an incremental CoverBatch refines this slot's covers across frames. */
    bool coversPending = false;
  };

  struct DecalSlot {
    LandmarkDecalDef def;
    std::shared_ptr<Mesh> mesh;
    bool dirty = false;
  };

  bool parseManifest(const std::string& json);
  Task<void> fetchManifestAsync(uint64_t gen);
  Task<void> fetchBuildingAsync(size_t index, std::string url, std::string rawGlb, uint64_t gen);
  bool buildSlotFromGlb(BuildingSlot& slot, const Bytes& bytes);
  /** Parse/build once per unique GLB path and return a cached template (null when invalid GLB). */
  std::string canonicalTemplateKey(const BuildingSlot& slot) const;
  std::shared_ptr<const TemplateData> buildTemplateFromGlb(const std::string& templateKey, const Bytes& bytes,
                                                          const LandmarkBuildingDef& seedDef, bool isTree = false);
  static std::shared_ptr<PreparedGlb> prepareGlbCpu(const Bytes& bytes, bool isTree = false);
  std::shared_ptr<const TemplateData> finalizeTemplateFromPrepared(const std::string& templateKey,
                                                                   const std::shared_ptr<PreparedGlb>& prepared,
                                                                   const LandmarkBuildingDef& seedDef);
  void dispatchAsyncParses(double camX, double camZ, double rScale, double vx, double vz);
  void cancelAllAsyncParses();
  std::shared_ptr<const TemplateData> lookupTemplate(const std::string& key);
  bool installSlotFromTemplate(BuildingSlot& slot, const std::shared_ptr<const TemplateData>& tmpl);
  void drainPendingStreaming(double camX, double camZ, TileManager& tiles, double rScale, double vx, double vz,
                             bool budgeted, double frameStartMs, double& spentMs, size_t& parsesThisFrame);
  void cancelPendingSlot(size_t index);
  void advanceCoverBatch(double budgetMs, bool& refined);
  bool slotTouchesGround(const BuildingSlot& slot) const;
  bool tryPlaceBuilding(BuildingSlot& slot, TileManager& tiles);
  void disposeBuilding(BuildingSlot& slot);
  void clearTreeBatches();
  void rebuildTreeBatches();
  void disposeDecal(DecalSlot& slot);
  void evictExcess(double camX, double camZ);
  void evictTemplates();
  size_t templateCacheBytes() const;
  void updateDecals(double camX, double camZ, TileManager& tiles, double radiusScale, double deadlineMs);
  void syncMasks(TileManager& tiles, bool active);
  void unmaskAll(TileManager& tiles);
  void rebuildGroundSurfaces(TileManager& tiles, bool active);
  void rebuildDrivableDeckSurfaces(bool active);
  bool sampleDrivableDeckRaw(double x, double z, double yRef, double baseTerrainY, bool allowMargin, GroundHit& out) const;
  bool sampleGroundRaw(double x, double z, double yRef, double baseTerrainY, bool allowMargin, GroundHit& out) const;

  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  std::shared_ptr<MaskState> maskState_ = std::make_shared<MaskState>();

  std::string baseUrl_;
  uint64_t manifestGen_ = 1;
  uint64_t lruClock_ = 0;
  uint64_t collisionRev_ = 0;
  bool manifestAsked_ = false;
  bool manifestOverride_ = false;
  bool manifestLoaded_ = false;
  int manifestRetries_ = 0;
  double manifestNextRetryMs_ = 0.0;
  bool layerVisible_ = true;
  bool lastActive_ = false;
  bool masksDirty_ = false;
  bool masksDirtyAll_ = true;
  bool coverBatchActive_ = false;
  CoverBatch coverBatch_;
  size_t lastSyncTileCount_ = static_cast<size_t>(-1);
  uint64_t maskRev_ = 1;
  uint64_t groundMaskRev_ = 1;
  uint64_t structMaskRev_ = 1;
  uint64_t treeMaskRev_ = 1;
  std::unordered_map<std::string, uint64_t> maskedTileRev_;
  std::unordered_map<std::string, uint64_t> maskedGroundRev_;
  std::unordered_map<std::string, uint64_t> maskedStructRev_;
  std::unordered_map<std::string, uint64_t> maskedTreeRev_;
  std::unordered_map<std::string, uint64_t> maskedTileHash_;
  uint64_t templateClock_ = 0;
  std::vector<std::string> pendingSignTiles_;
  double frameDeadlineMs_ = 1e300;
  bool groundSurfacesDirty_ = false;
  bool groundSurfacesBuilt_ = false;
  double lastCamX_ = 0.0, lastCamZ_ = 0.0;
  double groundBuiltX_ = 1e18, groundBuiltZ_ = 1e18;
  bool drivableDirty_ = true;
  size_t drivableDeckTriCount_ = 0;
  bool interactive_ = false;
  double frameBudgetMs_ = DEFAULT_FRAME_BUDGET_MS;
  size_t maxParsesPerFrame_ = DEFAULT_MAX_PARSES_PER_FRAME;
  size_t parsesThisFrame_ = 0;
  /** Adaptive heavy-parse cooldown (frames): after a GLB parse exceeding the frame budget, space
   *  out subsequent parses so bursts of downloaded GLBs do not chain into repeated hitches. */
  size_t parseCooldownFrames_ = 0;

  int inflightFetches_ = 0;
  size_t maxActive_ = DEFAULT_MAX_ACTIVE;
  size_t maxBytes_ = DEFAULT_MAX_BYTES;

  std::vector<PendingBody> pendingBodies_;
  std::vector<AsyncParseJob> asyncParses_;
  std::vector<PendingInstall> pendingInstalls_;
  std::unordered_map<std::string, std::shared_ptr<const TemplateData>> templateCache_;
  /** Strong cache for the handful of shared tree GLBs (e.g. 5 lod1 species) so eviction never re-downloads them. */
  std::unordered_map<std::string, std::shared_ptr<const TemplateData>> persistentTemplates_;
  /** Active URL dedup: URL -> one or more slot indices waiting for the same GLB body. */
  struct InflightUrl {
    std::vector<size_t> waiters;
  };
  std::unordered_map<std::string, InflightUrl> inflightUrls_;

  std::vector<LandmarkBuildingDef> buildingDefs_;
  std::vector<LandmarkDecalDef> decalDefs_;
  std::vector<BuildingSlot> buildings_;
  std::vector<DecalSlot> decals_;
  /** Batched GPU instanced meshes for shared-GLB landmark trees, grouped by (template, 128 m cell). */
  std::vector<std::shared_ptr<InstancedMesh>> treeBatches_;
  bool treeBatchesDirty_ = false;
  std::vector<std::shared_ptr<const GroundSurface>> groundSurfaces_;
  std::vector<std::shared_ptr<const DrivableDeckSurface>> drivableDeckSurfaces_;

  /** Loaded tile keys currently masked by landmarks, mapped to the `LoadedTile*` pointer for reload detection. */
  std::unordered_map<std::string, const LoadedTile*> maskedTiles_;
  std::unordered_map<std::string, const LoadedTile*> treeMaskedTiles_;
  /** Cross-landmark content-hashed weak texture cache so shared PBR/brick/roof textures upload once across all buildings. */
  std::shared_ptr<std::unordered_map<uint64_t, std::weak_ptr<Texture>>> sharedTextures_ =
      std::make_shared<std::unordered_map<uint64_t, std::weak_ptr<Texture>>>();
  std::function<double(double, double)> surfaceHeight_;
  PropRenderer* props_ = nullptr;
  TransitScene* transit_ = nullptr;
  SignRenderer* signs_ = nullptr;
  bool signRebuildNeeded_ = false;
  double nightFactor_ = 0.0;
  UniformPtr uNight_ = uniform(0.0);
  UniformPtr uSkyZenith_ = uniform(Color(0x0a1020));
  UniformPtr uSkyHorizon_ = uniform(Color(0x1a2030));
};

}  // namespace fs
