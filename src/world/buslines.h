// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Scheduled city bus and trolleybus route catalog (`BusLines`, `BusLine`, `BusLineStop`)
 * loaded from `buslines.json.gz` (extracted from OSM route relations by `tools/build-buslines.ts`).
 *
 * Pipeline role & callers (9 source files + 7 tests):
 * - Loaded via `loadBusLines()` / `loadBusLinesJson()` during startup (`game/game_transit.cpp`,
 *   `game/game_busedit.cpp`, `game/game_frame.cpp`, `game/spectate.cpp`), edited via
 *   `patch/busedit.cpp`, baked in `editor/bake.cpp`, displayed on `ui/transitmap.h`, and
 *   queried by traffic/transit simulation (`sim/hooks.h`).
 *
 * Data layout & build-compatibility invariants:
 * - Each `BusLine` stores a sequence of directed road ways (`way = edgeId * 2 + (0: a->b, 1: b->a)`),
 *   delta-encoded on disk via `encodeWays()` (typically +/-2) and expanded in memory alongside
 *   sorted `stops` `(placeId, wayIndex k, metres m)` and optional return-trip pointer `back`.
 * - A CSR inverted index (`start_[w] .. start_[w+1] -> refLine_, refK_`) answers O(1) lookup
 *   of every bus line passing along a given road way `w` (`forEachAt`, `at`, `has`).
 * - `fits(generated, places)` rejects stale `buslines.json.gz` files whose `map` timestamp or
 *   `places` count does not match the active map build, preventing misrouted buses on shifted IDs.
 */
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/task.h"
#include "world/types.h"
#include "world/netfile.h"

namespace fs { class World; }

namespace fs {

class MapLoader;

/** A stop of a line: the stop place (its number in stops.json.gz), the line's way it lies on (index into `ways`) and how far along that way (m, in the direction of travel). */
struct BusLineStop {
  int place = 0;
  int k = 0;
  double m = 0;
};

/** One direction of a bus line. */
struct BusLine {
  /** its number in BusLines.lines */
  int index = 0;
  /** "52", "N3" – '' where OpenStreetMap has none */
  std::string ref;
  std::string name;
  std::string from;
  std::string to;
  std::string operator_;
  /** "#e3000f" or '' */
  std::string colour;
  /** 0 bus, 1 trolleybus */
  int kind = 0;
  /** the route relation in OpenStreetMap */
  int64_t osm = 0;
  /** the ways it drives, in order: its route – and from `end` on the way round to where `back` begins */
  std::vector<int32_t> ways;
  int end = 0;
  /** its stops, in order */
  std::vector<BusLineStop> stops;
  /** the line it goes on as at the end of its route (the line back, or itself round again), or null */
  BusLine* back = nullptr;
};

/** The ways of a line as the file keeps them: each as the difference to the one before (mostly ±2, which packs small). */
std::vector<int> encodeWays(const std::vector<int32_t>& ways);

/**
 * Drops service/footpath ways that cut across custom ground sidewalks (minor service ways outside the
 * urban network, where one direction is not drivable) from a buslines file before it is turned into
 * BusLines, remapping each line's stops and route end onto the remaining ways.  Returns the number of
 * ways removed.
 */
int sanitizeBusLinesForSidewalks(BusLinesJson& json, const NetData* net, const World* world = nullptr);

class BusLines {
 public:
  explicit BusLines(const BusLinesJson& json);
  BusLines(const BusLines&) = delete;
  BusLines& operator=(const BusLines&) = delete;

  struct At {
    BusLine* line = nullptr;
    int k = 0;
  };
  /** (pointers into `own_`, which keeps them in place) */
  std::vector<BusLine*> lines;
  /** the build of the road network the ways belong to (meta.generated of the map), and how many stop places the stops count on */
  std::string map;
  int places = 0;

  /** Do these lines belong to this build of the map – its road network (meta.generated) and, if given, the number of its stop places? */
  bool fits(const std::string& generated, std::optional<int> places = std::nullopt) const;
  /** Visit the lines that drive along way `w`, each with where on its ways that is (a line that drives it twice comes twice). */
  void forEachAt(int w, const std::function<void(BusLine& line, int k)>& visit) const;
  /** The lines along way `w`, with where on their ways it is. */
  std::vector<At> at(int w) const;
  /** Does any line drive along way `w`? */
  bool has(int w) const;
  /** The stops of a line on its ways k0 … k1, in order. */
  std::vector<BusLineStop>& stopsOn(const BusLine& line, int k0, int k1, std::vector<BusLineStop>& out) const;

 private:
  std::deque<BusLine> own_;
  /** for each way, which lines drive along it: refLine/refK[start[w] … start[w + 1] - 1] (ways beyond `start` have none) */
  std::vector<uint32_t> start_;
  std::vector<uint32_t> refLine_;
  std::vector<uint32_t> refK_;
};

/**
 * The bus lines of a map – null where the map has none, or where they
 * were made for another build of its road network (the numbers of the roads
 * would lead astray), or – given the number of its stop places – for other
 * stops.
 */
Task<std::shared_ptr<BusLines>> loadBusLines(MapLoader* map, std::optional<int> places);
/** 2.5.0 (lane z): the same file as it is (the base of patches' bus lines – patch/busedit.h); null where loadBusLines would give none. */
Task<std::shared_ptr<const BusLinesJson>> loadBusLinesJson(MapLoader* map, std::optional<int> places);

}  // namespace fs
