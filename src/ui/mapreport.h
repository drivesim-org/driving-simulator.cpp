// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.1.2 (not in 1.7.7 – issue #1, item 3): reporting a map problem from the
 * 3D picture.
 *
 * From the pause menu ("Report a map problem") the player sees the reports
 * kept so far (game/mapreports.h) and "Mark a spot in the picture": the drive
 * goes on with a bar at the top saying to tap the place where the map is
 * wrong (✕ ends it).  A tap – let go soon and near where it came down, one
 * finger or the left mouse button, as ui/worldtap.h counts one – sends a ray
 * from the camera through that point of the picture: the first building, road
 * surface or ground it meets is the spot (pickMapSpot).  Then the game pauses
 * and asks what is wrong there – big buttons for the categories, a note
 * that may be left empty – and the report is kept (and sent where a server
 * is set).  No keyboard is needed anywhere.
 */
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

#include "engine/engine.h"
#include "game/mapreports.h"
#include "i18n/index.h"
#include "platform/dom.h"

namespace fs {

/** What a tap on the picture met: the place (world metres) and what is there ('building' | 'road' | 'ground'). */
struct MapSpot {
  double x = 0;
  double y = 0;
  double z = 0;
  std::string hit;
};

/**
 * Where a ray (from `origin`, along the unit vector `dir`) first meets the map within `max`
 * metres: the meshes of the tiles under `world` (by their names: `bldg` a building; `ground`,
 * `mark`, `struct` the road surfaces, their paint, bridges and walls – the terrain's own meshes are
 * left to heightAt) or the ground (game/spawnplace.h rayGround through `heightAt`, NaN where it is
 * not loaded), whichever is nearer.  Null: it meets nothing.
 */
std::optional<MapSpot> pickMapSpot(const Vector3& origin, const Vector3& dir, Object3D* world, const std::function<double(double x, double z)>& heightAt, double max = 2500);

/** `(key, vars?) => string` */
using MapReportT = std::function<std::string(const std::string& key, const TrParams& vars)>;

struct MapReportPickHost {
  dom::El canvas;
  std::shared_ptr<Camera> camera;
  /** where the bar goes (the game's #ui element) */
  dom::El ui;
  /** the tiles' group (render/tiles.h TileManager::group; null: only the ground) */
  std::function<Object3D*()> world;
  std::function<double(double x, double z)> heightAt;
  MapReportT t;
  /** a spot was tapped (the bar is gone by then) */
  std::function<void(const MapSpot& spot)> picked;
};

/** The mode in which a tap on the picture marks the spot of a report. */
class MapReportPick {
 public:
  explicit MapReportPick(MapReportPickHost host);
  ~MapReportPick();
  // (the page's listeners name this object: it stays where it is)
  MapReportPick(const MapReportPick&) = delete;
  MapReportPick& operator=(const MapReportPick&) = delete;

  /** Taps mark a spot from now on: the bar shows. */
  void start();
  /** No more (✕, a spot was picked, the drive ended). */
  void stop();
  bool active() const { return on; }
  /** A tap at (cx, cy) of the page: the ray through it, and – if it meets the map – the spot handed on. */
  bool tap(double cx, double cy);

 private:
  const MapReportPickHost host;
  bool on = false;
  dom::El bar;
  dom::El hint;
  dom::El cancel;
  struct Down {
    double x = 0;
    double y = 0;
    double t = 0;
  };
  std::unordered_map<int, Down> downs;
  bool multi = false;
  /** (the listeners of the page outlive this object: they ask this first) */
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
};

/**
 * The form after a spot was picked: where it is (what was met, lat/lon), the categories as big
 * buttons (one must be chosen), a note (optional), "Save" and "Cancel".  `save` gets the category
 * and the note.
 */
dom::El mapReportForm(const MapSpot& spot, double lat, double lon, MapReportT t, std::function<void(const std::string& category, const std::string& note)> save,
                      std::function<void()> cancel);

struct MapReportListHost {
  MapReportT t;
  /** the locale of the player's language (for the times) */
  std::string locale;
  std::shared_ptr<MapReports> reports;
  /** the server set in the settings ('' none) */
  std::string server;
  /** a line said above the list ('' none): how the last sending went */
  std::string message;
  /** "Mark a spot in the picture" */
  std::function<void()> pick;
  /** "Send now" (offered where a server is set and something is not sent yet) */
  std::function<void()> send;
  /** the server's address was changed here (normalised; '' none) */
  std::function<void(const std::string& server)> setServer;
  std::function<void()> back;
};

/**
 * The reports kept, newest first – each with its category, where it is, its note, when, and
 * whether the server has it; ✕ deletes one.  Under them: "Mark a spot", "Send now", "Copy list"
 * (the list as GeoJSON, for the developer), the server's address, "Back".  The whole overlay.
 */
dom::El mapReportList(const MapReportListHost& h);

}  // namespace fs
