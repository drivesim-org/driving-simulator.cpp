// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The game content of the patches in use (docs/EDITOR.md 3.3 `content`, 5.8; lane C, S7): what a
 * patch says that is no record of the map – read out of the set here, asked for by the game:
 *
 *   price   the prices of the fuels at one station: {osm, x, z, prices: {e5: 1.799, …}}
 *   route   a set route (game/routepresets.h): {id, name, desc, points: [{x, z, road}], replaces, off}
 *   works   a road-works site at an exact place of a road: {x, z, len} – the place lies beside the
 *           middle of the road, on the side that is being worked on
 *   lesson  (2.5, G1) a lesson of the game's menu: {id, title, intro, words: {<lang>: {title, intro}}, kind,
 *           targets, route, drills, tasks, yard, vehicles, replaces, off} – a new one, or one of the game's own
 *           changed (`replaces` its id) or not offered (`off`)
 *   yard    (2.5, G1) a test place: a practice yard put anywhere, laid with the drill yard's kit – {id, name, x,
 *           z, rot, len, wid, edge, start: {u, w, yaw}, goal: [u0, u1, w0, w1], pieces: [{k, …}]}
 *
 * Each is one `content` operation with an id, named – as a note is – by the patch that made it
 * ("<patch id>:<its id>"); a `del` with such a ref takes it away, whichever patch says so.  Changing
 * one writes it anew (the old one deleted), which folds away inside one patch.  Of two prices for one
 * station, two routes of one id or two sites at one place the later holds.
 *
 * (Notes are `PatchSet::notes()`, areas patch/arearules.h.)
 */
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "patch/apply.h"

namespace fs::patch {

/** the kinds of content this file reads */
bool gameContentKind(const std::string& k);

struct FuelPriceRule {
  /** "<patch id>:<its id>" */
  std::string p;
  /** the station: its object in OpenStreetMap ("n123"; '' not known) and its middle */
  std::string osm;
  double x = 0, z = 0;
  /** euros a litre (CNG: a kilogram), by the game's fuels ("e5", "diesel" …) */
  std::map<std::string, double> prices;
  bool mine = false;
  // --- 2.6 lane x ---
  /** euros added to the price it would have without the patch (today's real one, else the typical one), by fuel: "always 3 ct above" */
  std::map<std::string, double> off;
  /** what it sells, by the game's fuels (none: what the map says) */
  std::vector<std::string> sells;
  // --- 2.6 lane x: end ---
  // --- 2.6.x lane editor: the price sign moved: x, z and the way it faces (yaw: 0 north, + to the left); none: where the map has it ---
  std::optional<std::array<double, 3>> sign;
  // --- 2.6.x lane editor: end ---

