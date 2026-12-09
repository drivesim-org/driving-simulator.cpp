// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A search over everything the editor can do (docs/EDITOR.md 5.1 "Finding things", 2.6.0, lane s): the panel "More"
 * begins with a field – "collision", "door", "several" typed there lists the commands whose name, explanation or
 * key words have every word typed, and a tap does it or says where it is.  Three of the fifteen requests of 2.6.0
 * were for things the editor had and the user did not find; this is where they are found.
 *
 * Free of the DOM: the list and the matching (the shell draws it).
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "i18n/index.h"

namespace fs::ed {

struct ShellCommand {
  /** the editor text of its name ("ed.s26.cmd.collision") – what `data-cmd` of its button says */
  std::string key;
  /** the editor text that says what it does or where the control is ('' none) */
  std::string hint;
  /** more words it is found by, in English, lower case ("hitbox collider box") */
  std::string words;
  /** an icon of ui/editor/icons.h */
  std::string icon;
  /** what a tap does (null: it only says its hint) */
  std::function<void()> run;
};

/** A text for comparing: lower case (ASCII, the Latin letters with marks, Greek, Cyrillic), white space as single blanks. */
std::string searchFold(const std::string& s);

/** Does a command have every word of `query` – in its name or hint as `t` gives them, or in its key words? */
bool commandMatches(const ShellCommand& c, const std::string& query, const std::function<std::string(const std::string& key)>& t);

}  // namespace fs::ed
