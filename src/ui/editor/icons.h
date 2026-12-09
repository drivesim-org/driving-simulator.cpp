// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world editor's icons (docs/EDITOR.md 5.1): small line drawings of the editor's own, as
 * SVG in the page – a cross, two bent arrows, an eye above a ground plane …  Letters and
 * symbols of the fonts are not used for buttons: they look different on every device (or are
 * missing), and several read like letters.  Every button with an icon also has a title.
 */
#pragma once

#include <functional>
#include <string>

#include "platform/dom.h"

namespace fs::ed {

/**
 * An icon by its name: 'close' | 'undo' | 'redo' | 'viewTop' | 'viewSide' | 'add' | 'layers' | 'changes' | 'more' | 'select' | 'list' |
 * 'patches' | 'move' | 'duplicate' | 'delete' | 'download' | 'upload' | 'import' | 'edit' | 'goto' | 'rename' |
 * 'back' | 'left' | 'right' | 'signal' | 'area' | 'route' | 'note' | 'measure' | 'aerial' | 'snap' | 'fuel' | 'play' | 'pause' | 'up' | 'down' | 'check' | 'tickOff' | 'tickOn' | 'parking' | 'path' | 'brush' (lane B, R4) | 'share' (2.5)
 * (a name that is none: an empty box).  A `<span class="ed-icon">` holding the drawing.
 */
dom::El icon(const std::string& name);
/** the drawing itself: the inside of an `<svg viewBox="0 0 24 24">` ('' for a name that is none) */
const char* iconPath(const std::string& name);

/**
 * A button of the editor (class `ed-btn` and `cls`): an icon ('' none), words beside it ('' none), and what it does
 * said as its title – and, where it has no words, as its name for a screen reader.
 */
dom::El iconButton(const std::string& cls, const std::string& iconName, const std::string& words, const std::string& title, std::function<void()> run);

}  // namespace fs::ed
