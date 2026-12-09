// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (lane nm – docs/EDITOR.md 7.3 G2, 5.8 "New map"; not in 1.7.7): the maps made in the editor, on the menu.
 *
 *  - The menu's section **My maps**: "New map", each map made or opened here (a tap: its page), "Open a map file",
 *    and – while one of them is played – "Back to this site's map".
 *  - **New map** (a page): its name, its size (1, 2, 4 km), the ground (flat or hills), what grows on it (meadow,
 *    fields, lawn), where a drive starts (in the middle, at the south edge).  "Make the map": it is kept, chosen, and
 *    the game loads anew on it with the editor open at the start (world/newmap.h setEditAfterLoad) – an empty land
 *    to draw roads on.
 *  - A map's page: play it, open it in the editor, save it as a file (editor/mapshare.h: the map with all that was
 *    built on it, one patch file – for another player, the server, or `fs_bake --new-map`), delete it (asked first).
 *  - "Open a map file": a shared map (editor/mapshare.h importNewMap) is kept and played.
 */
#pragma once

#include <functional>
#include <string>

#include "i18n/index.h"
#include "platform/dom.h"

namespace fs {

struct NewMapMenu {
  std::function<std::string(const std::string& key, const TrParams& vars)> t;
  /** shows a page (an overlay) in the menu's place */
  std::function<void(const dom::El& page)> show;
  /** the menu again */
  std::function<void()> back;
  /** the game is loaded anew (default: the page is reloaded) */
  std::function<void()> reload;
  /** the game's version (into a shared map's patch) */
  std::string game;
};

/** The menu's section "My maps": its heading and cards. */
dom::El newMapSection(NewMapMenu m);
/** The page "New map". */
void showNewMapSheet(NewMapMenu m);
/** The page of one map. */
void showNewMapPage(NewMapMenu m, const std::string& id);
/** "Open a map file": a file picked, the map in it kept and played.  (`done`: what came of it – '' the map was opened.) */
void openNewMapFile(NewMapMenu m, std::function<void(const std::string& message)> done = nullptr);

}  // namespace fs
