// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The sign changer's screen (docs/EDITOR.md 5.6, slice S1), drawn into the editor's inspector
 * when a sign post is selected: the post's plates as pictures, top to bottom – each to be
 * replaced, moved up or down, taken away –, "add a plate", a back side, the rule the sign
 * stands for offered for its road; and the catalogue to choose from: groups, a search by number
 * or name, the signs used last, and what a plate shows of its own (a time, a mass, a name).
 */
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "core/task.h"
#include "editor/tools/sign.h"
#include "platform/dom.h"

namespace fs::ed {

class Shell;

class SignUi {
 public:
  explicit SignUi(Shell& shell);
  ~SignUi();

  /** the catalogue is open (the inspector shows it instead of the post) */
  bool choosing = false;
  /** The plates of the selected post and what can be done with them, appended to the inspector. */
  void drawPost(const dom::El& into);
  /** The catalogue (or the value of the sign just chosen), as the whole inspector. */
  void drawCatalogue(const dom::El& into);
  /** Open the catalogue: to replace plate `at` of the front or the back (-1: one more plate). */
  void choose(int at, bool back);
  void close();
  /** (several posts selected) the plate to be replaced on every one that carries it ('' none): the catalogue says by what */
  std::string replacing;
  /** Open the catalogue to choose what takes that plate's place on all the selected posts. */
  void chooseFor(const std::string& plate);
  /** The signs a road's changed rule asks for – the offer to put them up –, appended to the road's inspector. */
  void drawRoad(const dom::El& into);
  /** A sign of the catalogue is taken (with what it shows, where it shows something). */
  void take(const std::string& code);

  SignCatalogue catalogue;
  /** the group shown ('' all, 'recent'), the words searched for */
  std::string group;
  std::string query;
  std::vector<std::string> recent;
  /** a plate's picture as the catalogue shows it (its graphic, else drawn as the game draws it), `px` wide or high */
  dom::El picture(const std::string& code, int px) const;

 private:
  Shell& shell_;
  int at_ = -1;
  bool back_ = false;
  /** the sign chosen that still needs to be told what it shows ('' none) */
  std::string pending_;
  bool asked_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  Task<void> load();
  void drawValue(const dom::El& into);
};

// --- 2.6 lane x ---
/**
 * The sign posts that stand along the roads that are selected (the selected one and the others): within `reach`
 * metres of their carriageway's edge, in the loaded tiles.  None: no road is selected.
 */
std::vector<Thing> signsAlongRoads(const Editor& ed, double reach = 8);
// --- 2.6 lane x: end ---

}  // namespace fs::ed
