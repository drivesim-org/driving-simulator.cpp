// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/roadside.ts @ v1.7.7 (+17)
/**
 * @file roadside.h
 * @brief Roadside kerbed planting boxes, verge trees, and parking-strip tree bulbs.
 *
 * Provides the runtime-regenerated subset of offline `tools/mapgen/roadside.ts` needed whenever
 * roads are rebuilt in the world editor (`editor/tools/roadregen.cpp`,
 * `editor/tools/streetthings.cpp`) or when `worldgen/streetpaint.cpp` builds kerb build-outs:
 * - `kerbedBox`: reusable kerbed bed primitive (`Layer::ground` granite kerb sides + top fill).
 * - `vergeTreesOf`: periodic young trees planted down the centerline of wide grassy verges (`vt`).
 * - `treeBulbsOf`: kerbed tree-bulb beds and full-height street trees replacing periodic bays in
 *   parking strips (`pt`).
 */
#pragma once

#include "world/world.h"
#include "worldgen/meshacc.h"

namespace fs::gen {

/**
 * Emits a kerbed rectangular prism along edge `e` spanning stations `[s0, s1]` and lateral
 * distances `[o0, o1]` on `side` (`+1` left, `-1` right), rising height `h` above `World::edgeY`
 * with `GM_KERB` vertical face/end-caps and `top` ground material across its deck.
 */
void kerbedBox(World& world, TileSet& ts, const Edge& e, int side, double s0, double s1, double o0, double o1, double h, int top);

// --- 2.6 lane n --- (per-edge verge trees and parking-strip tree bulbs for runtime editor rebuilds)
/**
 * Plants young trees (`5..7 m`, kind `3`, quantized to `0.1 m`) every `10 m` along the midline of
 * each side's verge when `RoadSideJson::vt` is enabled and verge width is `>= 0.8 m`, skipping
 * positions that overlap a junction or another road via `World::surfaceAt`. Returns tree count.
 */
int vergeTreesOf(World& world, TileSet& ts, const Edge& e);
/**
 * Emits kerbed `GM_VERGE` tree bulbs (omitted on `PARK_ON_KERB`) and full-size street trees
 * (`8..13 m`, kind `0`) into `ts` for every bay marked `Bay::tree` in `sideParking(e, side)` when
 * `RoadSideJson::pt > 0`. Returns tree-bulb count.
 */
int treeBulbsOf(World& world, TileSet& ts, const Edge& e);
// --- lane n: end ---

}  // namespace fs::gen
