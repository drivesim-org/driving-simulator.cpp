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

#include <string>
#include <vector>

#include "patch/apply.h"
#include "patch/format.h"
#include "world/assets.h"

namespace fs::patch {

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

// --- 2.6 lane t: pictures on the ground's surfaces ---
/**
 * The pictures the areas of a set's patches put on the ground (their rule `tex`), in the order they apply – a later
 * one lies over an earlier one where both reach.  An area whose `tex` names no asset, or a part this game does not
 * know, gives none.
 */
std::vector<SurfacePicture> surfacePictures(const PatchSet& set);
/** A `tex` record: `{"a", "m", "r", "on"}` and, where given, `of` (what it was made for), `l` (the line it runs along), and (2.8.0) `uo`/`vo` UV crop offset + `patch` draped fragment flag. */
Json texRecord(const std::string& asset, double metres, double turnDeg, const std::string& on, const std::string& of = "", const std::vector<double>& along = {}, double uo = 0, double vo = 0, bool patch = false);
// --- lane t: end ---

// --- things drawn with a model ---

/**
 * The box it stands in, for the collisions (docs/EDITOR.md 5.8): its model's footprint, turned with it, sized by its
 * `s`, from the ground to its top.  False: no model known, or one too small to be in anybody's way (under 15 cm).
 */
bool modelShape(const TileObject& o, CollShape& out);

}  // namespace fs::patch
