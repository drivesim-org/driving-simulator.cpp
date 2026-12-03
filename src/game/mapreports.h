// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.1.2 (not in 1.7.7 – issue #1, item 3): the places where the player found
 * the map wrong.  In the game the player taps the spot in the 3D picture
 * (ui/mapreport.h), says what is wrong there (a road missing, a wrong speed
 * limit, a building … and a short note if they like), and the entry is kept
 * here: on this device (localStorage, beside the other things the game keeps),
 * listed in the menu, deletable, and copied out as GeoJSON for the developer.
 *
 * Where a server is set (Settings.server – the Fahrsim Baunatal server of
 * net/client.ts, server/PROTOCOL.md "Map reports") and it says it takes map
 * reports (GET /api/v1/info: capability `mapReports`), each entry is sent there
 * (POST /api/v1/map-reports) and marked as sent; the game's own id goes along,
 * so a report sent twice (the answer was lost) is kept once.  Without a server
 * nothing leaves the device.
 */
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core/task.h"
#include "platform/plat.h"

namespace fs {

/** What a report may say is wrong (the server takes these; the game offers them in this order). */
inline constexpr const char* MAP_REPORT_CATEGORIES[] = {"road_missing", "road_wrong", "speed_limit", "building", "other"};
/** the longest note (characters – the server's limits.mapReportNote) */
inline constexpr size_t MAP_REPORT_NOTE = 500;
/** how many reports the device keeps (the oldest go first) */
inline constexpr size_t MAP_REPORTS_KEPT = 300;
/** where they are kept (localStorage) */
inline constexpr const char* MAP_REPORTS_KEY = "fahrsim2.mapReports";

struct MapReport {
  /** the game's own id (8–40 of A-Za-z0-9_-): sent along, so that the server keeps a report sent twice once */
  std::string id;
  /** the spot in the world frame (metres: x east, y up, z south) */
  double x = 0;
  double y = 0;
  double z = 0;
  /** … and on the globe (degrees) */
  double lat = 0;
  double lon = 0;
  /** what the tap met there: 'building' | 'road' | 'ground' */
  std::string hit;
  /** the region of map-assets the map is ('' the site's own map) */
  std::string region;
  /** one of MAP_REPORT_CATEGORIES */
  std::string category;
  /** what the player wrote (may be empty) */
  std::string note;
  /** the game's version */
  std::string version;
  /** when it was reported (ms since 1970) */
  double time = 0;
  /** the server has it */
  bool sent = false;
  /** the server's id of it (once sent) */
  std::string serverId;
};

/** A moment as an ISO-8601 time in UTC ("2026-12-01T18:30:00.000Z": `new Date(ms).toISOString()`). */
std::string mapReportTime(double ms);

/** A new id for a report (random; not from the game's seeded stream). */
std::string newMapReportId();

/** Is it one of MAP_REPORT_CATEGORIES? */
bool mapReportCategory(std::string_view c);

/** The list as it is stored: a JSON array, every field of every report. */
std::string mapReportsToJson(const std::vector<MapReport>& list);
/** … and back (entries that are broken – no id, no number for a place, an unknown category – are left out). */
std::vector<MapReport> mapReportsFromJson(std::string_view text);

/** The list for the developer: a GeoJSON FeatureCollection, a point each with its fields as properties. */
std::string mapReportsGeoJson(const std::vector<MapReport>& list);

/** The body of POST /api/v1/map-reports for a report (server/PROTOCOL.md "Map reports"). */
std::string mapReportBody(const MapReport& r);

/**
 * A server address as typed, the way net/client.ts normaliseServerUrl puts it: trimmed, `https://`
 * added without a scheme (`http://` for localhost and plain IP addresses), no query, no fragment,
 * no trailing slash, no `/api/v1` at its end.  '' too for what is no address.
 * (the port's, 2.2) Nothing set ('' – also what 1.7.7 and 2.1 store) is the game's official server, OFFICIAL_SERVER;
 * NO_SERVER ("none") is the player's choice of none: ''.
 */
std::string mapReportServer(const std::string& raw);
/** (2.2) the game's own server: map reports, the editor's patches (drivesim.org/api/v1 – the driving-simulator.ts server) */
inline constexpr const char* OFFICIAL_SERVER = "https://drivesim.org";
/** (2.2) Settings.server when the player wants no server at all */
inline constexpr const char* NO_SERVER = "none";

/** The access token kept for the server (net/client.ts: localStorage `fahrsim.server.tokens`); '' none. */
std::string mapReportToken(const std::string& server);

/** The request that sends a report to the server (`server` normalised; `token` '' : sent without one). */
plat::Request mapReportRequest(const MapReport& r, const std::string& server, const std::string& token);

/** fetch, or what stands for it in a test */
using MapReportFetch = std::function<Task<plat::Response>(plat::Request request)>;

/** The reports the device keeps, newest first. */
class MapReports {
 public:
  std::vector<MapReport> list;
  /** something changed (one added, deleted, sent): the list shown is drawn again */
  std::function<void()> onChange = nullptr;

  /** The reports kept (`load`: read from localStorage; false: an empty list). */
  explicit MapReports(bool load = true);

  /** Adds a report (an id and the time given where it has none), keeps it; returns it. */
  const MapReport& add(MapReport r);
  /** Deletes one (also from the device's store); false: there is none of that id. */
  bool remove(const std::string& id);
  /** The report of that id, or null. */
  MapReport* byId(const std::string& id);
  /** How many are not sent yet. */
  size_t pending() const;
  /** Keeps the list in localStorage; false: it could not be kept. */
  bool save() const;

  /** a sending is under way (a second one waits for none: it is not begun) */
  bool sending = false;
  /** the server last asked whether it takes reports, and its answer */
  std::string askedServer;
  bool serverTakes = false;
};

/** How a sending went. */
struct MapReportSend {
  /** sent now */
  int sent = 0;
  /** not sent (no answer, refused) */
  int failed = 0;
  /** the server does not take map reports (or there is none, or it cannot be reached) */
  bool unsupported = false;
};

/**
 * Sends every report not sent yet to the server (`server` as typed in the settings; '': nothing is
 * done) – after asking once whether it takes them (GET /api/v1/info).  Each one sent is marked so
 * and the list kept again.  (`reports` is held while the answers come: the game may let go of it.)
 */
Task<MapReportSend> sendMapReports(std::shared_ptr<MapReports> reports, std::string server, MapReportFetch fetch = nullptr);

}  // namespace fs
