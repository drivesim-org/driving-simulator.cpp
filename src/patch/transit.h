// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Rails, stops and lines changed by patches (docs/EDITOR.md 3.3, 5.8 "Rails, stops, lines"; slices N3, N4 – 2.4, lane t).
 *
 * The tracks (rails.json.gz), the stops (stops.json.gz), the lines of the trams (lines.json.gz) and their
 * timetables (timetable.json.gz) are files of the whole region: the game builds its trams, their lines, the stops'
 * furniture and the departure boards from them once.  The operations of the kinds `rail`, `stop` and `line` change
 * these files – `applyTransit` makes them anew from the map's own and every operation in use, and the game builds
 * its trams from what comes out (game/game_railedit.cpp).  Nothing of it is kept between two calls: an undo is
 * simply the list without the step.
 *
 *   rail   add   {"op":"add","k":"rail","id":"4","v":{"k":0,"e":1,"p":[x,y,z,…],"deck":[s0,s1,…],"twin":{rail ref}}}
 *                 a new piece of track (`k` RAIL: 0 tram, 1 light rail, 2 train; `e` an overhead wire; `deck` the
 *                 stretches laid as a bridge, metres from its start; `twin`: it is the second track of that piece –
 *                 the lines that run that piece against the way it keeps now run this one)
 *          geom  another line for a piece (x, y, z, …) – its stops stay at their metres (as far as it reaches);
 *                 `v.deck` with it: the bridge stretches of the new line
 *          set   `k` (what runs on it), `e` (the wire)
 *          split {"op":"split","id":"5","t":{rail},"v":{"s":42.5}} cut at `s` metres: the piece keeps the part up
 *                 to there, `p:<patch>:5` is the rest – they join there (a switch is where a third piece joins)
 *          del   the piece is gone; a line that ran it runs its twin if it has one (a piece alongside whose ends
 *                 lie at its ends), else the way it is routed anew over its stops, else it has none
 *   stop   add   {"v":{"name":"Am Bahnhof","kind":64,"x":…,"z":…,"poles":[[x,z,flags],…]}} – a stop place; `kind`
 *                 STOP_FLAG_TRAM | BUS | RAIL, a pole's flags what it has (STOP_FLAG_SHELTER …) and who calls
 *          set   `name`, `look` (the bits SHELTER BENCH BIN BOARD TACTILE LIT of all its poles), `poles`
 *          del   the place and what stands there are gone, and so are the tracks' stops of its name near it: the
 *                 lines no longer call there
 *   line   add   {"v":{"ref":"9","name":"…","colour":"#e3000f","kind":0,"calls":[[x,z,"name"],…],"tt":[[from,to,every],…]}}
 *                 a line of the trams: the places it calls at, in order (each on a track within 8 m – where the
 *                 track has no stop there one is made), routed over the tracks; `tt` a headway timetable per day
 *                 type (Monday–Friday, Saturday, Sunday): its first and last departure (seconds after midnight) and
 *                 every how many minutes (0: none that day)
 *          set   `calls` (re-routed – a stop taken out of the line or put in), `tt`, `ref`, `name`, `colour`
 *          del   the line runs no more (it keeps its place in the list: the timetables count the lines so)
 *
 * Refs: `rail` by its number in the map's file (`n`, on the build the patch was made on), by the patch that made it
 * (`p`; the rest of a cut: the cut's `p`), else by its ends and middle (`at`: x, z of start, middle, end – within 3 m
 * and 2 m).  `stop` by its number in stops.json.gz or `p`, else by its name within 60 m.  `line` by its place in
 * lines.json.gz or `p`, else by `name` (its ref) and `code` (where it goes).
 */
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "patch/apply.h"
#include "world/types.h"

