// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.0: places anywhere, from the online place search Photon by komoot
 * (https://photon.komoot.io – OpenStreetMap data, ODbL; it answers with a
 * CORS header).  The big map's search field asks it when the player has
 * stopped typing; its hits lead into the loaded map, into another region, or
 * are only listed (greyed) where there is no map of the game.
 * Credit, shown under the hits: PHOTON_CREDIT (map2.onlineCredit).
 * (New in 2.0: 1.7.7 searches the map's own lists only.)
 */
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/task.h"
#include "game/routeplanner.h"

namespace fs {

inline constexpr const char* PHOTON_API = "https://photon.komoot.io/api/";
inline constexpr const char* NOMINATIM_API = "https://nominatim.openstreetmap.org/search";

/** A place the online search found. */
struct OnlinePlace {
  /** its name ("Kassel", "Wilhelmshöher Allee 12") */
  std::string name;
  /** where it is ("Hessen, Deutschland"): its town, state and country as far as known */
  std::string detail;
  double lat = 0;
  double lon = 0;
  /** OpenStreetMap's kind of it ("city", "town", "residential" …) */
  std::string kind;
};

/** 3.0.4: Administrative city/municipality boundary polygon(s) returned by OSM Nominatim. */
struct AdminBoundaryHit {
  std::string name;
  std::string displayName;
  /** e.g. "city", "municipality", "town", "village", "suburb", "borough", "administrative" */
  std::string adminType;
  double lat = 0;
  double lon = 0;
  /** Polygons in WGS84: polygonsLatLon[p][r] is flat [lat0, lon0, lat1, lon1, ...] (r == 0 outer, r > 0 holes). */
  std::vector<std::vector<std::vector<double>>> polygonsLatLon;
};

/** The address of a search: `q`, the place to prefer hits near (lat, lon), how many, the language of the names (only those Photon knows: de, en, fr, it). */
std::string photonUrl(const std::string& q, std::optional<std::pair<double, double>> near, int limit, const std::string& lang);

/** The places of Photon's answer (GeoJSON); nothing for anything else. */
std::vector<OnlinePlace> parsePhoton(const std::string& text);

/** Ask Photon (nothing when it does not answer). */
Task<std::vector<OnlinePlace>> searchPhoton(std::string q, std::optional<std::pair<double, double>> near, int limit, std::string lang);

inline constexpr const char* PHOTON_REVERSE_API = "https://photon.komoot.io/reverse";

/** 3.1.9: Reverse-geocoded building / street address returned by Photon. */
struct ReverseAddressHit {
  /** Human-readable address, e.g. "Max-Kolbe-Straße 12, Baunatal" or "Rathaus · Marktplatz 14, Baunatal" */
  std::string label;
  std::string street;
  std::string houseNumber;
  std::string city;
  std::string postcode;
  std::string name;
  double lat = 0;
  double lon = 0;
  bool hasHouseNumber = false;
};

/** Build a Photon reverse-geocode URL for WGS84 `(lat, lon)`. */
std::string photonReverseUrl(double lat, double lon, const std::string& lang);

/** Parse Photon reverse-geocode GeoJSON, preferring the closest feature with an exact house number. */
std::optional<ReverseAddressHit> parsePhotonReverse(const std::string& text, double queryLat, double queryLon, double maxDistM = 75.0);

/** Ask Photon for the address at `(lat, lon)` (cached; returns nullopt if offline or nothing nearby). */
Task<std::optional<ReverseAddressHit>> reverseGeocodePhoton(double lat, double lon, std::string lang);

/** Build a Nominatim administrative boundary search URL with GeoJSON polygon output. */
std::string nominatimBoundaryUrl(const std::string& q, std::optional<std::pair<double, double>> near, int limit, const std::string& lang);

/** Parse Nominatim JSONv2 output with polygon_geojson into prioritized administrative boundary hits. */
std::vector<AdminBoundaryHit> parseNominatimBoundaries(const std::string& text);

/** Query Nominatim for administrative city/municipality boundaries (empty if offline or none found). */
Task<std::vector<AdminBoundaryHit>> searchAdminBoundaries(std::string q, std::optional<std::pair<double, double>> near, int limit, std::string lang);

/** Convert a WGS84 AdminBoundaryHit into a local-world PlanZone (kind == "polygon"). */
PlanZone zoneFromAdminBoundary(const AdminBoundaryHit& hit, const std::function<std::pair<double, double>(double lat, double lon)>& worldFromLatLon);

}  // namespace fs
