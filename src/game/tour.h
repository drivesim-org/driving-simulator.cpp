// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/tour.ts @ v1.7.7
/**
 * A tour of the streets: a way of about a given length, from a road back to
 * it or on to another one, that leads through as many different streets as
 * it can and along as few of them twice.
 *
 * Finding the best such way is hard (it is a cousin of the Chinese postman's
 * and the orienteering problem), so it is looked for: the tour is walked
 * street by street, at each junction turning into a street not driven yet –
 * the one from which the walk can best go on through new streets –, and when
 * there is none, driving to the nearest new street the remaining length
 * still allows.  It always keeps enough length to get to the end.  This is
 * done many times with different inclinations (and some chance), and the
 * tour with the most new street is kept.
 *
 * It works on the route graph (world/routegraph.h): no turning round, no
 * private roads, no yards and car parks, no walking-pace streets.  Motorways
 * are used to get somewhere, but are not what the tour is after.
 */
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "world/routegraph.h"

namespace fs {

/** 3.1.8: Explicit U-turn / cul-de-sac turnaround marker along a planned route. */
struct TurnaroundPoint {
  double x = 0;
  double z = 0;
  /** Unit inbound heading vector (dx, dz) pointing into the cul-de-sac tip before turning around. */
  double dirX = 0;
  double dirZ = -1;
};

/**
 * 3.3.6: A wanted mix of road types for a tour: shares of its metres along farm roads (0), main roads (1) and ordinary
 * streets (2), and where along the tour each type should lie (`place`: 0 = start .. 1 = end, negative = anywhere).
 * The tour objective punishes the distance from the wanted mix; the wishes (`TourOptions::like`) steer the walk to it.
 */
struct TourMix {
  bool on = false;
  double target[3] = {1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0};
  double place[3] = {-1.0, -1.0, -1.0};
  /** how much the mix counts against everything else (1 = default) */
  double weight = 1.0;
};

struct TourPlan {
  /** the ways to drive along, one after the other, after the one the tour starts on */
  std::vector<int> ways;
  /** its length in metres, */
  double metres = 0;
  /** of which along streets for the first time, */
  double fresh = 0;
  /** and along streets driven before (on this tour, or known already) */
  double again = 0;
  /** the new metres weighed by how welcome each street was (the wishes, see TourOptions.like) */
  double valued = 0;
  /** distinct road edges visited for the first time on this tour */
  int uniqueEdges = 0;
  /** distinct street groups / named streets covered (falls back to distinct fresh edges when streetGroup is unset) */
  int uniqueStreets = 0;
  /** fraction of total metres along fresh streets (0 .. 1) */
  double uniqueShare = 0;
  /** estimated driving time along the planned route in seconds */
  double estSeconds = 0;
  /** 3.0.3: cumulative safety/risk penalty along the route (0 = completely calm/safe) */
  double riskScore = 0;
  /** 3.0.3: count of high-risk multi-lane / major arterial crossings along the route */
  int majorCrossings = 0;
  /** 3.0.3: metres repeated along explicitly marked safe connectors (bridges/underpasses) */
  double safeRepeatMetres = 0;
  /** 3.1.8: count and world coordinates of U-turn turnarounds (e.g. dead-end / cul-de-sac visits) */
  int turnaroundCount = 0;
  std::vector<TurnaroundPoint> turnarounds;
  /** 3.3.6: metres along farm / main / ordinary roads and the mean place of each along the tour (0 .. 1, -1 = none); only with a `TourMix` */
  double mixM[3] = {0, 0, 0};
  double mixPos[3] = {-1, -1, -1};
};

struct TourOptions {
  /** roads (by edge) that are known already: driving them is nothing new */
  std::function<bool(int edge)> known = nullptr;
  /** how long to look for a better tour, in milliseconds */
  std::optional<double> budgetMs = std::nullopt;
  /** for the chance in it: the same seed gives the same tour */
  std::optional<double> seed = std::nullopt;
  /** ways the tour must not use (a motorway, a main road – as the driver wishes) */
  std::function<bool(int way)> avoid = nullptr;
  /** how welcome a road (by edge) is as a new street of the tour: 1 as any, 0 not looked for, 2 twice as welcome */
  std::function<double(int edge)> like = nullptr;
  /** planning strategy: 'balanced' | 'strict' | 'explore' | 'scenic' */
  std::string mode = "balanced";
  /** optional street-name / corridor group ID per edge (< 0 for unnamed) used for street-level uniqueness */
  std::function<int(int edge)> streetGroup = nullptr;
  /** 3.0.3: optional custom per-way allow predicate (overrides default tourable() for bicycle/foot/tram/zone modes) */
  std::function<bool(int way)> allow = nullptr;
  /** 3.0.3: optional extra risk penalty (equivalent metres) for traversing way `way` (e.g. high-speed road for cyclists) */
  std::function<double(int way)> wayRisk = nullptr;
  /** 3.0.3: optional extra risk penalty (equivalent metres) for a junction turn/crossing (fromWay -> toWay, turnKind) */
  std::function<double(int fromWay, int toWay, int turnKind)> turnRisk = nullptr;
  /** 3.0.3: edges whose repetition is not penalized (e.g. safe bridges/underpasses for cyclists) */
  std::function<bool(int edge)> freeRepeat = nullptr;
  /** 3.0.3: optional speed override in m/s for ETA estimation (0 = use RouteGraph::secs) */
  double speedOverrideMs = 0;
  /** 3.1.8: optionally allow entering dead-end streets / cul-de-sacs and turning around cleanly at their tip */
  bool allowDeadEnds = false;
  /** 3.3.3: prioritize total fresh-road coverage over repeat penalties (used by multi-day / City 50 km sweepers). */
  bool maximizeCoverage = false;
  /** 3.3.4: scale of the repeat penalty in the tour objective (1 = as before, below 1 tolerates repeats, above 1 avoids them harder). */
  double repeatWeight = 1.0;
  /** 3.3.4: share of a tour's metres (0 .. 0.6) that may be repeats before any repeat penalty applies. */
  double repeatFreeShare = 0.0;
  /** 3.3.6: wanted mix of road types (see TourMix) and the type of each road edge: 0 farm road, 1 main road, 2 ordinary street */
  TourMix mix;
  std::function<int(int edge)> mixCategory = nullptr;
};

/** … and, planned a slice at a time: who is told how far it is, and how long a slice may take (ms; 30 unless said) */
struct TourSliceOptions : TourOptions {
  std::function<void(double share)> progress = nullptr;
  std::optional<double> sliceMs = std::nullopt;
};

/**
 * Plan a tour of about `metres` that starts at the end of way `start` and
 * ends with way `goal` (the same way: a round trip).  Null when the end
 * cannot be reached from the start without turning round.
 */
std::optional<TourPlan> planTour(const RouteGraph& g, int start, int goal, double metres, const TourOptions& opt = {});

/**
 * The same, a slice at a time: a long tour takes the phone a while to work
 * out, and the page stays alive meanwhile – `progress` is told how far it is
 * (0 … 1) between the slices.
 *
 * (`g` is the map's network: it must stay where it is until the task has finished.)
 */
Task<std::optional<TourPlan>> planTourInSlices(const RouteGraph& g, int start, int goal, double metres, TourSliceOptions opt = {});

}  // namespace fs
