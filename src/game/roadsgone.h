// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2 (the world editor): the game's own keepers of roads, lanes and paths through junctions – the vehicle
 * that drives itself, the navigation, the way the HUD draws, the roads the navigation allows, the goal of a
 * placing – follow the road network as it is changed (world/goneroads.h; the lanes, the traffic and the rule
 * monitor follow by sim/follow.h).
 */
#pragma once

namespace fs {

class Game;

/** Hangs the game into its map's listeners (after `followMap`: the lanes are made anew before the navigation looks for its way again). */
void followRoadsGone(Game& g);

}  // namespace fs
