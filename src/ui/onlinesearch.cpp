// SPDX-License-Identifier: AGPL-3.0-only
// 2.0: the online place search (ui/onlinesearch.h)
#include "ui/onlinesearch.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "core/js.h"
#include "platform/json.h"
#include "platform/plat.h"

namespace fs {

namespace {

/** Decimate very dense GeoJSON rings while preserving start/end and overall boundary shape. */
std::vector<double> parseGeoJsonRingLatLon(const Json& ringJson) {
  std::vector<double> raw;
  if (!ringJson.isArray()) return raw;
  raw.reserve(ringJson.array.size() * 2);
  for (const Json& pt : ringJson.array) {
    if (!pt.isArray() || pt.array.size() < 2 || !pt.array[0].isNumber() || !pt.array[1].isNumber()) continue;
    const double lon = pt.array[0].number;
    const double lat = pt.array[1].number;
    if (!std::isfinite(lat) || !std::isfinite(lon)) continue;
    raw.push_back(lat);
    raw.push_back(lon);
  }
  const size_t n = raw.size() / 2;
  if (n < 3) return {};
  constexpr size_t kMaxRingPts = 420;
  if (n <= kMaxRingPts) return raw;
  std::vector<double> slim;
  slim.reserve(kMaxRingPts * 2);
  const double step = static_cast<double>(n - 1) / static_cast<double>(kMaxRingPts - 1);
  for (size_t i = 0; i < kMaxRingPts; i++) {
    const size_t idx = std::min(n - 1, static_cast<size_t>(std::llround(static_cast<double>(i) * step)));
    slim.push_back(raw[idx * 2]);
    slim.push_back(raw[idx * 2 + 1]);
  }
  return slim;
}

int adminScore(const std::string& cls, const std::string& typ, const std::string& addrType) {
  int score = 0;
  if (cls == "boundary" && typ == "administrative") score += 40;
  else if (cls == "boundary") score += 25;
  else if (cls == "place") score += 15;
  if (addrType == "city" || addrType == "municipality" || addrType == "town") score += 30;
  else if (addrType == "borough" || addrType == "suburb" || addrType == "village") score += 22;
  else if (addrType == "county" || addrType == "district") score += 12;
  else if (addrType == "state") score += 5;
  return score;
}

}  // namespace

std::string photonUrl(const std::string& q, std::optional<std::pair<double, double>> near, int limit, const std::string& lang) {
  std::string url = std::string(PHOTON_API) + "?q=" + encodeURIComponent(q) + "&limit=" + std::to_string(limit);
  if (near) url += "&lat=" + toFixed(near->first, 4) + "&lon=" + toFixed(near->second, 4);
  if (lang == "de" || lang == "en" || lang == "fr" || lang == "it") url += "&lang=" + lang;
  return url;
}

std::vector<OnlinePlace> parsePhoton(const std::string& text) {
  std::vector<OnlinePlace> out;
  Json j;
  if (!Json::parse(text, j) || !j.isObject() || !j.at("features").isArray()) return out;
  for (const Json& f : j.at("features").array) {
    const Json& c = f.at("geometry").at("coordinates");
    if (!c.isArray() || c.array.size() < 2 || !c.array[0].isNumber() || !c.array[1].isNumber()) continue;
    const Json& p = f.at("properties");
    const auto str = [&p](const char* k) { return p.at(k).isString() ? p.at(k).str : std::string(); };
    OnlinePlace o;
    o.lon = c.array[0].number;
    o.lat = c.array[1].number;
    if (!std::isfinite(o.lat) || !std::isfinite(o.lon)) continue;
    o.name = str("name");
    const std::string street = str("street"), house = str("housenumber");
    if (o.name.empty()) o.name = house.empty() ? street : street + " " + house;
    else if (!street.empty() && o.name != street) o.name += ", " + (house.empty() ? street : street + " " + house);
    if (o.name.empty()) continue;
    // its town (where it is not the place itself), the state, the country
    std::vector<std::string> where;
    for (const char* k : {"city", "state", "country"}) {
      const std::string v = str(k);
      if (!v.empty() && v != o.name && (where.empty() || where.back() != v)) where.push_back(v);
    }
    o.detail = join(where, ", ");
    o.kind = str("osm_value");
    out.push_back(std::move(o));
  }
  return out;
}

Task<std::vector<OnlinePlace>> searchPhoton(std::string q, std::optional<std::pair<double, double>> near, int limit, std::string lang) {
  plat::Response res = co_await plat::fetch(photonUrl(q, near, limit, lang));
  // (a language the server does not know is refused with an error: then once more without asking for one)
  if (!res.ok() && res.status >= 400 && res.status < 500 && !lang.empty()) res = co_await plat::fetch(photonUrl(q, near, limit, ""));
  if (!res.ok()) co_return std::vector<OnlinePlace>();
  co_return parsePhoton(res.text());
}

std::string photonReverseUrl(double lat, double lon, const std::string& lang) {
  std::string url = std::string(PHOTON_REVERSE_API) + "?lat=" + toFixed(lat, 6) + "&lon=" + toFixed(lon, 6) + "&limit=4";
  if (lang == "de" || lang == "en" || lang == "fr" || lang == "it") url += "&lang=" + lang;
  return url;
}

std::optional<ReverseAddressHit> parsePhotonReverse(const std::string& text, double queryLat, double queryLon, double maxDistM) {
  Json j;
  if (!Json::parse(text, j) || !j.isObject() || !j.at("features").isArray()) return std::nullopt;
  const double cosLat = std::cos(queryLat * 0.017453292519943295);
  std::optional<ReverseAddressHit> best;
  double bestScore = 1e30;
  for (const Json& f : j.at("features").array) {
    const Json& c = f.at("geometry").at("coordinates");
    if (!c.isArray() || c.array.size() < 2 || !c.array[0].isNumber() || !c.array[1].isNumber()) continue;
    const double lon = c.array[0].number;
    const double lat = c.array[1].number;
    if (!std::isfinite(lat) || !std::isfinite(lon)) continue;
    const double dy = (lat - queryLat) * 111320.0;
    const double dx = (lon - queryLon) * 111320.0 * cosLat;
    const double distM = std::hypot(dx, dy);
    if (distM > maxDistM) continue;

    const Json& p = f.at("properties");
    const auto str = [&p](const char* k) { return p.at(k).isString() ? p.at(k).str : std::string(); };
    ReverseAddressHit h;
    h.lat = lat;
    h.lon = lon;
    h.name = str("name");
    h.street = str("street");
    h.houseNumber = str("housenumber");
    h.city = !str("city").empty() ? str("city") : (!str("town").empty() ? str("town") : (!str("village").empty() ? str("village") : str("district")));
    h.postcode = str("postcode");
    h.hasHouseNumber = !h.houseNumber.empty() && !h.street.empty();

    std::string addrLine;
    if (!h.street.empty()) addrLine = h.houseNumber.empty() ? h.street : (h.street + " " + h.houseNumber);
    if (!h.name.empty() && h.name != h.street && h.name != addrLine) {
      h.label = addrLine.empty() ? h.name : (h.name + " · " + addrLine);
    } else {
      h.label = addrLine;
    }
    if (h.label.empty()) continue;
    std::string loc;
    if (!h.postcode.empty() && !h.city.empty()) loc = h.postcode + " " + h.city;
    else if (!h.city.empty()) loc = h.city;
    if (!loc.empty() && h.label.find(h.city) == std::string::npos) h.label += ", " + loc;

    // Strongly prefer an exact house-number hit over a bare street/POI slightly closer to the tap.
    const double score = distM + (h.hasHouseNumber ? 0.0 : (!h.street.empty() ? 32.0 : 55.0));
    if (score < bestScore) {
      bestScore = score;
      best = std::move(h);
    }
  }
  return best;
}

Task<std::optional<ReverseAddressHit>> reverseGeocodePhoton(double lat, double lon, std::string lang) {
  if (!std::isfinite(lat) || !std::isfinite(lon)) co_return std::nullopt;
  static std::unordered_map<std::string, std::optional<ReverseAddressHit>> cache;
  const std::string key = toFixed(lat, 5) + "," + toFixed(lon, 5) + "|" + lang;
  if (auto it = cache.find(key); it != cache.end()) co_return it->second;
  plat::Response res = co_await plat::fetch(photonReverseUrl(lat, lon, lang));
  if (!res.ok() && res.status >= 400 && res.status < 500 && !lang.empty()) {
    res = co_await plat::fetch(photonReverseUrl(lat, lon, ""));
  }
  if (!res.ok()) co_return std::nullopt;
  std::optional<ReverseAddressHit> hit = parsePhotonReverse(res.text(), lat, lon);
  if (cache.size() >= 128) cache.clear();
  cache[key] = hit;
  co_return hit;
}

std::string nominatimBoundaryUrl(const std::string& q, std::optional<std::pair<double, double>> near, int limit, const std::string& lang) {
  std::string url = std::string(NOMINATIM_API) + "?q=" + encodeURIComponent(q) +
                    "&format=jsonv2&polygon_geojson=1&polygon_threshold=0.0002&addressdetails=1&limit=" +
                    std::to_string(std::clamp(limit, 1, 10));
  if (near) {
    const double dLat = 0.75, dLon = 1.1;
    url += "&viewbox=" + toFixed(near->second - dLon, 4) + "," + toFixed(near->first + dLat, 4) + "," +
           toFixed(near->second + dLon, 4) + "," + toFixed(near->first - dLat, 4) + "&bounded=0";
  }
  if (!lang.empty()) url += "&accept-language=" + encodeURIComponent(lang);
  return url;
}

std::vector<AdminBoundaryHit> parseNominatimBoundaries(const std::string& text) {
  struct Scored {
    int score = 0;
    AdminBoundaryHit hit;
  };
  std::vector<Scored> scored;
  Json arr;
  if (!Json::parse(text, arr) || !arr.isArray()) return {};

  for (const Json& item : arr.array) {
    if (!item.isObject()) continue;
    const auto str = [&item](const char* k) { return item.has(k) && item.at(k).isString() ? item.at(k).str : std::string(); };
    if (!item.has("geojson") || !item.at("geojson").isObject()) continue;
    const Json& gj = item.at("geojson");
    const std::string gtype = gj.has("type") && gj.at("type").isString() ? gj.at("type").str : "";
    if ((gtype != "Polygon" && gtype != "MultiPolygon") || !gj.has("coordinates") || !gj.at("coordinates").isArray()) continue;

    AdminBoundaryHit hit;
    hit.name = str("name");
    hit.displayName = str("display_name");
    if (hit.name.empty() && !hit.displayName.empty()) {
      const size_t comma = hit.displayName.find(',');
      hit.name = comma == std::string::npos ? hit.displayName : hit.displayName.substr(0, comma);
    }
    if (hit.name.empty()) continue;

    const std::string cls = str("category").empty() ? str("class") : str("category");
    const std::string typ = str("type");
    const std::string addrType = str("addresstype");
    hit.adminType = !addrType.empty() ? addrType : (!typ.empty() ? typ : "administrative");

    const std::string latS = str("lat"), lonS = str("lon");
    hit.lat = latS.empty() ? 0.0 : jsNumber(latS);
    hit.lon = lonS.empty() ? 0.0 : jsNumber(lonS);
    if (!std::isfinite(hit.lat) || !std::isfinite(hit.lon)) continue;

    auto addPolygon = [&](const Json& ringsJson) {
      if (!ringsJson.isArray() || ringsJson.array.empty()) return;
      std::vector<std::vector<double>> rings;
      for (const Json& rj : ringsJson.array) {
        std::vector<double> r = parseGeoJsonRingLatLon(rj);
        if (r.size() >= 6) rings.push_back(std::move(r));
      }
      if (!rings.empty()) hit.polygonsLatLon.push_back(std::move(rings));
    };

    if (gtype == "Polygon") {
      addPolygon(gj.at("coordinates"));
    } else if (gtype == "MultiPolygon") {
      for (const Json& polyJson : gj.at("coordinates").array) addPolygon(polyJson);
    }
    if (hit.polygonsLatLon.empty()) continue;

    scored.push_back(Scored{adminScore(cls, typ, addrType), std::move(hit)});
  }

  std::stable_sort(scored.begin(), scored.end(), [](const Scored& a, const Scored& b) { return a.score > b.score; });
  std::vector<AdminBoundaryHit> out;
  out.reserve(scored.size());
  for (auto& s : scored) out.push_back(std::move(s.hit));
  return out;
}

Task<std::vector<AdminBoundaryHit>> searchAdminBoundaries(std::string q, std::optional<std::pair<double, double>> near, int limit, std::string lang) {
  plat::Request req;
  req.url = nominatimBoundaryUrl(q, near, limit, lang);
  req.headers = {{"Accept", "application/json"}};
#if !defined(__EMSCRIPTEN__)
  req.headers.emplace_back("User-Agent", "DriveSim/3.0.4 (+https://drivesim.org)");
#endif
  plat::Response res = co_await plat::fetch(std::move(req));
  if (!res.ok()) co_return std::vector<AdminBoundaryHit>();
  co_return parseNominatimBoundaries(res.text());
}

PlanZone zoneFromAdminBoundary(const AdminBoundaryHit& hit, const std::function<std::pair<double, double>(double lat, double lon)>& worldFromLatLon) {
  PlanZone z;
  z.kind = "polygon";
  z.name = hit.name;
  z.adminLevel = hit.adminType.empty() ? "administrative" : hit.adminType;
  z.boundarySource = "osm";
  if (!worldFromLatLon) return z;

  for (const auto& ringsLatLon : hit.polygonsLatLon) {
    if (ringsLatLon.empty()) continue;
    ZonePolygon zp;
    auto convertRing = [&](const std::vector<double>& ll) {
      std::vector<double> w;
      w.reserve(ll.size());
      for (size_t i = 0; i + 1 < ll.size(); i += 2) {
        const auto [wx, wz] = worldFromLatLon(ll[i], ll[i + 1]);
        if (std::isfinite(wx) && std::isfinite(wz)) {
          w.push_back(wx);
          w.push_back(wz);
        }
      }
      return w;
    };
    zp.outer = convertRing(ringsLatLon[0]);
    if (zp.outer.size() < 6) continue;
    for (size_t r = 1; r < ringsLatLon.size(); r++) {
      std::vector<double> h = convertRing(ringsLatLon[r]);
      if (h.size() >= 6) zp.holes.push_back(std::move(h));
    }
    z.polygons.push_back(std::move(zp));
  }
  finalizePolygonZone(z);
  return z;
}

}  // namespace fs
