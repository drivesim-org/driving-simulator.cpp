// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.0.0: Custom 2D/3D Vehicle Emblem & Badge Tuning Renderer (`EmblemRig` + procedural
 * brand presets + arbitrary 2D PNG/JPG/SVG medallion + auto-normalized 3D GLB/glTF badge).
 *
 * Pipeline role & callers:
 * - Mounted and kept in sync by `TuningKitRig` (`render/tuningkit.cpp`) onto `PlayerCar`
 *   for BOTH experimental Blender GLBs (`ExpVehicleRig`) and procedural `CarExterior`.
 * - Detects stock front/rear badge meshes on loaded vehicle GLBs (`trunk_vw_*`, `*emblem*`,
 *   `*badge*`, `*logo*`) with clean fallback surface anchors on front grille and rear trunk.
 * - Zero overhead when `EmblemTuning::isStock()` is true (leaves stock vehicle badge untouched).
 * - Persists user-uploaded 2D images and 3D `.glb`/`.gltf` models in `plat::blobs()` under
 *   `EMBLEM_BLOB_2D` / `EMBLEM_BLOB_3D` so custom emblems survive page reloads and restarts.
 */
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/task.h"
#include "engine/engine.h"
#include "platform/plat.h"
#include "sim/vehicle/tuning.h"

namespace fs {

class PlayerCar;
class ExpVehicleRig;

/** Shared persistent cache for user-uploaded custom 2D/3D emblem blobs (`plat::blobs()`). */
namespace emblem {

/** Base nominal radius of a standard passenger-car front/rear emblem (metres). */
inline constexpr double BASE_EMBLEM_RADIUS = 0.068;

/** Monotonic version incremented whenever cached custom 2D/3D blobs change. */
uint64_t assetVersion();

/** Load persisted custom 2D/3D emblem blobs from `plat::blobs()` into RAM (safe to call repeatedly). */
Task<void> loadStoredBlobs();

/** Validate, cache in RAM, and persist a custom 2D logo (PNG/JPG/WebP/SVG) to `plat::blobs()`. */
Task<bool> saveCustom2d(Bytes bytes, std::string mime = "", std::string* why = nullptr);

/** Validate via glTF/GLB parser, cache in RAM, and persist a custom 3D `.glb`/`.gltf` to `plat::blobs()`. */
Task<bool> saveCustom3d(Bytes bytes, std::string* why = nullptr);

/** Synchronous cache setters/getters (primarily for tests & immediate in-memory previews). */
bool setCustom2dMemory(Bytes bytes, std::string mime = "", std::string* why = nullptr);
bool setCustom3dMemory(Bytes bytes, std::string* why = nullptr);
const Bytes& cachedCustom2dBytes();
const std::string& cachedCustom2dMime();
const Bytes& cachedCustom3dBytes();
void clearCustomMemory();

/** Detect MIME type from image header bytes or filename extension (`image/png`, `image/jpeg`, `image/webp`, `image/svg+xml`). */
std::string detectImageMime(const Bytes& bytes, const std::string& filename = "");

}  // namespace emblem

/**
 * Strictly parse, clamp, center, and auto-normalize a user `.glb` or `.gltf` model into a
 * badge-sized `Group` of radius `targetRadius * tuning.scale`.
 *
 * Returns `nullptr` (and populates `why`) on corrupt, truncated, empty, non-finite, or
 * oversized (>20 MiB / >500k triangles) inputs without ever throwing or crashing.
 */
ObjectPtr buildCustom3dEmblem(const Bytes& bytes, const EmblemTuning& tuning, int bodyPaintHex = 0x1b3252,
                              double targetRadius = emblem::BASE_EMBLEM_RADIUS, std::string* why = nullptr);

/**
 * Build a standalone 3D emblem `Group` centered at local `(0, 0, 0)` facing `+Z` for any preset:
 *  - `brand_audi`, `brand_bmw`, `brand_mercedes`, `brand_opel`, `brand_porsche`, `brand_skoda`, `drivesim`
 *  - `stock` / `matte_black` / `oversized` (fallback metallic medallion when a car lacks a stock badge mesh)
 *  - `custom_2d` (beveled circular or aspect-matched 3D medallion plate with decoded image texture;
 *    gracefully falls back to a clean medallion on empty/invalid image bytes)
 *  - `custom_3d` (auto-normalized `.glb`/`.gltf` via `buildCustom3dEmblem`; falls back gracefully if missing/invalid)
 */
ObjectPtr buildEmblemObject(const EmblemTuning& tuning, int bodyPaintHex = 0x1b3252,
                            double targetRadius = emblem::BASE_EMBLEM_RADIUS, const Bytes* custom2dBytes = nullptr,
                            const std::string& custom2dMime = "", const Bytes* custom3dBytes = nullptr,
                            std::string* diag = nullptr);

/**
 * Mounted front/rear emblem rig owned by `TuningKitRig`:
 * - Detects & snapshots stock badge meshes on `ExpVehicleRig` (restoring them 100% cleanly on reset/destroy).
 * - Applies material/scale modifications directly to stock badges for `matte_black` / `oversized` / finish tweaks.
 * - Replaces stock badges with procedural brand, `drivesim`, `custom_2d`, or `custom_3d` mounts on front & rear.
 */
class EmblemRig {
 public:
  EmblemRig() = default;
  ~EmblemRig();
  EmblemRig(const EmblemRig&) = delete;
  EmblemRig& operator=(const EmblemRig&) = delete;

  /** Rebuild emblem mounts on `car` inside `tuningRoot` (body-relative container). */
  void apply(PlayerCar* car, const std::shared_ptr<Group>& tuningRoot, const EmblemTuning& tuning, int bodyPaintHex);

  /** Restore any hidden/recolored/scaled stock badge meshes and detach mounted emblem nodes. */
  void restore();

  /** Number of currently mounted custom/replacement emblem assemblies (0..2). */
  size_t mountedCount() const { return mounted_.size(); }
  /** Number of stock GLB badge meshes detected on the active vehicle. */
  size_t detectedStockBadges() const { return stockSnaps_.size(); }
  uint64_t builtAssetVersion() const { return builtAssetVer_; }

 private:
  struct StockSnap {
    std::weak_ptr<Mesh> mesh;
    bool visible = true;
    MaterialPtr material;
    Vector3 position;
    Vector3 scale;
    Euler rotation;
  };
  struct Mounted {
    std::weak_ptr<Object3D> parent;
    ObjectPtr node;
  };

  std::vector<StockSnap> stockSnaps_;
  std::vector<Mounted> mounted_;
  uint64_t builtAssetVer_ = 0;
};

}  // namespace fs
