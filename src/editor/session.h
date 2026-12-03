// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's work in progress (docs/EDITOR.md 4.8): every step the player made, and a
 * cursor – what lies before the cursor is in force, what lies after it was undone and can be
 * done again.  The steps are operations of the patch format; the patch that is saved is the
 * steps in force, compacted.  Undo computes nothing: the cursor moves and the things the step
 * touched are made anew from the map's own records through the applier.
 *
 * The session is kept on the device after every step (localStorage `fahrsim2.editor.session`),
 * so nothing is lost when the page goes away.
 */
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "patch/format.h"

namespace fs::ed {

inline constexpr const char* SESSION_KEY = "fahrsim2.editor.session";
/** the most steps a session keeps for undo (the oldest are folded into one) */
inline constexpr size_t SESSION_MAX_STEPS = 2000;

/** One thing the player did: one or more operations that are undone together. */
struct Step {
  /** what it was, for the list of changes: an i18n key of the editor's texts ("ed.step.move") and the thing's name */
  std::string label;
  std::string what;
  std::vector<patch::Op> ops;
};

class Session {
 public:
  /** the patch this session becomes */
  std::string id;
  std::string title;
  /** the map it is made on: the region of map-assets ('' the site's own map) and its build (meta.generated) */
  std::string region;
  std::string generated;
  std::string patched;
  std::vector<Step> steps;
  /** how many steps are in force */
  size_t cursor = 0;

  /** A new, empty session on a map. */
  Session(std::string region, std::string generated, std::string patched = "");

  /** A step is made: what was undone before it is gone for good. */
  void push(Step step);
  bool canUndo() const { return cursor > 0; }
  bool canRedo() const { return cursor < steps.size(); }
  /** The step that was undone / done again (null: there is none). */
  const Step* undo();
  const Step* redo();
  bool empty() const { return cursor == 0; }

  // --- lane C (S6): the sources changes were traced from (the aerial picture shown while they were made) ---
  /** as a patch lists them: [{"id", "name", "licence", "derive"}] (null: none) */
  Json sources;
  /** A source is noted (one of that id is there already: its name, licence and `derive` as said now). */
  void addSource(const std::string& sourceId, const std::string& name, const std::string& licence, int derive);
  // --- lane C (S5) ---
  /** A finished patch becomes the work in progress again (to go on editing it): its operations as one step in force, its id and title. */
  void adopt(const patch::PatchDoc& doc);
  // --- end lane C ---

  /** An id for something this session adds (unique in its patch). */
  std::string newThingId();
  /** The ref of a thing an `add` of this session made. */
  patch::Ref madeRef(const std::string& kind, const std::string& thingId) const;

  /** The operations in force, as they were made. */
  std::vector<patch::Op> ops() const;
  /**
   * The patch: the operations in force – compacted (`compacted`: what is saved) or as they were made
   * (what is applied while editing, so that an undo is exactly one step back) –, with the map it was
   * made on and what it says of itself.
   */
  std::shared_ptr<patch::PatchDoc> doc(bool compacted, const std::string& game = "") const;

  /** The session as text, and back (false: not a session, or of another map). */
  std::string toText() const;
  bool fromText(const std::string& text);
  /** Kept on the device / read from it (false: nothing kept for this map) / forgotten. */
  void save() const;
  bool restore();
  static void forget();

 private:
  int counter_ = 0;
};

}  // namespace fs::ed
