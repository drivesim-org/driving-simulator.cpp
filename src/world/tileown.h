// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.x (maps lane – G6, docs/EDITOR.md 7.3 "G6 – tile format v3"): who owns the triangles of a tile.
 *
 * A tile of v3 has, beside what v2 has, per mesh layer `ground`, `mark`, `struct` a section `<layer>_own`: runs
 * (owner, triangles) over the layer's triangles in the order of its index – u32 pairs.  `owner` 0 is nobody (terrain
 * skirts, what the build cannot say), 1 + 2·edge a road, 2 + 2·node a junction (the numbers of the map's network);
 * `bldg_own` (and `fdet_own`) runs (id high 32 bits, id low 32 bits, triangles) – the building's id is the pipeline's
 * (the OSM way or relation of observed-buildings.json), beyond 32 bits.  Runs, not a number per triangle: a tile has
 * ~10⁵ triangles and ~10³ owners.
 *
 * A reader that does not know the sections passes them by (1.7.7's ts:src/world/tilefmt.ts and every 2.x reader read
 * a tile's sections by name; neither looks at the header's `v`), so a tile with them opens everywhere – tile_v3_test
 * shows it.  Runs whose triangles do not add up to the layer's are none: the layer is then a v2 layer.
 *
 * What is built of G6 so far (2.6.x): this record, read and written; the generators' owners (worldgen/meshacc.h
 * `OwnerScope`, RoadMesher round each road and junction).  Not yet: fs_bake writing it, the exact masks – 7.3.
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "world/tilefmt.h"

namespace fs {

/** the header's `v` of a tile with owner runs */
inline constexpr int TILE_V3 = 3;

inline uint64_t roadOwner(int64_t edge) { return 1 + 2 * static_cast<uint64_t>(edge); }
inline uint64_t junctionOwner(int64_t node) { return 2 + 2 * static_cast<uint64_t>(node); }
/** the road (or -1) and the junction (or -1) an owner names */
inline int64_t ownerRoad(uint64_t owner) { return owner != 0 && (owner & 1) ? static_cast<int64_t>((owner - 1) / 2) : -1; }
inline int64_t ownerJunction(uint64_t owner) { return owner != 0 && !(owner & 1) ? static_cast<int64_t>((owner - 2) / 2) : -1; }

struct OwnerRun {
  uint64_t owner = 0;
  uint32_t count = 0;
  bool operator==(const OwnerRun&) const = default;
};

/** the section of a layer's runs ("ground" → "ground_own") */
std::string ownSection(std::string_view layer);
/** buildings' layers name ids beyond 32 bits: three numbers a run */
bool ownWide(std::string_view layer);

/** The runs of one owner per triangle (consecutive equal owners joined). */
std::vector<OwnerRun> runsOf(const std::vector<uint64_t>& perTriangle);
/** … and back. */
std::vector<uint64_t> perTriangle(const std::vector<OwnerRun>& runs);
/** The runs as a section (u32). */
SectionArray ownerSection(const std::vector<OwnerRun>& runs, bool wide);

/**
 * The runs of a layer of a tile that was read – empty when it has none, or when they do not add up to the triangles
 * of the layer's index (`<layer>_idx`): then the layer is as v2 has it.
 */
std::vector<OwnerRun> ownerRuns(UnpackedTile& tile, std::string_view layer);

/**
 * The owners of the triangles a mask keeps: `kept` – for each triangle of the layer, whether it stays (in order).
 * (A layer masked keeps its triangles' order: maskedIndex.)
 */
std::vector<OwnerRun> keptRuns(const std::vector<OwnerRun>& runs, const std::vector<bool>& kept);

}  // namespace fs
