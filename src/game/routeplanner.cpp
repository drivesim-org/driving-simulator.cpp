// SPDX-License-Identifier: AGPL-3.0-only
#include "game/routeplanner.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <limits>
#include <unordered_map>
#include <unordered_set>

#include "core/date.h"
#include "core/geom.h"
#include "core/js.h"
#include "platform/plat.h"
#include "world/lanes.h"
#include "world/xsection.h"

namespace fs {

namespace {

constexpr double PI_VAL = 3.14159265358979323846;

std::string nowIsoUtc() {
  const DateFields f = utcFields(plat::dateMs());
  char buf[32];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02dZ", f.year, f.month + 1, f.date, f.hours, f.minutes, f.seconds);
  return buf;
}

std::string makePlanId() {
  static uint64_t seq = 1;
  char buf[48];
  std::snprintf(buf, sizeof buf, "plan-%lld-%llu", static_cast<long long>(plat::dateMs()), static_cast<unsigned long long>(seq++));
  return buf;
}

/** Check whether a loaded World edge has dedicated cycle infrastructure (bicycle road or cycle lane/track). */
bool hasCycleInfra(const Edge* e) {
  if (!e) return false;
  if ((e->flags & EF_BICYCLE_ROAD) != 0) return true;
  if (e->xl && e->xl->c && *e->xl->c > 0) return true;
  if (e->xr && e->xr->c && *e->xr->c > 0) return true;
  return false;
}

/** Check whether a loaded World edge has a sidewalk on either side. */
bool hasSidewalk(const Edge* e) {
  if (!e) return false;
  return e->swL > 0.2 || e->swR > 0.2;
}

/** Estimate total carriage lanes on an edge (falls back to road class heuristic when unloaded). */
int estimateLaneCount(const RouteGraph& g, const Edge* e, size_t edgeIdx) {
  if (e) {
    const int sum = std::max(0, e->lanesF) + std::max(0, e->lanesB);
    if (sum > 0) return sum;
  }
  const size_t w0 = edgeIdx * 2;
  const int cls = w0 < g.cls.size() ? static_cast<int>(g.cls[w0]) : static_cast<int>(RESIDENTIAL);
  const bool both = w0 + 1 < g.len.size() && g.len[w0] > 0 && g.len[w0 + 1] > 0;
  if (cls <= TRUNK_LINK) return both ? 4 : 2;
  if (cls <= PRIMARY_LINK) return both ? 3 : 2;
  if (cls <= SECONDARY_LINK) return both ? 2 : 2;
  return both ? 2 : 1;
}

/** Estimate posted speed (km/h) for way `w`. */
double estimateSpeedKmh(const RouteGraph& g, const Edge* e, size_t w) {
  if (e) {
    const double ms = (w & 1) == 0 ? e->maxF : e->maxB;
    if (ms > 0) return ms;
    if (e->zone > 0) return static_cast<double>(e->zone);
  }
  if (w < g.len.size() && w < g.secs.size() && g.len[w] > 0 && g.secs[w] > 0) {
    return std::clamp((static_cast<double>(g.len[w]) / static_cast<double>(g.secs[w])) * 3.6, 5.0, 130.0);
  }
  const int cls = w < g.cls.size() ? static_cast<int>(g.cls[w]) : static_cast<int>(RESIDENTIAL);
  if (cls <= MOTORWAY_LINK) return 120.0;
  if (cls <= TRUNK_LINK) return 100.0;
  if (cls <= PRIMARY_LINK) return 70.0;
  if (cls <= SECONDARY_LINK) return 60.0;
  if (cls == LIVING_STREET) return 10.0;
  if (cls >= SERVICE) return 20.0;
  return 50.0;
}

/** Classify whether an edge is safe/calm for cyclists (for safeShare metric and bridge/underpass reuse). */
bool isBridgeOrTunnel(const Edge* e) {
  return e != nullptr && (e->flags & (EF_BRIDGE | EF_TUNNEL)) != 0;
}

bool isMajorArterial(const RouteGraph& g, const Edge* e, size_t edgeIdx) {
  const size_t w = edgeIdx * 2 < g.cls.size() && g.len[edgeIdx * 2] > 0 ? edgeIdx * 2 : edgeIdx * 2 + 1;
  if (w >= g.cls.size()) return false;
  const int cls = g.cls[w];
  if (cls <= PRIMARY_LINK) return true;
  if (cls <= SECONDARY_LINK) {
    const int lanes = estimateLaneCount(g, e, edgeIdx);
    const double spd = estimateSpeedKmh(g, e, w);
    if (lanes >= 3 || spd >= 60.0 || (e && (e->flags & EF_DUAL) != 0)) return true;
  }
  return false;
}

bool isSafeCrossingConnector(const RouteGraph& g, const Edge* e, size_t edgeIdx) {
  if (isBridgeOrTunnel(e)) return true;
  if (hasCycleInfra(e)) return true;
  const size_t w = edgeIdx * 2 < g.kind.size() && g.len[edgeIdx * 2] > 0 ? edgeIdx * 2 : edgeIdx * 2 + 1;
  if (w < g.kind.size() && (g.kind[w] & RG_ROUNDABOUT) != 0) return true;
  if (e && e->a && e->a->ctrl == CTRL_SIGNALS) return true;
  if (e && e->b && e->b->ctrl == CTRL_SIGNALS) return true;
  return false;
}

/** Midpoint of edge `e` in `g`. */
bool edgeMidpoint(const RouteGraph& g, size_t e, double& mx, double& mz) {
  const size_t w0 = e * 2;
  const size_t w1 = e * 2 + 1;
  size_t w = w0;
  if (w0 >= g.len.size() || g.len[w0] <= 0) {
    if (w1 >= g.len.size() || g.len[w1] <= 0) return false;
    w = w1;
  }
  mx = (static_cast<double>(g.x0[w]) + static_cast<double>(g.x1[w])) * 0.5;
  mz = (static_cast<double>(g.z0[w]) + static_cast<double>(g.z1[w])) * 0.5;
  return std::isfinite(mx) && std::isfinite(mz);
}

/** Determine whether edge `e` (way `w`) passes transport + zone filters. */
bool wayEligibleFor(const RouteGraph& g, const World* world, size_t w, const ZoneFilters& f, const TransportMode& transport) {
  if (w >= g.len.size() || g.len[w] <= 0) return false;
  const size_t eIdx = w >> 1;
  const Edge* e = (world && eIdx < world->edges.size()) ? world->edges[static_cast<int>(eIdx)] : nullptr;
  const int cls = g.cls[w];
  const uint8_t kind = g.kind[w];
  const uint8_t no = !g.no.empty() ? g.no[w] : 0;

  if (transport == "tram") return true;

  // Private / no-entry roads are never tour targets.
  if ((kind & RG_NO_ENTRY) != 0) return false;
  if ((no & NO_ALL) != 0) return false;

  // Hard transport restrictions
  if (transport == "bicycle") {
    if (cls <= TRUNK_LINK) return false;
    if ((no & NO_BICYCLE) != 0) return false;
  } else if (transport == "foot") {
    if (cls <= TRUNK_LINK) return false;
    if ((no & NO_PEDESTRIAN) != 0) return false;
  } else {
    if ((no & NO_MOTOR) != 0) return false;
    if (transport == "bus" && (no & NO_BUS) != 0) return false;
  }

  // User category filters
  if (cls <= MOTORWAY_LINK) return f.includeMotorway;
  if (cls <= TRUNK_LINK) return f.includeExpress;
  if (cls <= SECONDARY_LINK) return f.includeMain;
  if (cls == TRACK) return f.includeTracks || f.includeFootpaths || (f.includeCycleways && (transport == "bicycle" || transport == "foot"));
  if (cls == SERVICE) {
    if ((kind & RG_ACCESS_ONLY) != 0 && transport != "bicycle" && transport != "foot") return false;
    return f.includeService || (f.includeFootpaths && transport == "foot");
  }
  if (cls == LIVING_STREET) return f.includeResidential || f.includeCycleways || f.includeFootpaths;
  if (hasCycleInfra(e)) return f.includeCycleways || f.includeResidential;
  if (cls >= TERTIARY && cls <= RESIDENTIAL) return f.includeResidential;
  return f.includeResidential;
}

/** Find nearest allowed start way in `g` to world position `(x, z)`. */
int findNearestAllowedWay(const RouteGraph& g, double x, double z, const std::function<bool(int)>& allowed) {
  int bestWay = -1;
  double bestD2 = std::numeric_limits<double>::infinity();
  for (int w = 0; w < g.n; w++) {
    const size_t wu = static_cast<size_t>(w);
    if (g.len[wu] <= 0) continue;
    if (allowed && !allowed(w)) continue;
    const double mx = (static_cast<double>(g.x0[wu]) + static_cast<double>(g.x1[wu])) * 0.5;
    const double mz = (static_cast<double>(g.z0[wu]) + static_cast<double>(g.z1[wu])) * 0.5;
    const double dx = mx - x;
    const double dz = mz - z;
    const double d2 = dx * dx + dz * dz;
    if (d2 < bestD2) {
      bestD2 = d2;
      bestWay = w;
    }
  }
  return bestWay;
}

/** Reconstruct flat [x0, z0, x1, z1, ...] world polyline along `ways` starting from `startWay`. */
std::vector<double> polylineForWays(const RouteGraph& g, const World* world, const NetData* net, int startWay, const std::vector<int>& ways) {
  std::vector<double> line;
  auto pushPt = [&](double x, double z) {
    if (!line.empty() && std::hypot(line[line.size() - 2] - x, line[line.size() - 1] - z) < 0.25) return;
    line.push_back(jsRound(x * 10.0) * 0.1);
    line.push_back(jsRound(z * 10.0) * 0.1);
  };
  auto appendWay = [&](int w) {
    if (w < 0 || w >= g.n) return;
    const int eId = w >> 1;
    const Edge* e = (world && static_cast<size_t>(eId) < world->edges.size()) ? world->edges[eId] : nullptr;
    if (e && !e->pl.pts.empty()) {
      const size_t n = e->pl.cum.size();
      for (size_t i = 0; i < n; i++) {
        const size_t k = (w & 1) == 0 ? i : (n - 1 - i);
        pushPt(e->pl.pts[k * 3], e->pl.pts[k * 3 + 2]);
      }
      return;
    }
    if (net && static_cast<size_t>(eId) < net->edgeA.size()) {
      const std::vector<double> c = netPolyline(*net, eId);
      if ((w & 1) == 0) {
        for (size_t i = 0; i + 1 < c.size(); i += 2) pushPt(c[i], c[i + 1]);
      } else {
        for (ptrdiff_t i = static_cast<ptrdiff_t>(c.size()) - 2; i >= 0; i -= 2)
          pushPt(c[static_cast<size_t>(i)], c[static_cast<size_t>(i + 1)]);
      }
      return;
    }
    const size_t wu = static_cast<size_t>(w);
    pushPt(static_cast<double>(g.x0[wu]), static_cast<double>(g.z0[wu]));
    pushPt(static_cast<double>(g.x1[wu]), static_cast<double>(g.z1[wu]));
  };
  appendWay(startWay);
  for (int w : ways) appendWay(w);
  return line;
}

/** Deterministic spatial k-means++ partitioning of zone edges into `k` balanced, compact sectors. */
std::vector<int> partitionEdgesIntoSectors(const RouteGraph& g, const std::vector<size_t>& edges, int k) {
  const size_t m = edges.size();
  std::vector<int> assign(m, 0);
  if (m == 0 || k <= 1) return assign;
  k = std::min(k, static_cast<int>(m));

  std::vector<double> ex(m), ez(m), ew(m);
  for (size_t i = 0; i < m; i++) {
    edgeMidpoint(g, edges[i], ex[i], ez[i]);
    const size_t w0 = edges[i] * 2;
    const size_t w1 = w0 + 1;
    ew[i] = std::max(1.0, static_cast<double>(g.len[w0] > 0 ? g.len[w0] : g.len[w1]));
  }

  // Deterministic farthest-first seeding starting from the edge farthest from the centroid.
  double cx = 0, cz = 0, wSum = 0;
  for (size_t i = 0; i < m; i++) {
    cx += ex[i] * ew[i];
    cz += ez[i] * ew[i];
    wSum += ew[i];
  }
  if (wSum > 0) {
    cx /= wSum;
    cz /= wSum;
  }

  std::vector<double> sx(static_cast<size_t>(k), cx), sz(static_cast<size_t>(k), cz);
  size_t seed0 = 0;
  double far0 = -1.0;
  for (size_t i = 0; i < m; i++) {
    const double d2 = (ex[i] - cx) * (ex[i] - cx) + (ez[i] - cz) * (ez[i] - cz);
    if (d2 > far0) {
      far0 = d2;
      seed0 = i;
    }
  }
  sx[0] = ex[seed0];
  sz[0] = ez[seed0];

  std::vector<double> minD2(m, std::numeric_limits<double>::infinity());
  for (int c = 1; c < k; c++) {
    size_t best = 0;
    double bestD = -1.0;
    for (size_t i = 0; i < m; i++) {
      const double dx = ex[i] - sx[static_cast<size_t>(c - 1)];
      const double dz = ez[i] - sz[static_cast<size_t>(c - 1)];
      minD2[i] = std::min(minD2[i], dx * dx + dz * dz);
      if (minD2[i] > bestD) {
        bestD = minD2[i];
        best = i;
      }
    }
    sx[static_cast<size_t>(c)] = ex[best];
    sz[static_cast<size_t>(c)] = ez[best];
  }

  // Length-balanced k-means iterations (soft capacity penalty keeps daily km balanced!).
  const double targetPerSector = wSum / static_cast<double>(k);
  std::vector<double> sectorLoad(static_cast<size_t>(k), 0.0);
  for (int iter = 0; iter < 10; iter++) {
    std::vector<double> nx(static_cast<size_t>(k), 0.0), nz(static_cast<size_t>(k), 0.0), nw(static_cast<size_t>(k), 0.0);
    for (size_t i = 0; i < m; i++) {
      int bestC = 0;
      double bestScore = std::numeric_limits<double>::infinity();
      for (int c = 0; c < k; c++) {
        const double dx = ex[i] - sx[static_cast<size_t>(c)];
        const double dz = ez[i] - sz[static_cast<size_t>(c)];
        const double loadRatio = iter > 0 && targetPerSector > 1.0 ? (sectorLoad[static_cast<size_t>(c)] / targetPerSector) : 1.0;
        const double mult = 0.75 + 0.35 * std::clamp(loadRatio, 0.4, 2.2);
        const double score = std::hypot(dx, dz) * mult;
        if (score < bestScore) {
          bestScore = score;
          bestC = c;
        }
      }
      assign[i] = bestC;
      nx[static_cast<size_t>(bestC)] += ex[i] * ew[i];
      nz[static_cast<size_t>(bestC)] += ez[i] * ew[i];
      nw[static_cast<size_t>(bestC)] += ew[i];
    }
    sectorLoad = nw;
    for (int c = 0; c < k; c++) {
      if (nw[static_cast<size_t>(c)] > 0) {
        sx[static_cast<size_t>(c)] = nx[static_cast<size_t>(c)] / nw[static_cast<size_t>(c)];
        sz[static_cast<size_t>(c)] = nz[static_cast<size_t>(c)] / nw[static_cast<size_t>(c)];
      }
    }
  }

  // Order sectors clockwise around centroid so Day 1..D progress smoothly around the town.
  std::vector<int> order(static_cast<size_t>(k));
  for (int c = 0; c < k; c++) order[static_cast<size_t>(c)] = c;
  std::sort(order.begin(), order.end(), [&](int a, int b) {
    const double aa = std::atan2(sz[static_cast<size_t>(a)] - cz, sx[static_cast<size_t>(a)] - cx);
    const double ab = std::atan2(sz[static_cast<size_t>(b)] - cz, sx[static_cast<size_t>(b)] - cx);
    return aa < ab;
  });
  std::vector<int> remap(static_cast<size_t>(k), 0);
  for (int i = 0; i < k; i++) remap[static_cast<size_t>(order[static_cast<size_t>(i)])] = i;
  for (int& a : assign) a = remap[static_cast<size_t>(a)];
  return assign;
}

/** Add `days` to a YYYY-MM-DD date string (or return "" if invalid/empty). */
std::string addDaysIso(const std::string& iso, int days) {
  int y = 0, m = 0, d = 0;
  if (std::sscanf(iso.c_str(), "%d-%d-%d", &y, &m, &d) != 3) return "";
  const double ms = utcMs(y, m - 1, d, 12, 0, 0, 0) + static_cast<double>(days) * 86400000.0;
  const DateFields f = utcFields(ms);
  char buf[20];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", f.year, f.month + 1, f.date);
  return buf;
}

double computeSafeShare(const RouteGraph& g, const World* world, const std::vector<int>& ways, const BikeSafetyConfig& bs) {
  if (ways.empty()) return 1.0;
  double total = 0, safe = 0;
  for (int w : ways) {
    if (w < 0 || w >= g.n) continue;
    const size_t wu = static_cast<size_t>(w);
    const double lv = static_cast<double>(g.len[wu]);
    total += lv;
    const size_t eIdx = wu >> 1;
    const Edge* e = (world && eIdx < world->edges.size()) ? world->edges[static_cast<int>(eIdx)] : nullptr;
    const double spd = estimateSpeedKmh(g, e, wu);
    const bool calm = hasCycleInfra(e) || isBridgeOrTunnel(e) || (!isMajorArterial(g, e, eIdx) && spd <= bs.maxSafeSpeedKmh);
    if (calm) safe += lv;
  }
  return total > 0 ? std::clamp(safe / total, 0.0, 1.0) : 1.0;
}

// JSON helpers
std::string jStr(const Json& o, const char* k, const std::string& def = "") {
  return o.has(k) && o.at(k).isString() ? o.at(k).str : def;
}
double jNum(const Json& o, const char* k, double def = 0.0) {
  return o.has(k) && o.at(k).isNumber() && std::isfinite(o.at(k).number) ? o.at(k).number : def;
}
bool jBool(const Json& o, const char* k, bool def = false) {
  return o.has(k) && o.at(k).isBool() ? o.at(k).boolean : def;
}

Json spawnToJson(const SpawnJson& s) {
  Json o = Json::makeObject();
  o.set("name", s.name);
  o.set("x", s.x);
  o.set("z", s.z);
  o.set("yaw", s.yaw);
  o.set("kind", s.kind);
  return o;
}

SpawnJson spawnFromJson(const Json& o) {
  SpawnJson s;
  if (!o.isObject()) return s;
  s.name = jStr(o, "name");
  s.x = jNum(o, "x");
  s.z = jNum(o, "z");
  s.yaw = jNum(o, "yaw");
  s.kind = jStr(o, "kind", "street");
  return s;
}

Json filtersToJson(const ZoneFilters& f) {
  Json o = Json::makeObject();
  o.set("includeMotorway", f.includeMotorway);
  o.set("includeExpress", f.includeExpress);
  o.set("includeMain", f.includeMain);
  o.set("includeResidential", f.includeResidential);
  o.set("includeCycleways", f.includeCycleways);
  o.set("includeFootpaths", f.includeFootpaths);
  o.set("includeService", f.includeService);
  o.set("includeTracks", f.includeTracks);
  o.set("excludeAlreadyDriven", f.excludeAlreadyDriven);
  return o;
}

ZoneFilters filtersFromJson(const Json& o) {
  ZoneFilters f;
  if (!o.isObject()) return f;
  f.includeMotorway = jBool(o, "includeMotorway", f.includeMotorway);
  f.includeExpress = jBool(o, "includeExpress", f.includeExpress);
  f.includeMain = jBool(o, "includeMain", f.includeMain);
  f.includeResidential = jBool(o, "includeResidential", f.includeResidential);
  f.includeCycleways = jBool(o, "includeCycleways", f.includeCycleways);
  f.includeFootpaths = jBool(o, "includeFootpaths", f.includeFootpaths);
  f.includeService = jBool(o, "includeService", f.includeService);
  f.includeTracks = jBool(o, "includeTracks", f.includeTracks);
  f.excludeAlreadyDriven = jBool(o, "excludeAlreadyDriven", f.excludeAlreadyDriven);
  return f;
}

Json bikeSafetyToJson(const BikeSafetyConfig& b) {
  Json o = Json::makeObject();
  o.set("enabled", b.enabled);
  o.set("avoidMultiLaneCrossings", b.avoidMultiLaneCrossings);
  o.set("preferSafeCrossings", b.preferSafeCrossings);
  o.set("preferCycleInfra", b.preferCycleInfra);
  o.set("avoidHighSpeed", b.avoidHighSpeed);
  o.set("allowSafeBridgeRepeat", b.allowSafeBridgeRepeat);
  o.set("maxSafeSpeedKmh", b.maxSafeSpeedKmh);
  return o;
}

BikeSafetyConfig bikeSafetyFromJson(const Json& o) {
  BikeSafetyConfig b;
  if (!o.isObject()) return b;
  b.enabled = jBool(o, "enabled", b.enabled);
  b.avoidMultiLaneCrossings = std::clamp(jNum(o, "avoidMultiLaneCrossings", b.avoidMultiLaneCrossings), 0.0, 10.0);
  b.preferSafeCrossings = std::clamp(jNum(o, "preferSafeCrossings", b.preferSafeCrossings), 0.0, 10.0);
  b.preferCycleInfra = std::clamp(jNum(o, "preferCycleInfra", b.preferCycleInfra), 0.0, 10.0);
  b.avoidHighSpeed = std::clamp(jNum(o, "avoidHighSpeed", b.avoidHighSpeed), 0.0, 10.0);
  b.allowSafeBridgeRepeat = jBool(o, "allowSafeBridgeRepeat", b.allowSafeBridgeRepeat);
  b.maxSafeSpeedKmh = std::clamp(jNum(o, "maxSafeSpeedKmh", b.maxSafeSpeedKmh), 20.0, 100.0);
  return b;
}

Json zoneToJson(const PlanZone& z) {
  Json o = Json::makeObject();
  o.set("kind", z.kind);
  o.set("name", z.name);
  o.set("cx", z.cx);
  o.set("cz", z.cz);
  o.set("radiusM", z.radiusM);
  o.set("minX", z.minX);
  o.set("minZ", z.minZ);
  o.set("maxX", z.maxX);
  o.set("maxZ", z.maxZ);
  return o;
}

PlanZone zoneFromJson(const Json& o) {
  PlanZone z;
  if (!o.isObject()) return z;
  z.kind = jStr(o, "kind", "circle");
  z.name = jStr(o, "name");
  z.cx = jNum(o, "cx");
  z.cz = jNum(o, "cz");
  z.radiusM = jNum(o, "radiusM", 2000.0);
  z.minX = jNum(o, "minX");
  z.minZ = jNum(o, "minZ");
  z.maxX = jNum(o, "maxX");
  z.maxZ = jNum(o, "maxZ");
  return z;
}

}  // namespace

bool zoneContains(const PlanZone& zone, double x, double z) {
  if (zone.kind == "box") {
    return x >= zone.minX && x <= zone.maxX && z >= zone.minZ && z <= zone.maxZ;
  }
  const double dx = x - zone.cx;
  const double dz = z - zone.cz;
  return dx * dx + dz * dz <= zone.radiusM * zone.radiusM;
}

ZoneFilters defaultFiltersForTransport(const TransportMode& transport) {
  ZoneFilters f;
  if (transport == "bicycle") {
    f.includeMotorway = false;
    f.includeExpress = false;
    f.includeMain = true;
    f.includeResidential = true;
    f.includeCycleways = true;
    f.includeFootpaths = false;
    f.includeService = true;
    f.includeTracks = true;
  } else if (transport == "foot") {
    f.includeMotorway = false;
    f.includeExpress = false;
    f.includeMain = true;
    f.includeResidential = true;
    f.includeCycleways = true;
    f.includeFootpaths = true;
    f.includeService = true;
    f.includeTracks = true;
  } else if (transport == "tram") {
    f.includeMotorway = false;
    f.includeExpress = false;
    f.includeMain = false;
    f.includeResidential = false;
    f.includeCycleways = false;
    f.includeFootpaths = false;
    f.includeService = false;
    f.includeTracks = false;
  } else {
    f.includeMotorway = false;
    f.includeExpress = false;
    f.includeMain = true;
    f.includeResidential = true;
    f.includeCycleways = false;
    f.includeFootpaths = false;
    f.includeService = false;
    f.includeTracks = false;
  }
  return f;
}

double nominalSpeedMs(const TransportMode& transport) {
  if (transport == "foot") return 1.35;        // ~4.9 km/h
  if (transport == "bicycle") return 5.0;      // ~18 km/h
  if (transport == "tram") return 7.5;         // ~27 km/h incl. stops
  if (transport == "bus") return 7.0;          // ~25 km/h
  if (transport == "motorcycle") return 12.5;  // ~45 km/h
  return 0.0;                                  // car: use RouteGraph::secs
}

void markEdgesNearLine(const RouteGraph& g, const std::vector<double>& line, double radiusM, std::vector<uint8_t>& mask) {
  const size_t numEdges = static_cast<size_t>(g.n) >> 1;
  if (mask.size() < numEdges) mask.resize(numEdges, 0);
  if (line.size() < 2 || numEdges == 0) return;

  const double cell = std::max(10.0, radiusM);
  const auto keyOf = [](int cx, int cz) -> int64_t {
    return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
  };
  std::unordered_map<int64_t, std::vector<std::pair<float, float>>> grid;
  auto addPt = [&](double px, double pz) {
    const int cx = static_cast<int>(std::floor(px / cell));
    const int cz = static_cast<int>(std::floor(pz / cell));
    grid[keyOf(cx, cz)].emplace_back(static_cast<float>(px), static_cast<float>(pz));
  };
  for (size_t i = 0; i + 1 < line.size(); i += 2) {
    addPt(line[i], line[i + 1]);
    if (i + 3 < line.size()) {
      const double dx = line[i + 2] - line[i];
      const double dz = line[i + 3] - line[i + 1];
      const double d = std::hypot(dx, dz);
      if (d > cell && d <= 800.0) {
        const int steps = static_cast<int>(std::ceil(d / cell));
        for (int s = 1; s < steps; s++) {
          const double t = static_cast<double>(s) / static_cast<double>(steps);
          addPt(line[i] + dx * t, line[i + 1] + dz * t);
        }
      }
    }
  }
  const double r2 = radiusM * radiusM;
  for (size_t e = 0; e < numEdges; e++) {
    if (mask[e]) continue;
    double mx = 0, mz = 0;
    if (!edgeMidpoint(g, e, mx, mz)) continue;
    const int cx = static_cast<int>(std::floor(mx / cell));
    const int cz = static_cast<int>(std::floor(mz / cell));
    bool hit = false;
    for (int dz = -1; dz <= 1 && !hit; dz++) {
      for (int dx = -1; dx <= 1 && !hit; dx++) {
        auto it = grid.find(keyOf(cx + dx, cz + dz));
        if (it == grid.end()) continue;
        for (const auto& [px, pz] : it->second) {
          const double ddx = static_cast<double>(px) - mx;
          const double ddz = static_cast<double>(pz) - mz;
          if (ddx * ddx + ddz * ddz <= r2) {
            hit = true;
            break;
          }
        }
      }
    }
    if (hit) mask[e] = 1;
  }
}

RouteGraph buildTramRouteGraph(const std::vector<std::vector<float>>& tracks) {
  RouteGraph g;
  if (tracks.empty()) return g;
  struct Seg {
    float x0, z0, x1, z1, len;
    int nodeA, nodeB;
  };
  // Snap track endpoints within 4 m into shared switch nodes.
  std::vector<std::pair<float, float>> nodes;
  auto nodeFor = [&](float x, float z) -> int {
    for (size_t i = 0; i < nodes.size(); i++) {
      if (std::hypot(nodes[i].first - x, nodes[i].second - z) <= 4.0f) return static_cast<int>(i);
    }
    nodes.emplace_back(x, z);
    return static_cast<int>(nodes.size() - 1);
  };
  std::vector<Seg> segs;
  for (const auto& tr : tracks) {
    if (tr.size() < 4) continue;
    double len = 0;
    for (size_t i = 0; i + 3 < tr.size(); i += 2) len += std::hypot(tr[i + 2] - tr[i], tr[i + 3] - tr[i + 1]);
    if (len < 3.0) continue;
    const float x0 = tr[0], z0 = tr[1];
    const float x1 = tr[tr.size() - 2], z1 = tr[tr.size() - 1];
    const int na = nodeFor(x0, z0);
    const int nb = nodeFor(x1, z1);
    if (na == nb) continue;
    segs.push_back(Seg{x0, z0, x1, z1, static_cast<float>(len), na, nb});
  }
  const size_t E = segs.size();
  g.n = static_cast<int>(E * 2);
  g.len.assign(E * 2, 0.0f);
  g.secs.assign(E * 2, 0.0f);
  g.kind.assign(E * 2, RG_URBAN);
  g.cls.assign(E * 2, RESIDENTIAL);
  g.x0.assign(E * 2, 0.0f);
  g.z0.assign(E * 2, 0.0f);
  g.x1.assign(E * 2, 0.0f);
  g.z1.assign(E * 2, 0.0f);

  std::vector<std::vector<int>> outgoing(nodes.size());
  for (size_t e = 0; e < E; e++) {
    const Seg& s = segs[e];
    const size_t w0 = e * 2;
    const size_t w1 = e * 2 + 1;
    g.len[w0] = g.len[w1] = s.len;
    g.secs[w0] = g.secs[w1] = s.len / 7.5f;
    g.x0[w0] = s.x0; g.z0[w0] = s.z0; g.x1[w0] = s.x1; g.z1[w0] = s.z1;
    g.x0[w1] = s.x1; g.z0[w1] = s.z1; g.x1[w1] = s.x0; g.z1[w1] = s.z0;
    outgoing[static_cast<size_t>(s.nodeA)].push_back(static_cast<int>(w0));
    outgoing[static_cast<size_t>(s.nodeB)].push_back(static_cast<int>(w1));
  }

  g.first.assign(E * 2 + 1, 0);
  std::vector<std::vector<std::pair<uint32_t, uint32_t>>> inAdj(E * 2);
  for (size_t w = 0; w < E * 2; w++) {
    g.first[w] = static_cast<uint32_t>(g.to.size());
    const int endNode = (w & 1) == 0 ? segs[w >> 1].nodeB : segs[w >> 1].nodeA;
    for (int nxt : outgoing[static_cast<size_t>(endNode)]) {
      const uint8_t tk = (nxt == static_cast<int>(w ^ 1)) ? static_cast<uint8_t>(TURN_UTURN) : static_cast<uint8_t>(TURN_STRAIGHT);
      const uint32_t kIdx = static_cast<uint32_t>(g.to.size());
      g.to.push_back(static_cast<uint32_t>(nxt));
      g.turn.push_back(tk);
      g.across.push_back(2.0f);
      inAdj[static_cast<size_t>(nxt)].emplace_back(static_cast<uint32_t>(w), kIdx);
    }
  }
  g.first[E * 2] = static_cast<uint32_t>(g.to.size());
  g.firstIn.assign(E * 2 + 1, 0);
  for (size_t w = 0; w < E * 2; w++) {
    g.firstIn[w] = static_cast<uint32_t>(g.from.size());
    for (const auto& [fr, kIdx] : inAdj[w]) {
      g.from.push_back(fr);
      g.inTurn.push_back(kIdx);
    }
  }
  g.firstIn[E * 2] = static_cast<uint32_t>(g.from.size());
  return g;
}

ZoneRoadStats analyzeZoneRoads(
    const RouteGraph& g,
    const World* world,
    const std::vector<std::vector<float>>* tramTracks,
    const PlanZone& zone,
    const ZoneFilters& filters,
    const TransportMode& transport,
    const std::vector<uint8_t>* knownEdges) {
  ZoneRoadStats st;
  if (!zone.valid()) return st;

  if (tramTracks) {
    for (const auto& tr : *tramTracks) {
      for (size_t i = 0; i + 3 < tr.size(); i += 2) {
        const double mx = (tr[i] + tr[i + 2]) * 0.5;
        const double mz = (tr[i + 1] + tr[i + 3]) * 0.5;
        if (zoneContains(zone, mx, mz)) st.tramM += std::hypot(tr[i + 2] - tr[i], tr[i + 3] - tr[i + 1]);
      }
    }
  }

  if (transport == "tram") {
    st.totalM = st.tramM;
    st.remainingM = st.tramM;
    st.eligibleEdges = tramTracks ? static_cast<int>(tramTracks->size()) : 0;
    st.remainingEdges = st.eligibleEdges;
    return st;
  }

  const size_t numEdges = static_cast<size_t>(g.n) >> 1;
  for (size_t e = 0; e < numEdges; e++) {
    double mx = 0, mz = 0;
    if (!edgeMidpoint(g, e, mx, mz)) continue;
    if (!zoneContains(zone, mx, mz)) continue;

    const size_t w0 = e * 2;
    const size_t w1 = w0 + 1;
    const size_t wRef = g.len[w0] > 0 ? w0 : w1;
    const double lenM = static_cast<double>(g.len[wRef]);
    if (lenM <= 0) continue;

    const Edge* we = (world && e < world->edges.size()) ? world->edges[static_cast<int>(e)] : nullptr;
    const int cls = g.cls[wRef];

    if (cls <= MOTORWAY_LINK) st.motorwayM += lenM;
    else if (cls <= TRUNK_LINK) st.expressM += lenM;
    else if (cls <= SECONDARY_LINK) st.mainM += lenM;
    else if (cls == TRACK) st.trackM += lenM;
    else if (cls == SERVICE) st.serviceM += lenM;
    else st.residentialM += lenM;

    if (hasCycleInfra(we) || cls == LIVING_STREET) st.cyclewayM += lenM;
    if (hasSidewalk(we) || cls == TRACK || cls == LIVING_STREET) st.footpathM += lenM;

    const bool ok = wayEligibleFor(g, world, w0, filters, transport) || wayEligibleFor(g, world, w1, filters, transport);
    if (!ok) continue;
    st.totalM += lenM;
    st.eligibleEdges++;
    const bool covered = filters.excludeAlreadyDriven && knownEdges && e < knownEdges->size() && (*knownEdges)[e] != 0;
    if (covered) {
      st.coveredM += lenM;
    } else {
      st.remainingM += lenM;
      st.remainingEdges++;
    }
  }
  return st;
}

TourOptions buildTransportTourOptions(
    const RouteGraph& g,
    const World* world,
    const ZoneFilters& filters,
    const TransportMode& transport,
    const BikeSafetyConfig& bikeSafety,
    const std::string& strategy,
    const std::vector<uint8_t>* knownEdges,
    const std::vector<uint8_t>* sectorMask) {
  TourOptions opt;
  opt.mode = strategy;
  opt.speedOverrideMs = nominalSpeedMs(transport);

  const size_t numWays = static_cast<size_t>(g.n);
  const size_t numEdges = numWays >> 1;
  auto allowedW = std::make_shared<std::vector<uint8_t>>(numWays, 0);
  auto worthE = std::make_shared<std::vector<float>>(numEdges, 1.0f);
  auto wayRiskW = std::make_shared<std::vector<float>>(numWays, 0.0f);
  auto freeRepE = std::make_shared<std::vector<uint8_t>>(numEdges, 0);
  auto isMajorE = std::make_shared<std::vector<uint8_t>>(numEdges, 0);
  auto isSafeCrossE = std::make_shared<std::vector<uint8_t>>(numEdges, 0);

  const bool bikeSafe = (transport == "bicycle" || transport == "foot") && bikeSafety.enabled;
  const double crossW = bikeSafe ? bikeSafety.avoidMultiLaneCrossings / 10.0 : 0.0;
  const double bridgeW = bikeSafe ? bikeSafety.preferSafeCrossings / 10.0 : 0.0;
  const double cycleW = bikeSafe ? bikeSafety.preferCycleInfra / 10.0 : 0.0;
  const double speedW = bikeSafe ? bikeSafety.avoidHighSpeed / 10.0 : 0.0;

  for (size_t e = 0; e < numEdges; e++) {
    const Edge* we = (world && e < world->edges.size()) ? world->edges[static_cast<int>(e)] : nullptr;
    const bool major = isMajorArterial(g, we, e);
    const bool safeCross = isSafeCrossingConnector(g, we, e);
    const bool cycleInf = hasCycleInfra(we);
    const bool bridge = isBridgeOrTunnel(we);
    (*isMajorE)[e] = major ? 1 : 0;
    (*isSafeCrossE)[e] = safeCross ? 1 : 0;

    if (bikeSafe && bikeSafety.allowSafeBridgeRepeat && (bridge || (cycleInf && !major))) {
      (*freeRepE)[e] = 1;
    }

    double like = 1.0;
    if (sectorMask && e < sectorMask->size()) {
      const uint8_t sm = (*sectorMask)[e];
      if (sm == 2) like = 3.5;       // Target day's sector
      else if (sm == 1) like = 0.85; // Other uncovered streets inside the zone
      else like = 0.02;              // Outside zone: connector only
    }

    if (bikeSafe) {
      if (cycleInf) like *= (1.0 + 0.85 * cycleW);
      else if (!major) like *= (1.0 + 0.30 * cycleW);
      else like *= std::max(0.15, 1.0 - 0.65 * crossW);
      if (bridge) like *= (1.0 + 0.45 * bridgeW);
    }
    (*worthE)[e] = static_cast<float>(like);

    for (size_t d = 0; d < 2; d++) {
      const size_t w = e * 2 + d;
      if (w >= numWays || g.len[w] <= 0) continue;
      const bool ok = wayEligibleFor(g, world, w, filters, transport);
      // Outside the zone, still allow calm/main connectors so the vehicle can reach the zone from home.
      const bool outsideConnector = sectorMask && e < sectorMask->size() && (*sectorMask)[e] == 0 &&
                                    ((g.kind[w] & RG_NO_ENTRY) == 0) &&
                                    (transport == "car" || transport == "motorcycle" || transport == "bus" || g.cls[w] > TRUNK_LINK);
      (*allowedW)[w] = (ok || outsideConnector) ? 1 : 0;

      if (bikeSafe) {
        double r = 0.0;
        const double spd = estimateSpeedKmh(g, we, w);
        const int lanes = estimateLaneCount(g, we, e);
        if (!cycleInf && spd > bikeSafety.maxSafeSpeedKmh) {
          r += (spd - bikeSafety.maxSafeSpeedKmh) * 3.2 * speedW;
        }
        if (major && !cycleInf && !bridge) {
          r += (lanes >= 3 ? 95.0 : 45.0) * crossW;
        }
        if (transport == "foot" && !hasSidewalk(we) && spd >= 50.0) {
          r += 85.0 * speedW;
        }
        (*wayRiskW)[w] = static_cast<float>(r);
      }
    }
  }

  opt.allow = [allowedW](int w) -> bool {
    return w >= 0 && static_cast<size_t>(w) < allowedW->size() && (*allowedW)[static_cast<size_t>(w)] != 0;
  };
  opt.like = [worthE](int e) -> double {
    return (e >= 0 && static_cast<size_t>(e) < worthE->size()) ? static_cast<double>((*worthE)[static_cast<size_t>(e)]) : 1.0;
  };
  if (knownEdges && !knownEdges->empty()) {
    auto knownCopy = std::make_shared<std::vector<uint8_t>>(*knownEdges);
    opt.known = [knownCopy](int e) -> bool {
      return e >= 0 && static_cast<size_t>(e) < knownCopy->size() && (*knownCopy)[static_cast<size_t>(e)] != 0;
    };
  }
  if (bikeSafe) {
    opt.wayRisk = [wayRiskW](int w) -> double {
      return (w >= 0 && static_cast<size_t>(w) < wayRiskW->size()) ? static_cast<double>((*wayRiskW)[static_cast<size_t>(w)]) : 0.0;
    };
    opt.freeRepeat = [freeRepE](int e) -> bool {
      return e >= 0 && static_cast<size_t>(e) < freeRepE->size() && (*freeRepE)[static_cast<size_t>(e)] != 0;
    };
    opt.turnRisk = [isMajorE, isSafeCrossE, crossW, bridgeW](int fromW, int toW, int turnKind) -> double {
      const size_t fe = static_cast<size_t>(fromW) >> 1;
      const size_t te = static_cast<size_t>(toW) >> 1;
      if (fe >= isMajorE->size() || te >= isMajorE->size()) return 0.0;
      const bool fromMaj = (*isMajorE)[fe] != 0;
      const bool toMaj = (*isMajorE)[te] != 0;
      const bool safeJct = (*isSafeCrossE)[fe] != 0 || (*isSafeCrossE)[te] != 0;
      double risk = 0.0;
      // Left turn across oncoming lanes of a major road or crossing into a major multi-lane arterial
      if ((fromMaj || toMaj) && turnKind == TURN_LEFT) {
        risk += (safeJct ? 55.0 : 210.0) * crossW;
      } else if ((!fromMaj && toMaj) || (fromMaj && !toMaj)) {
        // Entering or exiting a multi-lane arterial (crossing traffic stream)
        risk += (safeJct ? 25.0 : 120.0) * crossW;
      } else if (fromMaj && toMaj && turnKind != TURN_STRAIGHT) {
        risk += (safeJct ? 30.0 : 95.0) * crossW;
      }
      if (safeJct && bridgeW > 0.0) risk *= std::max(0.15, 1.0 - 0.70 * bridgeW);
      return risk;
    };
  }

  // Group edges sharing a street name (loaded world edges) for genuine street-level novelty.
  if (world) {
    auto groups = std::make_shared<std::vector<int>>(numEdges, -1);
    std::unordered_map<std::string, int> byName;
    int nextGrp = 0;
    for (size_t e = 0; e < numEdges; e++) {
      const Edge* we = e < world->edges.size() ? world->edges[static_cast<int>(e)] : nullptr;
      if (!we) continue;
      const std::string& raw = !we->name.empty() ? we->name : we->ref;
      if (raw.empty()) continue;
      std::string norm;
      norm.reserve(raw.size());
      for (unsigned char ch : raw)
        if (!std::isspace(ch)) norm.push_back(static_cast<char>(std::tolower(ch)));
      if (norm.empty()) continue;
      auto it = byName.find(norm);
      if (it == byName.end()) {
        byName.emplace(std::move(norm), nextGrp);
        (*groups)[e] = nextGrp++;
      } else {
        (*groups)[e] = it->second;
      }
    }
    if (nextGrp > 0) {
      opt.streetGroup = [groups](int e) -> int {
        return (e >= 0 && static_cast<size_t>(e) < groups->size()) ? (*groups)[static_cast<size_t>(e)] : -1;
      };
    }
  }
  return opt;
}

Task<std::optional<SavedPlan>> planMultiDayZone(
    const RouteGraph& gIn,
    const World* world,
    const NetData* net,
    const std::vector<std::vector<float>>* tramTracks,
    MultiDayRequest req,
    std::function<void(double share)> progress) {
  RouteGraph tramG;
  const bool isTram = req.transport == "tram" && tramTracks && !tramTracks->empty();
  if (isTram) tramG = buildTramRouteGraph(*tramTracks);
  const RouteGraph& g = isTram ? tramG : gIn;
  const size_t numEdges = static_cast<size_t>(g.n) >> 1;
  if (numEdges == 0 || !req.zone.valid()) co_return std::nullopt;

  std::vector<uint8_t> known(numEdges, 0);
  if (req.filters.excludeAlreadyDriven && !req.knownEdges.empty()) {
    const size_t n = std::min(numEdges, req.knownEdges.size());
    for (size_t i = 0; i < n; i++) known[i] = req.knownEdges[i];
  }

  // Collect all uncovered eligible edges inside the zone.
  std::vector<size_t> zoneEdges;
  std::vector<uint8_t> inZone(numEdges, 0);
  double totalZoneM = 0;
  double uncoveredZoneM = 0;
  for (size_t e = 0; e < numEdges; e++) {
    double mx = 0, mz = 0;
    if (!edgeMidpoint(g, e, mx, mz)) continue;
    if (!zoneContains(req.zone, mx, mz)) continue;
    const size_t w0 = e * 2, w1 = w0 + 1;
    if (!wayEligibleFor(g, isTram ? nullptr : world, w0, req.filters, req.transport) &&
        !wayEligibleFor(g, isTram ? nullptr : world, w1, req.filters, req.transport))
      continue;
    const double lm = static_cast<double>(g.len[w0] > 0 ? g.len[w0] : g.len[w1]);
    totalZoneM += lm;
    inZone[e] = 1;
    if (!known[e]) {
      zoneEdges.push_back(e);
      uncoveredZoneM += lm;
    }
  }
  if (zoneEdges.empty()) co_return std::nullopt;

  int numDays = std::clamp(req.numDays, 1, 30);
  if (req.splitByKm && req.targetKmPerDay > 0.5) {
    // Account for ~25% transit/stem overhead when splitting by target km/day.
    const double estTotalM = uncoveredZoneM * 1.25;
    numDays = std::clamp(static_cast<int>(std::ceil(estTotalM / (req.targetKmPerDay * 1000.0))), 1, 30);
  }
  numDays = std::min(numDays, static_cast<int>(zoneEdges.size()));

  const std::vector<int> sectors = partitionEdgesIntoSectors(g, zoneEdges, numDays);
  std::vector<double> sectorKm(static_cast<size_t>(numDays), 0.0);
  for (size_t i = 0; i < zoneEdges.size(); i++) {
    const size_t e = zoneEdges[i];
    const size_t w = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
    sectorKm[static_cast<size_t>(sectors[i])] += static_cast<double>(g.len[w]) / 1000.0;
  }

  // Locate start way near departure point.
  const auto basicAllow = [&](int w) -> bool {
    const size_t wu = static_cast<size_t>(w);
    if (wu >= g.len.size() || g.len[wu] <= 0) return false;
    if (isTram) return true;
    return (g.kind[wu] & RG_NO_ENTRY) == 0 &&
           (req.transport == "car" || req.transport == "motorcycle" || req.transport == "bus" || g.cls[wu] > TRUNK_LINK);
  };
  const int startWay = findNearestAllowedWay(g, req.start.x, req.start.z, basicAllow);
  if (startWay < 0) co_return std::nullopt;

  SavedPlan plan;
  plan.id = makePlanId();
  plan.title = !req.title.empty() ? req.title : (!req.zone.name.empty() ? req.zone.name : "Multi-day zone");
  plan.createdIso = nowIsoUtc();
  plan.scheduledDate = req.scheduledDate;
  plan.transport = req.transport;
  plan.kind = numDays > 1 ? "multiday" : "tour";
  plan.start = req.start;
  plan.roundTrip = req.roundTrip;
  plan.zone = req.zone;
  plan.filters = req.filters;
  plan.bikeSafety = req.bikeSafety;
  plan.totalZoneM = totalZoneM;

  std::vector<uint8_t> cumulativeKnown = known;
  double coveredFreshZone = totalZoneM - uncoveredZoneM;

  for (int d = 0; d < numDays; d++) {
    std::vector<uint8_t> sectorMask(numEdges, 0);
    double secLenM = 0;
    double secCx = 0, secCz = 0;
    int secCount = 0;
    for (size_t i = 0; i < zoneEdges.size(); i++) {
      const size_t e = zoneEdges[i];
      if (cumulativeKnown[e]) continue;
      if (sectors[i] == d) {
        sectorMask[e] = 2;
        const size_t w = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
        secLenM += static_cast<double>(g.len[w]);
        double mx = 0, mz = 0;
        if (edgeMidpoint(g, e, mx, mz)) {
          secCx += mx;
          secCz += mz;
          secCount++;
        }
      } else {
        sectorMask[e] = 1;
      }
    }
    if (secCount == 0) continue;
    secCx /= static_cast<double>(secCount);
    secCz /= static_cast<double>(secCount);

    // Distance budget for day d: outbound stem + sector length * 1.25 + return stem.
    const double stemDist = std::hypot(secCx - req.start.x, secCz - req.start.z);
    double targetM = req.splitByKm && req.targetKmPerDay > 0.5
                         ? req.targetKmPerDay * 1000.0
                         : std::max(1200.0, secLenM * 1.35 + (req.roundTrip ? stemDist * 2.2 : stemDist * 1.2));

    TourOptions baseOpt = buildTransportTourOptions(
        g, isTram ? nullptr : world, req.filters, req.transport, req.bikeSafety, req.strategy, &cumulativeKnown, &sectorMask);
    TourSliceOptions sliceOpt;
    static_cast<TourOptions&>(sliceOpt) = std::move(baseOpt);
    sliceOpt.budgetMs = req.budgetPerDayMs;
    sliceOpt.seed = req.seed + static_cast<double>(d) * 37.0;
    if (progress) {
      sliceOpt.progress = [progress, d, numDays](double s) {
        progress((static_cast<double>(d) + std::clamp(s, 0.0, 1.0)) / static_cast<double>(numDays));
      };
    }

    int goalWay = startWay;
    if (!req.roundTrip) {
      const int nearSec = findNearestAllowedWay(g, secCx, secCz, sliceOpt.allow);
      if (nearSec >= 0) goalWay = nearSec;
    }

    std::optional<TourPlan> tp = co_await planTourInSlices(g, startWay, goalWay, targetM, sliceOpt);
    if (!tp && (startWay ^ 1) < g.n && g.len[static_cast<size_t>(startWay ^ 1)] > 0) {
      tp = co_await planTourInSlices(g, startWay ^ 1, req.roundTrip ? (startWay ^ 1) : goalWay, targetM, sliceOpt);
    }
    if (!tp || tp->ways.empty()) continue;

    // Update cumulative coverage mask so subsequent days avoid repeating today's streets!
    for (int w : tp->ways) {
      const size_t e = static_cast<size_t>(w) >> 1;
      if (e < numEdges && !cumulativeKnown[e]) {
        cumulativeKnown[e] = 1;
        if (inZone[e]) {
          const size_t wr = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
          coveredFreshZone += static_cast<double>(g.len[wr]);
        }
      }
    }

    DayPlan day;
    day.dayIndex = static_cast<int>(plan.days.size());
    day.title = "Day " + std::to_string(day.dayIndex + 1);
    if (!req.scheduledDate.empty()) day.scheduledDate = addDaysIso(req.scheduledDate, day.dayIndex);
    day.ways = tp->ways;
    day.line = polylineForWays(g, isTram ? nullptr : world, isTram ? nullptr : net, startWay, tp->ways);
    day.metres = tp->metres;
    day.fresh = tp->fresh;
    day.again = tp->again;
    day.uniqueStreets = tp->uniqueStreets;
    day.estSeconds = tp->estSeconds;
    day.riskScore = tp->riskScore;
    day.majorCrossings = tp->majorCrossings;
    day.safeShare = computeSafeShare(g, isTram ? nullptr : world, tp->ways, req.bikeSafety);
    plan.days.push_back(std::move(day));
  }

  if (plan.days.empty()) co_return std::nullopt;
  plan.coveredZoneM = std::min(totalZoneM, coveredFreshZone);
  if (progress) progress(1.0);
  co_return plan;
}

Task<std::optional<SavedPlan>> recalculatePlanFrom(
    const SavedPlan& orig,
    int activeDayIndex,
    const SpawnJson& fromSpot,
    const std::vector<double>& actualTrackLine,
    const RouteGraph& gIn,
    const World* world,
    const NetData* net,
    const std::vector<std::vector<float>>* tramTracks,
    std::function<void(double share)> progress) {
  if (orig.days.empty()) co_return std::nullopt;
  const int clampedIdx = std::clamp(activeDayIndex, 0, static_cast<int>(orig.days.size()) - 1);

  RouteGraph tramG;
  const bool isTram = orig.transport == "tram" && tramTracks && !tramTracks->empty();
  if (isTram) tramG = buildTramRouteGraph(*tramTracks);
  const RouteGraph& g = isTram ? tramG : gIn;
  const size_t numEdges = static_cast<size_t>(g.n) >> 1;
  if (numEdges == 0) co_return std::nullopt;

  // Build known-covered mask from all completed days + actual GPS track recorded so far!
  std::vector<uint8_t> known(numEdges, 0);
  for (size_t i = 0; i < orig.days.size(); i++) {
    const DayPlan& d = orig.days[i];
    if (static_cast<int>(i) < clampedIdx || d.completed) {
      for (int w : d.ways) {
        const size_t e = static_cast<size_t>(w) >> 1;
        if (e < numEdges) known[e] = 1;
      }
      if (!d.actualLine.empty()) markEdgesNearLine(g, d.actualLine, 18.0, known);
    }
  }
  if (!actualTrackLine.empty()) markEdgesNearLine(g, actualTrackLine, 18.0, known);

  SavedPlan updated = orig;
  if (clampedIdx >= 0 && static_cast<size_t>(clampedIdx) < updated.days.size() && !actualTrackLine.empty()) {
    updated.days[static_cast<size_t>(clampedIdx)].actualLine = actualTrackLine;
  }

  // Case A: Zone-based multi-day campaign -> replan active day from `fromSpot` AND adapt all remaining future days!
  if (orig.zone && orig.zone->valid()) {
    const int remainingDays = std::max(1, static_cast<int>(orig.days.size()) - clampedIdx);

    // 1. Replan the active day from `fromSpot` back to `orig.start` (if roundTrip) covering today's uncovered share.
    MultiDayRequest remReq;
    remReq.title = orig.title;
    remReq.scheduledDate = orig.days[static_cast<size_t>(clampedIdx)].scheduledDate;
    remReq.transport = orig.transport;
    remReq.zone = *orig.zone;
    remReq.filters = orig.filters;
    remReq.filters.excludeAlreadyDriven = true;
    remReq.bikeSafety = orig.bikeSafety;
    remReq.start = fromSpot;
    remReq.roundTrip = orig.roundTrip;
    remReq.numDays = remainingDays;
    remReq.strategy = "strict";
    remReq.knownEdges = known;
    remReq.budgetPerDayMs = 200.0;

    // First day starts from `fromSpot`; future days (clampedIdx+1..) resume from `orig.start`!
    std::optional<SavedPlan> replanned = co_await planMultiDayZone(g, world, net, tramTracks, remReq, [&](double s) {
      if (progress) progress(s * 0.55);
    });
    if (!replanned || replanned->days.empty()) co_return std::nullopt;

    // Replace active day with replanned Day 0 (from `fromSpot`)
    DayPlan newActive = replanned->days[0];
    newActive.dayIndex = clampedIdx;
    newActive.title = orig.days[static_cast<size_t>(clampedIdx)].title;
    newActive.scheduledDate = orig.days[static_cast<size_t>(clampedIdx)].scheduledDate;
    newActive.actualLine = actualTrackLine;
    updated.days[static_cast<size_t>(clampedIdx)] = newActive;

    // Mark newly replanned active day's streets as known, then adapt future days starting from original home `orig.start`!
    for (int w : newActive.ways) {
      const size_t e = static_cast<size_t>(w) >> 1;
      if (e < numEdges) known[e] = 1;
    }

    const int futureDays = static_cast<int>(orig.days.size()) - (clampedIdx + 1);
    if (futureDays > 0) {
      MultiDayRequest futReq = remReq;
      futReq.start = orig.start;
      futReq.numDays = futureDays;
      futReq.knownEdges = known;
      futReq.scheduledDate = orig.days[static_cast<size_t>(clampedIdx + 1)].scheduledDate;
      std::optional<SavedPlan> fut = co_await planMultiDayZone(g, world, net, tramTracks, futReq, [&](double s) {
        if (progress) progress(0.55 + s * 0.45);
      });
      updated.days.resize(static_cast<size_t>(clampedIdx + 1));
      if (fut) {
        for (size_t i = 0; i < fut->days.size(); i++) {
          DayPlan fd = fut->days[i];
          fd.dayIndex = clampedIdx + 1 + static_cast<int>(i);
          fd.title = "Day " + std::to_string(fd.dayIndex + 1);
          if (static_cast<size_t>(fd.dayIndex) < orig.days.size() && !orig.days[static_cast<size_t>(fd.dayIndex)].scheduledDate.empty()) {
            fd.scheduledDate = orig.days[static_cast<size_t>(fd.dayIndex)].scheduledDate;
          }
          updated.days.push_back(std::move(fd));
        }
      }
    }
    const ZoneRoadStats st = analyzeZoneRoads(g, isTram ? nullptr : world, tramTracks, *orig.zone, orig.filters, orig.transport, &known);
    updated.totalZoneM = st.totalM;
    updated.coveredZoneM = st.coveredM;
    if (progress) progress(1.0);
    co_return updated;
  }

  // Case B: Non-zone tour / stop route -> replan active day from `fromSpot` avoiding already-covered streets.
  const DayPlan& curDay = orig.days[static_cast<size_t>(clampedIdx)];
  TourOptions baseOpt = buildTransportTourOptions(g, isTram ? nullptr : world, orig.filters, orig.transport, orig.bikeSafety, "strict", &known, nullptr);
  const int startW = findNearestAllowedWay(g, fromSpot.x, fromSpot.z, baseOpt.allow);
  if (startW < 0) co_return std::nullopt;
  const int goalW = orig.roundTrip
                        ? findNearestAllowedWay(g, orig.start.x, orig.start.z, baseOpt.allow)
                        : (!curDay.ways.empty() ? curDay.ways.back() : startW);
  if (goalW < 0) co_return std::nullopt;

  const double remainingM = std::max(800.0, curDay.metres * 0.8);
  TourSliceOptions sliceOpt;
  static_cast<TourOptions&>(sliceOpt) = std::move(baseOpt);
  sliceOpt.budgetMs = 300.0;
  sliceOpt.progress = progress;
  std::optional<TourPlan> tp = co_await planTourInSlices(g, startW, goalW, remainingM, sliceOpt);
  if (!tp || tp->ways.empty()) co_return std::nullopt;

  DayPlan nd = curDay;
  nd.ways = tp->ways;
  nd.line = polylineForWays(g, isTram ? nullptr : world, isTram ? nullptr : net, startW, tp->ways);
  nd.metres = tp->metres;
  nd.fresh = tp->fresh;
  nd.again = tp->again;
  nd.uniqueStreets = tp->uniqueStreets;
  nd.estSeconds = tp->estSeconds;
  nd.riskScore = tp->riskScore;
  nd.majorCrossings = tp->majorCrossings;
  nd.safeShare = computeSafeShare(g, isTram ? nullptr : world, tp->ways, orig.bikeSafety);
  nd.actualLine = actualTrackLine;
  updated.days[static_cast<size_t>(clampedIdx)] = std::move(nd);
  if (progress) progress(1.0);
  co_return updated;
}

GpxDocument savedPlanToGpx(
    const SavedPlan& plan,
    int dayIndex,
    const std::function<std::pair<double, double>(double x, double z)>& latLon) {
  GpxDocument doc;
  doc.name = !plan.title.empty() ? plan.title : "DriveSim Plan";
  doc.desc = "Transport: " + plan.transport + " · Days: " + std::to_string(plan.days.size());
  doc.timeMs = plat::dateMs();

  if (latLon) {
    const auto [slat, slon] = latLon(plan.start.x, plan.start.z);
    if (std::isfinite(slat) && std::isfinite(slon)) {
      GpxWaypoint sw;
      sw.lat = slat;
      sw.lon = slon;
      sw.name = !plan.start.name.empty() ? plan.start.name : "Start";
      sw.desc = "Departure point";
      doc.waypoints.push_back(std::move(sw));
    }
    for (size_t i = 0; i < plan.stops.size(); i++) {
      const auto [lat, lon] = latLon(plan.stops[i].x, plan.stops[i].z);
      if (!std::isfinite(lat) || !std::isfinite(lon)) continue;
      GpxWaypoint w;
      w.lat = lat;
      w.lon = lon;
      w.name = !plan.stops[i].name.empty() ? plan.stops[i].name : ("Stop " + std::to_string(i + 1));
      doc.waypoints.push_back(std::move(w));
    }
  }

  for (size_t i = 0; i < plan.days.size(); i++) {
    if (dayIndex >= 0 && static_cast<int>(i) != dayIndex) continue;
    const DayPlan& d = plan.days[i];
    GpxTrack trk;
    trk.name = plan.title + " - " + d.title + (d.scheduledDate.empty() ? "" : " (" + d.scheduledDate + ")");
    char desc[160];
    std::snprintf(desc, sizeof desc, "%.2f km (%.0f%% unique, %d streets, safety %.0f%%)",
                  d.metres / 1000.0, d.metres > 0 ? (d.fresh / d.metres) * 100.0 : 0.0, d.uniqueStreets, d.safeShare * 100.0);
    trk.desc = desc;
    trk.type = plan.transport;
    trk.points = gpxPointsFromWorldLine(d.line, latLon);
    if (!trk.points.empty()) doc.tracks.push_back(std::move(trk));
  }
  return doc;
}

// --- Persistence & JSON ---

Json savedPlanToJson(const SavedPlan& p) {
  Json o = Json::makeObject();
  o.set("id", p.id);
  o.set("title", p.title);
  o.set("createdIso", p.createdIso);
  o.set("scheduledDate", p.scheduledDate);
  o.set("transport", p.transport);
  o.set("kind", p.kind);
  o.set("start", spawnToJson(p.start));
  o.set("roundTrip", p.roundTrip);
  Json stopsArr = Json::makeArray();
  for (const SpawnJson& s : p.stops) stopsArr.push(spawnToJson(s));
  o.set("stops", std::move(stopsArr));
  if (p.zone) o.set("zone", zoneToJson(*p.zone));
  o.set("filters", filtersToJson(p.filters));
  o.set("bikeSafety", bikeSafetyToJson(p.bikeSafety));
  o.set("totalZoneM", jsRound(p.totalZoneM));
  o.set("coveredZoneM", jsRound(p.coveredZoneM));

  Json daysArr = Json::makeArray();
  for (const DayPlan& d : p.days) {
    Json dj = Json::makeObject();
    dj.set("dayIndex", d.dayIndex);
    dj.set("title", d.title);
    dj.set("scheduledDate", d.scheduledDate);
    dj.set("metres", jsRound(d.metres));
    dj.set("fresh", jsRound(d.fresh));
    dj.set("again", jsRound(d.again));
    dj.set("uniqueStreets", d.uniqueStreets);
    dj.set("estSeconds", jsRound(d.estSeconds));
    dj.set("riskScore", jsRound(d.riskScore));
    dj.set("majorCrossings", d.majorCrossings);
    dj.set("safeShare", jsRound(d.safeShare * 1000.0) / 1000.0);
    dj.set("completed", d.completed);
    Json wArr = Json::makeArray();
    for (int w : d.ways) wArr.push(w);
    dj.set("ways", std::move(wArr));
    Json lArr = Json::makeArray();
    for (double v : d.line) lArr.push(jsRound(v * 10.0) * 0.1);
    dj.set("line", std::move(lArr));
    if (!d.actualLine.empty()) {
      Json aArr = Json::makeArray();
      for (double v : d.actualLine) aArr.push(jsRound(v * 10.0) * 0.1);
      dj.set("actualLine", std::move(aArr));
    }
    daysArr.push(std::move(dj));
  }
  o.set("days", std::move(daysArr));
  return o;
}

std::optional<SavedPlan> savedPlanFromJson(const Json& j) {
  if (!j.isObject()) return std::nullopt;
  SavedPlan p;
  p.id = jStr(j, "id");
  if (p.id.empty()) return std::nullopt;
  p.title = jStr(j, "title", "Saved route");
  p.createdIso = jStr(j, "createdIso");
  p.scheduledDate = jStr(j, "scheduledDate");
  p.transport = jStr(j, "transport", "car");
  p.kind = jStr(j, "kind", "tour");
  if (j.has("start")) p.start = spawnFromJson(j.at("start"));
  p.roundTrip = jBool(j, "roundTrip", true);
  if (j.has("stops") && j.at("stops").isArray()) {
    for (const Json& sj : j.at("stops").array) p.stops.push_back(spawnFromJson(sj));
  }
  if (j.has("zone") && j.at("zone").isObject()) p.zone = zoneFromJson(j.at("zone"));
  if (j.has("filters")) p.filters = filtersFromJson(j.at("filters"));
  if (j.has("bikeSafety")) p.bikeSafety = bikeSafetyFromJson(j.at("bikeSafety"));
  p.totalZoneM = jNum(j, "totalZoneM");
  p.coveredZoneM = jNum(j, "coveredZoneM");
  if (j.has("days") && j.at("days").isArray()) {
    for (const Json& dj : j.at("days").array) {
      if (!dj.isObject()) continue;
      DayPlan d;
      d.dayIndex = static_cast<int>(jNum(dj, "dayIndex", static_cast<double>(p.days.size())));
      d.title = jStr(dj, "title", "Day " + std::to_string(p.days.size() + 1));
      d.scheduledDate = jStr(dj, "scheduledDate");
      d.metres = jNum(dj, "metres");
      d.fresh = jNum(dj, "fresh");
      d.again = jNum(dj, "again");
      d.uniqueStreets = static_cast<int>(jNum(dj, "uniqueStreets"));
      d.estSeconds = jNum(dj, "estSeconds");
      d.riskScore = jNum(dj, "riskScore");
      d.majorCrossings = static_cast<int>(jNum(dj, "majorCrossings"));
      d.safeShare = jNum(dj, "safeShare", 1.0);
      d.completed = jBool(dj, "completed", false);
      if (dj.has("ways") && dj.at("ways").isArray()) {
        for (const Json& wj : dj.at("ways").array)
          if (wj.isNumber()) d.ways.push_back(static_cast<int>(wj.number));
      }
      if (dj.has("line") && dj.at("line").isArray()) {
        for (const Json& vj : dj.at("line").array)
          if (vj.isNumber()) d.line.push_back(vj.number);
      }
      if (dj.has("actualLine") && dj.at("actualLine").isArray()) {
        for (const Json& vj : dj.at("actualLine").array)
          if (vj.isNumber()) d.actualLine.push_back(vj.number);
      }
      p.days.push_back(std::move(d));
    }
  }
  return p;
}

std::vector<SavedPlan> loadSavedPlans() {
  std::vector<SavedPlan> out;
  const auto raw = plat::localStorage().getItem(SAVED_PLANS_KEY);
  Json arr;
  if (!raw || raw->empty() || !Json::parse(*raw, arr) || !arr.isArray()) return out;
  for (const Json& item : arr.array) {
    if (auto p = savedPlanFromJson(item)) out.push_back(std::move(*p));
  }
  return out;
}

void saveSavedPlan(const SavedPlan& plan) {
  std::vector<SavedPlan> list = loadSavedPlans();
  SavedPlan copy = plan;
  if (copy.id.empty()) copy.id = makePlanId();
  if (copy.createdIso.empty()) copy.createdIso = nowIsoUtc();
  bool replaced = false;
  for (SavedPlan& existing : list) {
    if (existing.id == copy.id) {
      existing = copy;
      replaced = true;
      break;
    }
  }
  if (!replaced) list.insert(list.begin(), copy);
  if (list.size() > 30) list.resize(30);
  Json arr = Json::makeArray();
  for (const SavedPlan& p : list) arr.push(savedPlanToJson(p));
  plat::localStorage().setItem(SAVED_PLANS_KEY, arr.stringify());
}

void deleteSavedPlan(const std::string& id) {
  std::vector<SavedPlan> list = loadSavedPlans();
  list.erase(std::remove_if(list.begin(), list.end(), [&](const SavedPlan& p) { return p.id == id; }), list.end());
  Json arr = Json::makeArray();
  for (const SavedPlan& p : list) arr.push(savedPlanToJson(p));
  plat::localStorage().setItem(SAVED_PLANS_KEY, arr.stringify());
}

PlannerSettings loadPlannerSettings() {
  PlannerSettings s;
  const auto raw = plat::localStorage().getItem(PLANNER_SETTINGS_KEY);
  Json o;
  if (!raw || raw->empty() || !Json::parse(*raw, o) || !o.isObject()) return s;
  s.transport = jStr(o, "transport", s.transport);
  if (o.has("filters")) s.filters = filtersFromJson(o.at("filters"));
  if (o.has("bikeSafety")) s.bikeSafety = bikeSafetyFromJson(o.at("bikeSafety"));
  s.defaultDays = std::clamp(static_cast<int>(jNum(o, "defaultDays", s.defaultDays)), 1, 30);
  s.targetKmPerDay = std::clamp(jNum(o, "targetKmPerDay", s.targetKmPerDay), 1.0, 200.0);
  s.splitByKm = jBool(o, "splitByKm", s.splitByKm);
  s.roundTrip = jBool(o, "roundTrip", s.roundTrip);
  s.syncToAccount = jBool(o, "syncToAccount", s.syncToAccount);
  s.rainLockHoldSec = std::clamp(jNum(o, "rainLockHoldSec", s.rainLockHoldSec), 1.0, 5.0);
  return s;
}

void savePlannerSettings(const PlannerSettings& s) {
  Json o = Json::makeObject();
  o.set("transport", s.transport);
  o.set("filters", filtersToJson(s.filters));
  o.set("bikeSafety", bikeSafetyToJson(s.bikeSafety));
  o.set("defaultDays", s.defaultDays);
  o.set("targetKmPerDay", s.targetKmPerDay);
  o.set("splitByKm", s.splitByKm);
  o.set("roundTrip", s.roundTrip);
  o.set("syncToAccount", s.syncToAccount);
  o.set("rainLockHoldSec", s.rainLockHoldSec);
  plat::localStorage().setItem(PLANNER_SETTINGS_KEY, o.stringify());
}

}  // namespace fs
