// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (lane nm – docs/EDITOR.md 7.3 G2): a new map shared, opened, sent, taken away (the map itself: world/newmap.h).
 *
 * A new map goes to another player as **one patch file**: all that was built on it – the patches kept on the device
 * under its region (`new:<id>`, those switched on, in their order) and the work in progress – merged into one patch
 * (`patch::mergePatches`), whose document carries the map in a member of its own:
 *
 *   { "fspatch": 1, "id": "map-<the map's 16 letters>", "title": "<its name>", "base": [{"region": "new:<id>", …}],
 *     "map": {"id", "name", "size", "ground", "cover", "seed", "start": [x, z, yaw], "created"}, "ops": [ … ] }
 *
 * A game that does not know new maps keeps `map` as an unknown member and sees a patch of a map it has not got.
 * The id is the map's, so the server takes a later sending as a new revision of the same patch (3.7).  Opened
 * (`importNewMap`), the map is put into the device's list (one of the same id replaced) and the patch into the store
 * under the map's region – the map is the same in every game: its ground comes from its seed.
 */
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "patch/format.h"
#include "patch/store.h"
#include "patch/store_upload.h"
#include "world/newmap.h"

namespace fs::ed {

/** the id of the patch a map is shared as ("map-" and the map's 16 letters) */
std::string newMapShareId(const NewMapSpec& m);
/**
 * The map and all that was built on it as one patch: the stored patches of its region that are switched on, in the
 * order they were made, then `session` (the work in progress, if any) – merged.  Never null.
 */
std::shared_ptr<patch::PatchDoc> newMapShare(const NewMapSpec& m, const patch::PatchStore& store, std::shared_ptr<const patch::PatchDoc> session, const std::string& game);
/** The map a patch carries (none: it is an ordinary patch). */
std::optional<NewMapSpec> newMapOf(const patch::PatchDoc& doc);
/** The name its file is saved under ("fahrsim-map-<name>.fspatch(.json)"). */
std::string newMapFileName(const NewMapSpec& m, const patch::PatchDoc& doc);
/** The file of a shared map (as `patch::patchFile`). */
Bytes newMapFile(const NewMapSpec& m, const patch::PatchDoc& doc);
/**
 * A shared map opened from its file: the map into the device's list, its patch into the store (switched on).  The map's
 * id; '' and `why` ('not-map': a patch, but of no new map; 'not-patch': no patch at all; 'full': it could not be kept).
 */
std::string importNewMap(const Bytes& file, patch::PatchStore& store, std::string* why = nullptr);
/**
 * (2.6 lane x) Another player's shared map merged into this one: this map grows to the box round both (`mergeNewMaps`)
 * and keeps its id, name and start; the other's patch is kept under this map's region (its base made this map's, its
 * id "merged-<the other's>": opened again, it replaces itself).  The map as it is now; none and `why` ('not-map',
 * 'not-patch', 'same': it is this map, 'full').
 */
std::optional<NewMapSpec> mergeNewMapFile(const NewMapSpec& into, const Bytes& file, patch::PatchStore& store, std::string* why = nullptr);

/** A map taken away: from the list, with its patches and its work in progress. */
void removeNewMapAll(const std::string& id, patch::PatchStore& store);
/** The shared map sent to a server as a patch (3.7: the server is asked first whether it takes patches). */
Task<patch::PatchSent> sendNewMap(std::shared_ptr<const patch::PatchDoc> doc, std::string region, std::string server, std::string token, patch::PatchFetch fetch = nullptr);

}  // namespace fs::ed
