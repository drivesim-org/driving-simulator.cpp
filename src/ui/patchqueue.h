// SPDX-License-Identifier: AGPL-3.0-only
/**
 * G4 (docs/EDITOR.md 3.7, 7.3): the review queue of the world editor's patches, in the game's admin
 * panel (ui/netpanels.h "Admin" → "Patches sent by players").  Tabs by the server's state – waiting,
 * accepted, rejected, part of the map –, and per patch: who sent it, where, how many changes, the
 * admin's note; **Look on the map** (the game goes into the editor where the patch acts, the patch
 * applied as a copy of the queue, with the applier's report – OnlineHost::reviewPatch), the report the
 * admin's tools stored on the server, **Download**, **Accept** / **Reject** with a note to the player,
 * **Part of the map now** once the official map has taken it, **Delete**; and **Merge the chosen**:
 * several accepted patches as one file for `patchtool apply` (docs/EDITOR.md 3.6).
 *
 * Plain DOM in the look of the other server panels (big buttons, nothing needs a keyboard but the note).
 */
#pragma once

#include <functional>

namespace fs::net {

class Online;

void showPatchQueue(Online& on, std::function<void()> back);

}  // namespace fs::net
