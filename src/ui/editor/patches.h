// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The patch manager (docs/EDITOR.md 3.7, 5.1 "⋯"; lane C, S5): the player's patches on the
 * device as a list – each one switched on or off, opened again to go on editing, renamed,
 * downloaded again, sent to the server, deleted; a patch taken from a file; what the applier
 * said of every patch that is in use (applied, the map says so already, a conflict, the
 * target not found …) with "Go there" for each change that was not simply applied; and what
 * "Done" does (download, send, both, ask, only keep).
 *
 * It is drawn into the shell's dialog layer as one sheet with big buttons; no keyboard is
 * needed except to type a name.
 */
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "core/task.h"
#include "editor/editor.h"
#include "i18n/index.h"
#include "patch/store_upload.h"
#include "platform/dom.h"

namespace fs::ed {

/** What the player chose for "Done" and for their patches (the game's settings). */
struct SavePrefs {
  /** 'download+server' | 'download' | 'server' | 'ask' | 'device' */
  std::string mode = "download";
  bool useMine = true;
  std::string author;
  /** agreed to send edits under the licence asked for */
  bool licenceOk = false;
};

struct PatchesHost {
  Editor* editor = nullptr;
  /** the shell's layer for questions and sheets (shown while the manager is open) */
  dom::El into;
  /** a text of the editor in the language in use */
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  /** look at a place (the manager closes itself first) */
  std::function<void(double x, double z)> goTo;
  std::function<SavePrefs()> prefs;
  std::function<void(const SavePrefs&)> setPrefs;
  /** is a server set that a patch could be sent to? */
  std::function<bool()> hasServer;
  /** send the stored patch of that id */
  std::function<Task<patch::PatchSent>(std::string id)> send;
  /** (S5, second part) ask the server what became of the patches that were sent; how many states changed (null: not asked) */
  std::function<Task<int>()> refreshStates;
  /** choose a file (null: plat::pickFile) */
  std::function<Task<std::optional<plat::PickedFile>>()> pick;
};

class PatchesPanel {
 public:
  explicit PatchesPanel(PatchesHost host);
  ~PatchesPanel();
  PatchesPanel(const PatchesPanel&) = delete;
  PatchesPanel& operator=(const PatchesPanel&) = delete;

  void open();
  /** (G4) open with the report of that patch shown (an admin looks at a patch of the review queue) */
  void openOn(const std::string& id);
  void close();
  bool shown() const { return on; }
  /** drawn anew from what the store and the map's set hold */
  void draw();

  /** the sheet (for the tests to press) */
  dom::El box;
  /** what the last action said ('' nothing) */
  std::string message;

  /** (S5, second part) "Merge patches": the patches chosen so far (ids), while choosing */
  bool merging = false;
  std::vector<std::string> chosen;
  /** The chosen patches become one (false and `message`: it could not be done). */
  bool mergeChosen();
  /** What the server says of the sent patches is asked for (when the manager opens, where a server is set). */
  Task<void> askServer();
  /** "Import a file": the player chooses one; it is kept and applied. */
  Task<void> importFile();
  /** "Send": to the server, after the licence was agreed to (asked once). */
  Task<void> sendNow(std::string id);

 private:
  const PatchesHost host;
  bool on = false;
  /** the patch whose report is open, the one being renamed, the one asked about (delete; the licence before sending), the one on its way */
  std::string details, renaming, deleting, agreeing, sending;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);

  std::string t(const std::string& key, const TrParams& params = {}) const;
  dom::El card(const patch::StoredPatch& p);
  dom::El report(const patch::StoredPatch& p);
  dom::El settings();
};

/** Where an operation acts (false: it has no place). */
bool opPlace(const patch::Op& o, double& x, double& z);

}  // namespace fs::ed
