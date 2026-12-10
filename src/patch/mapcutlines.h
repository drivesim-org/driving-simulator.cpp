// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.x (maps lane – docs/MAPCUT.md "Lines over a seam"): the trams' and buses' lines of a map that is cut, and of maps
 * put together, where a line runs over the seam.
 *
 *  - **Cut** (segment, split, and a combine where another map keeps some of a line's tiles): a line that does not stay
 *    whole is **shortened** to the longest stretch of its route that stays – whole roads, and at its ends a road cut where
 *    it leaves the map (the line then ends, or begins, at the end of the map, as the map build ends a line at its map's
 *    edge) – with the stops on that stretch whose stop places stay; with fewer than two stops it goes.  Its timetable
 *    calls at the stops kept: the times between them as they were, the trips leaving the first kept stop when they left
 *    it, "comes from further back" / "goes on beyond" (`pre` / `post`) where stops were cut off.
 *  - **Put together** (combine): two halves of one bus line – the same route relation of OpenStreetMap (`osm`) in two
 *    maps, the first half's last way arriving at a junction where the maps were stitched and the second's first way
 *    leaving it – become **one line**: the ways and stops of both, the timetables of both (the trips of each half calling
 *    at its own stops, as the halves' timetables had them).
 *
 * Pure functions on the files' JSON (buslines.json.gz, lines.json.gz, timetable.json.gz) – patch/mapcut.cpp calls them.
 */
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "platform/json.h"

namespace fs::patch {

/** What a cut did to a way (road * 2 + direction) a line drives. */
struct WayFate {
  /** its number in the result (-1: the road went) */
  int out = -1;
  /** 0: the road stays whole; +1: the way drives into the cut (only its first `keep` metres stay); -1: it comes out of the cut (its first `drop` metres went) */
  int cut = 0;
  double keep = 0;
  double drop = 0;
};

/**
 * A bus line (one of buslines.json.gz `lines`, the old numbers) shortened in place to its longest stretch that stays:
 * `fate` of every way, `place` – a stop place's number in the result (-1: it went), `name` – a place's name in the
 * result (for `from` / `to`).  Returns, per old stop, its index among the stops kept (-1: gone) – or nothing when fewer
 * than two stops stay (the line goes).  `back` / `end` stay only where the stretch reaches the route's end and the way
 * round is kept whole; the ways and stop places are written in the result's numbers.
 */
std::optional<std::vector<int>> shortenBusLine(Json& line, const std::function<WayFate(int way)>& fate, const std::function<int(int place)>& place,
                                               const std::function<std::string(int place)>& name);

/**
 * A bus line's timetable (timetable.json.gz `bus.lines[…]`) for the stops kept (`stopOut` as shortenBusLine gives it):
 * `s` and the patterns.  `s` stays in the old place numbers (the caller maps them).  False: no pattern keeps two stops.
 */
bool shortenBusTimetable(Json& entry, const std::vector<int>& stopOut);

/** The same for a tram line (lines.json.gz): `rail` – a track's number in the result (-1: it went). */
std::optional<std::vector<int>> shortenTramLine(Json& line, const std::function<int(int rail)>& rail);
/** … and its timetable (timetable.json.gz `lines[…]`): the patterns' `s`, `j`, `d`, `a`, `t`, `pre`, `post`. */
bool shortenTramTimetable(Json& entry, const std::vector<int>& stopOut);

/** The ways of a bus line (its `w` decoded) and back. */
std::vector<int> busWays(const Json& line);
Json encodeBusWays(const std::vector<int>& ways);

/**
 * Bus line `b` put after `a` (both in the result's numbers): `a`'s route and then `b`'s (with `b`'s way round and
 * `back`), the stops of both, `to` of `b`.  `a`'s way round (if any) is dropped – it led to its own end of the map.
 */
void joinBusLines(Json& a, const Json& b);
/**
 * Their timetables put together: the patterns of `b` call at `b`'s stops, which follow `aStops` stops of `a` in the line
 * (`a` may be empty – then its `s` is `aPlaces`, the places of `a`'s stops).
 */
void joinBusTimetables(Json& a, const Json& b, const std::vector<int>& aPlaces);

}  // namespace fs::patch
