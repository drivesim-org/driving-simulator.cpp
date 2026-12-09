// SPDX-License-Identifier: AGPL-3.0-only
/**
 * First-use cards (docs/EDITOR.md 5.2; 2.6.0, lane s – F3's "not yet"): the first time the editor opens, and the
 * first time a thing, a house or a road is selected, a card says in two sentences what can be done there that is
 * not seen at a glance – that every thing's sheet has "Collision" and "Edit collision", that a house gets a door by
 * "Door" and a tap on the wall, that "Select several" moves many things together, that "More" has a search.  A card
 * is shown once per device ("Got it"); which were seen is kept in the device's store (`fahrsim2.editor.cards`).
 *
 * Free of the DOM: which card is due (the shell draws it).
 */
#pragma once

#include <set>
#include <string>

namespace fs::ed {

inline constexpr const char* CARDS_KEY = "fahrsim2.editor.cards";

class Cards {
 public:
  Cards();
  /** The card for what is on the screen – `kind`: '' (nothing selected: the editor itself) or the selected thing's kind –; '' none is due.  Its text is "ed.s26.card.<name>". */
  std::string due(const std::string& kind) const;
  /** "Got it": not shown again on this device. */
  void seen(const std::string& name);
  /** every card as not seen (a test's, and "Show the tips again") */
  void forget();
  /** no card is shown at all (the tests of other slices press the screen without them) */
  static bool off;

 private:
  std::set<std::string> seen_;
  void save() const;
};

}  // namespace fs::ed
