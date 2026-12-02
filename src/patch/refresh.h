// SPDX-License-Identifier: AGPL-3.0-only
/**
 * A patch brought up to a newer build of its map, and several patches made one (docs/EDITOR.md 3.2
 * rule 1, 3.4, 3.6; lane C, S5):
 *
 *  - refresh: a patch names its targets by their numbers in the build it was made on, by their source
 *    ids and by where they are.  On another build the numbers mean nothing and the applier finds the
 *    targets the slow way.  `resolvedHook` is told what each operation's target turned out to be; with
 *    that, `refreshRefs` writes the refs anew – the numbers and ids of this build – and names this build
 *    as the patch's base, so that it applies by the quick way again and survives the *next* rebuild
 *    with fresh anchors.  A target that was not found keeps the ref it has.
 *  - merge: the operations of several patches in the order given, compacted, under a new id; what each
 *    one made keeps a name of its own ("m1-a3"), and whoever refers to it – in any of them – follows.
 */
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "patch/format.h"

namespace fs::patch {

/**
 * Told by the applier for every operation whose target it found on the map it is applied to: `now` is
 * that thing's ref as this map has it.  Null: nobody listens.  (Whoever sets it takes it away again.)
 */
std::function<void(const PatchDoc& doc, size_t op, const Ref& now)>& resolvedHook();

/**
 * The refs of a patch written anew: the target of operation `first` is `second`.  Things a patch made are
 * named by the patch and stay as they are.  The patch then names (region, generated, patched) as its one
 * base.  Returns how many refs are other than they were.
 */
int refreshRefs(PatchDoc& doc, const std::vector<std::pair<size_t, Ref>>& found, const std::string& region, const std::string& generated, const std::string& patched);

/**
 * Several patches as one, in the order given: a new id, `merged` names the old ones, the titles joined
 * unless one is given, authors and bases and sources joined, the operations compacted.  `notes`: what there
 * is to say (two licences).  Null: none were given.
 */
std::shared_ptr<PatchDoc> mergePatches(const std::vector<std::shared_ptr<const PatchDoc>>& docs, const std::string& title = "", std::vector<std::string>* notes = nullptr);

}  // namespace fs::patch