  /** Is it that station (the same object, or – where one of them has none – within 40 m)? */
  bool of(const std::string& osmId, double sx, double sz) const;
};

struct RoutePlace {
  double x = 0, z = 0;
  /** 'street' | 'motorway' | 'rural' (game/routepresets.h RoutePoint::road) */
  std::string road = "street";
};

struct RouteRule {
  std::string p;
  /** the route's own id, kept when it is changed (the game's "route:<id>") */
  std::string id;
  std::string name;
  std::string desc;
  std::vector<RoutePlace> points;
  /** the id of one of the game's own routes that this one takes the place of ('' none) */
  std::string replaces;
  /** with `replaces`: that route is not offered at all */
  bool off = false;
  bool mine = false;
  // --- 2.6 lane x ---
  /** 'tour' (a drive to look round) | 'exam' (an exam route) | '' (a set route) */
  std::string kind;
  /** its name and description in other languages: lang → {name, desc} */
  std::map<std::string, std::pair<std::string, std::string>> words;
  // --- 2.6 lane x: end ---
};

struct WorksSite {
  std::string p;
  double x = 0, z = 0;
  /** how long the site is along the road (m) */
  double len = 30;
  bool mine = false;
};

// --- 2.5, G1: lessons and test places -------------------------------------------------------------------

/** the steps a lesson on the road can have (game/nav.h TargetType) */
inline const std::vector<std::string> LESSON_TARGETS = {"rbl", "priority", "signals", "roundabout", "rural", "motorway", "home"};
/** the basic tasks of class B (game/drills.h DRILL_IDS, and "exam": three as in the test) */
inline const std::vector<std::string> LESSON_DRILLS = {"parallel", "bayFwd", "bayBack", "backStraight", "backCorner", "turn", "hill", "brake", "exam"};
/** (2.6 lane x) the rule monitor's fault kinds a lesson can be failed by (sim/rules.cpp – the texts "v.<kind>.title") */
inline const std::vector<std::string> LESSON_FAULTS = {"speed", "redLight", "amberLight", "stopSign", "stopLine", "rightBeforeLeft", "prioritySign", "leftTurnOncoming", "pedestrian", "zebra",
                                                       "cyclistHit", "crash", "crashObject", "wrongWay", "solidLane", "laneArrow", "turnBan", "offRoad", "sidewalk", "seatbelt",
                                                       "noShoulderCheck", "noIndicator", "wrongIndicator", "distance", "keepRight", "busLane", "stall",
                                                       "disabledBay" /* 2.6.x lane editor */};
/** the tasks of class CE on the map's practice yard (game/ce.h TaskId) */
inline const std::vector<std::string> LESSON_TASKS = {"couple", "corner", "ramp"};

struct LessonRule {
  std::string p;
  /** the lesson's id ("u-…" for a new one; the id of the game's own one it changes) */
  std::string id;
  /** in the author's language, and – optionally – in others: lang → {title, intro} */
  std::string title;
  std::string intro;
  std::map<std::string, std::pair<std::string, std::string>> words;
  /** 'route' (on the road) | 'exam' (on the road, as strict as the test) | 'yard' (the basic tasks on a practice yard) | 'place' (a test place: from its start into its goal) */
  std::string kind = "route";
  /** on the road: the steps, in order (LESSON_TARGETS) */
  std::vector<std::string> targets;
  /** on the road: a set route (game/routeextra.h) driven first, from its first place (an exam route) – '' none */
  std::string route;
  /** on a yard: the basic tasks of class B (LESSON_DRILLS), the tasks of class CE (LESSON_TASKS) */
  std::vector<std::string> drills;
  std::vector<std::string> tasks;
  /** the test place it takes place on ('' the map's practice yard) */
  std::string yard;
  /** only for these kinds of vehicle (none: as the game has it – all but the tram, the aeroplane …) */
  std::vector<std::string> vehicles;
  /** the id of one of the game's own lessons it takes the place of ('' none); with it: not offered at all */
  std::string replaces;
  bool off = false;
  bool mine = false;
  // --- 2.6 lane x: pass conditions from the rule monitor's fault kinds (sim/rules.h – "speeding", "redLight" …) ---
  /** a fault of one of these kinds fails the lesson at once */
  std::vector<std::string> fails;
  /** at most this many faults of any kind (-1: as the game judges) */
  int most = -1;
  // --- 2.6 lane x: end ---
  // --- 2.6.x lane editor: a route drawn for the lesson alone (its places, 2 … 40; it is driven first, as a set route is) ---
  std::vector<RoutePlace> way;
  // --- 2.6.x lane editor: end ---
};

/** A thing of the kit on a test place, in the place's own frame (u along it, w across; game/ce.h YardFrame). */
struct YardPiece {
  /** 'cone' (u, w) | 'line' (u, w → u1, w1: painted) | 'kerb' (u, w → u1, w1) | 'car' (a parked car: u, w, yaw) | 'ramp' (the hill start's: from u to u1, across w … w1, h high) */
  std::string k;
  double u = 0, w = 0, u1 = 0, w1 = 0, yaw = 0, h = 0;
};

struct TestPlaceRule {
  std::string p;
  std::string id;
  std::string name;
  /** the middle, quarter turns (0: u points east, 1: north – as the map's yard), length along u and width */
  double x = 0, z = 0;
  int rot = 0;
  double len = 60, wid = 30;
  /** what bounds it: 'line' (painted; leaving it is a fault) | 'kerb' (touching it is) */
  std::string edge = "line";
  /** where the vehicle stands at the start and the box it is to stop in (the place's frame) */
  double su = 0, sw = 0, syaw = 0;
  std::array<double, 4> goal = {0, 0, 0, 0};
  std::vector<YardPiece> pieces;
  bool mine = false;

