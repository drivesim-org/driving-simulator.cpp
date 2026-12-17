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

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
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
    size_t inflightFetches = 0;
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
  static constexpr size_t DEFAULT_MAX_ACTIVE = 72;
  static constexpr size_t DEFAULT_MAX_BYTES = 384ull * 1024ull * 1024ull;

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

  /** Configure LRU eviction caps (default: 24 active buildings, ~192 MB estimated GPU memory). */
  void setMaxActive(size_t maxBuildings) { maxActive_ = maxBuildings; }
  void setMaxMemoryBytes(size_t maxBytes) { maxBytes_ = maxBytes; }
  size_t maxActive() const { return maxActive_; }
  size_t maxMemoryBytes() const { return maxBytes_; }

  /** Optional surface-elevation sampler (e.g. `Game::groundHeight`) so road decals sit cleanly above raised carriageways. */
  void setSurfaceHeight(std::function<double(double, double)> fn) { surfaceHeight_ = std::move(fn); }
  /** Optional PropRenderer reference so active landmark `clearTrees` boxes suppress duplicate stock OSM trees cleanly. */
  void setProps(PropRenderer* props) { props_ = props; }
  /** Optional TransitScene reference so active landmark `clearStops`/`stopMasks` boxes suppress overlapping procedural stop furniture cleanly. */
  void setTransit(TransitScene* transit) { transit_ = transit; }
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
   */
  void update(double camX, double camZ, TileManager& tiles, bool active, double radiusScale = 1.0);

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
    bool contains(double x, double z) const {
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

  struct BuildingSlot {
    LandmarkBuildingDef def;
    std::shared_ptr<Group> node;
    std::shared_ptr<std::vector<TexturePtr>> pbrMaps;
    std::array<double, 6> localBox{0, 0, 0, 0, 0, 0};
    /** World-space base elevation (`groundY + def.yOffset`) from the most recent placement. */
    double placedBaseY = 0.0;
    /** Drivable triangles extracted from `FS_DRIVABLE*` GLB nodes/meshes (in landmark model space). */
    std::vector<LandmarkDrivableTri> glbDrivableTris;
    /** Local-space collision boxes extracted from `FS_COLLIDER*` GLB nodes/meshes (minX..maxZ, minY..maxY). */
    std::vector<LandmarkMaskBox> glbColliderBoxes;
    size_t estimatedBytes = 0;
    size_t lastEstimatedBytes = 0;
    uint64_t lastUsedTick = 0;
    bool loading = false;
    bool loaded = false;
    bool placed = false;
    bool failed = false;
    /** where the model stands, one grid per mask box of `def` – measured once it is placed (for the node it was measured on) */
    std::vector<std::shared_ptr<const LandmarkCover>> covers;
    std::weak_ptr<Group> coversOf;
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
  bool tryPlaceBuilding(BuildingSlot& slot, TileManager& tiles);
  void disposeBuilding(BuildingSlot& slot);
  void disposeDecal(DecalSlot& slot);
  void evictExcess(double camX, double camZ);
  void updateDecals(double camX, double camZ, TileManager& tiles, double radiusScale);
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
  bool layerVisible_ = true;
  bool lastActive_ = false;
  bool masksDirty_ = false;
  bool groundSurfacesDirty_ = false;
  bool drivableDirty_ = true;
  size_t drivableDeckTriCount_ = 0;

  int inflightFetches_ = 0;
  size_t maxActive_ = DEFAULT_MAX_ACTIVE;
  size_t maxBytes_ = DEFAULT_MAX_BYTES;

  std::vector<LandmarkBuildingDef> buildingDefs_;
  std::vector<LandmarkDecalDef> decalDefs_;
  std::vector<BuildingSlot> buildings_;
  std::vector<DecalSlot> decals_;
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
