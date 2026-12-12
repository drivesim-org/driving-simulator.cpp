// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Content-addressed imported asset registry (`Assets`, `AssetMeta`, `Licence`), device
 * import budgets (`ImportLimits`), draped ground/terrain material overrides (`SurfacePicture`),
 * and tree-model replacement helpers in `namespace fs::patch`.
 *
 * Pipeline role & callers (20 source files + 7 tests):
 * - Placed in the `world` layer (rather than `patch`) so renderers (`render/assetmodels.cpp`,
 *   `render/garages.cpp`, `render/offroad.cpp`, `render/props.cpp`, `render/tiles.h`) and
 *   gameplay (`game/openables.cpp`, `game/game_openables.cpp`) can resolve custom glTF models,
 *   PBR skin textures (`nor`, `arm`), and ground overlays without depending on editor tools.
 * - Populated by editor importers (`editor/tools/place3d.cpp`, `polyhaven.cpp`, `scatter.cpp`,
 *   `treemodel.cpp`, `attach.cpp`, `openable.cpp`) and patch deserializers (`patch/assets.h`,
 *   `patch/object3d.cpp`, `patch/treemodel.h`).
 *
 * Content-addressing & storage invariants:
 * - Asset IDs are strictly deterministic: `"a-" + sha256Hex(bytes)[0..23]` (26 ASCII chars).
 *   `assetFrom()` and `Assets::put()` verify both `bytes.size() == meta.bytes` and full
 *   64-hex SHA-256 integrity before accepting payload bytes, rejecting tampered or mismatched data.
 * - Player-imported assets persist metadata in `localStorage[ASSETS_KEY]` and raw binary
 *   payloads in `plat::blobs()` under `"ed/assets/<sha256>"` (while patch-delivered `url:`
 *   assets are fetched on demand with a 60 s timeout via `Assets::fetch()`).
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/task.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "world/tilefmt.h"

