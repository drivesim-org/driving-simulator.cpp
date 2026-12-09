// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The player's own patches, kept on the device (docs/EDITOR.md 3.6, 4.11): what the editor
 * finished ("Done") is stored here, applied again at the next load (for this player only) and
 * listed in the editor.  Kept in localStorage, beside the other things the game keeps – as
 * JSON text: patches with binary sections (textures, rasters) do not exist yet, and when they
 * do they need the store for large files.
 *
 *   fahrsim2.editor.patches       the list: [{ id, title, created, region, ops, on, sent, state }]
 *   fahrsim2.editor.patch.<id>    one patch, as its *.fspatch.json text
 */
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "patch/apply.h"
#include "patch/format.h"

namespace fs::patch {

inline constexpr const char* STORE_LIST_KEY = "fahrsim2.editor.patches";
inline constexpr const char* STORE_PATCH_KEY = "fahrsim2.editor.patch.";
/** the largest patch kept here (bytes of its text): localStorage holds a few megabytes for everything */
inline constexpr size_t STORE_MAX_BYTES = 1 << 20;

struct StoredPatch {
  std::string id;
  std::string title;
  std::string created;
  /** the region of map-assets it was made in ('' the site's own map) */
  std::string region;
  int ops = 0;
  /** applied while playing (the list's switch) */
  bool on = true;
  /** sent to the server as it is now (a change makes it unsent again), and what the server last said of it ('new' | 'accepted' | 'rejected' | 'applied'; '' not known) */
  bool sent = false;
  std::string state;
  /** (G4) what the server's admin wrote about it (with the state: "rejected – the lane is one-way") */
  std::string note;
  /** (G4) not the player's own: a patch of the server's review queue an admin took to look at on the map */
  bool review = false;
};

class PatchStore {
 public:
  std::vector<StoredPatch> list;

  /** The list as the device has it (`load` false: empty). */
  explicit PatchStore(bool load = true);

  /** Keeps a patch (one of the same id is replaced).  False: it could not be kept (too large, the store is full). */
  bool put(const PatchDoc& doc, const std::string& region);
  /** The patch of that id, or null. */
  std::shared_ptr<PatchDoc> get(const std::string& id) const;
  bool remove(const std::string& id);
  bool setOn(const std::string& id, bool on);
  /** Another title – in the list and in the patch itself (which is unsent again). */
  bool rename(const std::string& id, const std::string& title);
  /** It was sent as it is now (`state`: what the server said of it; `note`, where given: the admin's word on it). */
  bool markSent(const std::string& id, const std::string& state, const std::string* note = nullptr);
  /** (G4) It is a copy of the review queue (an admin looks at it), not the player's own. */
  bool markReview(const std::string& id);
  /**
   * A patch from a file the player chose: kept, switched on – one of the same id is replaced.  The id it was kept by
   * ('' and `why`: it is no patch, or could not be kept).
   */
  std::string import(const Bytes& file, const std::string& region, std::string* why = nullptr);
  const StoredPatch* byId(const std::string& id) const;

  /** Puts the patches of a region that are `on` into a set, as the player's own (in the order they were made). */
  void addTo(PatchSet& set, const std::string& region) const;

 private:
  bool saveList() const;
};

}  // namespace fs::patch