namespace fs::patch {

/** 'rail' | 'stop' | 'line' */
bool transitKind(const std::string& k);

/** The map's own files (null: the map has none of them). */
struct TransitBase {
  std::shared_ptr<const std::vector<RailJson>> rails;
  std::shared_ptr<const StopsJson> stops;
  std::shared_ptr<const LinesJson> lines;
  std::shared_ptr<const TimetableJson> timetable;
  bool operator==(const TransitBase&) const = default;
};

/** A place a line calls at: on a track (x, z) and the stop's name. */
struct LineCall {
  double x = 0;
  double z = 0;
  std::string name;
};

/** One day type of a headway timetable: the first and the last departure (seconds after midnight), every `every` minutes (0: none). */
struct Headway {
  double from = 0;
  double to = 0;
  double every = 0;
};

/** A stretch of a piece laid as a bridge (metres from its start). */
struct RailDeck {
  double s0 = 0;
  double s1 = 0;
};

/** The files as the patches have them. */
struct TransitResult {
  std::shared_ptr<const std::vector<RailJson>> rails;
  std::shared_ptr<const StopsJson> stops;
  std::shared_ptr<const LinesJson> lines;
  std::shared_ptr<const TimetableJson> timetable;
  /** what each piece, stop place and line is for a patch: "n:<its number in the map's file>" or "p:<patch id>:<op id>" */
  std::vector<std::string> railIds;
  std::vector<std::string> placeIds;
  std::vector<std::string> lineIds;
  /** each line's calls (where it stops, in order) – for the editor's list of its stops */
  std::vector<std::vector<LineCall>> calls;
  /** each line's headway timetable, where a patch gave it one (empty: none) */
  std::vector<std::vector<Headway>> headways;
  /** the pieces drawn anew (not as the map's tiles show them): their number in `rails`, and their bridge stretches */
  std::vector<int> drawn;
  std::vector<std::vector<RailDeck>> decks;
  /** the map's own pieces (their x, y, z, … as the map's file has them) whose picture in the tiles is to be taken away */
  std::vector<std::vector<double>> hidden;
  /** the lines a change left without a way over the tracks (their number in `lines`) */
  std::vector<int> broken;
  /** the stop places that are gone (their number) */
  std::vector<int> placesGone;
  /** do the patches change any of it? */
  bool edited = false;
};

/**
 * The files as the operations of the set change them – and every operation of the kinds above marked in the set's
 * report.  `base` as the map has them (any may be null).
 */
TransitResult applyTransit(PatchSet& set, const TransitBase& base);

/** Follows a set: the result made anew when the set or the base changed. */
class TransitEdits {
 public:
  TransitBase base;
  TransitResult result;
  /** counts up whenever the result was made anew */
  uint64_t version = 0;
  /** Made anew if the set or the base changed (cheap when nothing did).  Returns whether it was. */
  bool sync(PatchSet& set);
  /** a fingerprint of the operations of the kinds above in the set: the result changes only when it does */
  static std::string fingerprint(const PatchSet& set);
  /** the fingerprint the result was made for */
  const std::string& seen() const { return seen_; }

 private:
  std::string seen_;
  TransitBase seenBase_;
  bool made_ = false;
};

// --- how the editor names them ---
/** a piece of the result (its ends and middle in `at`) */
Ref railRef(const TransitResult& r, int piece);
/** a stop place of the result (its middle and its name) */
Ref stopRef(const TransitResult& r, int place);
/** a line of the result (its ref and where it goes) */
Ref lineRef(const TransitResult& r, int line);
/** The piece / place / line of the result a ref names (-1: none). */
int findRail(const TransitResult& r, const Ref& ref);
int findStop(const TransitResult& r, const Ref& ref);
int findLine(const TransitResult& r, const Ref& ref);

/** the calls as a patch writes them ([[x, z, name], …]) and back */
Json callsJson(const std::vector<LineCall>& calls);
std::vector<LineCall> callsFrom(const Json& j);
Json headwayJson(const std::vector<Headway>& h);
std::vector<Headway> headwayFrom(const Json& j);

/**
 * The trips of a headway timetable: departures from the first stop of each day type, and the seconds from the first
 * stop to each of `metres` (the distance of each call from the first along the line) – at 5.5 m/s between them and
 * 20 s at each stop.
 */
std::vector<double> headwayTimes(const std::vector<double>& metres);
std::vector<double> headwayDepartures(const Headway& h);

/** The way a tram takes from one place on a piece to another (pieces and the way each is run), over the joints of `rails` – none: no way within `reach` metres. */
struct RailWay {
  std::vector<std::pair<int, int>> seq;
  double metres = 0;
};
std::optional<RailWay> railWay(const std::vector<RailJson>& rails, int fromPiece, double fromS, int fromDir, int toPiece, double toS, double reach = 9000);
/** Which way each piece is run (1 as drawn, −1 against it, 0 both – a single track): as the trams' network works it out (sim/rail.cpp RailNetwork, "double track"). */
std::vector<int> railWays(const std::vector<RailJson>& rails);

}  // namespace fs::patch
