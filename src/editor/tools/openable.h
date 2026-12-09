// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Things that open, in the editor (2.6, lane g – docs/EDITOR.md 5.8.2; the record: TileObject::op, world/tilefmt.h):
 * a thing drawn with a model – a door fixed to a wall, a gate, a barrier – is said to open: how (it swings round a
 * hinge at its left or right edge, slides aside, lifts like a barrier's arm, goes up), how far, in what time, and
 * whether it is open when the game starts.  In the game a tap on it (or the key ".") opens and shuts it
 * (game/openables.h).  One step each.
 */
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/pick.h"
#include "world/tilefmt.h"

namespace fs::ed {

/** Can the thing be made to open (an object drawn with a model; a garage opens by itself)? */
bool canOpen(const Thing& t);
/** How it opens (none: it does not). */
std::optional<ObjectOpens> opensOf(const Thing& t);
/** The ways offered, in their order: 'left' | 'right' (a door hinged at that edge) | 'slide' | 'lift' (a barrier) | 'up'. */
const std::vector<std::string>& openWays();
/** Which of the ways a record is ('' none of them: made elsewhere). */
std::string openWay(const ObjectOpens& op);
/** A way for this thing: the hinge and the axis from its model's bounds, the usual angle or distance and time. */
ObjectOpens openPreset(const Thing& t, const std::string& way);
/** The selected thing opens so – or (none) does not open any more.  False: nothing changes. */
bool setOpens(Editor& ed, const std::optional<ObjectOpens>& op);

}  // namespace fs::ed