namespace fs::patch {


// --- limits (docs/EDITOR.md 4.10) ---------------------------------------------------------------------------------
// (2.6: these are the presets "phone" and "desktop" of `ImportLimits` below – what is in force is `importLimits`)

/** a picture's longest side after import (it is made smaller on import) */
inline constexpr int TEXTURE_SIDE_PHONE = 1024;
inline constexpr int TEXTURE_SIDE_DESKTOP = 2048;
/** a model: triangles and bytes (its pictures included) */
inline constexpr size_t MODEL_TRIANGLES_PHONE = 20000;
inline constexpr size_t MODEL_TRIANGLES_DESKTOP = 100000;
inline constexpr size_t MODEL_BYTES_PHONE = 2u << 20;
inline constexpr size_t MODEL_BYTES_DESKTOP = 8u << 20;
/** a picture's bytes after import */
inline constexpr size_t TEXTURE_BYTES_MAX = 4u << 20;
/** a patch file: a word of warning from, refused from (the server's limit) */
inline constexpr size_t PATCH_BYTES_WARN = 8u << 20;
inline constexpr size_t PATCH_BYTES_MAX = 32u << 20;

// --- 2.6 lane t: the limits for imported files, set by the player (request 6) ---
/**
 * The limits an import is held to.  Each value by itself; **0: no limit**.  The presets: "phone" and "desktop" (the
 * constants above – what the device gets until the player says otherwise), "large" (64 MB models, 500 000 triangles,
 * pictures of 4096) and "none" (nothing is refused or made smaller).  Kept on the device (`LIMITS_KEY`).  The
 * server's limit for an uploaded patch (PATCH_BYTES_MAX) is not the player's to set: `patchBytes` is only where the
 * word of warning begins.
 */
struct ImportLimits {
  /** 'phone' | 'desktop' | 'large' | 'none' | 'custom' (values set one by one) */
  std::string preset = "desktop";
  double modelBytes = static_cast<double>(MODEL_BYTES_DESKTOP);
  double triangles = static_cast<double>(MODEL_TRIANGLES_DESKTOP);
  double textureBytes = static_cast<double>(TEXTURE_BYTES_MAX);
  /** a picture's longest side: a larger one is made smaller on import */
  double textureSide = TEXTURE_SIDE_DESKTOP;
  double patchBytes = static_cast<double>(PATCH_BYTES_WARN);
  /** is `value` more than a limit allows (a limit of 0 allows everything)? */
  static bool over(double value, double limit) { return limit > 0 && value > limit; }
};
inline constexpr const char* LIMITS_KEY = "fahrsim2.editor.limits";
/** 'phone', 'desktop', 'large', 'none' */
const std::vector<std::string>& limitPresets();
/** A preset's values (a name that is none: the desktop's). */
ImportLimits limitsPreset(const std::string& name);
/** The limits in force: the player's where they set any, else the device's preset (`phone`). */
ImportLimits importLimits(bool phone);
/** Has the player set limits of their own on this device? */
bool ownImportLimits();
/** The player's limits from now on (kept on the device). */
void setImportLimits(const ImportLimits& l);
/** The device's preset again. */
void resetImportLimits();
/** The values of a limits record by their names ('modelBytes', 'triangles', 'textureBytes', 'textureSide', 'patchBytes'), in the order the sheet shows them. */
const std::vector<std::string>& limitNames();
double limitValue(const ImportLimits& l, const std::string& name);
/** One value changed: the preset becomes 'custom' (or the preset whose values these now are). */
void setLimitValue(ImportLimits& l, const std::string& name, double value);
/** The next value of a limit a tap on − / + gives (the steps 1, 2, 4, 8 … of its unit; below the smallest: 0 – no limit; from 0 up: the smallest). */
double limitStep(const std::string& name, double value, bool up);
/**
 * What an asset costs in the picture's memory, in bytes (estimated: each picture's pixels × 4 with its smaller
 * copies, each triangle's corners), and what a device can spend on imported assets without the tab dying.
 */
double pictureMemory(double w, double h);
double modelMemory(double triangles, double picturePixels);
double memoryBudget(bool phone);
// --- lane t: end ---

/** Where the player's assets are listed (localStorage) and the key of an asset's bytes in plat::blobs(). */
inline constexpr const char* ASSETS_KEY = "fahrsim2.editor.assets";
std::string assetBlobKey(const std::string& sha256);

// --- licences ------------------------------------------------------------------------------------------------------

struct Licence {
  /** SPDX id ("CC0-1.0", "CC-BY-4.0" …), "LicenseRef-not-free" for one that is not free; '' not said */
  std::string spdx;
  std::string author;
  /** where it comes from (an address); '' for own work */
  std::string source;
  /** own work of the player (released under `spdx`) */
  bool own = false;
};
/** A licence the import sheet offers: its SPDX id, whether it is free (may go into shared patches), whether it needs an author. */
struct LicenceKind {
  std::string spdx;
  bool free = true;
  bool needsAuthor = false;
};
/** CC0-1.0, CC-BY-4.0, CC-BY-SA-4.0, CC-BY-3.0, CC-BY-SA-3.0, MIT, then LicenseRef-not-free */
const std::vector<LicenceKind>& licenceKinds();
/**
 * May the asset's bytes go into a patch that leaves the device?  '' yes, else what is missing, as a text key of the
 * editor ("ed.asset.why.licence" – none said, "….notfree", "….author", "….source").
 */
std::string licenceProblem(const Licence& l);
Json licenceJson(const Licence& l);
Licence licenceFrom(const Json& j);

// --- an asset --------------------------------------------------------------------------------------------------------

struct AssetMeta {
  /** "a-" + the first 24 hex digits of `sha256` */
  std::string id;
  /** 'model' | 'texture' */
  std::string kind;
  std::string name;
  /** 'model/gltf-binary' | 'image/png' | 'image/jpeg' | 'image/webp' */
  std::string mime;
  size_t bytes = 0;
  std::string sha256;
  Licence licence;
  /** where a patch has its bytes: "asset:<id>" (a section), "url:<address>", "none" (not with it: a stand-in is drawn) */
  std::string in;
  /** a model: its bounds as imported (min x, y, z, max x, y, z; metres, y up) and its triangles */
  std::array<double, 6> box{0, 0, 0, 0, 0, 0};
  size_t triangles = 0;
  /** a picture: its pixels; how many metres of a wall or roof one picture covers */
  int w = 0;
  int h = 0;
  double tile = 3;
  /**
   * 2.6 (lane t), a picture: the assets of its normal map (OpenGL's way, as glTF has them) and of its occlusion /
   * roughness / metalness map ("ARM": red, green, blue) – '' none.  Pictures like any other (kind 'texture'); the
   * renderer draws them where the detailed materials are on (render/skinmat.h).  `role`: '' a colour picture |
   * 'nor' | 'arm' – a map that belongs to another picture (the library does not list it by itself).
   */
  std::string nor;
  std::string arm;
  std::string role;
  /** where it was imported from ("polyhaven:<slug>", a file's name) – the device's only */
  std::string from;
  /** a small picture of it (a data: address) for the library – the device's only, never in a patch */
  std::string thumb;
  /** members this game does not know */
  Json more;
};
/** The id of these bytes. */
std::string assetId(const Bytes& bytes);
std::string assetIdOfHash(const std::string& sha256);
/** As a patch's `assets` lists it (`device`: with what only the device keeps – thumbnail, origin). */
Json assetJson(const AssetMeta& a, bool device = false);
bool assetFrom(const Json& j, AssetMeta& out);

// --- what the game has: every asset known, its bytes where they are here ----------------------------------------------

class Assets {
 public:
  struct Entry {
    AssetMeta meta;
    /** null: not here (yet) – a patch names it, its bytes have not come */
    std::shared_ptr<const Bytes> bytes;
    /** imported by the player (in the device's list) */
    bool mine = false;
    /** its bytes were asked for at `in`'s address and are on their way / did not come */
    bool asked = false;
  };

