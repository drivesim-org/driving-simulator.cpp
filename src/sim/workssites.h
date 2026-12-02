// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2 (not in 1.7.7; the world editor, docs/EDITOR.md 5.7): a road-works site at an exact place of a
 * road.  The game's own work zones come by the day and by chance (sim/roadevents.h worksOn); a
 * patch may put one where its author wants it – for good, every day.  Whoever knows the patches
 * sets `fixedWorksHook`; RoadEvents asks it for every road that comes and makes that zone in place
 * of the day's own.
 *
 * (In a header of its own: sim/roadevents.h is read by nearly everything of the game.)
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>

namespace fs {

struct Edge;
struct WorkZone;
class LaneGraph;

/** A site on a road: the station of its middle (m from junction a), its length, and the side (1: the lanes a → b, -1: those b → a). */
struct FixedWorks {
  double s = 0;
  double len = 30;
  int side = 1;
};

/** Asked for every road that comes into the world: the site a patch puts on it (none: the day's own chance).  Null: nobody says. */
std::function<std::optional<FixedWorks>(const Edge& e)>& fixedWorksHook();

/**
 * The work zone of a site – how the traffic passes is chosen as worksOn chooses it (a light or signs where one
 * lane each way remains, a closed lane where a direction has two); its place is the site's, moved only as far as
 * the road's ends and its length ask.  Null: the road cannot have one (a bridge, a tunnel, a roundabout, a road
 * with one lane only, too short, a crossing for people in it).
 */
std::shared_ptr<WorkZone> worksAt(Edge& e, const LaneGraph& lanes, const FixedWorks& site);

/** A site for a place beside a road's middle: the station nearest to it and the side it lies on (none: further than `within` metres from the road's line). */
std::optional<FixedWorks> worksSiteOn(const Edge& e, double x, double z, double len, double within = 12);

}  // namespace fs
