// SPDX-License-Identifier: AGPL-3.0-only
#include "world/osmpaths.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "core/js.h"
#include "platform/json.h"
#include "platform/plat.h"
#include "world/lanes.h"
#include "world/types.h"

namespace fs {

namespace {

constexpr const char* kOverpassPrimary = "https://overpass-api.de/api/interpreter";
constexpr const char* kOverpassBackup = "https://overpass.kumi.systems/api/interpreter";
constexpr const char* kCachePrefix = "fahrsim.osmPaths.v1.";
constexpr size_t kMaxCachedWays = 3500;
constexpr size_t kMaxCachedJsonBytes = 420000;

std::string tagStr(const Json& tags, const char* key) {
  if (!tags.isObject() || !tags.has(key)) return {};
  const Json& v = tags.at(key);
  return v.isString() ? v.str : std::string();
}

bool isBikeableOsmTags(const Json& tags, std::string& outKind, bool& outBikeDesignated) {
  const std::string hw = tagStr(tags, "highway");
  if (hw != "cycleway" && hw != "pedestrian" && hw != "footway" && hw != "path" && hw != "bridleway") return false;

  const std::string access = tagStr(tags, "access");
  if (access == "private" || access == "no" || access == "customers" || access == "military") return false;

  const std::string bicycle = tagStr(tags, "bicycle");
  if (bicycle == "no" || bicycle == "dismount" || bicycle == "private" || bicycle == "prohibited") return false;

  const std::string indoor = tagStr(tags, "indoor");
  if (indoor == "yes") return false;

  const std::string fw = tagStr(tags, "footway");
  if (hw == "footway" && (fw == "crossing" || fw == "sidewalk" || fw == "link" || fw == "traffic_island" || fw == "access_aisle")) {
    return false;
  }

  // Exclude alpine hiking trails, extreme MTB grades, and unrideable surfaces
  if (!tagStr(tags, "sac_scale").empty()) return false;
  const std::string mtb = tagStr(tags, "mtb:scale");
  if (!mtb.empty() && mtb[0] >= '3' && mtb[0] <= '6') return false;

  const std::string surf = tagStr(tags, "surface");
  if (surf == "sand" || surf == "mud" || surf == "rock" || surf == "scree" || surf == "marsh" || surf == "swamp" || surf == "ice" || surf == "snow") {
    return false;
  }
  const std::string smooth = tagStr(tags, "smoothness");
  if (smooth == "impassable" || smooth == "very_horrible") return false;

  if (hw == "bridleway" && bicycle != "yes" && bicycle != "designated" && bicycle != "permissive") return false;

  outKind = hw;
  outBikeDesignated = (hw == "cycleway" || bicycle == "designated" || bicycle == "yes" || bicycle == "official" || bicycle == "permissive");
  return true;
}

int classifyTurnAngle(double ax, double az, double bx, double bz) {
  const double la = std::hypot(ax, az);
  const double lb = std::hypot(bx, bz);
  if (la < 1e-4 || lb < 1e-4) return TURN_STRAIGHT;
  const double ux = ax / la, uz = az / la;
  const double vx = bx / lb, vz = bz / lb;
  const double dot = std::clamp(ux * vx + uz * vz, -1.0, 1.0);
  const double ang = std::acos(dot);
  if (ang <= 0.62) return TURN_STRAIGHT;
  if (ang > 2.80) return TURN_UTURN;
  // Right-handed XZ plane (+x east, +z south): cross = ux*vz - uz*vx > 0 turns right, < 0 turns left.
  const double cross = ux * vz - uz * vx;
  return cross > 0.0 ? TURN_RIGHT : TURN_LEFT;
}

int64_t cellKey(int cx, int cz) {
  return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
}

void rebuildReverseAdjacency(RouteGraph& g) {
  const size_t n = static_cast<size_t>(std::max(0, g.n));
  std::vector<uint32_t> count(n + 1, 0);
  for (uint32_t t : g.to) {
    if (t < n) count[static_cast<size_t>(t) + 1]++;
  }
  for (size_t w = 0; w < n; ++w) count[w + 1] += count[w];
  g.firstIn = count;
  g.from.assign(g.to.size(), 0);
  g.inTurn.assign(g.to.size(), 0);
  std::vector<uint32_t> fill(count.begin(), count.begin() + static_cast<ptrdiff_t>(n));
  for (size_t w = 0; w < n; ++w) {
    for (uint32_t k = g.first[w]; k < g.first[w + 1]; ++k) {
      const uint32_t t = g.to[k];
      if (t >= n) continue;
      const uint32_t at = fill[t]++;
      g.from[at] = static_cast<uint32_t>(w);
      g.inTurn[at] = k;
    }
  }
}

}  // namespace

std::string overpassBikeablePathsQuery(double southLat, double westLon, double northLat, double eastLon) {
  const double s = std::min(southLat, northLat);
  const double n = std::max(southLat, northLat);
  const double w = std::min(westLon, eastLon);
  const double e = std::max(westLon, eastLon);
  // Clamp overly huge boxes around their centre so Overpass stays responsive on mobile connections.
  const double cLat = 0.5 * (s + n);
  const double cLon = 0.5 * (w + e);
  const double halfLat = std::min(0.11, std::max(0.004, 0.5 * (n - s)));
  const double halfLon = std::min(0.16, std::max(0.005, 0.5 * (e - w)));
  const std::string bb = toFixed(cLat - halfLat, 5) + "," + toFixed(cLon - halfLon, 5) + "," +
                         toFixed(cLat + halfLat, 5) + "," + toFixed(cLon + halfLon, 5);
  return "[out:json][timeout:14];("
         "way[\"highway\"=\"cycleway\"][\"access\"!=\"private\"][\"bicycle\"!=\"no\"](" + bb + ");"
         "way[\"highway\"=\"pedestrian\"][\"access\"!=\"private\"][\"bicycle\"!=\"no\"](" + bb + ");"
         "way[\"highway\"=\"footway\"][\"access\"!=\"private\"][\"bicycle\"!=\"no\"][\"footway\"!~\"^(crossing|sidewalk|link|traffic_island)$\"][\"indoor\"!=\"yes\"](" + bb + ");"
         "way[\"highway\"=\"path\"][\"access\"!=\"private\"][\"bicycle\"!=\"no\"][\"sac_scale\"!~\".\"][\"indoor\"!=\"yes\"](" + bb + ");"
         "way[\"highway\"=\"bridleway\"][\"bicycle\"~\"^(yes|designated|permissive)$\"](" + bb + ");"
         ");out geom;";
}

std::vector<OsmPathWay> parseOverpassBikeablePaths(
    const std::string& jsonText,
    const std::function<std::pair<double, double>(double lat, double lon)>& worldFromLatLon) {
  std::vector<OsmPathWay> out;
  if (!worldFromLatLon || jsonText.empty()) return out;
  Json root;
  if (!Json::parse(jsonText, root) || !root.isObject() || !root.has("elements") || !root.at("elements").isArray()) {
    return out;
  }
  std::unordered_set<int64_t> seenIds;
  const auto& elems = root.at("elements").array;
  out.reserve(std::min<size_t>(elems.size(), 4000));

  for (const Json& el : elems) {
    if (!el.isObject()) continue;
    if (tagStr(el, "type") != "way") continue;
    if (!el.has("tags") || !el.at("tags").isObject()) continue;
    if (!el.has("geometry") || !el.at("geometry").isArray()) continue;

    std::string kind;
    bool bikeDesig = false;
    if (!isBikeableOsmTags(el.at("tags"), kind, bikeDesig)) continue;

    const int64_t osmId = (el.has("id") && el.at("id").isNumber()) ? static_cast<int64_t>(el.at("id").number) : 0;
    if (osmId > 0 && !seenIds.insert(osmId).second) continue;

    const auto& geom = el.at("geometry").array;
    if (geom.size() < 2) continue;

    OsmPathWay way;
    way.osmId = osmId;
    way.kind = std::move(kind);
    way.name = tagStr(el.at("tags"), "name");
    way.surface = tagStr(el.at("tags"), "surface");
    way.bikeDesignated = bikeDesig;
    way.minX = 1e30f;
    way.minZ = 1e30f;
    way.maxX = -1e30f;
    way.maxZ = -1e30f;
    way.pts.reserve(geom.size() * 2);

    double totalLen = 0.0;
    for (const Json& pt : geom) {
      if (!pt.isObject() || !pt.has("lat") || !pt.has("lon") || !pt.at("lat").isNumber() || !pt.at("lon").isNumber()) continue;
      const double lat = pt.at("lat").number;
      const double lon = pt.at("lon").number;
      if (!std::isfinite(lat) || !std::isfinite(lon)) continue;
      const auto [wx, wz] = worldFromLatLon(lat, lon);
      if (!std::isfinite(wx) || !std::isfinite(wz)) continue;
      const float fx = static_cast<float>(wx);
      const float fz = static_cast<float>(wz);
      if (way.pts.size() >= 2) {
        const double seg = std::hypot(wx - static_cast<double>(way.pts[way.pts.size() - 2]),
                                      wz - static_cast<double>(way.pts.back()));
        if (seg < 0.75) continue;
        totalLen += seg;
      }
      way.pts.push_back(fx);
      way.pts.push_back(fz);
      way.minX = std::min(way.minX, fx);
      way.minZ = std::min(way.minZ, fz);
      way.maxX = std::max(way.maxX, fx);
      way.maxZ = std::max(way.maxZ, fz);
    }
    if (way.pts.size() < 4 || totalLen < 4.0) continue;
    out.push_back(std::move(way));
  }
  return out;
}

std::optional<OsmPathNetwork> loadCachedOsmPaths(const std::string& cacheKey) {
  if (cacheKey.empty()) return std::nullopt;
  const std::optional<std::string> raw = plat::localStorage().getItem(std::string(kCachePrefix) + cacheKey);
  if (!raw || raw->empty()) return std::nullopt;
  Json j;
  if (!Json::parse(*raw, j) || !j.isObject() || !j.has("ways") || !j.at("ways").isArray()) return std::nullopt;
  OsmPathNetwork net;
  net.version = 1;
  net.minX = (j.has("minX") && j.at("minX").isNumber()) ? j.at("minX").number : 0.0;
  net.minZ = (j.has("minZ") && j.at("minZ").isNumber()) ? j.at("minZ").number : 0.0;
  net.maxX = (j.has("maxX") && j.at("maxX").isNumber()) ? j.at("maxX").number : 0.0;
  net.maxZ = (j.has("maxZ") && j.at("maxZ").isNumber()) ? j.at("maxZ").number : 0.0;
  for (const Json& wj : j.at("ways").array) {
    if (!wj.isObject() || !wj.has("p") || !wj.at("p").isArray()) continue;
    const auto& pa = wj.at("p").array;
    if (pa.size() < 4) continue;
    OsmPathWay w;
    w.osmId = (wj.has("id") && wj.at("id").isNumber()) ? static_cast<int64_t>(wj.at("id").number) : 0;
    w.kind = tagStr(wj, "k");
    if (w.kind.empty()) w.kind = "footway";
    w.name = tagStr(wj, "n");
    w.bikeDesignated = wj.has("b") && wj.at("b").isBool() && wj.at("b").boolean;
    w.minX = 1e30f;
    w.minZ = 1e30f;
    w.maxX = -1e30f;
    w.maxZ = -1e30f;
    w.pts.reserve(pa.size());
    for (size_t i = 0; i + 1 < pa.size(); i += 2) {
      if (!pa[i].isNumber() || !pa[i + 1].isNumber()) continue;
      const float fx = static_cast<float>(pa[i].number);
      const float fz = static_cast<float>(pa[i + 1].number);
      w.pts.push_back(fx);
      w.pts.push_back(fz);
      w.minX = std::min(w.minX, fx);
      w.minZ = std::min(w.minZ, fz);
      w.maxX = std::max(w.maxX, fx);
      w.maxZ = std::max(w.maxZ, fz);
    }
    if (w.pts.size() >= 4) net.ways.push_back(std::move(w));
  }
  if (net.ways.empty()) return std::nullopt;
  return net;
}

void saveCachedOsmPaths(const std::string& cacheKey, const OsmPathNetwork& net) {
  if (cacheKey.empty() || net.ways.empty()) return;
  Json root = Json::makeObject();
  root.set("minX", jsRound(net.minX));
  root.set("minZ", jsRound(net.minZ));
  root.set("maxX", jsRound(net.maxX));
  root.set("maxZ", jsRound(net.maxZ));
  Json arr = Json::makeArray();
  size_t approxBytes = 64;
  for (size_t i = 0; i < net.ways.size() && i < kMaxCachedWays; ++i) {
    const OsmPathWay& w = net.ways[i];
    const size_t est = 40 + w.name.size() + w.pts.size() * 7;
    if (approxBytes + est > kMaxCachedJsonBytes) break;
    approxBytes += est;
    Json wj = Json::makeObject();
    if (w.osmId > 0) wj.set("id", static_cast<double>(w.osmId));
    wj.set("k", w.kind);
    if (!w.name.empty()) wj.set("n", w.name);
    if (w.bikeDesignated) wj.set("b", true);
    Json pa = Json::makeArray();
    for (float v : w.pts) pa.push(jsRound(static_cast<double>(v) * 2.0) * 0.5);
    wj.set("p", std::move(pa));
    arr.push(std::move(wj));
  }
  root.set("ways", std::move(arr));
  try {
    plat::localStorage().setItem(std::string(kCachePrefix) + cacheKey, root.stringify());
  } catch (...) {
  }
}

Task<std::optional<OsmPathNetwork>> fetchOverpassBikeablePaths(
    double southLat,
    double westLon,
    double northLat,
    double eastLon,
    std::function<std::pair<double, double>(double lat, double lon)> worldFromLatLon,
    std::string cacheKey) {
  if (!worldFromLatLon) co_return std::nullopt;
  if (!cacheKey.empty()) {
    if (auto cached = loadCachedOsmPaths(cacheKey)) {
      co_return cached;
    }
  }

  const std::string ql = overpassBikeablePathsQuery(southLat, westLon, northLat, eastLon);
  const std::string encoded = encodeURIComponent(ql);
  std::string bodyText;
  for (const char* endpoint : {kOverpassPrimary, kOverpassBackup}) {
    plat::Request req;
    req.url = std::string(endpoint) + "?data=" + encoded;
    req.headers = {{"Accept", "application/json"}};
#if !defined(__EMSCRIPTEN__)
    req.headers.emplace_back("User-Agent", "DriveSim/3.3.3 (+https://drivesim.org)");
#endif
    plat::Response res = co_await plat::fetch(std::move(req));
    if (res.ok() && !res.body.empty()) {
      bodyText = res.text();
      if (!bodyText.empty() && bodyText.find("\"elements\"") != std::string::npos) break;
    }
  }
  if (bodyText.empty()) co_return std::nullopt;

  std::vector<OsmPathWay> ways = parseOverpassBikeablePaths(bodyText, worldFromLatLon);
  if (ways.empty()) co_return std::nullopt;

  OsmPathNetwork net;
  net.version = 1;
  const auto [xA, zA] = worldFromLatLon(southLat, westLon);
  const auto [xB, zB] = worldFromLatLon(northLat, eastLon);
  net.minX = std::min(xA, xB);
  net.maxX = std::max(xA, xB);
  net.minZ = std::min(zA, zB);
  net.maxZ = std::max(zA, zB);
  for (const OsmPathWay& w : ways) {
    net.minX = std::min(net.minX, static_cast<double>(w.minX));
    net.maxX = std::max(net.maxX, static_cast<double>(w.maxX));
    net.minZ = std::min(net.minZ, static_cast<double>(w.minZ));
    net.maxZ = std::max(net.maxZ, static_cast<double>(w.maxZ));
  }
  net.ways = std::move(ways);
  if (!cacheKey.empty()) saveCachedOsmPaths(cacheKey, net);
  co_return net;
}

OsmAugmentedGraph augmentRouteGraphWithOsmPaths(const RouteGraph& base, const OsmPathNetwork& paths) {
  OsmAugmentedGraph out;
  out.graph = base;
  const size_t baseWays = static_cast<size_t>(std::max(0, base.n));
  out.baseEdgeCount = static_cast<int>(baseWays >> 1);
  if (paths.ways.empty() || baseWays == 0) return out;

  // 1. Spatially index non-motorway, non-private road junction coordinates of `base` so OSM paths stitch cleanly.
  struct BaseNode {
    float x = 0;
    float z = 0;
    std::vector<uint32_t> inWays;
    std::vector<uint32_t> outWays;
  };
  constexpr double kRoadCell = 20.0;
  std::vector<BaseNode> baseNodes;
  std::unordered_map<int64_t, std::vector<size_t>> baseGrid;
  baseNodes.reserve(baseWays / 2 + 16);

  auto findOrCreateBaseNode = [&](float x, float z) -> size_t {
    const int cx = static_cast<int>(std::floor(x / kRoadCell));
    const int cz = static_cast<int>(std::floor(z / kRoadCell));
    for (int dz = -1; dz <= 1; ++dz) {
      for (int dx = -1; dx <= 1; ++dx) {
        auto it = baseGrid.find(cellKey(cx + dx, cz + dz));
        if (it == baseGrid.end()) continue;
        for (size_t id : it->second) {
          if (std::hypot(baseNodes[id].x - x, baseNodes[id].z - z) <= 2.5) return id;
        }
      }
    }
    const size_t id = baseNodes.size();
    baseNodes.push_back(BaseNode{x, z, {}, {}});
    baseGrid[cellKey(cx, cz)].push_back(id);
    return id;
  };

  // 3.2.0: Also spatially index base road segments so footpaths joining the middle of long road edges (>18 m from
  // endpoints) stitch smoothly onto the road network instead of staying unreachable isolated islands!
  struct BaseSeg {
    float x0 = 0, z0 = 0, x1 = 0, z1 = 0;
    size_t nStart = 0;
    size_t nEnd = 0;
  };
  constexpr double kSegCell = 40.0;
  std::vector<BaseSeg> baseSegs;
  std::unordered_map<int64_t, std::vector<size_t>> segGrid;
  baseSegs.reserve(baseWays / 2 + 16);

  for (size_t w = 0; w < baseWays; ++w) {
    if (base.len[w] <= 0.0f) continue;
    // Never stitch footpaths onto motorways/expressways or roads explicitly barring bikes/all traffic.
    // Motor-restricted bike-legal streets (e.g. ZOB / transit hubs / school service zones) stay stitchable!
    if (base.cls[w] <= TRUNK_LINK) continue;
    if (!base.no.empty() && (base.no[w] & (NO_ALL | NO_BICYCLE)) != 0) continue;
    const size_t nStart = findOrCreateBaseNode(base.x0[w], base.z0[w]);
    const size_t nEnd = findOrCreateBaseNode(base.x1[w], base.z1[w]);
    baseNodes[nStart].outWays.push_back(static_cast<uint32_t>(w));
    baseNodes[nEnd].inWays.push_back(static_cast<uint32_t>(w));
    // Index each undirected road edge once (prefer even way, or odd if one-way).
    if ((w & 1u) == 0 || base.len[w ^ 1u] <= 0.0f) {
      const size_t sid = baseSegs.size();
      baseSegs.push_back(BaseSeg{base.x0[w], base.z0[w], base.x1[w], base.z1[w], nStart, nEnd});
      const double pad = 20.0;
      const int minCx = static_cast<int>(std::floor((std::min(base.x0[w], base.x1[w]) - pad) / kSegCell));
      const int maxCx = static_cast<int>(std::floor((std::max(base.x0[w], base.x1[w]) + pad) / kSegCell));
      const int minCz = static_cast<int>(std::floor((std::min(base.z0[w], base.z1[w]) - pad) / kSegCell));
      const int maxCz = static_cast<int>(std::floor((std::max(base.z0[w], base.z1[w]) + pad) / kSegCell));
      // Guard against unusually long edges flooding the hash map
      if ((maxCx - minCx) <= 24 && (maxCz - minCz) <= 24) {
        for (int cz = minCz; cz <= maxCz; ++cz) {
          for (int cx = minCx; cx <= maxCx; ++cx) {
            segGrid[cellKey(cx, cz)].push_back(sid);
          }
        }
      }
    }
  }

  struct SegHit {
    size_t targetBaseNode = 0;
    float projX = 0;
    float projZ = 0;
    double distToSeg = 1e18;
    double stitchLen = 1e18;
  };
  auto nearestBaseSeg = [&](float x, float z, double maxRadiusM) -> std::optional<SegHit> {
    const int cx = static_cast<int>(std::floor(x / kSegCell));
    const int cz = static_cast<int>(std::floor(z / kSegCell));
    auto it = segGrid.find(cellKey(cx, cz));
    if (it == segGrid.end()) return std::nullopt;
    double bestD2 = maxRadiusM * maxRadiusM;
    std::optional<SegHit> best;
    for (size_t sid : it->second) {
      const BaseSeg& sg = baseSegs[sid];
      const double dx = static_cast<double>(sg.x1 - sg.x0);
      const double dz = static_cast<double>(sg.z1 - sg.z0);
      const double l2 = dx * dx + dz * dz;
      if (l2 < 1.0) continue;
      const double t = std::clamp(((static_cast<double>(x) - sg.x0) * dx + (static_cast<double>(z) - sg.z0) * dz) / l2, 0.0, 1.0);
      const double px = sg.x0 + t * dx;
      const double pz = sg.z0 + t * dz;
      const double rx = static_cast<double>(x) - px;
      const double rz = static_cast<double>(z) - pz;
      const double d2 = rx * rx + rz * rz;
      if (d2 < bestD2) {
        const size_t bn = (t <= 0.5) ? sg.nStart : sg.nEnd;
        const double toBn = std::hypot(px - baseNodes[bn].x, pz - baseNodes[bn].z);
        if (toBn <= 180.0) {
          bestD2 = d2;
          best = SegHit{bn, static_cast<float>(px), static_cast<float>(pz), std::sqrt(d2), std::sqrt(d2) + toBn};
        }
      }
    }
    return best;
  };

  auto nearestBaseNode = [&](float x, float z, double maxRadiusM) -> int {
    const int cx = static_cast<int>(std::floor(x / kRoadCell));
    const int cz = static_cast<int>(std::floor(z / kRoadCell));
    double bestD2 = maxRadiusM * maxRadiusM;
    int bestId = -1;
    for (int dz = -1; dz <= 1; ++dz) {
      for (int dx = -1; dx <= 1; ++dx) {
        auto it = baseGrid.find(cellKey(cx + dx, cz + dz));
        if (it == baseGrid.end()) continue;
        for (size_t id : it->second) {
          const double ddx = static_cast<double>(baseNodes[id].x - x);
          const double ddz = static_cast<double>(baseNodes[id].z - z);
          const double d2 = ddx * ddx + ddz * ddz;
          if (d2 < bestD2) {
            bestD2 = d2;
            bestId = static_cast<int>(id);
          }
        }
      }
    }
    return bestId;
  };

  // 2. Build merged vertex graph for all OSM footpaths (merging path vertices within 3.5 m) and split at junctions / road snaps.
  struct PathNode {
    float x = 0;
    float z = 0;
    int snapBaseNode = -1;
    int degree = 0;
  };
  constexpr double kPathCell = 8.0;
  std::vector<PathNode> pathNodes;
  std::unordered_map<int64_t, std::vector<int>> pathGrid;

  auto getPathNode = [&](float x, float z, bool isEndpoint) -> int {
    const int cx = static_cast<int>(std::floor(x / kPathCell));
    const int cz = static_cast<int>(std::floor(z / kPathCell));
    for (int dz = -1; dz <= 1; ++dz) {
      for (int dx = -1; dx <= 1; ++dx) {
        auto it = pathGrid.find(cellKey(cx + dx, cz + dz));
        if (it == pathGrid.end()) continue;
        for (int nid : it->second) {
          if (std::hypot(pathNodes[static_cast<size_t>(nid)].x - x, pathNodes[static_cast<size_t>(nid)].z - z) <= 3.5) {
            if (isEndpoint && pathNodes[static_cast<size_t>(nid)].snapBaseNode < 0) {
              pathNodes[static_cast<size_t>(nid)].snapBaseNode = nearestBaseNode(x, z, 18.0);
            }
            return nid;
          }
        }
      }
    }
    const int nid = static_cast<int>(pathNodes.size());
    PathNode pn;
    pn.x = x;
    pn.z = z;
    pn.snapBaseNode = nearestBaseNode(x, z, isEndpoint ? 18.0 : 10.0);
    pathNodes.push_back(pn);
    pathGrid[cellKey(cx, cz)].push_back(nid);
    return nid;
  };

  std::vector<std::vector<int>> wayNodeIds(paths.ways.size());
  for (size_t wi = 0; wi < paths.ways.size(); ++wi) {
    const OsmPathWay& pw = paths.ways[wi];
    const size_t nPts = pw.pts.size() / 2;
    if (nPts < 2) continue;
    std::vector<int>& nids = wayNodeIds[wi];
    nids.reserve(nPts);
    for (size_t i = 0; i < nPts; ++i) {
      const bool endp = (i == 0 || i + 1 == nPts);
      const int nid = getPathNode(pw.pts[i * 2], pw.pts[i * 2 + 1], endp);
      if (nids.empty() || nids.back() != nid) {
        nids.push_back(nid);
      }
    }
    for (size_t i = 0; i < nids.size(); ++i) {
      int degAdd = 0;
      if (i > 0) degAdd++;
      if (i + 1 < nids.size()) degAdd++;
      pathNodes[static_cast<size_t>(nids[i])].degree += degAdd;
    }
  }

  // Split each OSM way at endpoints, intersections (degree != 2), and road-network stitch points.
  struct NewEdge {
    int nodeA = -1;
    int nodeB = -1;
    float len = 0.0f;
    std::vector<float> poly;
    std::string name;
  };
  std::vector<NewEdge> newEdges;
  newEdges.reserve(paths.ways.size() * 2);

  for (size_t wi = 0; wi < paths.ways.size(); ++wi) {
    const std::vector<int>& nids = wayNodeIds[wi];
    if (nids.size() < 2) continue;
    size_t segStart = 0;
    for (size_t i = 1; i < nids.size(); ++i) {
      const bool isSplit = (i + 1 == nids.size()) ||
                           (pathNodes[static_cast<size_t>(nids[i])].degree != 2) ||
                           (pathNodes[static_cast<size_t>(nids[i])].snapBaseNode >= 0);
      if (!isSplit) continue;
      const int na = nids[segStart];
      const int nb = nids[i];
      if (na != nb) {
        NewEdge ne;
        ne.nodeA = na;
        ne.nodeB = nb;
        ne.name = paths.ways[wi].name;
        double segLen = 0.0;
        ne.poly.reserve((i - segStart + 1) * 2);
        for (size_t k = segStart; k <= i; ++k) {
          const PathNode& pn = pathNodes[static_cast<size_t>(nids[k])];
          if (ne.poly.size() >= 2) {
            segLen += std::hypot(static_cast<double>(pn.x - ne.poly[ne.poly.size() - 2]),
                                 static_cast<double>(pn.z - ne.poly.back()));
          }
          ne.poly.push_back(pn.x);
          ne.poly.push_back(pn.z);
        }
        if (segLen >= 2.0) {
          ne.len = static_cast<float>(segLen);
          newEdges.push_back(std::move(ne));
        }
      }
      segStart = i;
    }
  }

  // 3.2.0: Stitch unmatched footpath endpoints / junctions that meet the middle of a base road edge (> 18 m from
  // endpoints) via a clean road-shoulder connector to the nearer base junction node.
  const size_t origPathNodes = pathNodes.size();
  for (size_t ni = 0; ni < origPathNodes; ++ni) {
    if (pathNodes[ni].snapBaseNode >= 0) continue;
    if (pathNodes[ni].degree == 0) continue;
    if (pathNodes[ni].degree == 2) continue;  // Only endpoints (deg 1) and path junctions (deg >= 3)
    const auto hit = nearestBaseSeg(pathNodes[ni].x, pathNodes[ni].z, 18.0);
    if (!hit) continue;
    const BaseNode& bn = baseNodes[hit->targetBaseNode];
    const int stitchNodeId = static_cast<int>(pathNodes.size());
    PathNode sn;
    sn.x = bn.x;
    sn.z = bn.z;
    sn.snapBaseNode = static_cast<int>(hit->targetBaseNode);
    sn.degree = 1;
    pathNodes.push_back(sn);
    NewEdge ne;
    ne.nodeA = static_cast<int>(ni);
    ne.nodeB = stitchNodeId;
    ne.len = static_cast<float>(std::max(2.0, hit->stitchLen));
    ne.poly = {pathNodes[ni].x, pathNodes[ni].z, hit->projX, hit->projZ, bn.x, bn.z};
    newEdges.push_back(std::move(ne));
  }
  if (newEdges.empty()) return out;

  // 3. Append new footpath ways to `out.graph` and construct complete forward + reverse CSR adjacency.
  RouteGraph& g = out.graph;
  const size_t extraWays = newEdges.size() * 2;
  const size_t totalWays = baseWays + extraWays;
  g.n = static_cast<int>(totalWays);
  g.len.resize(totalWays, 0.0f);
  g.secs.resize(totalWays, 0.0f);
  g.kind.resize(totalWays, 0);
  g.cls.resize(totalWays, TRACK);
  g.x0.resize(totalWays, 0.0f);
  g.z0.resize(totalWays, 0.0f);
  g.x1.resize(totalWays, 0.0f);
  g.z1.resize(totalWays, 0.0f);
  if (g.no.size() < baseWays) g.no.resize(baseWays, 0);
  g.no.resize(totalWays, 0);

  out.extraEdgePolys.reserve(newEdges.size());
  out.extraEdgeNames.reserve(newEdges.size());

  std::vector<std::vector<uint32_t>> pathNodeIn(pathNodes.size());
  std::vector<std::vector<uint32_t>> pathNodeOut(pathNodes.size());

  for (size_t i = 0; i < newEdges.size(); ++i) {
    const NewEdge& ne = newEdges[i];
    const size_t w0 = baseWays + i * 2;
    const size_t w1 = w0 + 1;
    const PathNode& pa = pathNodes[static_cast<size_t>(ne.nodeA)];
    const PathNode& pb = pathNodes[static_cast<size_t>(ne.nodeB)];
    const float secs = std::max(0.5f, ne.len / 4.2f);  // ~15 km/h realistic bicycle speed on paths
    const uint8_t kind = static_cast<uint8_t>(RG_MINOR | RG_NARROW | RG_URBAN | RG_BIKE_FOOTPATH);
    const uint8_t noMask = static_cast<uint8_t>(NO_MOTOR | NO_BUS);

    g.len[w0] = g.len[w1] = ne.len;
    g.secs[w0] = g.secs[w1] = secs;
    g.kind[w0] = g.kind[w1] = kind;
    g.cls[w0] = g.cls[w1] = static_cast<uint8_t>(TRACK);
    g.no[w0] = g.no[w1] = noMask;
    g.x0[w0] = pa.x;
    g.z0[w0] = pa.z;
    g.x1[w0] = pb.x;
    g.z1[w0] = pb.z;
    g.x0[w1] = pb.x;
    g.z0[w1] = pb.z;
    g.x1[w1] = pa.x;
    g.z1[w1] = pa.z;

    pathNodeOut[static_cast<size_t>(ne.nodeA)].push_back(static_cast<uint32_t>(w0));
    pathNodeIn[static_cast<size_t>(ne.nodeB)].push_back(static_cast<uint32_t>(w0));
    pathNodeOut[static_cast<size_t>(ne.nodeB)].push_back(static_cast<uint32_t>(w1));
    pathNodeIn[static_cast<size_t>(ne.nodeA)].push_back(static_cast<uint32_t>(w1));

    out.extraEdgePolys.push_back(ne.poly);
    out.extraEdgeNames.push_back(ne.name);
  }

  // Collect extra outgoing turns for both base ways (stitching onto paths) and new path ways.
  struct ExtraConn {
    uint32_t to = 0;
    uint8_t turn = TURN_STRAIGHT;
    float across = 2.0f;
  };
  std::vector<std::vector<ExtraConn>> extraOut(totalWays);
  auto addConn = [&](uint32_t fromW, uint32_t toW, uint8_t tk, float ac) {
    if (fromW >= totalWays || toW >= totalWays || g.len[fromW] <= 0.0f || g.len[toW] <= 0.0f) return;
    auto& dst = extraOut[fromW];
    for (const ExtraConn& c : dst) {
      if (c.to == toW) return;
    }
    dst.push_back(ExtraConn{toW, tk, ac});
  };

  auto wayDir = [&](uint32_t w, bool atEnd) -> std::pair<double, double> {
    if (w < baseWays) {
      return {static_cast<double>(g.x1[w] - g.x0[w]), static_cast<double>(g.z1[w] - g.z0[w])};
    }
    const size_t ei = (w - baseWays) >> 1;
    const std::vector<float>& poly = out.extraEdgePolys[ei];
    const size_t nPts = poly.size() / 2;
    if (nPts < 2) return {static_cast<double>(g.x1[w] - g.x0[w]), static_cast<double>(g.z1[w] - g.z0[w])};
    const bool fwd = (w & 1u) == 0;
    size_t i0 = 0, i1 = 1;
    if (fwd) {
      i0 = atEnd ? (nPts - 2) : 0;
      i1 = atEnd ? (nPts - 1) : 1;
    } else {
      i0 = atEnd ? 1 : (nPts - 1);
      i1 = atEnd ? 0 : (nPts - 2);
    }
    return {static_cast<double>(poly[i1 * 2] - poly[i0 * 2]), static_cast<double>(poly[i1 * 2 + 1] - poly[i0 * 2 + 1])};
  };

  for (size_t ni = 0; ni < pathNodes.size(); ++ni) {
    const auto& ins = pathNodeIn[ni];
    const auto& outs = pathNodeOut[ni];
    const int snap = pathNodes[ni].snapBaseNode;

    // Path <-> Path turns at this path node (including clean TURN_UTURN at cul-de-sac path tips!)
    for (uint32_t inW : ins) {
      const auto [ax, az] = wayDir(inW, true);
      int nonUturnCount = 0;
      for (uint32_t outW : outs) {
        if (outW == (inW ^ 1u)) continue;
        const auto [bx, bz] = wayDir(outW, false);
        addConn(inW, outW, static_cast<uint8_t>(classifyTurnAngle(ax, az, bx, bz)), 1.5f);
        nonUturnCount++;
      }
      if (snap >= 0) {
        const BaseNode& bn = baseNodes[static_cast<size_t>(snap)];
        const float ac = std::max(2.0f, std::hypot(bn.x - pathNodes[ni].x, bn.z - pathNodes[ni].z));
        for (uint32_t roadOut : bn.outWays) {
          const auto [bx, bz] = wayDir(roadOut, false);
          int tk = classifyTurnAngle(ax, az, bx, bz);
          if (tk == TURN_UTURN) tk = TURN_LEFT;
          addConn(inW, roadOut, static_cast<uint8_t>(tk), ac);
          nonUturnCount++;
        }
      }
      if (nonUturnCount == 0) {
        // Dead-end footpath tip: allow explicit U-turn reversal
        addConn(inW, inW ^ 1u, static_cast<uint8_t>(TURN_UTURN), 1.5f);
      }
    }

    // Base Road -> Path stitch turns at this junction
    if (snap >= 0) {
      const BaseNode& bn = baseNodes[static_cast<size_t>(snap)];
      const float ac = std::max(2.0f, std::hypot(bn.x - pathNodes[ni].x, bn.z - pathNodes[ni].z));
      for (uint32_t roadIn : bn.inWays) {
        const auto [ax, az] = wayDir(roadIn, true);
        for (uint32_t pathOut : outs) {
          const auto [bx, bz] = wayDir(pathOut, false);
          int tk = classifyTurnAngle(ax, az, bx, bz);
          if (tk == TURN_UTURN) tk = TURN_LEFT;
          addConn(roadIn, pathOut, static_cast<uint8_t>(tk), ac);
        }
      }
    }
  }

  // Rebuild unified forward CSR (`first`, `to`, `turn`, `across`) and reverse CSR (`firstIn`, `from`, `inTurn`).
  std::vector<uint32_t> newFirst(totalWays + 1, 0);
  std::vector<uint32_t> newTo;
  std::vector<uint8_t> newTurn;
  std::vector<float> newAcross;
  size_t totalConns = base.to.size();
  for (const auto& v : extraOut) totalConns += v.size();
  newTo.reserve(totalConns);
  newTurn.reserve(totalConns);
  newAcross.reserve(totalConns);

  for (size_t w = 0; w < totalWays; ++w) {
    newFirst[w] = static_cast<uint32_t>(newTo.size());
    if (w < baseWays) {
      for (uint32_t k = base.first[w]; k < base.first[w + 1]; ++k) {
        newTo.push_back(base.to[k]);
        newTurn.push_back(base.turn[k]);
        newAcross.push_back(base.across[k]);
      }
    }
    for (const ExtraConn& c : extraOut[w]) {
      newTo.push_back(c.to);
      newTurn.push_back(c.turn);
      newAcross.push_back(c.across);
    }
  }
  newFirst[totalWays] = static_cast<uint32_t>(newTo.size());

  g.first = std::move(newFirst);
  g.to = std::move(newTo);
  g.turn = std::move(newTurn);
  g.across = std::move(newAcross);
  rebuildReverseAdjacency(g);
  return out;
}

}  // namespace fs
