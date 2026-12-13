// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.8.0: Full Poly Haven World mode – one switch that progressively downloads, decimates, caches, and applies
 * diverse Poly Haven (CC0) textures and 3D models across the entire visible map (roads, pavements, terrain,
 * varied building walls and roofs, street furniture, and automatic 3D trees & shrubs with foreground-to-impostor
 * LODs), paired with a browser-safe RAM/VRAM LRU cache and dynamic texture resolution tiering driven by the
 * user's high-quality radius slider.
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/task.h"
#include "editor/tools/look.h"
#include "game/settings.h"
#include "render/tiles.h"

namespace fs::ed {

/**
 * Whether a Poly Haven tier draws the map's trees (and street furniture) with the Poly Haven models: Simplified
 * (High: lighter levels, a shorter radius) and Full (Ultra / No mercy); Selective (Medium) and None keep the stock
 * trees.
 */
inline bool phWorldTreesFor(PolyHavenTier tier) { return tier >= PolyHavenTier::Simplified; }

/** Extra curated Poly Haven texture used in Full Poly Haven World mode for architectural variety. */
struct PhWorldTexture {
  const char* slot;      // "plaster2" | "stone" | "roofTiles2" | "roofSlate"
  const char* slug;
  const char* name;
  const char* authors;
  double metres;
  bool pattern;
};

/** Curated Poly Haven 3D tree / shrub model assigned automatically to stock tree kinds. */
struct PhWorldTree {
  const char* slug;
  const char* name;
  const char* authors;
  /** primary tree kind (0=broadleaf, 1=conifer, 2=shrub, 3=fruit) */
  int kind;
  /** optional secondary kind sharing the same model (-1: none) */
  int alsoKind;
  /**
   * optional pre-baked CC0 GLB id (nullptr: Poly Haven API only): the Poly Haven model itself baked for the game
   * (decimated bark + leaf cards rendered from its own leaves, tools/assets/polyhaven_trees) and shipped with the
   * game in web/game_assets/ (`<id>_lod0.glb` desktop, `<id>_lod1.glb` phone) – no network needed
   */
  const char* gameAsset = nullptr;
  /**
   * whether the raw model may be fetched from the Poly Haven API when the bundled bake is not there: false for
   * the scanned trees whose 1k glTF is 100 MB and more (tree_small_02: 95 MB, fir trees: 75 … 480 MB) – a
   * browser cannot fetch nor decimate those, the tree then stays the stock tree
   */
  bool apiFallback = true;
};

/** Resolve a bundled game_assets model id to its resident asset id once loaded (empty: not loaded). */
std::string phWorldGameAsset(const char* gameId);

const std::vector<PhWorldTexture>& phWorldExtraTextures();
const std::vector<PhWorldTree>& phWorldTrees();

/** Monotonic version incremented whenever Full Poly Haven World downloads or updates an asset. */
uint64_t phWorldVersion();

/** True while a background progressive download/decimation pass is running. */
bool phWorldBusy();

/** Snapshot of resident Poly Haven world assets and estimated GPU VRAM usage (MB). */
struct PhWorldStatus {
  size_t texturesHave = 0;
  size_t texturesTotal = 0;
  size_t modelsHave = 0;
  size_t modelsTotal = 0;
  double vramMb = 0;
  bool busy = false;
  std::string current;
};
PhWorldStatus phWorldStatus();

/**
 * Single-flight progressive fetch of all assets needed for Full Poly Haven World mode:
 *   1) core Poly Haven look textures (13)
 *   2) diverse building wall/roof variant textures (4)
 *   3) street furniture models (lamp, bench) — controlled by `loadProps`, independent of normal `maps`
 *   4) lightweight / decimated 3D tree & bush models (pre-baked CC0 game_assets with Poly Haven API fallback)
 * Each downloaded asset is cached in patch::Assets so subsequent runs work offline.
 */
Task<size_t> phWorldFetch(bool phone, bool maps, std::function<void()> onProgress = nullptr, bool loadProps = true);

/**
 * Populate the 4 optional building variety slots (plaster2, stone, roofTiles2, roofSlate) on `look`
 * from resident Poly Haven assets, appending their ids to `look.key`.
 */
void phWorldFillLook(TileLook& look, bool normals);

/** Resident asset ids for automatic stock-tree replacement by kind [0..3] (empty if not yet fetched). */
std::array<std::string, 4> phWorldTreeAssets();

/**
 * Extra broadleaf species mixed with kind 0 for varied street/park canopies – Poly Haven models only (none bundled
 * yet: empty; the earlier non-Poly-Haven linden/oak/birch stand-ins are no longer mixed into the Poly Haven world).
 */
std::vector<std::string> phWorldBroadleafVariants();

/** Resident asset id for the bundled 356-tri modern German LED street lamp (`street_lamp_modern_de.glb`), or empty. */
std::string phWorldLampAsset();

/**
 * Street furniture models for Full / Simplified Poly Haven World mode: prefers bundled lightweight
 * `street_lamp_modern_de.glb` (~356 tris) over Poly Haven's 30,600-tri `street_lamp_01` when present,
 * falling back cleanly to `lookFurniture()`.
 */
std::vector<LookFurniture> phWorldFurniture();

/**
 * Periodic RAM/VRAM budget controller (safe to call every frame; throttled internally to ~2 s unless forced):
 *  - touches active Poly Haven textures & models so they remain hot in LRU;
 *  - adjusts decoded texture max-side in-place (512 / 1024 / 2048 px) from the high-quality radius slider
 *    without rebuilding shaders or leaking WebGL programs;
 *  - evicts least-recently-used textures and models to stay strictly within browser/WASM memory budgets.
 */
void phWorldMaintain(bool enabled, double radius, bool phone, double nowSec, bool force = false);

/** Attribution lines for extra Poly Haven world textures and tree models (CC0). */
std::vector<std::string> phWorldCredits();

}  // namespace fs::ed
