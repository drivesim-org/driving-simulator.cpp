// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4 (N6, docs/EDITOR.md 3.5 "Pipeline export"; `patchtool to-observed`): a patch as the facts lists of the map's
 * build (the original's tools/mapgen/observed-*.json – what was seen on site, read by every later build of the map), so
 * that an edit survives a full rebuild without being applied as a patch:
 *
 *   observed-roads.json      `ways.<OSM way>.tags` – the attributes of roads in OpenStreetMap's keys (name, ref,
 *                            maxspeed, zone:maxspeed, lanes, width, access, motor_vehicle, hgv, bus, bicycle, foot,
 *                            lit); `nodes.<OSM node>` – a junction moved ([dx, dz]); `newWays` – (N6, rails) new
 *                            tracks (railway=tram|light_rail|rail, electrified), their ends joined to the railways
 *                            they meet (`connect`: the switches)
 *   observed-buildings.json  `add` – new houses and houses of the map changed (their whole outline, height, roof,
 *                            colours, materials); `removeAt` – the map's houses changed or taken away, by a place in
 *                            their outline (the tiles do not know the models' identifiers – docs/EDITOR.md G6)
 *   observed-facades.json    the walls of the houses added with their windows, doors, shop fronts and balconies, as
 *                            the editor lays them out (`wallLayout`) – keyed by the `add`'s id
 *   observed-trees.json      the trees put in
 *   observed-terrain.json    the changes of the ground's heights: per changed rectangle of a tile's grid its first
 *                            point in world metres, the points' spacing, columns and rows and the change of each
 *                            point in centimetres (new: the original's tools/mapgen/observedterrain.ts reads it)
 *
 * What the lists cannot say stays a patch and is listed in `left` with the reason: the network's structure (roads
 * made, cut, moved, taken away – the build makes ways from OpenStreetMap), attributes a way does not carry in one tag
 * for both directions, signs, objects, parked cars, signals, cross-sections, areas' rules, trees taken away, game
 * content, the map's tracks changed or taken away (the tracks' files do not know their OpenStreetMap ways), tracks on
 * a bridge of their own, stops and lines (the build reads them from OpenStreetMap's data directly).
 */
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "platform/json.h"
#include "patch/format.h"
#include "world/loader.h"
#include "world/tilefmt.h"

namespace fs::ed {

struct ObservedFiles {
  /** the lists by their file names ("observed-roads.json" …) – only those that have something */
  std::vector<std::pair<std::string, Json>> files;
  /** how many operations went into them */
  size_t exported = 0;
  /** the operations that did not (or only in part): "op <i> <what>: <why>" */
  std::vector<std::string> left;
  const Json* file(const std::string& name) const {
    for (const auto& f : files)
      if (f.first == name) return &f.second;
    return nullptr;
  }
};

/** What the export needs to know of the map: its tiles' grid, and a tile's header (the grid of its heights) – none: not known. */
struct ObservedMap {
  TileGrid grid;
  std::function<std::optional<TileHeader>(const std::string& key)> header;
};

/** The patch's operations as the facts lists of the map's build. */
ObservedFiles toObserved(const patch::PatchDoc& doc, const ObservedMap& map);

/** A list merged into the one a file already has (`ways`, `nodes`: member by member; lists: appended, an entry of the same id replaced). */
Json mergeObserved(const std::string& name, const Json& had, const Json& add);

}  // namespace fs::ed
