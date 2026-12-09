// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The city buses' lines changed by patches (docs/EDITOR.md 3.3, 5.8 "Rails, stops, lines" – 2.5.0, lane z).
 *
 * buslines.json.gz names the roads a line drives by their numbers in the map's build (world/buslines.h); a patch
 * cannot: it says where a line calls, and the game routes it over the roads it has – the map's and those patches
 * made (`BusRouter`, world/busroute.h).  `applyBusLines` makes the file anew from the map's own and every operation of
 * kind `busline` in use, and marks them in the set's report:
 *
 *   busline add  {"op":"add","k":"busline","id":"4","v":{"ref":"B1","colour":"#0069b4","calls":[[x,z,"name"],…],
 *                 "tt":[[from,to,every],…]}}
 *                 a new line over the places it calls at, in order (two at least) – each a bus stop place within 30 m
 *                 where there is one (its number in the line's stops), routed over the roads; `tt` a headway
 *                 timetable per day type (Monday–Friday, Saturday, Sunday: the first and last departure in seconds
 *                 after midnight, every n minutes – 0: none that day), its buses come by it (game/timedtransit)
 *          set   `calls` (re-routed: a stop taken out, one put in), `tt`, `ref`, `colour`
 *          del   the line runs no more (it keeps its place in the list: the timetables count the lines so)
 *
 * A line of the map keeps its ways until a patch gives it calls; its calls are then its stops' places.  Refs: by its
 * place in buslines.json.gz (`n`, on the build the patch was made on), by the patch that made it (`p`), else by
 * `name` (its ref) and `code` (where it goes).
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "patch/apply.h"
#include "patch/transit.h"
#include "world/routegraph.h"
#include "world/types.h"

namespace fs::patch {

/** 'busline' */
bool busKind(const std::string& k);

/** A line's way over the roads: the ways (road * 2 + direction) in order, and for each call the way it is on (index into `ways`), the metres along that way and the metres from the first call. */
struct BusRoute {
  std::vector<int32_t> ways;
  std::vector<int> k;
  std::vector<double> m;
  std::vector<double> metres;
};
/** Routes a line over its calls (none: no way). */
using BusRouter = std::function<std::optional<BusRoute>(const std::vector<LineCall>& calls)>;

/** Where a call lies on the roads: the road (its number), the metres from its junction a, its length. */
struct RoadSpotAt {
  int edge = -1;
  double s = 0;
  double len = 0;
};
/**
 * A line over places on the roads, on the route planner's network: each place on one of its road's two ways (that
 * may be driven), chosen so that the whole is shortest – between two places the quickest way (routegraph `quickest`).
 * None: a place on no road, or no way between two.
 */
std::optional<BusRoute> routeOverWays(const RouteGraph& g, const std::vector<RoadSpotAt>& at);

/** The map's own (null: none). */
struct BusBase {
  std::shared_ptr<const BusLinesJson> lines;
  /** the stop places as they are now (the patches' among them): the calls are matched to them */
  std::shared_ptr<const StopsJson> stops;
  bool operator==(const BusBase&) const = default;
};

struct BusResult {
  /** the file as the patches have it (the map's own where nothing is edited) */
  std::shared_ptr<const BusLinesJson> lines;
  /** what each line is for a patch: "n:<its place in the map's file>" or "p:<patch>:<op>" */
  std::vector<std::string> ids;
  /** where each line calls (its stops' places, in order) */
  std::vector<std::vector<LineCall>> calls;
  /** each line's headway timetable, where a patch gave it one (empty: none) */
  std::vector<std::vector<Headway>> headways;
  /** for a line with a headway: the metres of each call from the first, and the stop place of each (-1: none) */
  std::vector<std::vector<double>> metres;
  std::vector<std::vector<int>> places;
  /** lines a patch made or re-routed that have no way over the roads (their number) */
  std::vector<int> broken;
  /** lines taken away (their number: they keep their place, with no ways) */
  std::vector<int> gone;
  bool edited = false;
};

/** The file as the operations of the set change it – each operation of kind `busline` marked in the set's report. */
BusResult applyBusLines(PatchSet& set, const BusBase& base, const BusRouter& route);

/** The stop place nearest a call within `reach` m that buses call at (-1: none). */
int busPlaceNear(const StopsJson& stops, double x, double z, double reach = 30);

/** Follows a set: the result made anew when the operations, the base or `routeKey()` (what the router routes on) changed. */
class BusEdits {
 public:
  BusBase base;
  BusRouter router;
  std::function<std::string()> routeKey;
  BusResult result;
  uint64_t version = 0;
  bool sync(PatchSet& set);
  static std::string fingerprint(const PatchSet& set);

 private:
  std::string seen_;
  BusBase seenBase_;
  bool made_ = false;
};

/** a line of the result as a patch names it */
Ref busLineRef(const BusResult& r, int line);
/** the line a ref names (-1: none) */
int findBusLine(const BusResult& r, const Ref& ref);

/**
 * The buses' timetables with the headway lines of the result in them (game/timedtransit brings their buses): one
 * pattern each – 5.5 m/s between the stops, 20 s at each (`headwayTimes`).  A timetable without buses gets them.
 */
void addBusHeadways(TimetableJson& tt, const BusResult& r);

}  // namespace fs::patch
