// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Imported assets in the editor (docs/EDITOR.md 5.4, slice B4; lane G): a file the player picked – a model (`.glb`,
 * or a `.gltf` with everything inside it) or a picture (PNG, JPEG, WebP) – read, checked against the phone's or the
 * desktop's limits, a picture made smaller where it is larger than they allow, a small picture made for the library;
 * then, once a licence is said, kept in the device's library (patch/assets.h).  From there:
 *
 *  - a model put into the world as a thing (an object of kind 'model' with `a` – moved, turned, sized like any thing;
 *    it stands in the box of its model for the collisions);
 *  - the model of things replaced – a lamp, a bench, a model drawn with another model, or with its own shape again;
 *  - a picture on the walls or the roof of the selected buildings (made anew by the map's mesher, B1).
 *
 * Each is one step of the session, undone as one.
 *
 * Poly Haven (polyhaven.com – every asset CC0): a file downloaded from there is recognised by its name and its
 * licence filled in (`licenceOfName`); editor/tools/polyhaven.h imports through their public API.
 *
 * (New in 2.3: there is no file of the original.)
 */
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "editor/editor.h"
#include "patch/assets.h"

namespace fs::ed {

/** What a file brought: the asset to be kept (its meta without id and hash yet) and its bytes, or why it cannot be. */
struct Imported {
  patch::AssetMeta meta;
  Bytes bytes;
  /** '' it can be kept; else a text key of the editor ("ed.asset.why.*") */
  std::string why;
  /** what was passed over (a model's animations …), for the import sheet */
  std::vector<std::string> notes;
  bool ok() const { return why.empty(); }
};

/** What a file is by its name and first bytes: 'model' | 'gltf' (a .gltf – JSON) | 'texture' | '' (none of them). */
std::string importKind(const std::string& name, const Bytes& bytes);
/** The kinds of file "Import" offers (the file input's `accept`). */
inline constexpr const char* IMPORT_ACCEPT = ".glb,.gltf,.png,.jpg,.jpeg,.webp";

/**
 * A picked file read: a model parsed and measured (triangles, bounds), a `.gltf` made one `.glb` (its buffers and
 * pictures must be inside it as data: addresses – a .gltf beside its files is offered as a .glb by Poly Haven and
 * by Blender); a picture decoded, made smaller to the limit's side (`phone`: 1024, else 2048 – JPEG then) and
 * measured.  `meta.name` from the file's name; the licence from the name where it is Poly Haven's.
 */
Task<Imported> readImport(std::string name, Bytes bytes, bool phone);
/** The same for a model already read into a `.glb` (Poly Haven's import; tests). */
Imported importModel(const std::string& name, Bytes glb, bool phone);

/**
 * A file of Poly Haven by its name ("wooden_crate_01_1k.glb", "brick_wall_02_diff_1k.jpg"): CC0-1.0, author
 * "Poly Haven", the asset's page as its source; `slug` its name there.  None: not a name of theirs.
 */
std::optional<patch::Licence> licenceOfName(const std::string& name, std::string* slug = nullptr);

// --- 2.6 lane t ---
/** What an import costs in the picture's memory once drawn, in bytes (patch::pictureMemory / modelMemory; a model: its triangles and all its pictures). */
double importMemory(const Imported& im);
/** The longest side among its pictures (a texture: its own; a model: of the pictures inside it; 0: none). */
int importSide(const Imported& im);
/**
 * An import made smaller: its pictures drawn again with their longer side `side` at most (a model's inside its .glb,
 * which is packed anew) – what "Reduce" of the import sheet does where a file is over a limit or over the device's
 * memory.  The triangles stay as they are.  Nothing to make smaller: as it came.
 */
Task<Imported> reduceImport(Imported im, bool phone, int side);
// --- lane t: end ---

/** A small picture of an asset for the library (a PNG as a data: address, 96 × 96): a picture scaled, a model drawn from the side and above. */
Task<std::string> thumbnail(patch::AssetMeta meta, Bytes bytes);
/** (2.6 fix: the Poly Haven look's textures and Quick look's downloads had none – shown as broken pictures) an asset of the library without its small picture gets it; true: it has one now */
Task<bool> ensureThumb(std::string id);

// --- the editor's steps (false: nothing to do, or it cannot be) ---

/** A model put down at a place, turned (radians) and sized; selected afterwards. */
bool placeModel(Editor& ed, const std::string& asset, double x, double z, double yaw = 0, double size = 1);
/** The things (objects) drawn with another model – '' gives each its own shape again (a thing of kind 'model' keeps its model). */
bool setModel(Editor& ed, const std::vector<Thing>& things, const std::string& asset);
/** Their size (1 as imported; 0.05 … 50). */
bool setModelSize(Editor& ed, const std::vector<Thing>& things, double size);
/** A picture on the walls (`roof` false) or the roof of the selected buildings – '' takes it away; `tile`: metres one picture covers (0: the asset's own). */
bool setBuildingPicture(Editor& ed, bool roof, const std::string& asset, double tile = 0);
/** The assets the work in progress uses (each once). */
std::vector<std::string> sessionAssets(const Editor& ed);

}  // namespace fs::ed
