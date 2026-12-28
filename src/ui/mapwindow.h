// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/mapwindow.ts @ v1.7.7
/**
 * The windows on the big map (the panel for planning a drive, the small
 * windows of a stop or a vehicle): as large as what is in them, without
 * scrollbars to be seen (they still scroll when taller than the screen), and
 * the player can make them smaller – fold one up to its title with the
 * button beside it, or drag the grip at its lower corner (a finger or the
 * mouse; a double tap on the grip gives it its own size back).
 *
 * Their looks are in maps.css (web/css, linked by the page).
 */
#pragma once

#include <functional>
#include <string>

#include "platform/dom.h"

namespace fs {

/** A button in the window's title row that folds it up to that row, and unfolds it again. */
dom::El foldButton(const dom::El& panel, const dom::El& head, std::function<std::string(bool folded)> label);

/** A button in the window's title row that expands the window to full screen and restores it. */
dom::El expandButton(const dom::El& panel, const dom::El& head,
                     std::function<std::string(bool expanded)> label,
                     std::function<void(bool expanded)> onToggle = nullptr);

/** the least a window can be made (px) */
struct GripMin {
  double w = 220;
  double h = 96;
};

/**
 * A grip at the lower corner of a window (one that lies in a box of its own,
 * at the top and the start of it): dragging it makes the window narrower or
 * lower than what is in it needs.  Returns what takes it away again.
 */
std::function<void()> addGrip(const dom::El& panel, const std::string& label, GripMin min = {});

/**
 * 3.3.3: Make a floating map window draggable by its header bar (both normal and folded/minimized
 * states; disabled while full-screen expanded). Ignores clicks on interactive header controls,
 * clamps inside `bounds`, optionally persists normalized position under `persistKey`, and resets
 * back to docked position on header double-tap.
 */
void makeWindowDraggable(const dom::El& panel, const dom::El& handle, const dom::El& bounds,
                         const std::string& persistKey = "", bool showGrip = true);

/**
 * 3.3.6 (GitHub issue #17): the same controls for every floating window of the big map in one call: a fold-up
 * button, a full-screen button and dragging by the title row.  `head` is the title row; the buttons go before its
 * close button (or at its end).  The window folds up to that row and fills the map when expanded.
 */
void addWindowControls(const dom::El& panel, const dom::El& head, const dom::El& bounds, const std::string& persistKey,
                       const std::string& foldLabel, const std::string& unfoldLabel,
                       const std::string& expandLabel, const std::string& restoreLabel);

/** Re-clamp a moved floating window inside `bounds` (after resize, fold/unfold, or tab changes). */
void clampMovedWindow(const dom::El& panel, const dom::El& bounds);

/** Return a moved floating window to its default docked layout and clear its saved position. */
void resetMovedWindow(const dom::El& panel, const std::string& persistKey = "");

}  // namespace fs
