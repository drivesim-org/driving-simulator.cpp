// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (lane nm – docs/EDITOR.md 7.3 G2): "More" → "This map" on a map made in the editor (world/newmap.h).
 *
 *  - its name (changed: kept at once), its size, ground and cover;
 *  - **Start here**: a free drive starts where the view looks, facing the way it looks;
 *  - **Save the map as a file**: the map with all that was built on it, the work in progress too, as one patch file
 *    (editor/mapshare.h) – for another player ("Open a map file" on the menu), or for `fs_bake --new-map`;
 *  - **Send the map to the server** (where one is set): the same file, sent as a patch;
 *  - how a map folder is baked of it (docs/BAKE.md "A new map").
 *
 * Roads, junctions, the ground and everything else are drawn with the editor's own tools – a new map is a map like any.
 */
#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "core/task.h"
#include "i18n/index.h"
#include "patch/format.h"
#include "patch/store_upload.h"
#include "platform/dom.h"
#include "platform/plat.h"
#include "world/newmap.h"

namespace fs::ed {

struct NewMapUiHost {
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  /** the map's id */
  std::string id;
  /** where the view looks, and the way it looks (yaw, radians) */
  std::function<std::array<double, 2>()> center;
  std::function<double()> viewYaw;
  /** the map was changed (its name, its start): the game takes it at once (the start of the next drive) */
  std::function<void(const NewMapSpec& m)> changed;
  /** the map as one patch, the work in progress with it (editor/mapshare.h newMapShare) */
  std::function<std::shared_ptr<patch::PatchDoc>(const NewMapSpec& m)> share;
  /** a server is set; the map sent there */
  std::function<bool()> canSend;
  std::function<Task<patch::PatchSent>(std::shared_ptr<const patch::PatchDoc> doc)> send;
  // --- 2.6 lane x: another player's map file merged into this one (editor/mapshare.h mergeNewMapFile); a file chosen (null: plat::pickFile) ---
  std::function<std::optional<NewMapSpec>(const Bytes& file, std::string* why)> merge;
  std::function<Task<std::optional<plat::PickedFile>>(std::string accept)> pick;
  // --- 2.6 lane x: end ---
};

class NewMapUi {
 public:
  explicit NewMapUi(NewMapUiHost host);
  std::string message;
  void panel(const dom::El& into);
  /** "Start here" (and the map kept) – false: the view looks outside the map */
  bool startHere();
  // --- 2.6 lane x: its width and depth (km, by half a kilometre), its middle where the view looks, a map merged ---
  bool resize(double wKm, double dKm);
  bool middleHere();
  Task<bool> mergeFile();
  // --- 2.6 lane x: end ---
  /** "Save the map as a file": the patch saved (null: the map is not there) */
  std::shared_ptr<patch::PatchDoc> saveFile();

 private:
  NewMapUiHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
};

}  // namespace fs::ed
