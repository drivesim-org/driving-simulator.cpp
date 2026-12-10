// SPDX-License-Identifier: AGPL-3.0-only
/**
 * New roads, motorways, bridges and tunnels (docs/EDITOR.md 7.3 slices N1 and N2; 2.4, lane x) – what the editor
 * works out before it writes the operations (editor/tools/newroad_edit.cpp makes the steps).
 *
 *  - **A motorway** ("new autobahn") is drawn as one line: two carriageways are made of it, one each way, each on its
 *    side of the line at the distance of a motorway's median – one-way roads of the class motorway with the map's
 *    own record of such a carriageway (A 44: lanes of 3.75 m, hard strips of 1.5 m, no limit, a dual road's
 *    carriageway).  **A slip road** (`ramp`) is a one-way road of the class motorway link with one lane; where its
 *    end meets a carriageway, the carriageway is cut there and the applier makes the junction a merge (or, leaving
 *    it, a diverge – patch/netops.cpp `rolesOf`, the map build's rule).
 *  - **How a new road meets the roads it crosses** (`Crossing`): it joins them (a junction at each – the road tool of
 *    R2), passes **over** them on a bridge, or **under** them in a tunnel.  Over or under, the road's heights are
 *    first those the map's build gives a road (worldgen/elevation – tools/mapgen/elevation.ts translated: the
 *    terrain, smoothed, the junctions it meets held), then lifted (lowered) where it crosses another road so that
 *    the deck clears it as the build asks of its decks (5.4 m over a road of standing, 3.6 m over a lesser one), with
 *    ramps of a grade a road of its class can have; the stretch that stands clear of the ground becomes a bridge, the
 *    stretch under the ground a tunnel – each a road of its own (EF_BRIDGE, layer 1 / EF_TUNNEL, layer −1).
 *  - **The signs of a new junction** – translated from the map's build (tools/mapgen/signs.ts `junctionSigns`,
 *    `limitSigns`): give way / stop / priority, a roundabout's, the motorway sign at the start of a slip road onto a
 *    motorway (330.1), no entry at the far end of a one-way road, a dead end, a zone's beginning and end, a speed
 *    limit after the junction.
 */
#pragma once

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "platform/json.h"
#include "world/tilefmt.h"
#include "world/world.h"

namespace fs::ed {

/** how a new road meets the roads it crosses: "join" (a junction), "over" (a bridge), "under" (a tunnel) */
const std::vector<std::string>& crossingModes();

/** One carriageway of a motorway with `lanes` lanes the way it is drawn (the map's own: A 44). */
Json motorwayRecord(int lanes);
/** A slip road: one lane, one way, the class motorway link, 80 km/h. */
Json slipRoadRecord();
/** How far from the line drawn each carriageway's middle lies (half of it, half the median of 4 m). */
double carriagewayOffset(int lanes);

/** A line (x, z, …) moved sideways: `d` metres to its left as it is drawn (negative: to the right). */
std::vector<double> offsetLine(const std::vector<double>& xz, double d);
/** The same line the other way round. */
std::vector<double> reversedLine(const std::vector<double>& xz);
/** A line (x, z, …) with a point at least every `step` metres – its own points kept. */
std::vector<double> denseLine(const std::vector<double>& xz, double step);

/** A road a new one crosses: how far along the new one, its height there, how much of the new road it covers (half), its tier. */
struct Crossed {
  double along = 0;
  double y = 0;
  double half = 0;
  double tier = 0;
  /** (crossingsAlong) the height of the road itself there, and the layer of the one crossed */
  double own = 0;
  int layer = 0;
};

/** The roads of the world that cross road `e` (in the plan; not those that meet it at a junction), along it. */
std::vector<Crossed> crossingsAlong(const World& w, const Edge& e);
/** A road's line (x, y, z, …) with a point at least every `step` metres – its own points kept, heights between them interpolated. */
std::vector<double> denseLine3(const std::vector<double>& pts, double step);

/** The headroom a road of this tier needs under a deck (tools/mapgen/elevation.ts: deck surface to road surface). */
double headroomFor(double tier);
/** How steep the ramps of a road of this class may be (a share: 0.04 = 4 %). */
double rampGrade(int cls);

// --- 2.6.x maps lane (the flaky game_newroads_test): a road beyond a structure ramped to the structure's new height ---
/**
 * The height of the road beyond a structure `d` metres from the junction the structure moved to `want`: from `want`
 * at the junction, over `ramp` metres, to what the road has of itself – the ground (`natural`) near the junction,
 * blending into its own height (`own`) over the second half of the ramp, so that the ramp meets its own heights
 * smoothly where it ends (they differ where the road already ramps to another structure: a bridge and a tunnel
 * close together).  Beyond the ramp: `own`.
 */
double rampHeight(double want, double own, double natural, double d, double ramp);
// --- maps lane: end ---

/**
 * The heights along a line (stations `at`, heights `base`) that pass over (`over`) or under every road crossed:
 * held at the deck height over (under) its footprint, ramps of `grade` either side, never below (above) `base`.
 */
std::vector<double> gradeSeparated(const std::vector<double>& at, const std::vector<double>& base, const std::vector<Crossed>& crossed, bool over, double grade);

/** A stretch of a new road: from, to (stations) and what it is (0 a road on the ground, EF_BRIDGE, EF_TUNNEL). */
struct Stretch {
  double from = 0;
  double to = 0;
  int kind = 0;
};

/**
 * Where a line drawn over (under) the roads it crosses is a bridge (tunnel): around each road crossed, as far as the
 * deck stands a metre clear of the ground (the tube lies deep enough under it for its cover); the rest stays on the
 * ground.  Stretches shorter than 3 m, or nearer than that to an end, are not made.
 */
std::vector<Stretch> structureStretches(const std::vector<double>& at, const std::vector<double>& heights, const std::vector<double>& ground, const std::vector<Crossed>& crossed, bool over);

/** The height at station `s` of a profile (stations `at`, heights `h`). */
double heightAlong(const std::vector<double>& at, const std::vector<double>& h, double s);

// --- the signs of a junction (tools/mapgen/signs.ts, translated) ---

/**
 * A post beside `road` at station `s` for traffic moving in direction `dir` (+1 along the road's course, −1 against
 * it), on the driver's right (`side` 1) or left (−1): on the pavement just behind the kerb, or a metre beyond the
 * edge where there is none – its plates facing that traffic (signs.ts `postBeside`).
 */
SignPost postBeside(const World& w, const Edge& road, double s, int dir, const std::vector<std::string>& codes, int side = 1, double extraOut = 0);

/**
 * The posts a road authority puts up at junction `node` (signs.ts `junctionSigns`, then `limitSigns`), as the map's
 * build would – posts that stand at almost the same place facing the same way are one post (up to four plates).
 * `mine`: the roads whose own signs are put up (the new ones); on the others only the signs of who gives way to
 * whom.  `has(x, z, yaw, code)`: such a plate stands there already – then it is not put up again.
 */
std::vector<SignPost> junctionPosts(const World& w, const Node& node, const std::function<bool(const Edge&)>& mine, const std::function<bool(double x, double z, double yaw, const std::string& code)>& has);

}  // namespace fs::ed
