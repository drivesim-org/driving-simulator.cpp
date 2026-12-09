// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tools/mapgen/roadside.ts @ v1.7.7 (+17)
/**
 * What stands along a street beyond its kerb and in its parking strips (see the original for the
 * whole of it).  In the game so far: the kerbed box – a bed on the road with kerb stones round it –
 * that the build-outs (worldgen/streetpaint) and the tree bulbs are made of.
 */
#pragma once

#include "world/world.h"
#include "worldgen/meshacc.h"

namespace fs::gen {

/** A box on the road: stations s0..s1, offsets o0..o1 (o0 the lanes' side), `h` high, its sides kerb stones. */
void kerbedBox(World& world, TileSet& ts, const Edge& e, int side, double s0, double s1, double o0, double o1, double h, int top);

// --- 2.6 lane n --- (the trees of a road's verges and the tree bulbs of its parking strips: tools/mapgen/roadside.ts
// addFrontage's verge trees and addTreeBulbs, one road at a time – for a road made anew in the game)
/**
 * The young trees of the verges of a road (`vt` of a side with a verge at least 0.8 m wide): one every 10 m in the
 * verge's middle, not where another road or a junction lies – into the trees of `ts`.  Returns how many.
 */
int vergeTreesOf(World& world, TileSet& ts, const Edge& e);
/**
 * The tree bulbs of a road's parking strips (`pt`: one in place of a bay every so many metres): the kerbed bed on
 * the road (ground of `ts`) and its tree (trees of `ts`).  Returns how many.
 */
int treeBulbsOf(World& world, TileSet& ts, const Edge& e);
// --- lane n: end ---

}  // namespace fs::gen