  /** the one of the game */
  static Assets& get();

  /** counts up with every change (an asset came, went, got its bytes) */
  uint64_t version = 0;
  /** an asset's bytes came (the renderer makes its model / picture) */
  std::vector<std::function<void(const std::string& id)>> arrived;

  const Entry* find(const std::string& id) const;
  const AssetMeta* meta(const std::string& id) const;
  std::shared_ptr<const Bytes> bytes(const std::string& id) const;
  /**
   * Known from now on.  `bytes` (may be null) must hash to the meta's `sha256` (else false – a file that is not what it
   * says); an asset known already keeps what it has and takes what it lacked.
   */
  bool put(const AssetMeta& meta, std::shared_ptr<const Bytes> bytes, bool mine = false);
  /** the player's imported assets, newest first */
  std::vector<AssetMeta> mine() const;

  // --- the device's library ---
  /** Reads the player's list and their bytes from the device (once at the start; again: nothing more is read). */
  Task<void> loadDevice();
  /**
   * Bytes imported by the player: kept in the device's library (the list at once, the bytes in plat::blobs()).  Its
   * meta as kept (id and hash worked out).  None: the bytes are too large for the device's limits (`why`).
   */
  std::optional<AssetMeta> keep(AssetMeta meta, Bytes bytes, bool phone, std::string* why = nullptr);
  /** An asset known (with its bytes) becomes one of the player's, kept on the device (`from`: where it came from).  False: not here. */
  bool adopt(const std::string& id, const std::string& from);
  /** another licence / name / tile size for one of the player's (the list is written again) */
  bool change(const std::string& id, const std::function<void(AssetMeta&)>& how);
  /** gone from the device's library (patches naming it draw the stand-in) */
  bool forget(const std::string& id);
  /** The bytes of one that a patch names at an address (`in` "url:…") fetched and checked; false: they did not come. */
  Task<bool> fetch(std::string id);
  /** Forget everything (tests). */
  void clear();

