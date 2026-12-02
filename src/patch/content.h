// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The game content of the patches in use (docs/EDITOR.md 3.3 `content`, 5.8; lane C, S7): what a
 * patch says that is no record of the map – read out of the set here, asked for by the game:
 *
 *   price   the prices of the fuels at one station: {osm, x, z, prices: {e5: 1.799, …}}
 *   route   a set route (game/routepresets.h): {id, name, desc, points: [{x, z, road}], replaces, off}
 *   works   a road-works site at an exact place of a road: {x, z, len} – the place lies beside the
 *           middle of the road, on the side that is being worked on
 *
 * Each is one `content` operation with an id, named – as a note is – by the patch that made it
 * ("<patch id>:<its id>"); a `del` with such a ref takes it away, whichever patch says so.  Changing
 * one writes it anew (the old one deleted), which folds away inside one patch.  Of two prices for one
 * station, two routes of one id or two sites at one place the later holds.
 *
 * (Notes are `PatchSet::notes()`, areas patch/arearules.h.)
 */
#pragma once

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
};

struct WorksSite {
  std::string p;
  double x = 0, z = 0;
  /** how long the site is along the road (m) */
  double len = 30;
  bool mine = false;
};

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
  /** counts up whenever the lists were made anew */
  uint64_t version = 0;

  /** Follows the set (cheap when nothing changed).  Returns whether the lists were made anew. */
  bool sync(const PatchSet& set);

  /** What a station's prices are said to be (null: no patch says). */
  const FuelPriceRule* station(const std::string& osm, double x, double z) const;
  /** … the price of one fuel there (none: as the game has it). */
  std::optional<double> price(const std::string& osm, double x, double z, const std::string& fuel) const;
  const RouteRule* route(const std::string& id) const;
  /** The site within `within` metres of a place (the nearest; null: none). */
  const WorksSite* worksNear(double x, double z, double within) const;

 private:
  uint64_t seen_ = ~0ull;
};

/** Everything of the kinds above that the set's patches say – without what a later operation deleted. */
void readContent(const PatchSet& set, std::vector<FuelPriceRule>& prices, std::vector<RouteRule>& routes, std::vector<WorksSite>& works);

}  // namespace fs::patch