  /** Is a place of its frame on it? */
  bool inside(double u, double w) const { return std::abs(u) <= len / 2 && std::abs(w) <= wid / 2; }
};

/** Is it an id a lesson or a test place may have (2–40 of a-z A-Z 0-9 _ -)? (the same as a route's) */
bool validContentId(const std::string& id);

/** A new lesson as the editor first makes it, and a new test place at a place: a box at its far end, cones along it. */
LessonRule newLesson(const std::string& id, const std::string& title);
TestPlaceRule newTestPlace(const std::string& id, const std::string& name, double x, double z);
Op lessonOp(const std::string& id, const LessonRule& r);
Op testPlaceOp(const std::string& id, const TestPlaceRule& r);
/** read out of a `content` operation's values (false: not a usable one) */
bool lessonOf(const Json& v, LessonRule& out);
bool testPlaceOf(const Json& v, TestPlaceRule& out);
/** the lessons and the test places of a set – of one id the later holds – without what a later operation deleted */
void readLessons(const PatchSet& set, std::vector<LessonRule>& lessons, std::vector<TestPlaceRule>& places);
// --- 2.5, G1: end ---

/** A `content` operation of one of the kinds – and what takes it away again. */
Op priceOp(const std::string& id, const FuelPriceRule& r);
Op routeOp(const std::string& id, const RouteRule& r);
Op worksOp(const std::string& id, const WorksSite& s);
/** (`x`, `z`: where it is – so that whoever applies the `del` knows what to make anew) */
Op contentGone(const std::string& kind, const std::string& p, double x, double z);

/** Is it an id a route may have (2–40 of a-z A-Z 0-9 _ -)? */
bool validRouteId(const std::string& id);

/** The game content of a set, asked by station, by id, by place (made anew when the set changed: `sync`). */
class Content {
 public:
  std::vector<FuelPriceRule> prices;
  std::vector<RouteRule> routes;
  std::vector<WorksSite> works;
  /** 2.5, G1 */
  std::vector<LessonRule> lessons;
  std::vector<TestPlaceRule> places;
  /** counts up whenever the lists were made anew */
  uint64_t version = 0;

  /** Follows the set (cheap when nothing changed).  Returns whether the lists were made anew. */
  bool sync(const PatchSet& set);

  /** What a station's prices are said to be (null: no patch says). */
  const FuelPriceRule* station(const std::string& osm, double x, double z) const;
  /** … the price of one fuel there (none: as the game has it). */
  std::optional<double> price(const std::string& osm, double x, double z, const std::string& fuel) const;
  /** (2.6 lane x) … what is added to the price it would have otherwise (0: nothing); what it sells (none: as the map says) */
  double offset(const std::string& osm, double x, double z, const std::string& fuel) const;
  std::optional<std::vector<std::string>> sells(const std::string& osm, double x, double z) const;
  const RouteRule* route(const std::string& id) const;
  /** The site within `within` metres of a place (the nearest; null: none). */
  const WorksSite* worksNear(double x, double z, double within) const;
  /** 2.5, G1: a lesson by its id, a test place by its id (null: none) */
  const LessonRule* lesson(const std::string& id) const;
  const TestPlaceRule* place(const std::string& id) const;

 private:
  uint64_t seen_ = ~0ull;
};

/** Everything of the kinds above that the set's patches say – without what a later operation deleted. */
void readContent(const PatchSet& set, std::vector<FuelPriceRule>& prices, std::vector<RouteRule>& routes, std::vector<WorksSite>& works);

}  // namespace fs::patch