 private:
  std::unordered_map<std::string, Entry> all_;
  bool loaded_ = false;
  void saveList() const;
};

// --- 2.6 lane t: a picture on the ground's surfaces -------------------------------------------------------------------
/**
 * A picture (a texture asset) drawn in place of the ground's own material inside an outline – what an area's rule
 * `tex` says (`{"a": asset, "m": metres one picture covers, "r": its turn in degrees, "on": which surfaces,
 * "of": what it was made for, "l": a line the picture runs along}`; patch/assets.h `surfacePictures`), as the
 * renderer takes it (render/tiles.h `TileManager::setSurfaces`).
 */
struct SurfacePicture {
  /** the area's name ("<patch>:<id>") */
  std::string id;
  std::string asset;
  double m = 3;
  /** radians */
  double r = 0;
  /** x, z, … (world metres) and the box round it */
  std::vector<double> ring;
  double x0 = 0, z0 = 0, x1 = 0, z1 = 0;
  /** which of the ground mesh's materials it takes inside the outline: a bit per GroundMat (tilefmt.h); 0: none of them */
  uint32_t mats = 0;
  /** the terrain inside the outline too: a mesh of its own laid on it */
  bool terrain = false;
  /** (the Poly Haven look) no outline: wherever the ground has these materials – a picture with an outline lies over it */
  bool everywhere = false;
  /** x, z, …: the picture runs along this line (v along it, u across); empty: it lies as the map's axes, turned by `r` */
  std::vector<double> along;
  // --- 2.8.0: sub-rect texture crop offset & draped fragment patch mode ---
  /** normalized UV offset [0..1) inside the texture (e.g. a random 40×40 cm crop from a 50×50 m material) */
  double uo = 0;
  double vo = 0;
  /** draped surface patch: clipped strictly to `ring` on top of roads/sidewalks/terrain without deleting road triangles */
  bool patch = false;
};
/** The surfaces a `tex` may name with `on`: 'road' (the carriageway's materials), 'walk' (pavements, paths, cycle tracks), 'kerb', 'verge', 'all' (every material of the ground's mesh), 'ground' (the terrain), 'both' ('all' and 'ground'). */
const std::vector<std::string>& surfaceParts();
/** The materials of the ground's mesh a part takes (bits by GroundMat) and whether it takes the terrain; false: no such part. */
bool surfacePart(const std::string& on, uint32_t& mats, bool& terrain);
// --- lane t: end ---

// --- things drawn with a model ------------------------------------------------------------------------------------

/** Is an object drawn with an imported model (its member `a`, or kind 'model')? */
bool hasModel(const TileObject& o);
/** How high it stands (its model's top × its size; 0: no model known). */
double modelHeight(const TileObject& o);

// --- 2.6.13 lane trees: a thing drawn with a model that stands for a tree of the map (patch/treemodel.h) ---
/** what `p` of a replaced tree begins with */
inline constexpr const char* TREE_TAG = "tree:";
/** the kinds of the map's trees (render/props.cpp): broadleaf, conifer, shrub, fruit tree */
inline constexpr int TREE_KINDS = 4;
/** "tree:<kind>:<height>" */
std::string treeTag(int kind, double h);
/** The stock tree a thing's `p` says it stands for (false: it says none). */
bool treeOfTag(const std::string& p, int& kind, double& h);
/** … of an object of kind 'model' */
bool treeOf(const TileObject& o, int& kind, double& h);
bool isTreeModel(const TileObject& o);
/** The turn the game draws a stock tree with (render/props.cpp PropRenderer::add): from its place in the tile's list and its kind. */
double stockTreeYaw(size_t index, int kind);
// --- lane trees: end ---
}  // namespace fs::patch
