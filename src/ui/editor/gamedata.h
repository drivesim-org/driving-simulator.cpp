// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Game content on the editor's screen (docs/EDITOR.md 5.8; lane C, S7 – patch/content.h):
 *
 *  - "Fuel prices" of the panel More: the stations near the place looked at; a station's sheet has a
 *    row per fuel it sells – its price, a cent or ten up or down, "as usual" –, and the price sign at
 *    the road shows the price at once;
 *  - "Set routes": the game's own (each offered or not, or laid through other places) and those of
 *    the patches; "New route" – the taps on the roads are the places it passes, in order –, its
 *    name, its places laid anew, deleted;
 *  - a road's inspector: "Road works exactly here" – a site at the place the road was tapped, on that
 *    side of it –, its length, the other side, taken away.
 */
#pragma once

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "ui/editor/shell.h"

namespace fs::ed {

/** A fuel station as the panel needs it. */
struct StationInfo {
  /** its object in OpenStreetMap ('' not known), its name or brand, its middle */
  std::string osm;
  std::string name;
  double x = 0, z = 0;
  /** the fuels it sells, by the game's names ("e5", "diesel" …) */
  std::vector<std::string> fuels;
  /** (2.6.x lane editor) its price sign as the map has it: x, z, yaw (none: it has none) */
  std::optional<std::array<double, 3>> sign;
};

struct GameDataHost {
  Editor* editor = nullptr;
  std::function<std::string(const std::string& key, const TrParams& params)> t;
  std::function<void()> redraw;
  std::function<void(double x, double z)> goTo;
  std::function<std::array<double, 2>()> center;
  /** the fuel stations of the map (null: none) */
  std::function<std::vector<StationInfo>()> stations;
  /** what a fuel is called ("Super E10"), and what a litre of it costs at a station now (with what the patches say) */
  std::function<std::string(const std::string& fuel)> fuelName;
  std::function<double(const StationInfo& station, const std::string& fuel)> price;
  /** a number as the player's language writes it, with `digits` behind the point */
  std::function<std::string(double v, int digits)> number;
  /** the game's own set routes: their ids and names */
  std::function<std::vector<std::pair<std::string, std::string>>()> ownRoutes;
  /** how long a route through these places is on the roads (m; NaN: it cannot be driven; null or -1: not known yet) */
  std::function<double(const std::vector<patch::RoutePlace>& places)> routeLength;
  /** the kind of road at a place ("motorway" on one, else "street") */
  std::function<std::string(double x, double z)> roadKind;
  /** is a work zone set up on the road at that place now?  (null: not known) */
  std::function<bool(double x, double z)> worksShown;
  // --- 2.6 lane x ---
  /** every fuel of the game, by its name ("e5", "diesel" …): what a station may be said to sell */
  std::function<std::vector<std::string>()> allFuels;
  /** the game's languages: code and name (a route's name in another language) */
  std::function<std::vector<std::pair<std::string, std::string>>()> languages;
  // --- 2.6 lane x: end ---
  // --- 2.6.x lane editor ---
  /** a line drawn with the finger (x, z, … in the order drawn) laid onto the roads: the places a route passes (none: no road near it) */
  std::function<std::vector<patch::RoutePlace>(const std::vector<double>& line)> strokePlaces;
  // --- 2.6.x lane editor: end ---
};

/** A place beside a road's middle for a road-works site: 1.5 m from the line, on the side of (x, z) – or, `flip`, on the other.  False: no road within 12 m. */
bool worksPlace(const World& world, double& x, double& z, bool flip);

class GameDataPanel {
 public:
  explicit GameDataPanel(GameDataHost host);

  /** the station whose sheet is open ('' the list): "<osm>" or "@x,z" */
  std::string station;
  /** a route's places are being tapped: the places so far, and what they become ('' a new route, "p:<its p>" one of a patch laid anew, "own:<id>" one of the game's) */
  bool drawing = false;
  std::vector<patch::RoutePlace> places;
  std::string target;
  std::string message;
  /** (2.6 lane x) the language a route's name is given in (its place in `languages`) */
  size_t routeLang = 0;
  // --- 2.6.x lane editor: the price sign being moved (the next tap is its place) ---
  std::optional<StationInfo> signFor;
  /** a route drawn with the finger (the bar's pen switch: one finger draws; off – as it comes – the places are tapped and the finger moves the view) */
  bool stroke = false;
  std::vector<double> line;
  /** a route drawn for something else (a lesson's own): what is done with its places instead of a set route ('' target "lesson") */
  std::function<void(std::vector<patch::RoutePlace>)> onPlaces;
  /** Begin a route whose places go to `done` (a lesson's own route). */
  void beginRouteFor(std::function<void(std::vector<patch::RoutePlace>)> done);
  /** A drag of one finger while a route is laid (ShellHost::placeDrag: 0 begins, 1 moves, 2 ends, 3 cancelled).  False: not the route's. */
  bool dragged(int phase, double x, double y, double z);
  // --- 2.6.x lane editor: end ---

  void beginRoute(const std::string& what = "");
  void cancelRoute();
  void undoPlace();
  bool finishRoute();
  /** A tap on the ground while a route is laid: a place.  False: the tap is the shell's. */
  bool tapped(double x, double y, double z);

  void toolBar(const dom::El& into);
  /** The panels "Fuel prices" and "Set routes". */
  void pricesPanel(const dom::El& into);
  void routesPanel(const dom::El& into);
  /** Under a road's inspector: road works exactly here, and the sites on this stretch. */
  void roadExtra(const dom::El& into, const Thing& road);
  /** Under anything's inspector that stands at a fuel station: "Fuel prices here". */
  void stationExtra(const dom::El& into, const Thing& thing, const std::function<void()>& open);
  /** The route being laid, and the road-works sites, over the picture. */
  std::vector<ShellOutline> outlines() const;

 private:
  const GameDataHost host;
  std::string t(const std::string& key, const TrParams& params = {}) const;
  void again();
  std::string num(double v, int digits) const;
  void stationSheet(const dom::El& into, const StationInfo& s);
};

}  // namespace fs::ed
