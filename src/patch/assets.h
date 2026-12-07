// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Imported assets – models (glTF) and pictures (textures) – as the patches carry them (docs/EDITOR.md 3.1 `assets`,
 * 3.4 "same asset id", 3.5, 4.11, 5.4; slice B4).
 *
 * An asset is named by the hash of its bytes: `a-` and the first 24 hex digits of its SHA-256.  The same file
 * brought twice – by two patches, or imported twice – is one asset, stored once.  A patch names the assets its
 * operations use in its list `assets` (each with its kind, name, type, size, hash, licence and where its bytes are)
 * and carries their bytes as sections `asset:<id>` of its container (`*.fspatch`), added when the file is made
 * (`patchFile`) – on the device the bytes are kept apart, once for all patches:
 *
 *   fahrsim2.editor.assets        localStorage: the list of the player's imported assets (meta, thumbnails)
 *   ed/assets/<sha256>            plat::blobs(): their bytes
 *
 * Where an operation uses an asset: an object's member `a` (its model – kind 'model', or a lamp, a bench … drawn
 * with it instead of its own shape) and `s` (its size, 1 as imported); a building's `wt` / `rt` (the picture on its
 * walls / its roof) and `tm` (metres one picture covers).
 *
 * **Licences.** Every asset says its licence (SPDX id, author, source address).  Only an asset of a free licence
 * whose terms are met (CC BY: an author) goes into a patch that leaves the device with its bytes; any other – "not
 * free", or a licence not said – is used on the device and named in the patch by hash, name and source address
 * only (`"in": "url:…"` or `"none"`): other players see a neutral stand-in and the link – supported, not left out.
 *
 * (New in 2.3: there is no file of the original.)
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
#include "patch/apply.h"
#include "patch/format.h"
#include "platform/json.h"
#include "platform/plat.h"

namespace fs::patch {

// --- limits (docs/EDITOR.md 4.10) ---------------------------------------------------------------------------------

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

// --- assets and patches --------------------------------------------------------------------------------------------

/** The ids of the assets the operations of a patch use (members `a`, `wt`, `rt`), each once, in order. */
std::vector<std::string> assetsNamed(const PatchDoc& doc);
/**
 * `assets` made from the operations: each asset used, as the game knows it, with `in` "asset:<id>" where its licence
 * lets it go with the patch, else its source address ("url:…") or "none".  An asset the game does not know keeps the
 * entry the document had.  (format.cpp `describe` calls it.)
 */
void listAssets(PatchDoc& doc);
/** The patch as its file carries it: a section `asset:<id>` for every asset listed so ("in": "asset:…") whose bytes are here. */
void bundleAssets(PatchDoc& doc);
/** The bytes the assets of a patch add to its file. */
size_t assetBytes(const PatchDoc& doc);
/**
 * A patch's `asset:` sections taken out: each checked against its entry (size, hash) and made known to the game –
 * `keep`: also into the device's library (an imported patch: kept for good); the sections go from the document.
 * Returns how many were taken; one that is not what its entry says is left out (`why`).
 */
int takeAssets(PatchDoc& doc, bool keep, std::string* why = nullptr);

// --- things drawn with a model ------------------------------------------------------------------------------------

/** Is an object drawn with an imported model (its member `a`, or kind 'model')? */
bool hasModel(const TileObject& o);
/** How high it stands (its model's top × its size; 0: no model known). */
double modelHeight(const TileObject& o);
/**
 * The box it stands in, for the collisions (docs/EDITOR.md 5.8): its model's footprint, turned with it, sized by its
 * `s`, from the ground to its top.  False: no model known, or one too small to be in anybody's way (under 15 cm).
 */
bool modelShape(const TileObject& o, CollShape& out);

}  // namespace fs::patch
