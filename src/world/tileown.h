// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Tile Format v3 (`TILE_V3 = 3`) per-triangle ownership metadata (`<layer>_own` sections).
 *
 * Pipeline role & callers:
 * - Part of the map-editor surgical masking / tile-rebuilding architecture (G6, docs/EDITOR.md 7.3).
 * - Produced by `worldgen/meshacc.h` (`OwnerScope`) while `worldgen/roadmesh.cpp` and building
 *   generators emit triangles; read and filtered during partial tile edits via `keptRuns()`.
 * - Backward-compatible by design: every `FSB1` reader looks up sections by name and ignores
 *   unknown `<layer>_own` sections, and `ownerRuns()` returns empty (gracefully degrading to
 *   tile v2 behavior) if the run lengths do not sum to exact triangle count `idx.size() / 3`.
 *
 * Binary wire layout (`<layer>_own` section, `SectionType::U32`):
 * - Why RLE instead of per-triangle IDs: a 500 m tile holds ~10^5 triangles emitted
 *   contiguously per road/junction/building (~10^3 owners), so RLE compresses ownership > 50x.
 * - Narrow layers (`ground`, `mark`, `struct`): 2 `u32` words per run `[owner, triCount]`:
 *   - `owner == 0`: unowned / terrain skirt / non-attributable geometry.
 *   - Odd `owner = 1 + 2 * edgeId`: road edge `edgeId` (parity bit 0 = 1).
 *   - Non-zero even `owner = 2 + 2 * nodeId`: junction node `nodeId` (parity bit 0 = 0).
 * - Wide layers (`bldg`, `fdet`, where `ownWide(layer) == true`): 3 `u32` words per run
 *   `[uint32(owner >> 32), uint32(owner & 0xFFFFFFFF), triCount]`, preserving 64-bit OSM
 *   way/relation IDs from `observed-buildings.json`.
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

/** Encode a road edge ID into an odd non-zero ownership tag (`1 + 2 * edge`). */
inline uint64_t roadOwner(int64_t edge) { return 1 + 2 * static_cast<uint64_t>(edge); }
/** Encode a junction node ID into an even non-zero ownership tag (`2 + 2 * node`). */
inline uint64_t junctionOwner(int64_t node) { return 2 + 2 * static_cast<uint64_t>(node); }
/** Decode an ownership tag back to a road edge ID (or `-1` if unowned or junction). */
inline int64_t ownerRoad(uint64_t owner) { return owner != 0 && (owner & 1) ? static_cast<int64_t>((owner - 1) / 2) : -1; }
/** Decode an ownership tag back to a junction node ID (or `-1` if unowned or road). */
inline int64_t ownerJunction(uint64_t owner) { return owner != 0 && !(owner & 1) ? static_cast<int64_t>((owner - 2) / 2) : -1; }

/** One contiguous RLE run of `count` triangles belonging to `owner` (0 = unowned). */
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
