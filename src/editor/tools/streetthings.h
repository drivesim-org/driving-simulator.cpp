// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What stands along a road a patch changed (2.6.0, lane n; docs/EDITOR.md 5.11): the things of the tiles' lists the
 * map's build puts there from a road's record – and which, until 2.6, stayed as the map's files had them whatever the
 * record said afterwards:
 *
 *  - the street lamps of a road whose "lit" a patch switched (an edge's `f&16`, an area's rule `lit`): those of a
 *    road that is not lit any more go, a road lit now gets them (patch/worldrules.h lampPlaces – also out of town:
 *    whoever says "lit" means lamps);
 *  - the trees of its verges (`xl.vt`), of its median (`md` bit 8), of its build-outs (`bo`) and of the tree bulbs of
 *    its parking strips (`xl.pt`): the map's own that stood there go, the generators' (worldgen/roadside.h, median.h,
 *    streetpaint.h) for the road as it is now come.
 *
 * The meshes of the same things (a median's hedge, a build-out's shrub and beacon, a bulb's bed) are RoadRegen's.
 * Asked when a tile's lists are made (PatchSet::streetThings), so the game started again and the bake have them too.
 */
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "patch/apply.h"
#include "world/tilefmt.h"
#include "world/world.h"

namespace fs::ed {

struct StreetThingsStats {
  int lampsGone = 0, lampsCame = 0, treesGone = 0, treesCame = 0;
};

/** Does a road have street lamps now – lit, no bridge, no tunnel, and a street in town or made lit by a patch (`was`: its record in the map's files; null: unchanged)? */
bool streetLampsNow(const Edge& e, const EdgeJson* was);
/** Did the map's build put lamps along it (the record of the map's files)? */
bool streetLampsThen(const EdgeJson& was);

/**
 * The lamps and trees of a tile (its middle, its side) along the roads patches changed (`set.streetBase`,
 * `set.netBase`) – see the file's note.  `treeIds` as PatchSet::applyLists numbers them (what comes: ED_UNKNOWN).
 */
StreetThingsStats streetThingsIntoTile(World& w, patch::PatchSet& set, double cx, double cz, double size, std::vector<TileObject>& objects, std::vector<float>& trees,
                                       std::vector<int32_t>& treeIds);

/** The trees the generators plant along one road as it is now (x, y, z, height, kind – five numbers each). */
std::vector<double> streetTreesOf(World& w, const Edge& e);

/** What of a road decides its lamps and trees: the tiles along it are stale when it changes. */
std::string streetSignature(const Edge& e, const EdgeJson* was);

/**
 * Which tiles' lists are stale because a road's lamps or trees are not as they were when the lists were made (the
 * roads arrive after the tiles; an edit changes a road): the keys of the tiles along each such road – the caller
 * makes them anew (TileManager::retile).  As editor/tools/parking.h StripWatch.
 */
class StreetWatch {
 public:
  std::vector<std::string> stale(const World& w, const patch::PatchSet& set);

 private:
  struct Seen {
    std::string sig;
    double x0 = 0, z0 = 0, x1 = 0, z1 = 0;
  };
  std::unordered_map<int, Seen> seen_;
};

}  // namespace fs::ed
