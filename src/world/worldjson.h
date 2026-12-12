// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Direct streaming JSON codecs (`fromJson` / `toJson`) for every serialized map schema
 * struct declared in `world/types.h` and `world/xsection.h`.
 *
 * Pipeline role & callers (23 source files + 27 tests):
 * - Powers `MapLoader::readJson` (`world/loader.h`), `MapSource::buildSyntheticMapJson`
 *   (`world/mapsource.cpp`), bus-line loading (`world/buslines.cpp`), editor baking and road/
 *   signal tools (`editor/bake.cpp`, `editor/tools/`), patch appliers (`patch/`), and CLI
 *   tools (`tools/dev/maptool.cpp`, `patchtool.cpp`, `world_dump.cpp`, `world_jsonbench.cpp`).
 *
 * Performance invariant:
 * - Parses straight from UTF-8 `std::string_view` into C++ structs via `JsonReader`
 *   (`platform/json.h`) without allocating an intermediate generic DOM tree, critical because
 *   4 km `w/<cx>_<cz>.json.gz` chunks are megabytes of numbers decoded during live gameplay.
 */
#pragma once

#include <string_view>

#include "platform/json.h"
#include "world/types.h"

namespace fs {

FS_JSON_DECLARE(GridBits)
FS_JSON_DECLARE(RoadSideJson)
FS_JSON_DECLARE(YardJson)
FS_JSON_DECLARE(RailJson)
FS_JSON_DECLARE(StopsJson)
FS_JSON_DECLARE(RunwayJson)
FS_JSON_DECLARE(TaxiwayJson)
FS_JSON_DECLARE(ApronJson)
FS_JSON_DECLARE(AirfieldJson)
FS_JSON_DECLARE(AirJson)
FS_JSON_DECLARE(LineJson)
FS_JSON_DECLARE(LinesJson)
FS_JSON_DECLARE(BusLineJson)
FS_JSON_DECLARE(BusLinesJson)
FS_JSON_DECLARE(TimetableFeedJson)
FS_JSON_DECLARE(TimetablePatternJson)
FS_JSON_DECLARE(TimetableLineJson)
FS_JSON_DECLARE(TimetableBusPatternJson)
FS_JSON_DECLARE(TimetableBusLineJson)
FS_JSON_DECLARE(TimetableBusJson)
FS_JSON_DECLARE(TimetableJson)
FS_JSON_DECLARE(EdgeCrossingJson)
FS_JSON_DECLARE(CrossingJson)
FS_JSON_DECLARE(EdgeJson)
FS_JSON_DECLARE(ArmJson)
FS_JSON_DECLARE(NodeJson)
FS_JSON_DECLARE(SignalPhaseJson)
FS_JSON_DECLARE(SignalControllerJson)
FS_JSON_DECLARE(PlaceJson)
FS_JSON_DECLARE(SpawnJson)
FS_JSON_DECLARE(WorldMetaJson)
FS_JSON_DECLARE(MapPatchJson)
FS_JSON_DECLARE(WorldJson)
FS_JSON_DECLARE(WorldChunkJson)
FS_JSON_DECLARE(MapIndexJson)

/** rails.json.gz: `{ rails: RailJson[] }` */
struct RailsFileJson {
  std::vector<RailJson> rails;
};
FS_JSON_DECLARE(RailsFileJson)

/** `map/world.json`, a chunk of the road network (`w/<key>.json.gz`), the index of a map in pieces (`map.json`): false when the text is not JSON. */
bool parseWorldJson(std::string_view text, WorldJson& out);
bool parseWorldChunkJson(std::string_view text, WorldChunkJson& out);
bool parseMapIndexJson(std::string_view text, MapIndexJson& out);

}  // namespace fs
