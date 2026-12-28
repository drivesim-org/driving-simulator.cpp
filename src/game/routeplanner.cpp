// SPDX-License-Identifier: AGPL-3.0-only
#include "game/routeplanner.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <limits>
#include <queue>
#include <unordered_map>
#include <unordered_set>

#include "core/date.h"
#include "core/geom.h"
#include "core/js.h"
#include "geo/gpstracker.h"
#include "game/history.h"
#include "game/tourlog.h"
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

  const bool isBikeLike = (transport == "bicycle" || transport == "ebike");
  const bool isFootLike = (isBikeLike || transport == "foot");
  const bool isBikeFootpath = (kind & RG_BIKE_FOOTPATH) != 0;

  // 3.1.8: Rideable OSM pedestrian/park/cycle footpaths are strictly for bicycle/e-bike/foot, never motor vehicles.
  if (isBikeFootpath) {
    if (!isFootLike) return false;
    if ((no & NO_ALL) != 0) return false;
    if (isBikeLike && (no & NO_BICYCLE) != 0) return false;
    if (transport == "foot" && (no & NO_PEDESTRIAN) != 0) return false;
    return f.includeFootpaths || f.includeCycleways;
  }

  // Private / motor-restricted roads:
  // - Cars & motorcycles strictly respect RG_NO_ENTRY.
  // - Cyclists & walkers may traverse motor-restricted streets (e.g. transit hubs/ZOB with motor_vehicle=no,
  //   bicycle=yes), open commercial/school service zones, and agricultural tracks unless explicitly barred by
  //   NO_ALL / NO_BICYCLE / NO_PEDESTRIAN (configurable via ZoneFilters::includeMotorRestrictedForBike).
  // - Buses may traverse bus/PSV corridors unless barred by NO_ALL / NO_BUS.
  const bool modeBanned =
      (no & NO_ALL) != 0 ||
      (isBikeLike && ((no & NO_BICYCLE) != 0 || (e != nullptr && (e->no & NO_BICYCLE) != 0))) ||
      (transport == "foot" && ((no & NO_PEDESTRIAN) != 0 || (e != nullptr && (e->no & NO_PEDESTRIAN) != 0)));
  const bool allowMotorRestricted =
      isFootLike && f.includeMotorRestrictedForBike && cls > TRUNK_LINK && !modeBanned;
  const bool allowBusCorridor =
      (transport == "bus") && cls > TRUNK_LINK && (cls <= RESIDENTIAL || cls == SERVICE) &&
      (no & (NO_ALL | NO_BUS)) == 0 && (e == nullptr || (e->no & (NO_ALL | NO_BUS)) == 0);
  const bool allowAgri = isFootLike &&
                         ((cls == TRACK && (e == nullptr || e->access == ACCESS_AGRICULTURAL || e->access == ACCESS_YES)) ||
                          (cls == SERVICE && e != nullptr && e->access == ACCESS_AGRICULTURAL)) &&
                         !modeBanned;
  if ((kind & RG_NO_ENTRY) != 0 && !allowAgri && !allowMotorRestricted && !allowBusCorridor) return false;
  if ((no & NO_ALL) != 0) return false;

  // Hard transport restrictions
  if (isBikeLike) {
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
  if (cls == TRACK) {
    if (!(f.includeTracks || f.includeFootpaths || (f.includeCycleways && isFootLike))) return false;
    // 3.3.5: "paved only" keeps asphalt / concrete / paving farm roads and drops gravel, dirt and grass ones
    if (f.trackSurface == "pavedOnly" && e != nullptr && e->surf > SURF_SETT) return false;
    return true;
  }
  if (cls == SERVICE) {
    const bool isParkingOrMinor = (kind & RG_ACCESS_ONLY) != 0;
    if (isParkingOrMinor && !f.includeParkingAisles) return false;
    return f.includeService || (f.includeFootpaths && isFootLike);
  }
  if (cls == LIVING_STREET) return f.includeResidential || f.includeCycleways || f.includeFootpaths;
  if (hasCycleInfra(e)) return f.includeCycleways || f.includeResidential;
  if (cls >= TERTIARY && cls <= RESIDENTIAL) return f.includeResidential;
  return f.includeResidential;
}

double pointToSegDist2(double px, double pz, double x0, double z0, double x1, double z1) {
  const double dx = x1 - x0;
  const double dz = z1 - z0;
  const double l2 = dx * dx + dz * dz;
  if (l2 <= 1e-9) {
    const double rx = px - x0;
    const double rz = pz - z0;
    return rx * rx + rz * rz;
  }
  const double t = std::clamp(((px - x0) * dx + (pz - z0) * dz) / l2, 0.0, 1.0);
  const double qx = x0 + t * dx;
  const double qz = z0 + t * dz;
  const double rx = px - qx;
  const double rz = pz - qz;
  return rx * rx + rz * rz;
}

/** Find up to `maxEdges` distinct nearest allowed road edges (one allowed way per edge), sorted by exact segment distance. */
std::vector<int> findNearestCandidateWays(
    const RouteGraph& g, double x, double z, const std::function<bool(int)>& allowed, size_t maxEdges = 16) {
  std::vector<std::pair<double, int>> cands;
  const size_t numEdges = static_cast<size_t>(std::max(0, g.n)) >> 1;
  cands.reserve(std::min<size_t>(numEdges, 256));
  for (size_t e = 0; e < numEdges; ++e) {
    int chosenW = -1;
    for (int d = 0; d < 2; ++d) {
      const int w = static_cast<int>(e * 2 + static_cast<size_t>(d));
      if (w >= g.n || g.len[static_cast<size_t>(w)] <= 0) continue;
      if (allowed && !allowed(w)) continue;
      chosenW = w;
      break;
    }
    if (chosenW < 0) continue;
    const size_t wu = static_cast<size_t>(chosenW);
    const double d2 = pointToSegDist2(
        x, z,
        static_cast<double>(g.x0[wu]), static_cast<double>(g.z0[wu]),
        static_cast<double>(g.x1[wu]), static_cast<double>(g.z1[wu]));
    cands.emplace_back(d2, chosenW);
  }
  if (cands.size() > maxEdges) {
    std::partial_sort(cands.begin(), cands.begin() + static_cast<ptrdiff_t>(maxEdges), cands.end(),
                      [](const auto& a, const auto& b) { return a.first < b.first; });
    cands.resize(maxEdges);
  } else {
    std::sort(cands.begin(), cands.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  }
  std::vector<int> out;
  out.reserve(cands.size());
  for (const auto& [d2, w] : cands) out.push_back(w);
  return out;
}

/** Find nearest allowed start way in `g` to world position `(x, z)` using exact point-to-segment distance. */
int findNearestAllowedWay(const RouteGraph& g, double x, double z, const std::function<bool(int)>& allowed) {
  const std::vector<int> cands = findNearestCandidateWays(g, x, z, allowed, 1);
  return cands.empty() ? -1 : cands[0];
}

/** Reconstruct flat [x0, z0, x1, z1, ...] world polyline along `ways` starting from `startWay`. */
std::vector<double> polylineForWays(
    const RouteGraph& g,
    const World* world,
    const NetData* net,
    int startWay,
    const std::vector<int>& ways,
    const OsmAugmentedGraph* extraPaths = nullptr) {
  std::vector<double> line;
  auto pushPt = [&](double x, double z) {
    if (!line.empty() && std::hypot(line[line.size() - 2] - x, line[line.size() - 1] - z) < 0.25) return;
    line.push_back(jsRound(x * 10.0) * 0.1);
    line.push_back(jsRound(z * 10.0) * 0.1);
  };
  auto appendWay = [&](int w) {
    if (w < 0 || w >= g.n) return;
    const int eId = w >> 1;
    if (extraPaths && eId >= extraPaths->baseEdgeCount) {
      const size_t exIdx = static_cast<size_t>(eId - extraPaths->baseEdgeCount);
      if (exIdx < extraPaths->extraEdgePolys.size() && extraPaths->extraEdgePolys[exIdx].size() >= 4) {
        const std::vector<float>& c = extraPaths->extraEdgePolys[exIdx];
        if ((w & 1) == 0) {
          for (size_t i = 0; i + 1 < c.size(); i += 2) pushPt(static_cast<double>(c[i]), static_cast<double>(c[i + 1]));
        } else {
          for (ptrdiff_t i = static_cast<ptrdiff_t>(c.size()) - 2; i >= 0; i -= 2)
            pushPt(static_cast<double>(c[static_cast<size_t>(i)]), static_cast<double>(c[static_cast<size_t>(i + 1)]));
        }
        return;
      }
    }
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

/**
 * 3.1.4: Sort `edges` in angular order around a shared departure/return depot `(refX, refZ)`,
 * rotating the circular order so it begins immediately after the largest angular gap.
 * Radial wedge ("petal") partitioning lets every round-trip loop leave the depot along one edge
 * of its wedge, sweep its streets cleanly, and return along the other edge with minimal shared stem!
 */
std::vector<size_t> orderEdgesRadially(const RouteGraph& g, const std::vector<size_t>& edges, double refX, double refZ) {
  const size_t m = edges.size();
  if (m <= 1) return edges;
  struct Item {
    size_t e;
    double ang;
    double dist;
  };
  std::vector<Item> items;
  items.reserve(m);
  for (size_t e : edges) {
    double mx = 0.0, mz = 0.0;
    edgeMidpoint(g, e, mx, mz);
    items.push_back(Item{e, std::atan2(mz - refZ, mx - refX), std::hypot(mx - refX, mz - refZ)});
  }
  std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
    if (std::fabs(a.ang - b.ang) > 1e-6) return a.ang < b.ang;
    return a.dist < b.dist;
  });
  // Find largest angular gap (including wrap-around) so wedges never slice across a dense neighborhood.
  size_t bestStart = 0;
  double bestGap = -1.0;
  constexpr double kTwoPi = 2.0 * PI_VAL;
  for (size_t i = 0; i < m; ++i) {
    const size_t nxt = (i + 1) % m;
    double gap = items[nxt].ang - items[i].ang;
    if (nxt == 0) gap += kTwoPi;
    if (gap > bestGap) {
      bestGap = gap;
      bestStart = nxt;
    }
  }
  std::vector<size_t> out;
  out.reserve(m);
  for (size_t i = 0; i < m; ++i) out.push_back(items[(bestStart + i) % m].e);
  return out;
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
  o.set("includeParkingAisles", f.includeParkingAisles);
  o.set("includeTracks", f.includeTracks);
  o.set("excludeAlreadyDriven", f.excludeAlreadyDriven);
  o.set("strictEdgeOverlapMatch", f.strictEdgeOverlapMatch);
  o.set("includeDeadEnds", f.includeDeadEnds);
  o.set("stitchDisconnectedStubs", f.stitchDisconnectedStubs);
  o.set("disconnectedStitchRadiusM", f.disconnectedStitchRadiusM);
  o.set("allowOneWayDeadEndUturn", f.allowOneWayDeadEndUturn);
  o.set("includeMotorRestrictedForBike", f.includeMotorRestrictedForBike);
  o.set("mainViaSidewalk", f.mainViaSidewalk);
  o.set("trackSurface", f.trackSurface);
  o.set("trackSurfaceDays", f.trackSurfaceDays);
  o.set("knownAvoidPct", f.knownAvoidPct);
  o.set("mixOn", f.mixOn);
  o.set("mixFarmPct", f.mixFarmPct);
  o.set("mixMainPct", f.mixMainPct);
  o.set("mixSidePct", f.mixSidePct);
  o.set("mixFarmAt", f.mixFarmAt);
  o.set("mixMainAt", f.mixMainAt);
  o.set("mixSideAt", f.mixSideAt);
  o.set("mixRoutes", f.mixRoutes);
  o.set("repeatMode", f.repeatMode);
  o.set("repeatWeight", f.repeatWeight);
  o.set("repeatFreeShare", f.repeatFreeShare);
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
  f.includeParkingAisles = jBool(o, "includeParkingAisles", f.includeParkingAisles);
  f.includeTracks = jBool(o, "includeTracks", f.includeTracks);
  f.excludeAlreadyDriven = jBool(o, "excludeAlreadyDriven", f.excludeAlreadyDriven);
  f.strictEdgeOverlapMatch = jBool(o, "strictEdgeOverlapMatch", f.strictEdgeOverlapMatch);
  f.includeDeadEnds = jBool(o, "includeDeadEnds", f.includeDeadEnds);
  f.stitchDisconnectedStubs = jBool(o, "stitchDisconnectedStubs", f.stitchDisconnectedStubs);
  f.disconnectedStitchRadiusM = std::clamp(jNum(o, "disconnectedStitchRadiusM", f.disconnectedStitchRadiusM), 0.0, 40.0);
  f.allowOneWayDeadEndUturn = jBool(o, "allowOneWayDeadEndUturn", f.allowOneWayDeadEndUturn);
  f.includeMotorRestrictedForBike = jBool(o, "includeMotorRestrictedForBike", f.includeMotorRestrictedForBike);
  f.mainViaSidewalk = jBool(o, "mainViaSidewalk", f.mainViaSidewalk);
  f.trackSurface = jStr(o, "trackSurface", f.trackSurface);
  if (f.trackSurface != "any" && f.trackSurface != "avoidSoft" && f.trackSurface != "pavedOnly") f.trackSurface = "any";
  f.trackSurfaceDays = std::clamp(static_cast<int>(std::llround(jNum(o, "trackSurfaceDays", 0.0))), 0, 30);
  f.knownAvoidPct = std::clamp(static_cast<int>(std::llround(jNum(o, "knownAvoidPct", f.knownAvoidPct))), 0, 400);
  f.mixOn = jBool(o, "mixOn", f.mixOn);
  f.mixFarmPct = std::clamp(static_cast<int>(std::llround(jNum(o, "mixFarmPct", f.mixFarmPct))), 0, 100);
  f.mixMainPct = std::clamp(static_cast<int>(std::llround(jNum(o, "mixMainPct", f.mixMainPct))), 0, 100);
  f.mixSidePct = std::clamp(static_cast<int>(std::llround(jNum(o, "mixSidePct", f.mixSidePct))), 0, 100);
  {
    const auto at = [&](const char* k, const std::string& def) {
      const std::string v = jStr(o, k, def);
      return (v == "start" || v == "end") ? v : std::string("any");
    };
    f.mixFarmAt = at("mixFarmAt", f.mixFarmAt);
    f.mixMainAt = at("mixMainAt", f.mixMainAt);
    f.mixSideAt = at("mixSideAt", f.mixSideAt);
  }
  f.mixRoutes = std::clamp(static_cast<int>(std::llround(jNum(o, "mixRoutes", f.mixRoutes))), 0, 30);
  f.repeatMode = jStr(o, "repeatMode", f.repeatMode);
  if (f.repeatMode != "minimize" && f.repeatMode != "balanced" && f.repeatMode != "tolerant" && f.repeatMode != "custom") f.repeatMode = "minimize";
  f.repeatWeight = std::clamp(jNum(o, "repeatWeight", f.repeatWeight), 0.0, 4.0);
  f.repeatFreeShare = std::clamp(jNum(o, "repeatFreeShare", f.repeatFreeShare), 0.0, 0.6);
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

Json homeConfigToJson(const HomeConfig& h) {
  Json o = Json::makeObject();
  o.set("hasHome", h.hasHome);
  if (h.hasHome) o.set("spot", spawnToJson(h.spot));
  o.set("priority", h.priority);
  o.set("uniqueWeight", h.uniqueWeight);
  o.set("safetyWeight", h.safetyWeight);
  o.set("maxDetourFactor", h.maxDetourFactor);
  return o;
}

HomeConfig homeConfigFromJson(const Json& o) {
  HomeConfig h;
  if (!o.isObject()) return h;
  h.hasHome = jBool(o, "hasHome", false);
  if (o.has("spot") && o.at("spot").isObject()) h.spot = spawnFromJson(o.at("spot"));
  h.priority = jStr(o, "priority", h.priority);
  if (h.priority != "fastest" && h.priority != "shortest" && h.priority != "balanced" && h.priority != "unique") {
    h.priority = "balanced";
  }
  h.uniqueWeight = std::clamp(jNum(o, "uniqueWeight", h.uniqueWeight), 0.0, 10.0);
  h.safetyWeight = std::clamp(jNum(o, "safetyWeight", h.safetyWeight), 0.0, 10.0);
  h.maxDetourFactor = std::clamp(jNum(o, "maxDetourFactor", h.maxDetourFactor), 1.05, 2.0);
  return h;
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
  if (!z.adminLevel.empty()) o.set("adminLevel", z.adminLevel);
  if (!z.boundarySource.empty()) o.set("boundarySource", z.boundarySource);
  if (z.areaSqKm > 0) o.set("areaSqKm", jsRound(z.areaSqKm * 100.0) / 100.0);
  if (!z.polygons.empty()) {
    Json pArr = Json::makeArray();
    for (const ZonePolygon& poly : z.polygons) {
      Json po = Json::makeObject();
      Json outArr = Json::makeArray();
      for (double v : poly.outer) outArr.push(jsRound(v * 10.0) * 0.1);
      po.set("outer", std::move(outArr));
      if (!poly.holes.empty()) {
        Json hArr = Json::makeArray();
        for (const auto& hole : poly.holes) {
          Json ring = Json::makeArray();
          for (double v : hole) ring.push(jsRound(v * 10.0) * 0.1);
          hArr.push(std::move(ring));
        }
        po.set("holes", std::move(hArr));
      }
      pArr.push(std::move(po));
    }
    o.set("polygons", std::move(pArr));
  }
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
  z.adminLevel = jStr(o, "adminLevel");
  z.boundarySource = jStr(o, "boundarySource");
  z.areaSqKm = jNum(o, "areaSqKm");
  if (o.has("polygons") && o.at("polygons").isArray()) {
    for (const Json& po : o.at("polygons").array) {
      if (!po.isObject()) continue;
      ZonePolygon zp;
      if (po.has("outer") && po.at("outer").isArray()) {
        for (const Json& v : po.at("outer").array)
          if (v.isNumber() && std::isfinite(v.number)) zp.outer.push_back(v.number);
      }
      if (po.has("holes") && po.at("holes").isArray()) {
        for (const Json& hj : po.at("holes").array) {
          if (!hj.isArray()) continue;
          std::vector<double> ring;
          for (const Json& v : hj.array)
            if (v.isNumber() && std::isfinite(v.number)) ring.push_back(v.number);
          if (ring.size() >= 6) zp.holes.push_back(std::move(ring));
        }
      }
      if (zp.outer.size() >= 6) z.polygons.push_back(std::move(zp));
    }
  }
  if (z.kind == "polygon" && !z.polygons.empty()) finalizePolygonZone(z);
  return z;
}

bool pointInRing(const std::vector<double>& ring, double x, double z) {
  const size_t n = ring.size() / 2;
  if (n < 3) return false;
  bool inside = false;
  for (size_t i = 0, j = n - 1; i < n; j = i++) {
    const double xi = ring[i * 2], zi = ring[i * 2 + 1];
    const double xj = ring[j * 2], zj = ring[j * 2 + 1];
    const bool intersect = ((zi > z) != (zj > z)) &&
                           (x < (xj - xi) * (z - zi) / (zj - zi + 1e-18) + xi);
    if (intersect) inside = !inside;
  }
  return inside;
}

double ringAreaM2(const std::vector<double>& ring) {
  const size_t n = ring.size() / 2;
  if (n < 3) return 0.0;
  double sum = 0.0;
  for (size_t i = 0, j = n - 1; i < n; j = i++) {
    sum += ring[j * 2] * ring[i * 2 + 1] - ring[i * 2] * ring[j * 2 + 1];
  }
  return std::abs(sum) * 0.5;
}

int placeRankLocal(const std::string& kind) {
  if (kind == "city") return 5;
  if (kind == "town" || kind == "municipality") return 4;
  if (kind == "borough" || kind == "suburb" || kind == "quarter") return 3;
  if (kind == "village") return 2;
  return 1;
}

/** Sutherland-Hodgman clip of flat [x, z, ...] polygon against half-plane nx*(x-px) + nz*(z-pz) <= 0. */
std::vector<double> clipPolyHalfPlane(const std::vector<double>& poly, double px, double pz, double nx, double nz) {
  const size_t n = poly.size() / 2;
  if (n < 3) return {};
  std::vector<double> out;
  out.reserve((n + 1) * 2);
  auto side = [&](double x, double z) { return (x - px) * nx + (z - pz) * nz; };
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    const double ax = poly[i * 2], az = poly[i * 2 + 1];
    const double bx = poly[j * 2], bz = poly[j * 2 + 1];
    const double da = side(ax, az), db = side(bx, bz);
    const bool inA = da <= 1e-6, inB = db <= 1e-6;
    if (inA && inB) {
      out.push_back(bx);
      out.push_back(bz);
    } else if (inA && !inB) {
      const double t = da / (da - db);
      out.push_back(ax + (bx - ax) * t);
      out.push_back(az + (bz - az) * t);
    } else if (!inA && inB) {
      const double t = da / (da - db);
      out.push_back(ax + (bx - ax) * t);
      out.push_back(az + (bz - az) * t);
      out.push_back(bx);
      out.push_back(bz);
    }
  }
  return out;
}

}  // namespace

void finalizePolygonZone(PlanZone& z) {
  if (z.polygons.empty()) return;
  double minX = std::numeric_limits<double>::infinity();
  double minZ = std::numeric_limits<double>::infinity();
  double maxX = -std::numeric_limits<double>::infinity();
  double maxZ = -std::numeric_limits<double>::infinity();
  double areaSum = 0.0;
  double cxSum = 0.0, czSum = 0.0, wSum = 0.0;
  for (const ZonePolygon& poly : z.polygons) {
    if (poly.outer.size() < 6) continue;
    double pCx = 0.0, pCz = 0.0;
    const size_t n = poly.outer.size() / 2;
    for (size_t i = 0; i < n; i++) {
      const double x = poly.outer[i * 2], y = poly.outer[i * 2 + 1];
      minX = std::min(minX, x);
      maxX = std::max(maxX, x);
      minZ = std::min(minZ, y);
      maxZ = std::max(maxZ, y);
      pCx += x;
      pCz += y;
    }
    double a = ringAreaM2(poly.outer);
    for (const auto& h : poly.holes) a -= ringAreaM2(h);
    a = std::max(0.0, a);
    areaSum += a;
    const double w = std::max(1.0, a);
    cxSum += (pCx / static_cast<double>(n)) * w;
    czSum += (pCz / static_cast<double>(n)) * w;
    wSum += w;
  }
  if (!std::isfinite(minX) || !std::isfinite(maxX)) return;
  z.minX = minX;
  z.minZ = minZ;
  z.maxX = maxX;
  z.maxZ = maxZ;
  z.cx = wSum > 0 ? (cxSum / wSum) : 0.5 * (minX + maxX);
  z.cz = wSum > 0 ? (czSum / wSum) : 0.5 * (minZ + maxZ);
  z.areaSqKm = areaSum * 1e-6;
  z.radiusM = std::max(250.0, 0.5 * std::hypot(maxX - minX, maxZ - minZ));
}

namespace {

double ptSegDist(double px, double pz, double ax, double az, double bx, double bz) {
  const double dx = bx - ax, dz = bz - az;
  const double l2 = dx * dx + dz * dz;
  if (l2 < 1e-9) return std::hypot(px - ax, pz - az);
  const double t = std::clamp(((px - ax) * dx + (pz - az) * dz) / l2, 0.0, 1.0);
  return std::hypot(px - (ax + t * dx), pz - (az + t * dz));
}

void dpSimplifyRec(const std::vector<double>& pts, size_t a, size_t b, double tol, std::vector<uint8_t>& keep) {
  if (b <= a + 1) return;
  const double ax = pts[a * 2], az = pts[a * 2 + 1];
  const double bx = pts[b * 2], bz = pts[b * 2 + 1];
  double maxD = -1.0;
  size_t idx = a;
  for (size_t i = a + 1; i < b; ++i) {
    const double d = ptSegDist(pts[i * 2], pts[i * 2 + 1], ax, az, bx, bz);
    if (d > maxD) {
      maxD = d;
      idx = i;
    }
  }
  if (maxD > tol && idx > a && idx < b) {
    keep[idx] = 1;
    dpSimplifyRec(pts, a, idx, tol, keep);
    dpSimplifyRec(pts, idx, b, tol, keep);
  }
}

bool edgeInAvoid(const RouteGraph& g, size_t e, const std::vector<AvoidSpot>* avoidAreas) {
  if (!avoidAreas || avoidAreas->empty()) return false;
  const size_t w0 = e * 2;
  const size_t w = (w0 < g.len.size() && g.len[w0] > 0) ? w0 : (w0 + 1);
  if (w >= g.x0.size() || w >= g.x1.size() || g.len[w] <= 0) return false;
  const double ax = static_cast<double>(g.x0[w]);
  const double az = static_cast<double>(g.z0[w]);
  const double bx = static_cast<double>(g.x1[w]);
  const double bz = static_cast<double>(g.z1[w]);
  const double dx = bx - ax, dz = bz - az;
  const double l2 = dx * dx + dz * dz;
  for (const AvoidSpot& sp : *avoidAreas) {
    const double r = std::max(15.0, sp.radiusM);
    double cx = ax, cz = az;
    if (l2 > 1e-6) {
      const double t = std::clamp(((sp.x - ax) * dx + (sp.z - az) * dz) / l2, 0.0, 1.0);
      cx = ax + t * dx;
      cz = az + t * dz;
    }
    const double ex = sp.x - cx, ez = sp.z - cz;
    if (ex * ex + ez * ez <= r * r) return true;
  }
  return false;
}

bool sampleEdgeHeights(const RouteGraph& g, const Edge* we, size_t w, const FarGround* farGround, double& h0, double& h1) {
  // Prefer global DEM FarGround first (matches estimateElevationAndBattery & buildRouteSegmentProfile);
  // fall back to loaded road polyline elevation when FarGround is unavailable or out of bounds.
  if (farGround && w < g.x0.size() && w < g.x1.size()) {
    const double y0 = farHeight(*farGround, static_cast<double>(g.x0[w]), static_cast<double>(g.z0[w]));
    const double y1 = farHeight(*farGround, static_cast<double>(g.x1[w]), static_cast<double>(g.z1[w]));
    if (std::isfinite(y0) && std::isfinite(y1)) {
      h0 = y0;
      h1 = y1;
      return true;
    }
  }
  if (we && we->pl.pts.size() >= 6) {
    const size_t n = we->pl.pts.size() / 3;
    const double yA = static_cast<double>(we->pl.pts[1]);
    const double yB = static_cast<double>(we->pl.pts[(n - 1) * 3 + 1]);
    if (std::isfinite(yA) && std::isfinite(yB)) {
      if ((w & 1) == 0) {
        h0 = yA;
        h1 = yB;
      } else {
        h0 = yB;
        h1 = yA;
      }
      return true;
    }
  }
  return false;
}

/** 3.0.6: Classify a road edge into a speed bucket (0 = fast/paved/cycleway, 1 = residential, 2 = farm/rough/slow). */
int classifyRoadSpeedBucket(const RouteGraph& g, const Edge* we, size_t e) {
  if (hasCycleInfra(we)) return 0;
  const size_t w0 = e * 2;
  const size_t wr = (w0 < g.len.size() && g.len[w0] > 0) ? w0 : (w0 + 1);
  const int cls = (wr < g.cls.size()) ? static_cast<int>(g.cls[wr]) : static_cast<int>(RESIDENTIAL);
  if (cls <= TERTIARY_LINK) return 0;
  if (cls >= LIVING_STREET) return 2;
  return 1;
}

std::string lowerTrimAscii(const std::string& s) {
  size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  std::string out;
  out.reserve(e - b);
  for (size_t i = b; i < e; ++i) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(s[i]))));
  }
  return out;
}

std::string edgeRoadLabel(const Edge* we, int cls, size_t edgeIdx) {
  if (we) {
    if (!we->name.empty() && !we->ref.empty() && we->name != we->ref) return we->name + " (" + we->ref + ")";
    if (!we->name.empty()) return we->name;
    if (!we->ref.empty()) return we->ref;
  }
  const char* cname = (cls >= 0 && cls < 15) ? ROAD_CLASSES[cls] : "road";
  return std::string(cname) + " #" + std::to_string(edgeIdx);
}

bool edgeMatchesAvoidRoad(const RouteGraph& g, const Edge* we, size_t e, const AvoidRoad& ar) {
  if (ar.edgeId >= 0 && static_cast<size_t>(ar.edgeId) == e) return true;
  if (ar.entireStreet && !ar.name.empty() && we) {
    const std::string needle = lowerTrimAscii(ar.name);
    if (!needle.empty()) {
      const std::string ename = lowerTrimAscii(we->name);
      const std::string eref = lowerTrimAscii(we->ref);
      const std::string efull = lowerTrimAscii(edgeRoadLabel(we, we->cls, e));
      if (ename == needle || eref == needle || efull == needle) return true;
      if (!ename.empty() && (needle.find(ename) != std::string::npos || ename.find(needle) != std::string::npos) &&
          std::min(ename.size(), needle.size()) >= 4) {
        return true;
      }
      if (!eref.empty() && needle == eref) {
        return true;
      }
    }
  }
  // Geometry fallback when edgeId changed or unloaded tile lacks Edge::name
  const size_t w0 = e * 2;
  const size_t w = (w0 < g.len.size() && g.len[w0] > 0) ? w0 : (w0 + 1);
  if (w < g.x0.size() && w < g.x1.size() && g.len[w] > 0) {
    const double ax = static_cast<double>(g.x0[w]), az = static_cast<double>(g.z0[w]);
    const double bx = static_cast<double>(g.x1[w]), bz = static_cast<double>(g.z1[w]);
    const double dx = bx - ax, dz = bz - az;
    const double l2 = dx * dx + dz * dz;
    const double t = (l2 > 1e-6) ? std::clamp(((ar.x - ax) * dx + (ar.z - az) * dz) / l2, 0.0, 1.0) : 0.0;
    const double px = ax + t * dx, pz = az + t * dz;
    const double ex = ar.x - px, ez = ar.z - pz;
    if (ex * ex + ez * ez <= 18.0 * 18.0) return true;
  }
  return false;
}

bool edgeInAvoidRoads(const RouteGraph& g, const Edge* we, size_t e, const std::vector<AvoidRoad>* avoidRoads) {
  if (!avoidRoads || avoidRoads->empty()) return false;
  for (const AvoidRoad& ar : *avoidRoads) {
    if (edgeMatchesAvoidRoad(g, we, e, ar)) return true;
  }
  return false;
}

void zoneBounds(const PlanZone& zone, double& minX, double& maxX, double& minZ, double& maxZ) {
  if (zone.kind == "circle") {
    minX = zone.cx - zone.radiusM;
    maxX = zone.cx + zone.radiusM;
    minZ = zone.cz - zone.radiusM;
    maxZ = zone.cz + zone.radiusM;
  } else {
    minX = zone.minX;
    maxX = zone.maxX;
    minZ = zone.minZ;
    maxZ = zone.maxZ;
  }
}

}  // namespace

std::vector<double> simplifyPolygonRing(const std::vector<double>& ring, double toleranceM) {
  const size_t n = ring.size() / 2;
  if (n <= 4) return ring;
  std::vector<uint8_t> keep(n, 0);
  keep[0] = 1;
  keep[n - 1] = 1;
  dpSimplifyRec(ring, 0, n - 1, std::max(1.0, toleranceM), keep);
  std::vector<double> out;
  out.reserve(ring.size());
  for (size_t i = 0; i < n; ++i) {
    if (keep[i]) {
      out.push_back(ring[i * 2]);
      out.push_back(ring[i * 2 + 1]);
    }
  }
  return out.size() >= 6 ? out : ring;
}

PlanZone buildOfflineCityBoundary(const PlaceJson& target, const std::vector<PlaceJson>& allPlaces) {
  PlanZone z;
  z.kind = "polygon";
  z.name = target.name;
  z.adminLevel = target.kind.empty() ? "estimated" : target.kind;
  z.boundarySource = "offline";

  const int tRank = placeRankLocal(target.kind);
  double baseR = 1400.0;
  if (tRank >= 5) baseR = 6000.0;
  else if (tRank == 4) baseR = 3500.0;
  else if (tRank == 3) baseR = 1900.0;
  else if (tRank == 2) baseR = 1500.0;

  // Start with a 16-gon around the settlement centre and clip against neighbouring places (Voronoi cell).
  constexpr int kSides = 16;
  std::vector<double> poly;
  poly.reserve(kSides * 2);
  for (int i = 0; i < kSides; i++) {
    const double ang = (2.0 * PI_VAL * static_cast<double>(i)) / static_cast<double>(kSides);
    poly.push_back(target.x + std::cos(ang) * baseR);
    poly.push_back(target.z + std::sin(ang) * baseR);
  }

  for (const PlaceJson& other : allPlaces) {
    if (other.name == target.name && std::hypot(other.x - target.x, other.z - target.z) < 50.0) continue;
    const double dx = other.x - target.x;
    const double dz = other.z - target.z;
    const double dist = std::hypot(dx, dz);
    if (dist < 250.0 || dist > baseR * 2.4) continue;
    const int oRank = placeRankLocal(other.kind);
    // Avoid slicing a major city in half because of its own inner suburbs/hamlets.
    if (tRank >= 4 && oRank < tRank - 1) continue;
    const double nx = dx / dist, nz = dz / dist;
    const double share = std::clamp(0.5 + 0.1 * static_cast<double>(tRank - oRank), 0.35, 0.65);
    const double px = target.x + dx * share;
    const double pz = target.z + dz * share;
    std::vector<double> clipped = clipPolyHalfPlane(poly, px, pz, nx, nz);
    if (clipped.size() >= 6) poly = std::move(clipped);
  }

  ZonePolygon zp;
  zp.outer = std::move(poly);
  z.polygons.push_back(std::move(zp));
  finalizePolygonZone(z);
  return z;
}

bool zoneContains(const PlanZone& zone, double x, double z) {
  if (zone.kind == "box") {
    return x >= zone.minX && x <= zone.maxX && z >= zone.minZ && z <= zone.maxZ;
  }
  if (zone.kind == "polygon") {
    if (zone.polygons.empty()) return false;
    if (x < zone.minX || x > zone.maxX || z < zone.minZ || z > zone.maxZ) return false;
    for (const ZonePolygon& poly : zone.polygons) {
      if (!pointInRing(poly.outer, x, z)) continue;
      bool inHole = false;
      for (const auto& hole : poly.holes) {
        if (pointInRing(hole, x, z)) {
          inHole = true;
          break;
        }
      }
      if (!inHole) return true;
    }
    return false;
  }
  const double dx = x - zone.cx;
  const double dz = z - zone.cz;
  return dx * dx + dz * dz <= zone.radiusM * zone.radiusM;
}

ZoneFilters defaultFiltersForTransport(const TransportMode& transport) {
  ZoneFilters f;
  if (transport == "bicycle" || transport == "ebike") {
    f.includeMotorway = false;
    f.includeExpress = false;
    f.includeMain = true;
    f.includeResidential = true;
    f.includeCycleways = true;
    f.includeFootpaths = true;
    f.includeService = true;
    f.includeParkingAisles = true;
    f.includeTracks = true;
  } else if (transport == "foot") {
    f.includeMotorway = false;
    f.includeExpress = false;
    f.includeMain = true;
    f.includeResidential = true;
    f.includeCycleways = true;
    f.includeFootpaths = true;
    f.includeService = true;
    f.includeParkingAisles = true;
    f.includeTracks = true;
  } else if (transport == "tram") {
    f.includeMotorway = false;
    f.includeExpress = false;
    f.includeMain = false;
    f.includeResidential = false;
    f.includeCycleways = false;
    f.includeFootpaths = false;
    f.includeService = false;
    f.includeParkingAisles = false;
    f.includeTracks = false;
    f.stitchDisconnectedStubs = false;
    f.allowOneWayDeadEndUturn = false;
    f.includeMotorRestrictedForBike = false;
  } else {
    f.includeMotorway = false;
    f.includeExpress = false;
    f.includeMain = true;
    f.includeResidential = true;
    f.includeCycleways = false;
    f.includeFootpaths = false;
    f.includeService = true;
    f.includeParkingAisles = true;
    f.includeTracks = false;
  }
  return f;
}

double nominalSpeedMs(const TransportMode& transport, double ebikeSpeedKmh, double customSpeedKmh) {
  if (customSpeedKmh >= 2.0) return std::clamp(customSpeedKmh, 2.0, 160.0) / 3.6;
  if (transport == "foot") return 1.35;                                              // ~4.9 km/h
  if (transport == "bicycle") return 5.0;                                            // ~18 km/h
  if (transport == "ebike") return std::clamp(ebikeSpeedKmh, 12.0, 55.0) / 3.6;      // default 28 km/h brisk e-bike
  if (transport == "tram") return 7.5;                                               // ~27 km/h incl. stops
  if (transport == "bus") return 7.0;                                                // ~25 km/h
  if (transport == "motorcycle") return 12.5;                                        // ~45 km/h
  return 0.0;                                                                        // car: use RouteGraph::secs
}

double effectiveSpeedKmh(const TransportMode& transport, double ebikeSpeedKmh, double customSpeedKmh) {
  if (customSpeedKmh >= 2.0) return std::clamp(customSpeedKmh, 2.0, 160.0);
  const double ms = nominalSpeedMs(transport, ebikeSpeedKmh, 0.0);
  if (ms > 0.1) return ms * 3.6;
  return 40.0;  // typical mixed urban/suburban car average
}

double durationHoursToTargetMetres(double hours, const TransportMode& transport, double ebikeSpeedKmh, double customSpeedKmh) {
  const double h = std::clamp(hours, 0.1, 100.0);
  const double kmh = effectiveSpeedKmh(transport, ebikeSpeedKmh, customSpeedKmh);
  // Real-world turn/junction cadence factor so estimated travel time matches requested hours closely.
  double efficiency = 0.90;
  if (transport == "car" || transport == "motorcycle" || transport == "bus") efficiency = 0.86;
  else if (transport == "foot" || transport == "tram") efficiency = 0.95;
  return std::clamp(h * kmh * 1000.0 * efficiency, 400.0, 500000.0);
}

void markEdgesNearLine(
    const RouteGraph& g,
    const std::vector<double>& line,
    double radiusM,
    std::vector<uint8_t>& mask,
    bool strictOverlap) {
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
    if (!std::isfinite(line[i]) || !std::isfinite(line[i + 1])) continue;
    addPt(line[i], line[i + 1]);
    if (i + 3 < line.size() && std::isfinite(line[i + 2]) && std::isfinite(line[i + 3])) {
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
  auto pointNear = [&](double px, double pz) -> bool {
    const int cx = static_cast<int>(std::floor(px / cell));
    const int cz = static_cast<int>(std::floor(pz / cell));
    for (int dz = -1; dz <= 1; dz++) {
      for (int dx = -1; dx <= 1; dx++) {
        auto it = grid.find(keyOf(cx + dx, cz + dz));
        if (it == grid.end()) continue;
        for (const auto& [qx, qz] : it->second) {
          const double ddx = static_cast<double>(qx) - px;
          const double ddz = static_cast<double>(qz) - pz;
          if (ddx * ddx + ddz * ddz <= r2) return true;
        }
      }
    }
    return false;
  };
  for (size_t e = 0; e < numEdges; e++) {
    if (mask[e]) continue;
    const size_t w0 = e * 2;
    const size_t w1 = w0 + 1;
    const size_t wRef = (w0 < g.len.size() && g.len[w0] > 0) ? w0 : ((w1 < g.len.size() && g.len[w1] > 0) ? w1 : g.len.size());
    if (wRef >= g.len.size()) continue;
    const double x0 = static_cast<double>(g.x0[wRef]);
    const double z0 = static_cast<double>(g.z0[wRef]);
    const double x1 = static_cast<double>(g.x1[wRef]);
    const double z1 = static_cast<double>(g.z1[wRef]);
    if (!std::isfinite(x0) || !std::isfinite(z0) || !std::isfinite(x1) || !std::isfinite(z1)) continue;
    const double mx = 0.5 * (x0 + x1);
    const double mz = 0.5 * (z0 + z1);
    if (!pointNear(mx, mz)) continue;
    if (strictOverlap && g.len[wRef] > 2.0f) {
      // Require both near-start (15%) and near-end (85%) samples inside the buffer so short perpendicular
      // parking bays / cul-de-sacs off a driven arterial are not falsely marked as already covered.
      const double ax = x0 + 0.15 * (x1 - x0);
      const double az = z0 + 0.15 * (z1 - z0);
      const double bx = x0 + 0.85 * (x1 - x0);
      const double bz = z0 + 0.85 * (z1 - z0);
      if (!pointNear(ax, az) || !pointNear(bx, bz)) continue;
    }
    mask[e] = 1;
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
  double zMinX = 0, zMaxX = 0, zMinZ = 0, zMaxZ = 0;
  zoneBounds(zone, zMinX, zMaxX, zMinZ, zMaxZ);
  for (size_t e = 0; e < numEdges; e++) {
    double mx = 0, mz = 0;
    if (!edgeMidpoint(g, e, mx, mz)) continue;
    if (mx < zMinX || mx > zMaxX || mz < zMinZ || mz > zMaxZ) continue;
    if (!zoneContains(zone, mx, mz)) continue;

    const size_t w0 = e * 2;
    const size_t w1 = w0 + 1;
    const size_t wRef = g.len[w0] > 0 ? w0 : w1;
    const double lenM = static_cast<double>(g.len[wRef]);
    if (lenM <= 0) continue;

    const Edge* we = (world && e < world->edges.size()) ? world->edges[static_cast<int>(e)] : nullptr;
    const int cls = g.cls[wRef];
    const bool isBikeFootpath = (g.kind[wRef] & RG_BIKE_FOOTPATH) != 0;

    if (isBikeFootpath) {
      st.footpathM += lenM;
    } else if (cls <= MOTORWAY_LINK) {
      st.motorwayM += lenM;
    } else if (cls <= TRUNK_LINK) {
      st.expressM += lenM;
    } else if (cls <= SECONDARY_LINK) {
      st.mainM += lenM;
    } else if (cls == TRACK) {
      st.trackM += lenM;
    } else if (cls == SERVICE) {
      st.serviceM += lenM;
    } else {
      st.residentialM += lenM;
    }

    if (hasCycleInfra(we) || cls == LIVING_STREET) st.cyclewayM += lenM;
    if (!isBikeFootpath && (hasSidewalk(we) || cls == TRACK || cls == LIVING_STREET)) st.footpathM += lenM;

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

ZoneCoverageOverlay buildZoneCoverageOverlay(
    const RouteGraph& g,
    const World* world,
    const PlanZone& zone,
    const ZoneFilters& filters,
    const TransportMode& transport,
    const std::vector<uint8_t>* knownEdges) {
  ZoneCoverageOverlay ov;
  if (!zone.valid()) return ov;
  const size_t numEdges = static_cast<size_t>(g.n) >> 1;
  double zMinX = 0, zMaxX = 0, zMinZ = 0, zMaxZ = 0;
  zoneBounds(zone, zMinX, zMaxX, zMinZ, zMaxZ);
  for (size_t e = 0; e < numEdges; ++e) {
    double mx = 0, mz = 0;
    if (!edgeMidpoint(g, e, mx, mz)) continue;
    if (mx < zMinX || mx > zMaxX || mz < zMinZ || mz > zMaxZ) continue;
    if (!zoneContains(zone, mx, mz)) continue;
    const size_t w0 = e * 2, w1 = w0 + 1;
    const bool ok = wayEligibleFor(g, world, w0, filters, transport) || wayEligibleFor(g, world, w1, filters, transport);
    if (!ok) continue;
    const size_t wr = g.len[w0] > 0 ? w0 : w1;
    const double lenM = static_cast<double>(g.len[wr]);
    ov.totalM += lenM;
    const bool covered = knownEdges && e < knownEdges->size() && (*knownEdges)[e] != 0;
    std::vector<float>& dst = covered ? ov.coveredSegs : ov.remainingSegs;
    if (covered) ov.coveredM += lenM;
    dst.push_back(g.x0[wr]);
    dst.push_back(g.z0[wr]);
    dst.push_back(g.x1[wr]);
    dst.push_back(g.z1[wr]);
  }
  ov.pct = ov.totalM > 1.0 ? std::clamp(100.0 * ov.coveredM / ov.totalM, 0.0, 100.0) : 0.0;
  return ov;
}

ElevationBatteryStats estimateElevationAndBattery(
    const std::vector<double>& line,
    const World* world,
    const FarGround* farGround,
    const TransportMode& transport,
    double ebikeSpeedKmh,
    double customSpeedKmh,
    double batteryWhCap) {
  ElevationBatteryStats out;
  if (line.size() < 4) return out;

  double totalDistM = 0.0;
  double prevH = std::numeric_limits<double>::quiet_NaN();
  double segAccumM = 0.0;
  double segStartH = std::numeric_limits<double>::quiet_NaN();

  auto heightAt = [&](double x, double z) -> double {
    if (farGround) {
      const double fh = farHeight(*farGround, x, z);
      if (std::isfinite(fh)) return fh;
    }
    if (world && !world->json.meta.name.empty()) {
      // Fallback: zero flat terrain if farGround unavailable
    }
    return std::numeric_limits<double>::quiet_NaN();
  };

  for (size_t i = 0; i + 1 < line.size(); i += 2) {
    const double x = line[i], z = line[i + 1];
    if (!std::isfinite(x) || !std::isfinite(z)) {
      prevH = segStartH = std::numeric_limits<double>::quiet_NaN();
      segAccumM = 0.0;
      continue;
    }
    double stepM = 0.0;
    if (i >= 2 && std::isfinite(line[i - 2]) && std::isfinite(line[i - 1])) {
      stepM = std::hypot(x - line[i - 2], z - line[i - 1]);
      totalDistM += stepM;
    }
    const double h = heightAt(x, z);
    if (!std::isfinite(h)) continue;
    if (!std::isfinite(prevH)) {
      prevH = h;
      segStartH = h;
      segAccumM = 0.0;
      continue;
    }
    segAccumM += stepM;
    const double dh = h - prevH;
    if (std::fabs(dh) >= 0.45) {
      if (dh > 0) out.climbM += dh;
      else out.descentM += -dh;
      prevH = h;
    }
    if (segAccumM >= 25.0) {
      const double gradePct = std::fabs((h - segStartH) / segAccumM) * 100.0;
      if (gradePct < 35.0) out.maxGradePct = std::max(out.maxGradePct, gradePct);
      segStartH = h;
      segAccumM = 0.0;
    }
  }

  const double km = totalDistM * 0.001;
  const double kmh = effectiveSpeedKmh(transport, ebikeSpeedKmh, customSpeedKmh);
  // Hill speed penalty: +100 m climb adds ~1.4 min on ebike, ~4.5 min on bicycle, ~6.0 min on foot
  double secPerClimbM = 0.25;
  if (transport == "ebike") secPerClimbM = 0.85;
  else if (transport == "bicycle") secPerClimbM = 2.7;
  else if (transport == "foot") secPerClimbM = 3.6;
  out.adjustedSec = (kmh > 0.5 ? (totalDistM / (kmh / 3.6)) : 0.0) + out.climbM * secPerClimbM;

  // Realistic e-bike energy draw (aero drag scales with v^2 + rolling resistance + climbing potential energy)
  const double v = std::clamp(kmh, 12.0, 55.0);
  const double flatWhPerKm = 4.2 + 0.0068 * v * v;  // ~8.5 Wh/km @ 25 km/h, ~12.5 Wh/km @ 35 km/h, ~18 Wh/km @ 45 km/h
  const double climbWh = out.climbM * 0.36;         // ~95 kg rider+ebike at ~72% drivetrain/motor efficiency
  const double regenCredit = std::min(climbWh * 0.22, out.descentM * 0.08);
  out.batteryWh = std::max(0.0, km * flatWhPerKm + climbWh - regenCredit);
  const double cap = std::clamp(batteryWhCap, 150.0, 2000.0);
  out.batteryPct = std::clamp(100.0 * out.batteryWh / cap, 0.0, 999.0);
  return out;
}

std::vector<RouteSegmentProfile> buildRouteSegmentProfile(
    const std::vector<double>& line,
    const RouteGraph* g,
    const World* world,
    const FarGround* farGround,
    const TransportMode& transport,
    double ebikeSpeedKmh,
    double customSpeedKmh) {
  std::vector<RouteSegmentProfile> out;
  const size_t n = line.size() / 2;
  if (n < 2) return out;
  out.reserve(n - 1);

  // Build lightweight 120 m spatial hash over RouteGraph edges for fast O(1) road-class lookup
  constexpr double kCell = 120.0;
  auto cellKey = [](int cx, int cz) -> int64_t {
    return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
  };
  std::unordered_map<int64_t, std::vector<int>> grid;
  const size_t numEdges = (g && g->n > 0) ? (static_cast<size_t>(g->n) >> 1) : 0;
  if (g && numEdges > 0) {
    double minX = 1e30, maxX = -1e30, minZ = 1e30, maxZ = -1e30;
    for (size_t i = 0; i < n; ++i) {
      const double x = line[i * 2], z = line[i * 2 + 1];
      if (!std::isfinite(x) || !std::isfinite(z)) continue;
      minX = std::min(minX, x);
      maxX = std::max(maxX, x);
      minZ = std::min(minZ, z);
      maxZ = std::max(maxZ, z);
    }
    minX -= 180.0;
    maxX += 180.0;
    minZ -= 180.0;
    maxZ += 180.0;
    for (size_t e = 0; e < numEdges; ++e) {
      double mx = 0, mz = 0;
      if (!edgeMidpoint(*g, e, mx, mz)) continue;
      if (mx < minX || mx > maxX || mz < minZ || mz > maxZ) continue;
      const int gx = static_cast<int>(std::floor(mx / kCell));
      const int gz = static_cast<int>(std::floor(mz / kCell));
      grid[cellKey(gx, gz)].push_back(static_cast<int>(e));
    }
  }

  const double nomKmh = effectiveSpeedKmh(transport, ebikeSpeedKmh, customSpeedKmh);
  const RiderPaceProfile prior = RiderPaceProfile::makeDefault(transport, nomKmh);

  for (size_t i = 0; i + 1 < n; ++i) {
    RouteSegmentProfile sp;
    const double x0 = line[i * 2], z0 = line[i * 2 + 1];
    const double x1 = line[(i + 1) * 2], z1 = line[(i + 1) * 2 + 1];
    if (!std::isfinite(x0) || !std::isfinite(z0) || !std::isfinite(x1) || !std::isfinite(z1)) {
      out.push_back(sp);
      continue;
    }
    const double lenM = std::hypot(x1 - x0, z1 - z0);
    sp.lengthM = lenM;
    const double mx = 0.5 * (x0 + x1), mz = 0.5 * (z0 + z1);

    int bestEdge = -1;
    if (!grid.empty()) {
      const int gx = static_cast<int>(std::floor(mx / kCell));
      const int gz = static_cast<int>(std::floor(mz / kCell));
      double bestD2 = 65.0 * 65.0;
      for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
          auto it = grid.find(cellKey(gx + dx, gz + dz));
          if (it == grid.end()) continue;
          for (int eid : it->second) {
            const size_t w0 = static_cast<size_t>(eid) * 2;
            const size_t wr = (w0 < g->len.size() && g->len[w0] > 0) ? w0 : (w0 + 1);
            if (wr >= g->x0.size() || wr >= g->x1.size()) continue;
            const double ax = static_cast<double>(g->x0[wr]), az = static_cast<double>(g->z0[wr]);
            const double bx = static_cast<double>(g->x1[wr]), bz = static_cast<double>(g->z1[wr]);
            const double ex = bx - ax, ez = bz - az;
            const double l2 = ex * ex + ez * ez;
            const double t = (l2 > 1e-6) ? std::clamp(((mx - ax) * ex + (mz - az) * ez) / l2, 0.0, 1.0) : 0.0;
            const double px = ax + t * ex, pz = az + t * ez;
            const double d2 = (mx - px) * (mx - px) + (mz - pz) * (mz - pz);
            if (d2 < bestD2) {
              bestD2 = d2;
              bestEdge = eid;
            }
          }
        }
      }
    }

    const Edge* we = (bestEdge >= 0 && world && static_cast<size_t>(bestEdge) < world->edges.size())
                         ? world->edges[bestEdge]
                         : nullptr;
    if (bestEdge >= 0 && g) {
      sp.roadBucket = classifyRoadSpeedBucket(*g, we, static_cast<size_t>(bestEdge));
      if (we) {
        if (!we->name.empty()) sp.streetName = we->name;
        else if (!we->ref.empty()) sp.streetName = we->ref;
        const double mxSpd = std::max(we->maxF, we->maxB);
        if (mxSpd > 1.0 && mxSpd <= 150.0) sp.maxSpeedKmh = mxSpd;
      }
      if (sp.maxSpeedKmh <= 0.0) {
        const size_t w0 = static_cast<size_t>(bestEdge) * 2;
        const size_t wr = (w0 < g->len.size() && g->len[w0] > 0) ? w0 : (w0 + 1);
        if (wr < g->cls.size()) {
          const int cls = static_cast<int>(g->cls[wr]);
          if (cls == MOTORWAY) sp.maxSpeedKmh = 130.0;
          else if (cls == TRUNK) sp.maxSpeedKmh = 100.0;
          else if (cls == PRIMARY || cls == SECONDARY) sp.maxSpeedKmh = 70.0;
          else if (cls == TERTIARY) sp.maxSpeedKmh = 50.0;
          else if (cls == RESIDENTIAL || cls == UNCLASSIFIED) sp.maxSpeedKmh = 30.0;
          else if (cls == LIVING_STREET) sp.maxSpeedKmh = 10.0;
        }
      }
    }

    double h0 = std::numeric_limits<double>::quiet_NaN();
    double h1 = std::numeric_limits<double>::quiet_NaN();
    if (farGround) {
      h0 = farHeight(*farGround, x0, z0);
      h1 = farHeight(*farGround, x1, z1);
    }
    if ((!std::isfinite(h0) || !std::isfinite(h1)) && we && we->pl.pts.size() >= 6 && g && bestEdge >= 0) {
      const size_t w0 = static_cast<size_t>(bestEdge) * 2;
      double eh0 = 0, eh1 = 0;
      if (sampleEdgeHeights(*g, we, w0, nullptr, eh0, eh1)) {
        const double ax = static_cast<double>(g->x0[w0]), az = static_cast<double>(g->z0[w0]);
        const double bx = static_cast<double>(g->x1[w0]), bz = static_cast<double>(g->z1[w0]);
        const double dot = (x1 - x0) * (bx - ax) + (z1 - z0) * (bz - az);
        h0 = (dot >= 0.0) ? eh0 : eh1;
        h1 = (dot >= 0.0) ? eh1 : eh0;
        const double elen = std::max(8.0, std::hypot(bx - ax, bz - az));
        sp.grade = std::clamp((h1 - h0) / elen, -0.25, 0.25);
        sp.nominalSpeedMs = prior.predictSpeedMs(sp.grade, sp.roadBucket);
        out.push_back(sp);
        continue;
      }
    }
    if (std::isfinite(h0) && std::isfinite(h1) && lenM >= 1.0) {
      sp.grade = std::clamp((h1 - h0) / std::max(8.0, lenM), -0.25, 0.25);
    }
    sp.nominalSpeedMs = prior.predictSpeedMs(sp.grade, sp.roadBucket);
    out.push_back(sp);
  }
  return out;
}

TourOptions buildTransportTourOptions(
    const RouteGraph& g,
    const World* world,
    const ZoneFilters& filters,
    const TransportMode& transport,
    const BikeSafetyConfig& bikeSafety,
    const std::string& strategy,
    const std::vector<uint8_t>* knownEdges,
    const std::vector<uint8_t>* sectorMask,
    double ebikeSpeedKmh,
    double customSpeedKmh,
    const std::string& rideProfile,
    const std::string& hillMode,
    const std::vector<AvoidSpot>* avoidAreas,
    const FarGround* farGround,
    double chillStrength,
    const std::vector<AvoidRoad>* avoidRoads) {
  TourOptions opt;
  opt.mode = strategy;
  opt.speedOverrideMs = nominalSpeedMs(transport, ebikeSpeedKmh, customSpeedKmh);
  opt.allowDeadEnds = filters.includeDeadEnds;
  {
    const RepeatTune rt = resolveRepeatTune(filters);
    opt.repeatWeight = rt.weight;
    opt.repeatFreeShare = rt.freeShare;
  }

  const size_t numWays = static_cast<size_t>(g.n);
  const size_t numEdges = numWays >> 1;
  auto allowedW = std::make_shared<std::vector<uint8_t>>(numWays, 0);
  auto worthE = std::make_shared<std::vector<float>>(numEdges, 1.0f);
  auto wayRiskW = std::make_shared<std::vector<float>>(numWays, 0.0f);
  auto freeRepE = std::make_shared<std::vector<uint8_t>>(numEdges, 0);
  auto isMajorE = std::make_shared<std::vector<uint8_t>>(numEdges, 0);
  auto isSafeCrossE = std::make_shared<std::vector<uint8_t>>(numEdges, 0);

  const bool isDeepen = (rideProfile == "deepen");
  // 3.3.5 main-streets-first: `chillStrength` is then the day's strength of the preference for main streets
  // (3.3.5 "mainLast": the same weights, but the day strength grows towards the last route: main streets close the campaign)
  const bool isMainFirst = (rideProfile == "mainFirst" || rideProfile == "mainLast");
  const double mainW = isMainFirst ? std::clamp(chillStrength, 0.0, 1.0) : 0.0;
  const bool isChill = (rideProfile == "chill" || rideProfile == "chillFirst" || isDeepen) && chillStrength > 0.05;
  const double chill = isChill ? std::clamp(chillStrength, 0.0, 1.0) : 0.0;
  const bool bikeSafe = ((transport == "bicycle" || transport == "ebike" || transport == "foot") && bikeSafety.enabled) || isChill;
  const double crossW = bikeSafe ? std::min(1.5, (bikeSafety.avoidMultiLaneCrossings / 10.0) + 0.45 * chill) : 0.0;
  const double bridgeW = bikeSafe ? bikeSafety.preferSafeCrossings / 10.0 : 0.0;
  const double cycleW = bikeSafe ? std::min(1.5, (bikeSafety.preferCycleInfra / 10.0) + 0.55 * chill) : 0.0;
  const double speedW = bikeSafe ? std::min(1.5, (bikeSafety.avoidHighSpeed / 10.0) + 0.45 * chill) : 0.0;
  const bool wantFlat = (hillMode == "flat");
  const bool wantHilly = (hillMode == "hilly");
  const bool hasAvoid = (avoidAreas && !avoidAreas->empty());
  const bool hasAvoidRoads = (avoidRoads && !avoidRoads->empty());

  for (size_t e = 0; e < numEdges; e++) {
    const Edge* we = (world && e < world->edges.size()) ? world->edges[static_cast<int>(e)] : nullptr;
    const size_t wrCheck = (e * 2 < g.len.size() && g.len[e * 2] > 0) ? (e * 2) : (e * 2 + 1);
    const bool isBikePath = wrCheck < g.kind.size() && (g.kind[wrCheck] & RG_BIKE_FOOTPATH) != 0;
    const bool major = !isBikePath && isMajorArterial(g, we, e);
    const bool safeCross = isBikePath || isSafeCrossingConnector(g, we, e);
    const bool cycleInf = isBikePath || hasCycleInfra(we);
    const bool bridge = isBridgeOrTunnel(we);
    (*isMajorE)[e] = major ? 1 : 0;
    (*isSafeCrossE)[e] = safeCross ? 1 : 0;

    if (bikeSafe && bikeSafety.allowSafeBridgeRepeat && (bridge || (cycleInf && !major))) {
      (*freeRepE)[e] = 1;
    }

    double mx = 0, mz = 0;
    const bool hasMid = edgeMidpoint(g, e, mx, mz);
    const bool avoided = (hasAvoid && edgeInAvoid(g, e, avoidAreas)) ||
                         (hasAvoidRoads && edgeInAvoidRoads(g, we, e, avoidRoads));

    const size_t wr0 = e * 2;
    const size_t wr = (wr0 < g.len.size() && g.len[wr0] > 0) ? wr0 : (wr0 + 1);
    const int eCls = wr < g.cls.size() ? static_cast<int>(g.cls[wr]) : static_cast<int>(RESIDENTIAL);
    const bool isFarmTrack = (!isBikePath && eCls == TRACK);
    const bool isCalmLocal = (isBikePath || eCls == LIVING_STREET || eCls == SERVICE || cycleInf);
    const bool isOpenCountry = (farGround && hasMid) ? (farBuilt(*farGround, mx, mz) == 0) : false;

    double like = 1.0;
    const uint8_t sm = (sectorMask && e < sectorMask->size()) ? (*sectorMask)[e] : 255;
    const bool isActiveSyntheticBridge = (sm == 5 || sm == 6);
    const bool isCoveredSyntheticBridge = (sm == 7);
    const bool isIneligibleZoneEdge = (sm == 4);
    if (isActiveSyntheticBridge) {
      (*freeRepE)[e] = 1;
    }
    if (sectorMask && e < sectorMask->size()) {
      if (sm == 2 || sm == 6) like = 5.0;       // Active day's radial petal / target sector (or bridge into it)
      else if (sm == 1 || sm == 5) like = 0.65; // Other uncovered streets inside the zone (overflow reserve)
      else like = 0.01;                         // Outside zone / already covered / ineligible
    }

    if (bikeSafe) {
      if (cycleInf) like *= (1.0 + 0.85 * cycleW);
      else if (!major) like *= (1.0 + 0.30 * cycleW);
      else like *= std::max(0.15, 1.0 - 0.65 * crossW);
      if (bridge) like *= (1.0 + 0.45 * bridgeW);
    }

    // 3.0.5: Chill / farm-track profile: strongly prefer farm tracks, cycleways, open nature; stay away from cars.
    if (isChill) {
      if (isFarmTrack) like *= (1.0 + 3.2 * chill);
      else if (isCalmLocal) like *= (1.0 + 1.8 * chill);
      if (isOpenCountry) like *= (1.0 + 1.4 * chill);
      if (major) like *= std::max(0.05, 1.0 - 0.88 * chill);
      else if (eCls <= TERTIARY_LINK && !cycleInf) like *= std::max(0.25, 1.0 - 0.55 * chill);
      // 3.3.4 deepening mode: the calm first route keeps away from built-up city streets (farm tracks, cycleways and open country only)
      if (isDeepen && chill > 0.5 && !isFarmTrack && !isBikePath && !isOpenCountry) like *= std::max(0.15, 1.0 - 0.75 * chill);
    }

    // 3.3.5 farm roads by surface: soft ones (dirt / grass, then gravel) count for much less when the rider asks to avoid them
    if (isFarmTrack && filters.trackSurface == "avoidSoft" && we != nullptr) {
      if (we->surf >= SURF_DIRT) like *= 0.25;
      else if (we->surf == SURF_GRAVEL) like *= 0.6;
    }
    // 3.3.5 main streets first: arterial / primary / secondary / tertiary roads are worth much more early on, side streets wait
    if (mainW > 0.05) {
      if (major || eCls <= TERTIARY_LINK) like *= (1.0 + 2.6 * mainW);
      else like *= std::max(0.35, 1.0 - 0.5 * mainW);
    }

    if (avoided) like *= 0.01;

    // 3.0.5: Elevation preference ("flat" vs "hilly") using Edge 3D polylines / FarGround heights
    double edgeDhAbs = 0.0;
    double edgeGradePct = 0.0;
    if ((wantFlat || wantHilly) && wr < g.len.size() && g.len[wr] > 1.0f) {
      double h0 = 0, h1 = 0;
      if (sampleEdgeHeights(g, we, wr, farGround, h0, h1)) {
        edgeDhAbs = std::fabs(h1 - h0);
        edgeGradePct = 100.0 * edgeDhAbs / std::max(10.0, static_cast<double>(g.len[wr]));
        if (wantFlat) {
          like *= std::max(0.15, 1.0 - std::min(0.85, edgeGradePct * 0.09));
        } else if (wantHilly) {
          like *= (1.0 + std::clamp(edgeDhAbs / 5.0 + edgeGradePct * 0.25, 0.0, 4.0));
        }
      }
    }
    (*worthE)[e] = static_cast<float>(like);

    for (size_t d = 0; d < 2; d++) {
      const size_t w = e * 2 + d;
      if (w >= numWays || g.len[w] <= 0) continue;
      if (isActiveSyntheticBridge) {
        (*allowedW)[w] = !avoided ? 1 : 0;
      } else if (isCoveredSyntheticBridge || isIneligibleZoneEdge) {
        (*allowedW)[w] = 0;
      } else {
        const bool ok = wayEligibleFor(g, world, w, filters, transport);
        // Outside the zone (sm == 0), still allow calm/main connectors so the vehicle can reach the zone from home.
        const bool isMotorMode = (transport == "car" || transport == "motorcycle" || transport == "bus");
        const uint8_t wNo = (!g.no.empty() && w < g.no.size()) ? g.no[w] : 0;
        const bool noAll = (wNo & NO_ALL) != 0;
        const bool bikeOkNoEntry =
            !isMotorMode && filters.includeMotorRestrictedForBike && g.cls[w] > TRUNK_LINK &&
            ((transport == "foot") ? ((wNo & NO_PEDESTRIAN) == 0) : ((wNo & NO_BICYCLE) == 0));
        const bool outsideConnector =
            (sm == 0) && (((g.kind[w] & RG_NO_ENTRY) == 0) || bikeOkNoEntry) && !noAll &&
            (isMotorMode ? (filters.includeMotorway || g.cls[w] > MOTORWAY_LINK) : g.cls[w] > TRUNK_LINK);
        (*allowedW)[w] = ((ok || outsideConnector) && !avoided) ? 1 : 0;
      }

      double r = 0.0;
      if (bikeSafe) {
        const double spd = estimateSpeedKmh(g, we, w);
        const int lanes = estimateLaneCount(g, we, e);
        // 3.3.5: where the main street has a pavement and the rider may use it, the carriageway risks shrink
        const double padEase = (filters.mainViaSidewalk && hasSidewalk(we) && (transport == "bicycle" || transport == "ebike" || transport == "foot")) ? 0.3 : 1.0;
        if (!cycleInf && spd > bikeSafety.maxSafeSpeedKmh) {
          r += (spd - bikeSafety.maxSafeSpeedKmh) * 3.2 * speedW * padEase;
        }
        if (major && !cycleInf && !bridge) {
          r += (lanes >= 3 ? 95.0 : 45.0) * crossW * padEase;
        }
        if (transport == "foot" && !hasSidewalk(we) && spd >= 50.0) {
          r += 85.0 * speedW;
        }
        if (isChill) {
          if (major && !cycleInf) r += 160.0 * chill;
          else if (!isFarmTrack && !isCalmLocal && spd >= 50.0) r += 55.0 * chill;
        }
      }
      if (wantFlat || wantHilly) {
        double h0 = 0, h1 = 0;
        if (sampleEdgeHeights(g, we, w, farGround, h0, h1)) {
          const double climb = std::max(0.0, h1 - h0);
          const double gradePct = 100.0 * climb / std::max(10.0, static_cast<double>(g.len[w]));
          if (wantFlat && climb > 0.3) {
            r += climb * 14.0 + (gradePct > 4.0 ? (gradePct - 4.0) * 28.0 : 0.0);
          } else if (wantHilly && climb < 0.3) {
            r += 18.0;
          }
        }
      }
      if (avoided) r += 5000.0;
      // 3.1.4: In multi-day zone coverage (`sectorMask != nullptr`), discourage retracing streets
      // already covered on previous routes so each loop takes fresh parallel corridors out and back!
      // 3.3.6: the strength is configurable (filters.knownAvoidPct: 0 = off, 100 = as before, more also for single tours)
      const double knownK = std::clamp(static_cast<double>(filters.knownAvoidPct) / 100.0, 0.0, 4.0);
      if ((sectorMask || knownK > 1.0) && knownK > 0.0 && knownEdges && e < knownEdges->size() && (*knownEdges)[e] != 0 && (*freeRepE)[e] == 0) {
        r += std::clamp(static_cast<double>(g.len[w]) * 0.45 * knownK, 10.0 * knownK, 75.0 * knownK);
      }
      (*wayRiskW)[w] = static_cast<float>(r);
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
  const bool hasKnownPenalty = ((sectorMask != nullptr || filters.knownAvoidPct > 100) && knownEdges != nullptr && !knownEdges->empty() && filters.knownAvoidPct > 0);
  if (bikeSafe || wantFlat || wantHilly || hasAvoid || hasKnownPenalty) {
    opt.wayRisk = [wayRiskW](int w) -> double {
      return (w >= 0 && static_cast<size_t>(w) < wayRiskW->size()) ? static_cast<double>((*wayRiskW)[static_cast<size_t>(w)]) : 0.0;
    };
  }
  if (bikeSafe) {
    opt.freeRepeat = [freeRepE](int e) -> bool {
      return e >= 0 && static_cast<size_t>(e) < freeRepE->size() && (*freeRepE)[static_cast<size_t>(e)] != 0;
    };
    const double chillTurnBoost = isChill ? (1.0 + 1.1 * chill) : 1.0;
    opt.turnRisk = [isMajorE, isSafeCrossE, crossW, bridgeW, chillTurnBoost](int fromW, int toW, int turnKind) -> double {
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
      return risk * chillTurnBoost;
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

std::vector<TurnaroundPoint> extractRouteTurnarounds(const std::vector<double>& line) {
  std::vector<TurnaroundPoint> out;
  const size_t n = line.size() / 2;
  if (n < 3) return out;

  // Compact nearly-identical consecutive vertices first so micro-jitter never hides a 180-degree reversal.
  std::vector<std::pair<double, double>> pts;
  pts.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    const double x = line[i * 2];
    const double z = line[i * 2 + 1];
    if (!std::isfinite(x) || !std::isfinite(z)) continue;
    if (!pts.empty() && std::hypot(x - pts.back().first, z - pts.back().second) < 1.2) continue;
    pts.emplace_back(x, z);
  }
  if (pts.size() < 3) return out;

  const size_t m = pts.size();
  for (size_t i = 1; i + 1 < m; ++i) {
    // Accumulate inbound vector looking back ~8..25 m and outbound vector looking ahead ~8..25 m.
    size_t bIdx = i - 1;
    double backLen = std::hypot(pts[i].first - pts[bIdx].first, pts[i].second - pts[bIdx].second);
    while (bIdx > 0 && backLen < 9.0) {
      --bIdx;
      backLen = std::hypot(pts[i].first - pts[bIdx].first, pts[i].second - pts[bIdx].second);
    }
    size_t fIdx = i + 1;
    double fwdLen = std::hypot(pts[fIdx].first - pts[i].first, pts[fIdx].second - pts[i].second);
    while (fIdx + 1 < m && fwdLen < 9.0) {
      ++fIdx;
      fwdLen = std::hypot(pts[fIdx].first - pts[i].first, pts[fIdx].second - pts[i].second);
    }
    if (backLen < 5.0 || fwdLen < 5.0) continue;
    const double ix = (pts[i].first - pts[bIdx].first) / backLen;
    const double iz = (pts[i].second - pts[bIdx].second) / backLen;
    const double ox = (pts[fIdx].first - pts[i].first) / fwdLen;
    const double oz = (pts[fIdx].second - pts[i].second) / fwdLen;
    const double dot = ix * ox + iz * oz;
    // cos(155 deg) = -0.9063
    if (dot <= -0.906) {
      // Also confirm immediate local reversal is sharp (> 115 deg) so gentle roundabouts don't trigger false U-turns.
      const double lix = pts[i].first - pts[i - 1].first;
      const double liz = pts[i].second - pts[i - 1].second;
      const double lox = pts[i + 1].first - pts[i].first;
      const double loz = pts[i + 1].second - pts[i].second;
      const double lil = std::hypot(lix, liz);
      const double lol = std::hypot(lox, loz);
      if (lil > 0.5 && lol > 0.5 && ((lix * lox + liz * loz) / (lil * lol)) > -0.42) continue;

      bool nearPrev = false;
      for (const TurnaroundPoint& prev : out) {
        if (std::hypot(prev.x - pts[i].first, prev.z - pts[i].second) < 16.0) {
          nearPrev = true;
          break;
        }
      }
      if (!nearPrev) {
        out.push_back(TurnaroundPoint{pts[i].first, pts[i].second, ix, iz});
      }
    }
  }
  return out;
}

namespace {

/**
 * 3.2.0: Fast dead-end tree analysis & turn-valid helpers shared by `planMultiDayZone` (compact petal clustering,
 * zero-leftover mop-up) and `togglePlanDeadEndsFast` (O(N+M) dead-end stripping & Eulerian tree splicing).
 */
struct DeadEndGraphInfo {
  size_t numWays = 0;
  size_t numEdges = 0;
  std::vector<uint8_t> ok;
  std::vector<uint8_t> isTip;
  std::vector<uint8_t> hasStoredUturn;
  std::vector<uint8_t> peeledWay;
  std::vector<uint8_t> deadEndEdge;

  bool hasSyntheticUturn(size_t u) const {
    return u < isTip.size() && isTip[u] != 0 && u < hasStoredUturn.size() && hasStoredUturn[u] == 0 &&
           (u ^ 1) < numWays && ok[u ^ 1] != 0;
  }

  double turnAcross(const RouteGraph& g, size_t u, size_t v, bool allowUturn, bool* isUturnOut = nullptr) const {
    double uturnAc = -1.0;
    for (uint32_t k = g.first[u]; k < g.first[u + 1]; ++k) {
      if (g.to[k] != v) continue;
      if (g.turn[k] != TURN_UTURN) {
        if (isUturnOut) *isUturnOut = false;
        return static_cast<double>(g.across[k]);
      }
      if (allowUturn && uturnAc < 0.0 && u < isTip.size() && isTip[u] != 0) {
        uturnAc = static_cast<double>(g.across[k]);
      }
    }
    if (uturnAc >= 0.0) {
      if (isUturnOut) *isUturnOut = true;
      return uturnAc;
    }
    if (allowUturn && v == (u ^ 1) && hasSyntheticUturn(u)) {
      if (isUturnOut) *isUturnOut = true;
      return 1.5;
    }
    if (isUturnOut) *isUturnOut = false;
    return -1.0;
  }
};

DeadEndGraphInfo analyzeDeadEndGraph(const RouteGraph& g, const std::function<bool(int)>& allowFn) {
  DeadEndGraphInfo info;
  info.numWays = static_cast<size_t>(std::max(0, g.n));
  info.numEdges = info.numWays >> 1;
  info.ok.assign(info.numWays, 0);
  info.isTip.assign(info.numWays, 0);
  info.hasStoredUturn.assign(info.numWays, 0);
  info.peeledWay.assign(info.numWays, 0);
  info.deadEndEdge.assign(info.numEdges, 0);

  for (size_t w = 0; w < info.numWays; ++w) {
    if (g.len[w] > 0.0f && (!allowFn || allowFn(static_cast<int>(w)))) info.ok[w] = 1;
  }
  std::vector<int> nonUturnOut(info.numWays, 0);
  std::vector<size_t> peelQ;
  peelQ.reserve(info.numWays / 8 + 16);
  for (size_t w = 0; w < info.numWays; ++w) {
    if (!info.ok[w]) continue;
    int outCnt = 0;
    bool hasU = false;
    for (uint32_t k = g.first[w]; k < g.first[w + 1]; ++k) {
      const size_t v = g.to[k];
      if (v >= info.numWays || !info.ok[v]) continue;
      if (g.turn[k] == TURN_UTURN) {
        if (v == (w ^ 1)) hasU = true;
      } else {
        outCnt++;
      }
    }
    nonUturnOut[w] = outCnt;
    const bool oppOk = ((w ^ 1) < info.numWays && info.ok[w ^ 1] != 0 && g.len[w ^ 1] > 0.0f);
    if (outCnt == 0 && (hasU || oppOk)) {
      info.isTip[w] = 1;
      info.hasStoredUturn[w] = hasU ? 1 : 0;
      info.peeledWay[w] = 1;
      info.deadEndEdge[w >> 1] = 1;
      peelQ.push_back(w);
    }
  }
  for (size_t qi = 0; qi < peelQ.size(); ++qi) {
    const size_t w = peelQ[qi];
    for (uint32_t p = g.firstIn[w]; p < g.firstIn[w + 1]; ++p) {
      const size_t u = g.from[p];
      const uint32_t k = g.inTurn[p];
      if (u >= info.numWays || !info.ok[u] || info.peeledWay[u] || g.turn[k] == TURN_UTURN) continue;
      if (--nonUturnOut[u] == 0) {
        info.peeledWay[u] = 1;
        info.deadEndEdge[u >> 1] = 1;
        peelQ.push_back(u);
      }
    }
  }
  return info;
}

std::vector<uint8_t> markGoalDeadEndAncestors(const RouteGraph& g, const DeadEndGraphInfo& de, size_t goalW) {
  std::vector<uint8_t> anc(de.numWays, 0);
  if (goalW >= de.numWays || de.peeledWay.empty()) return anc;
  std::vector<size_t> q;
  for (size_t cand : {goalW, goalW ^ 1}) {
    if (cand < de.numWays && de.peeledWay[cand] && !anc[cand]) {
      anc[cand] = 1;
      q.push_back(cand);
    }
  }
  for (size_t qi = 0; qi < q.size(); ++qi) {
    const size_t w = q[qi];
    for (uint32_t p = g.firstIn[w]; p < g.firstIn[w + 1]; ++p) {
      if (g.turn[g.inTurn[p]] == TURN_UTURN) continue;
      const size_t u = g.from[p];
      if (u < de.numWays && de.peeledWay[u] && !anc[u]) {
        anc[u] = 1;
        q.push_back(u);
      }
    }
  }
  return anc;
}

std::vector<double> computeHomeDistances(
    const RouteGraph& g,
    const DeadEndGraphInfo& de,
    size_t goalW,
    size_t startW,
    bool allowUturn) {
  std::vector<double> home(de.numWays, std::numeric_limits<double>::infinity());
  if (goalW >= de.numWays) return home;
  const std::vector<uint8_t> goalInDe = allowUturn ? markGoalDeadEndAncestors(g, de, goalW) : std::vector<uint8_t>{};
  auto runDijkstra = [&](bool allowTransitDeadEnd) {
    std::fill(home.begin(), home.end(), std::numeric_limits<double>::infinity());
    using QItem = std::pair<double, size_t>;
    std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> pq;
    home[goalW] = 0.0;
    pq.push({0.0, goalW});
    while (!pq.empty()) {
      const auto [d, w] = pq.top();
      pq.pop();
      if (d > home[w]) continue;
      for (uint32_t p = g.firstIn[w]; p < g.firstIn[w + 1]; ++p) {
        const size_t u = g.from[p];
        const uint32_t k = g.inTurn[p];
        if (u >= de.numWays || (!de.ok[u] && u != startW)) continue;
        if (g.turn[k] == TURN_UTURN && (!allowUturn || !de.isTip[u])) continue;
        if (!allowTransitDeadEnd && allowUturn &&
            w < de.peeledWay.size() && de.peeledWay[w] && !goalInDe[w] && !de.peeledWay[u]) {
          continue;
        }
        const double nd = d + static_cast<double>(g.across[k]) + static_cast<double>(g.len[w]);
        if (nd < home[u]) {
          home[u] = nd;
          pq.push({nd, u});
        }
      }
      if (allowUturn) {
        const size_t tipW = w ^ 1;
        if (de.hasSyntheticUturn(tipW) && (de.ok[tipW] || tipW == startW)) {
          const double nd = d + 1.5 + static_cast<double>(g.len[w]);
          if (nd < home[tipW]) {
            home[tipW] = nd;
            pq.push({nd, tipW});
          }
        }
      }
    }
  };
  runDijkstra(false);
  if (allowUturn && startW < home.size() && !std::isfinite(home[startW])) {
    runDijkstra(true);
  }
  return home;
}

/** Check whether a peeled dead-end subtree rooted at `rootW` contains any uncovered in-zone edge. */
bool deadEndSubtreeHasFresh(
    const RouteGraph& g,
    const DeadEndGraphInfo& de,
    const std::vector<uint8_t>& inZone,
    const std::vector<uint8_t>& fresh,
    size_t rootW,
    int maxDepth = 5) {
  if (rootW >= de.numWays || !de.ok[rootW] || !de.peeledWay[rootW]) return false;
  const size_t re = rootW >> 1;
  if (re < fresh.size() && fresh[re] && (inZone.empty() || (re < inZone.size() && inZone[re]))) return true;
  if (maxDepth <= 0) return false;
  for (uint32_t k = g.first[rootW]; k < g.first[rootW + 1]; ++k) {
    if (g.turn[k] == TURN_UTURN) continue;
    const size_t cv = g.to[k];
    if (cv >= de.numWays || (cv >> 1) == re || !de.ok[cv] || !de.ok[cv ^ 1] || !de.peeledWay[cv]) continue;
    if (deadEndSubtreeHasFresh(g, de, inZone, fresh, cv, maxDepth - 1)) return true;
  }
  return false;
}

bool sweepDeadEndTreeFast(
    const RouteGraph& g,
    const DeadEndGraphInfo& de,
    const std::vector<uint8_t>& inZone,
    size_t curW,
    size_t entryW,
    std::vector<uint8_t>& fresh,
    double availM,
    std::vector<int>& outSeq,
    double& outLen,
    std::vector<size_t>* outNewlyCovered = nullptr) {
  outSeq.clear();
  outLen = 0.0;
  if (outNewlyCovered) outNewlyCovered->clear();
  if (availM < 8.0 || entryW >= de.numWays || !de.ok[entryW] || !de.ok[entryW ^ 1]) return false;
  if (!de.peeledWay[entryW] || de.turnAcross(g, curW, entryW, false) < 0.0) return false;
  std::vector<size_t> visitedEdges;
  visitedEdges.reserve(16);
  constexpr size_t MAX_TREE_EDGES = 128;

  auto dfs = [&](auto&& self, size_t fromW, size_t w) -> bool {
    const size_t e = w >> 1;
    const size_t opp = w ^ 1;
    if (e >= de.numEdges || !de.ok[w] || !de.ok[opp]) return false;
    if (visitedEdges.size() >= MAX_TREE_EDGES) return false;
    const double enterAc = de.turnAcross(g, fromW, w, false);
    if (enterAc < 0.0) return false;
    const double needMin = enterAc + static_cast<double>(g.len[w]) + static_cast<double>(g.len[opp]) + 3.0;
    if (outLen + needMin > availM) return false;
    if (fresh[e]) {
      fresh[e] = 0;
      visitedEdges.push_back(e);
    }
    outSeq.push_back(static_cast<int>(w));
    outLen += enterAc + static_cast<double>(g.len[w]);

    std::vector<size_t> children;
    for (uint32_t k = g.first[w]; k < g.first[w + 1]; ++k) {
      if (g.turn[k] == TURN_UTURN) continue;
      const size_t cv = g.to[k];
      if (cv >= de.numWays || !de.ok[cv] || !de.ok[cv ^ 1]) continue;
      const size_t ce = cv >> 1;
      if (ce == e || !de.peeledWay[cv]) continue;
      const bool childFresh = fresh[ce] && (inZone.empty() || inZone[ce]);
      if (!childFresh && !deadEndSubtreeHasFresh(g, de, inZone, fresh, cv, 4)) continue;
      children.push_back(cv);
    }
    size_t prevW = w;
    for (size_t cv : children) {
      const size_t ce = cv >> 1;
      const bool childFresh = fresh[ce] && (inZone.empty() || inZone[ce]);
      if (!childFresh && !deadEndSubtreeHasFresh(g, de, inZone, fresh, cv, 4)) continue;
      if (de.turnAcross(g, prevW, cv, false) < 0.0) continue;
      const size_t snapSeq = outSeq.size();
      const double snapLen = outLen;
      const size_t snapVis = visitedEdges.size();
      if (self(self, prevW, cv) && de.turnAcross(g, cv ^ 1, opp, true) >= 0.0) {
        prevW = cv ^ 1;
      } else {
        for (size_t vi = snapVis; vi < visitedEdges.size(); ++vi) fresh[visitedEdges[vi]] = 1;
        visitedEdges.resize(snapVis);
        outSeq.resize(snapSeq);
        outLen = snapLen;
      }
    }
    const double exitAc = de.turnAcross(g, prevW, opp, true);
    if (exitAc < 0.0 || outLen + exitAc + static_cast<double>(g.len[opp]) > availM) return false;
    outSeq.push_back(static_cast<int>(opp));
    outLen += exitAc + static_cast<double>(g.len[opp]);
    return true;
  };

  if (!dfs(dfs, curW, entryW) || visitedEdges.empty()) {
    for (size_t e : visitedEdges) fresh[e] = 1;
    outSeq.clear();
    outLen = 0.0;
    return false;
  }
  if (outNewlyCovered) *outNewlyCovered = std::move(visitedEdges);
  return true;
}

std::optional<std::vector<int>> shortestWayPathBounded(
    const RouteGraph& g,
    const DeadEndGraphInfo& de,
    size_t srcW,
    size_t dstW,
    bool allowUturn,
    bool forbidPeeled,
    double maxDistM) {
  if (srcW >= de.numWays || dstW >= de.numWays) return std::nullopt;
  if (srcW == dstW) return std::vector<int>{};
  std::unordered_map<size_t, double> dist;
  std::unordered_map<size_t, size_t> prev;
  using QItem = std::pair<double, size_t>;
  std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> pq;
  dist[srcW] = 0.0;
  pq.push({0.0, srcW});
  int expanded = 0;
  constexpr int MAX_EXPAND = 24000;
  while (!pq.empty() && expanded < MAX_EXPAND) {
    const auto [d, u] = pq.top();
    pq.pop();
    auto itU = dist.find(u);
    if (itU == dist.end() || d > itU->second || d > maxDistM) continue;
    if (u == dstW) {
      std::vector<int> path;
      for (size_t c = dstW; c != srcW; c = prev[c]) path.push_back(static_cast<int>(c));
      std::reverse(path.begin(), path.end());
      return path;
    }
    expanded++;
    auto relax = [&](size_t v, double ac) {
      if (v >= de.numWays || (!de.ok[v] && v != dstW)) return;
      if (forbidPeeled && de.peeledWay[v] && v != dstW) return;
      const double nd = d + ac + static_cast<double>(g.len[v]);
      if (nd > maxDistM) return;
      auto itV = dist.find(v);
      if (itV == dist.end() || nd < itV->second) {
        dist[v] = nd;
        prev[v] = u;
        pq.push({nd, v});
      }
    };
    for (uint32_t k = g.first[u]; k < g.first[u + 1]; ++k) {
      if (g.turn[k] == TURN_UTURN && (!allowUturn || !de.isTip[u])) continue;
      relax(g.to[k], static_cast<double>(g.across[k]));
    }
    if (allowUturn && de.hasSyntheticUturn(u)) relax(u ^ 1, 1.5);
  }
  return std::nullopt;
}

/**
 * 3.2.0 / 3.3.3: Deterministic RouteGraph-native mop-up route builder that picks up any remaining reachable
 * edges or dead-end trees inside a zone within `budgetM` (guaranteeing near-100% map coverage).
 * Uses stamped dense buffers and optional zone bbox pruning so Dijkstra never exhausts its expansion cap
 * in neighboring cities on large regional graphs.
 */
std::vector<int> buildMopUpWays(
    const RouteGraph& g,
    const DeadEndGraphInfo& de,
    const std::vector<uint8_t>& inZone,
    const std::vector<uint8_t>& preferredCluster,
    const std::vector<double>& home,
    size_t startW,
    size_t goalW,
    double budgetM,
    bool allowDeadEnds,
    std::vector<uint8_t> fresh,
    double bboxMinX = -1e18,
    double bboxMaxX = 1e18,
    double bboxMinZ = -1e18,
    double bboxMaxZ = 1e18) {
  std::vector<int> ways;
  double used = 0.0;
  size_t cur = startW;
  std::vector<int> deSeq;

  const bool hasBbox = (bboxMinX > -1e17 && bboxMaxX < 1e17 && bboxMinZ > -1e17 && bboxMaxZ < 1e17);
  std::vector<double> bDist(de.numWays, 0.0);
  std::vector<double> bGeom(de.numWays, 0.0);
  std::vector<uint32_t> bPrev(de.numWays, 0);
  std::vector<uint32_t> bStamp(de.numWays, 0);
  uint32_t bRound = 0;

  auto sweepAttached = [&](bool preferClusterOnly) {
    if (!allowDeadEnds) return;
    std::vector<size_t> newlyCov;
    for (int iter = 0; iter < 32; ++iter) {
      size_t cand = std::numeric_limits<size_t>::max();
      double candAvail = 0.0;
      for (uint32_t k = g.first[cur]; k < g.first[cur + 1]; ++k) {
        if (g.turn[k] == TURN_UTURN) continue;
        const size_t v = g.to[k];
        if (v >= de.numWays || !de.ok[v] || !de.ok[v ^ 1]) continue;
        const size_t ve = v >> 1;
        if (!de.peeledWay[v]) continue;
        const bool directFresh = fresh[ve] && inZone[ve];
        if (!directFresh && !deadEndSubtreeHasFresh(g, de, inZone, fresh, v, 4)) continue;
        if (preferClusterOnly && !preferredCluster.empty() && directFresh && !preferredCluster[ve]) continue;
        if (!std::isfinite(home[v ^ 1])) continue;
        const double av = budgetM - used - home[v ^ 1] - 2.0;
        if (av < 10.0) continue;
        cand = v;
        candAvail = av;
        break;
      }
      if (cand == std::numeric_limits<size_t>::max()) break;
      double addLen = 0.0;
      if (!sweepDeadEndTreeFast(g, de, inZone, cur, cand, fresh, candAvail, deSeq, addLen, &newlyCov)) break;
      if (used + addLen + home[static_cast<size_t>(deSeq.back())] > budgetM) {
        for (size_t e : newlyCov) fresh[e] = 1;
        break;
      }
      for (int sw : deSeq) {
        ways.push_back(sw);
        fresh[static_cast<size_t>(sw) >> 1] = 0;
      }
      used += addLen;
      cur = static_cast<size_t>(deSeq.back());
    }
  };

  auto bridgeToFresh = [&](double leftM, bool clusterOnly, bool allowTransitUturn) -> std::optional<std::vector<int>> {
    if (++bRound == 0) {
      std::fill(bStamp.begin(), bStamp.end(), 0);
      bRound = 1;
    }
    using QItem = std::pair<double, size_t>;
    std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> pq;
    bStamp[cur] = bRound;
    bDist[cur] = 0.0;
    bGeom[cur] = 0.0;
    bPrev[cur] = static_cast<uint32_t>(cur);
    pq.push({0.0, cur});
    size_t bestW = std::numeric_limits<size_t>::max();
    int expanded = 0;
    constexpr int MAX_EXPAND = 240000;
    while (!pq.empty() && expanded < MAX_EXPAND) {
      const auto [d, u] = pq.top();
      pq.pop();
      if (bStamp[u] != bRound || d > bDist[u]) continue;
      const size_t ue = u >> 1;
      if (u != cur && fresh[ue] && inZone[ue] && (!clusterOnly || preferredCluster.empty() || preferredCluster[ue])) {
        bestW = u;
        break;
      }
      expanded++;
      const double ug = bGeom[u];
      auto relax = [&](size_t v, double ac, bool isUturn) {
        if (v >= de.numWays || !de.ok[v]) return;
        const size_t ve = v >> 1;
        if (hasBbox && v != goalW && !inZone[ve]) {
          const double vx = static_cast<double>(g.x1[v]);
          const double vz = static_cast<double>(g.z1[v]);
          if (vx < bboxMinX || vx > bboxMaxX || vz < bboxMinZ || vz > bboxMaxZ) return;
        }
        const double gstep = ac + static_cast<double>(g.len[v]);
        const double ng = ug + gstep;
        if (ng + home[v] > leftM) return;
        const double step = gstep * (fresh[ve] ? 0.85 : 1.0) + (isUturn ? 15.0 : 0.0);
        const double nd = d + step;
        if (bStamp[v] != bRound || nd < bDist[v]) {
          bStamp[v] = bRound;
          bDist[v] = nd;
          bGeom[v] = ng;
          bPrev[v] = static_cast<uint32_t>(u);
          pq.push({nd, v});
        }
      };
      const bool blockDeadEndUturn =
          allowDeadEnds && !allowTransitUturn && u < de.peeledWay.size() && de.peeledWay[u] != 0 &&
          (cur >= de.peeledWay.size() || de.peeledWay[cur] == 0);
      for (uint32_t k = g.first[u]; k < g.first[u + 1]; ++k) {
        const bool isU = (g.turn[k] == TURN_UTURN);
        if (isU && (!allowDeadEnds || !de.isTip[u] || blockDeadEndUturn)) continue;
        relax(g.to[k], static_cast<double>(g.across[k]), isU);
      }
      if (allowDeadEnds && !blockDeadEndUturn && de.hasSyntheticUturn(u)) relax(u ^ 1, 1.5, true);
    }
    if (bestW == std::numeric_limits<size_t>::max()) return std::nullopt;
    std::vector<int> p;
    for (size_t c = bestW; c != cur; c = static_cast<size_t>(bPrev[c])) p.push_back(static_cast<int>(c));
    std::reverse(p.begin(), p.end());
    return p;
  };

  sweepAttached(true);
  for (int stepGuard = 0; stepGuard < 60000; ++stepGuard) {
    sweepAttached(true);
    const double left = budgetM - used;
    if (left <= home[cur] + 2.0) break;

    // 1) Adjacent fresh non-dead-end step (Warnsdorff fewest exits, preferring active cluster)
    size_t bestV = std::numeric_limits<size_t>::max();
    double bestCost = 0.0;
    double bestScore = -1e18;
    for (uint32_t k = g.first[cur]; k < g.first[cur + 1]; ++k) {
      if (g.turn[k] == TURN_UTURN) continue;
      const size_t v = g.to[k];
      if (v >= de.numWays || !de.ok[v]) continue;
      const size_t ve = v >> 1;
      if (!fresh[ve] || !inZone[ve] || (allowDeadEnds && de.peeledWay[v])) continue;
      const double c = static_cast<double>(g.across[k]) + static_cast<double>(g.len[v]);
      if (c + home[v] > left) continue;
      const bool inCl = preferredCluster.empty() || preferredCluster[ve] != 0;
      int exits = 0;
      for (uint32_t k2 = g.first[v]; k2 < g.first[v + 1]; ++k2) {
        if (g.turn[k2] == TURN_UTURN) continue;
        const size_t v2 = g.to[k2];
        if (v2 < de.numWays && de.ok[v2] && fresh[v2 >> 1] && (v2 >> 1) != ve) exits++;
      }
      const double sc = (inCl ? 10.0 : 1.0) + 3.0 / (1.0 + static_cast<double>(exits));
      if (sc > bestScore) {
        bestScore = sc;
        bestV = v;
        bestCost = c;
      }
    }
    if (bestV != std::numeric_limits<size_t>::max()) {
      ways.push_back(static_cast<int>(bestV));
      used += bestCost;
      fresh[bestV >> 1] = 0;
      cur = bestV;
      continue;
    }

    // 2) Shortest physical-budget bridge to nearest fresh edge in active cluster, then anywhere in zone
    std::optional<std::vector<int>> br = bridgeToFresh(left, true, false);
    if (!br) {
      sweepAttached(false);
      br = bridgeToFresh(budgetM - used, false, false);
    }
    if (!br && allowDeadEnds) {
      br = bridgeToFresh(budgetM - used, false, true);
    }
    if (!br || br->empty()) break;
    for (int sw : *br) {
      const size_t sv = static_cast<size_t>(sw);
      const double ac = de.turnAcross(g, cur, sv, allowDeadEnds);
      ways.push_back(sw);
      used += (ac >= 0.0 ? ac : 1.5) + static_cast<double>(g.len[sv]);
      fresh[sv >> 1] = 0;
      cur = sv;
    }
  }

  if (ways.empty()) return {};

  // Return cleanly to goalW using monotonic home descent (sweeping attached dead-ends if room allows).
  const std::vector<uint8_t> goalInDe = allowDeadEnds ? markGoalDeadEndAncestors(g, de, goalW) : std::vector<uint8_t>{};
  std::unordered_set<size_t> retSeen;
  for (int guard = 0; guard < 100000 && !(cur == goalW && !ways.empty()); ++guard) {
    if (cur == goalW && !ways.empty()) break;
    if (!retSeen.insert(cur).second) break;
    size_t bestV = std::numeric_limits<size_t>::max();
    double bestTotal = std::numeric_limits<double>::infinity();
    double bestStep = 0.0;
    const bool curOnMain = !allowDeadEnds || cur >= de.peeledWay.size() || de.peeledWay[cur] == 0;
    auto consider = [&](size_t v, double ac, bool avoidNonGoalDeadEnd) {
      if (v >= de.numWays || (!de.ok[v] && v != goalW) || !std::isfinite(home[v])) return;
      if (avoidNonGoalDeadEnd && allowDeadEnds && curOnMain &&
          v < de.peeledWay.size() && de.peeledWay[v] && !goalInDe[v]) {
        return;
      }
      const double c = ac + static_cast<double>(g.len[v]);
      if (c + home[v] < bestTotal) {
        bestTotal = c + home[v];
        bestV = v;
        bestStep = c;
      }
    };
    for (uint32_t k = g.first[cur]; k < g.first[cur + 1]; ++k) {
      if (g.turn[k] == TURN_UTURN && (!allowDeadEnds || !de.isTip[cur])) continue;
      consider(g.to[k], static_cast<double>(g.across[k]), true);
    }
    if (allowDeadEnds && de.hasSyntheticUturn(cur)) consider(cur ^ 1, 1.5, true);
    if (bestV == std::numeric_limits<size_t>::max()) {
      for (uint32_t k = g.first[cur]; k < g.first[cur + 1]; ++k) {
        if (g.turn[k] == TURN_UTURN && (!allowDeadEnds || !de.isTip[cur])) continue;
        consider(g.to[k], static_cast<double>(g.across[k]), false);
      }
      if (allowDeadEnds && de.hasSyntheticUturn(cur)) consider(cur ^ 1, 1.5, false);
    }
    if (bestV == std::numeric_limits<size_t>::max()) break;
    ways.push_back(static_cast<int>(bestV));
    used += bestStep;
    fresh[bestV >> 1] = 0;
    cur = bestV;
    if (cur != goalW) sweepAttached(false);
  }
  // Fallback bounded shortest path to guarantee clean loop closure at goalW even across asymmetric junctions.
  if (!ways.empty() && cur != goalW) {
    if (auto tail = shortestWayPathBounded(g, de, cur, goalW, allowDeadEnds, false, std::max(6000.0, (budgetM - used) + 4000.0))) {
      for (int sw : *tail) ways.push_back(sw);
      cur = goalW;
    }
  }
  if (ways.empty() || static_cast<size_t>(ways.back()) != goalW) return {};
  return ways;
}

/** Recompute full DayPlan stats & geometry from a sequence of ways. */
DayPlan buildDayPlanMetrics(
    const RouteGraph& g,
    const DeadEndGraphInfo& de,
    const World* world,
    const NetData* net,
    const OsmAugmentedGraph* extraPaths,
    const FarGround* farGround,
    const TransportMode& transport,
    const BikeSafetyConfig& bikeSafety,
    double ebikeSpeedKmh,
    double customSpeedKmh,
    double ebikeBatteryWh,
    bool allowDeadEnds,
    int startWay,
    std::vector<int> ways,
    std::vector<uint8_t>& cumulativeKnown,
    int dayIndex,
    const std::string& scheduledDate) {
  DayPlan day;
  day.dayIndex = dayIndex;
  day.title = "Day " + std::to_string(dayIndex + 1);
  day.scheduledDate = scheduledDate;
  const double speedMs = nominalSpeedMs(transport, ebikeSpeedKmh, customSpeedKmh);
  size_t cur = static_cast<size_t>(std::max(0, startWay));
  double used = 0.0;
  double freshM = 0.0;
  double estSec = 0.0;
  int turnarounds = 0;
  std::unordered_set<std::string> streetNames;
  int unnamedFresh = 0;

  for (int wi : ways) {
    const size_t v = static_cast<size_t>(wi);
    if (v >= de.numWays) continue;
    bool isU = false;
    const double tac = de.turnAcross(g, cur, v, allowDeadEnds, &isU);
    if (!isU && (cur >> 1) == (v >> 1) && cur != v) isU = true;
    const double ac = tac >= 0.0 ? tac : 0.0;
    const double lv = static_cast<double>(g.len[v]);
    used += ac + lv;
    if (speedMs > 0.2) {
      estSec += (lv + ac) / speedMs;
    } else {
      estSec += (v < g.secs.size() && g.secs[v] > 0.0f) ? static_cast<double>(g.secs[v]) * 1.15 : lv / 11.0;
      estSec += ac / 8.0;
    }
    if (isU) {
      estSec += 8.0;
      turnarounds++;
    }
    const size_t e = v >> 1;
    if (e < cumulativeKnown.size() && !cumulativeKnown[e]) {
      cumulativeKnown[e] = 1;
      freshM += lv;
      const Edge* we = (world && e < world->edges.size()) ? world->edges[static_cast<int>(e)] : nullptr;
      if (we && (!we->name.empty() || !we->ref.empty())) {
        streetNames.insert(!we->name.empty() ? we->name : we->ref);
      } else {
        unnamedFresh++;
      }
    }
    cur = v;
  }

  day.ways = std::move(ways);
  day.line = polylineForWays(g, world, net, startWay, day.ways, extraPaths);
  day.metres = used;
  day.fresh = freshM;
  day.again = std::max(0.0, used - freshM);
  day.uniqueStreets = static_cast<int>(streetNames.size()) + unnamedFresh;
  day.estSeconds = estSec;
  day.turnaroundCount = turnarounds;
  day.safeShare = computeSafeShare(g, world, day.ways, bikeSafety);
  const ElevationBatteryStats eb = estimateElevationAndBattery(
      day.line, world, farGround, transport, ebikeSpeedKmh, customSpeedKmh, ebikeBatteryWh);
  day.climbM = eb.climbM;
  day.descentM = eb.descentM;
  day.maxGradePct = eb.maxGradePct;
  day.batteryWh = eb.batteryWh;
  day.batteryPct = eb.batteryPct;
  if (eb.climbM > 10.0) {
    const double hillSec = transport == "ebike" ? eb.climbM * 0.85 : (transport == "bicycle" ? eb.climbM * 2.5 : eb.climbM * 0.3);
    day.estSeconds += hillSec;
  }
  return day;
}

/**
 * 3.3.3: Inline Gap & Spur Splicing Pass — weaves adjacent missed street connectors, parallel links,
 * and branching dead-ends directly into existing multi-day routes at shared junctions (strictly
 * turn-valid, zero extra round-trip stems!) before any tail mop-up routes are created.
 */
void spliceMissedZoneEdgesIntoDays(
    const RouteGraph& g,
    const DeadEndGraphInfo& de,
    const World* world,
    const NetData* net,
    const OsmAugmentedGraph* extraPaths,
    const FarGround* farGround,
    const std::vector<uint8_t>& inZone,
    const std::vector<size_t>& zoneEdges,
    size_t origNumEdges,
    const std::vector<uint8_t>& initialKnown,
    std::vector<uint8_t>& cumulativeKnown,
    std::vector<DayPlan>& days,
    const std::vector<int>& dayStartWays,
    int fallbackStartW,
    bool roundTrip,
    double fixedDayBudgetM,
    const TransportMode& transport,
    const BikeSafetyConfig& bikeSafety,
    double ebikeSpeedKmh,
    double customSpeedKmh,
    double ebikeBatteryWh,
    bool allowDeadEnds) {
  if (days.empty()) return;
  const size_t numWays = de.numWays;
  const size_t numEdges = de.numEdges;

  std::vector<uint8_t> fresh(numEdges, 0);
  size_t remCount = 0;
  for (size_t e : zoneEdges) {
    if (e < numEdges && !cumulativeKnown[e]) {
      fresh[e] = 1;
      remCount++;
    }
  }
  if (remCount == 0) return;

  auto resolveStartW = [&](size_t di, const DayPlan& dp) -> size_t {
    if (di < dayStartWays.size() && dayStartWays[di] >= 0 && static_cast<size_t>(dayStartWays[di]) < numWays) {
      return static_cast<size_t>(dayStartWays[di]);
    }
    size_t sW = static_cast<size_t>(std::max(0, fallbackStartW));
    if (roundTrip && !dp.ways.empty() && dp.ways.front() >= 0 && dp.ways.back() >= 0 &&
        static_cast<size_t>(dp.ways.front()) < numWays && static_cast<size_t>(dp.ways.back()) < numWays) {
      const size_t firstW = static_cast<size_t>(dp.ways.front());
      const size_t gW = static_cast<size_t>(dp.ways.back());
      if (de.turnAcross(g, gW, firstW, allowDeadEnds) >= 0.0) sW = gW;
      else if ((gW ^ 1) < numWays && de.turnAcross(g, gW ^ 1, firstW, allowDeadEnds) >= 0.0) sW = gW ^ 1;
    }
    return sW;
  };

  std::vector<uint8_t> priorKnown = initialKnown;
  if (priorKnown.size() < numEdges) priorKnown.resize(numEdges, 0);
  std::vector<uint8_t> newlySplicedByEarlier(numEdges, 0);
  bool anyEarlierModified = false;

  std::vector<int> spurSeq;
  std::vector<size_t> newlyCov;
  for (size_t di = 0; di < days.size() && (remCount > 0 || anyEarlierModified); ++di) {
    DayPlan& dp = days[di];
    if (dp.ways.empty()) continue;
    const size_t dayStartW = resolveStartW(di, dp);

    // Allow modest local slack (+6% of budget or up to +450 m / +8% floor) so adjacent 30..250 m missed connectors
    // weave cleanly into the route passing right past them instead of spawning a whole new 50 km loop!
    const double capM = fixedDayBudgetM > 100.0
                            ? std::max(dp.metres + std::min(450.0, fixedDayBudgetM * 0.08), fixedDayBudgetM * 1.06)
                            : (dp.metres + std::max(600.0, dp.metres * 0.12));
    double slack = std::max(0.0, capM - dp.metres);
    bool modified = false;

    if (remCount > 0 && slack >= 12.0) {
      std::vector<int> aug;
      aug.reserve(dp.ways.size() + 64);
      size_t prevW = dayStartW;

      for (size_t idx = 0; idx < dp.ways.size(); ++idx) {
        const int rawNext = dp.ways[idx];
        if (rawNext < 0 || static_cast<size_t>(rawNext) >= numWays) continue;
        const size_t target = static_cast<size_t>(rawNext);
        const double directAc = de.turnAcross(g, prevW, target, allowDeadEnds);

        if (remCount > 0 && slack >= 12.0 && directAc >= 0.0) {
          // 1) Splice any attached uncovered dead-end trees / side-branches at `prevW -> target`
          if (allowDeadEnds) {
            for (int spurGuard = 0; spurGuard < 8 && remCount > 0 && slack >= 12.0; ++spurGuard) {
              bool didSpur = false;
              for (uint32_t k = g.first[prevW]; k < g.first[prevW + 1]; ++k) {
                if (g.turn[k] == TURN_UTURN) continue;
                const size_t v = g.to[k];
                if (v == target || v >= numWays || !de.ok[v] || !de.ok[v ^ 1] || !de.peeledWay[v]) continue;
                const size_t ve = v >> 1;
                const bool hasFr = (fresh[ve] && inZone[ve]) || deadEndSubtreeHasFresh(g, de, inZone, fresh, v, 4);
                if (!hasFr) continue;
                const double outAc = de.turnAcross(g, v ^ 1, target, false);
                if (outAc < 0.0) continue;
                const double curDirAc = de.turnAcross(g, prevW, target, allowDeadEnds);
                const double availTree = slack + std::max(0.0, curDirAc) - outAc;
                if (availTree < 8.0) continue;
                double treeLen = 0.0;
                if (sweepDeadEndTreeFast(g, de, inZone, prevW, v, fresh, availTree, spurSeq, treeLen, &newlyCov) && !spurSeq.empty()) {
                  const double delta = treeLen + outAc - std::max(0.0, curDirAc);
                  if (delta <= slack + 1e-3) {
                    for (int sw : spurSeq) {
                      aug.push_back(sw);
                      const size_t se = static_cast<size_t>(sw) >> 1;
                      if (se < numEdges && !priorKnown[se]) newlySplicedByEarlier[se] = 1;
                      if (se < origNumEdges && inZone[se] && !cumulativeKnown[se]) {
                        cumulativeKnown[se] = 1;
                        if (remCount > 0) remCount--;
                      }
                    }
                    prevW = static_cast<size_t>(spurSeq.back());
                    slack = std::max(0.0, slack - std::max(0.0, delta));
                    modified = true;
                    didSpur = true;
                    break;
                  } else {
                    for (size_t se : newlyCov) fresh[se] = 1;
                  }
                }
              }
              if (!didSpur) break;
            }
          }

          // 2) Splice adjacent uncovered non-dead-end connectors / street links (`prevW -> v -> ... -> target`)
          if (remCount > 0 && slack >= 15.0) {
            const double curDirAc = de.turnAcross(g, prevW, target, allowDeadEnds);
            if (curDirAc >= 0.0) {
              for (uint32_t k = g.first[prevW]; k < g.first[prevW + 1] && remCount > 0 && slack >= 15.0; ++k) {
                if (g.turn[k] == TURN_UTURN) continue;
                const size_t v0 = g.to[k];
                if (v0 == target || v0 >= numWays || !de.ok[v0]) continue;
                const size_t ve0 = v0 >> 1;
                if (!fresh[ve0] || !inZone[ve0] || (allowDeadEnds && de.peeledWay[v0])) continue;
                const double firstCost = static_cast<double>(g.across[k]) + static_cast<double>(g.len[v0]);
                const double maxDetourM = std::min(slack + curDirAc, 1600.0);
                if (firstCost > maxDetourM) continue;

                // Greedily collect up to 10 consecutive fresh in-zone edges, tracking best direct rejoin to `target`.
                std::vector<int> chain;
                std::vector<size_t> chainEdges;
                chain.reserve(16);
                chainEdges.reserve(16);
                std::unordered_set<size_t> localE;
                chain.push_back(static_cast<int>(v0));
                chainEdges.push_back(ve0);
                localE.insert(ve0);
                fresh[ve0] = 0;
                double chainLen = firstCost;
                size_t curW = v0;

                size_t bestDirectSize = 0;
                double bestDirectDelta = std::numeric_limits<double>::infinity();
                if (const double exAc = de.turnAcross(g, curW, target, allowDeadEnds); exAc >= 0.0) {
                  const double dlt = chainLen + exAc - curDirAc;
                  if (dlt <= slack + 1e-3) {
                    bestDirectSize = chain.size();
                    bestDirectDelta = dlt;
                  }
                }

                for (int step = 0; step < 10; ++step) {
                  size_t nxt = std::numeric_limits<size_t>::max();
                  double nxtCost = 0.0;
                  for (uint32_t k2 = g.first[curW]; k2 < g.first[curW + 1]; ++k2) {
                    if (g.turn[k2] == TURN_UTURN) continue;
                    const size_t v2 = g.to[k2];
                    if (v2 == target || v2 >= numWays || !de.ok[v2]) continue;
                    const size_t ve2 = v2 >> 1;
                    if (!fresh[ve2] || !inZone[ve2] || localE.count(ve2) || (allowDeadEnds && de.peeledWay[v2])) continue;
                    const double c2 = static_cast<double>(g.across[k2]) + static_cast<double>(g.len[v2]);
                    if (chainLen + c2 > maxDetourM) continue;
                    nxt = v2;
                    nxtCost = c2;
                    break;
                  }
                  if (nxt == std::numeric_limits<size_t>::max()) break;
                  chain.push_back(static_cast<int>(nxt));
                  chainEdges.push_back(nxt >> 1);
                  localE.insert(nxt >> 1);
                  fresh[nxt >> 1] = 0;
                  chainLen += nxtCost;
                  curW = nxt;
                  if (const double exAc = de.turnAcross(g, curW, target, allowDeadEnds); exAc >= 0.0) {
                    const double dlt = chainLen + exAc - curDirAc;
                    if (dlt <= slack + 1e-3) {
                      bestDirectSize = chain.size();
                      bestDirectDelta = dlt;
                    }
                  }
                }

                std::vector<int> finalDetour;
                double finalDelta = std::numeric_limits<double>::infinity();
                if (bestDirectSize == chain.size() && bestDirectSize > 0) {
                  finalDetour = chain;
                  finalDelta = bestDirectDelta;
                } else {
                  const double retBudget = std::min(slack + curDirAc - chainLen, 1000.0);
                  if (retBudget > 5.0) {
                    if (auto retPath = shortestWayPathBounded(g, de, curW, target, allowDeadEnds, false, retBudget)) {
                      if (!retPath->empty() && static_cast<size_t>(retPath->back()) == target) {
                        retPath->pop_back();
                        std::vector<int> cand = chain;
                        cand.insert(cand.end(), retPath->begin(), retPath->end());
                        // Strictly validate every transition `prevW -> cand[0] -> ... -> cand.back() -> target`
                        double totLen = 0.0;
                        size_t pw = prevW;
                        bool valid = !cand.empty();
                        for (int cw : cand) {
                          const size_t cwu = static_cast<size_t>(cw);
                          const double ac = de.turnAcross(g, pw, cwu, allowDeadEnds);
                          if (ac < 0.0) {
                            valid = false;
                            break;
                          }
                          totLen += ac + static_cast<double>(g.len[cwu]);
                          pw = cwu;
                        }
                        const double endAc = valid ? de.turnAcross(g, pw, target, allowDeadEnds) : -1.0;
                        if (valid && endAc >= 0.0 && (totLen + endAc - curDirAc) <= slack + 1e-3) {
                          finalDetour = std::move(cand);
                          finalDelta = totLen + endAc - curDirAc;
                        }
                      }
                    }
                  }
                  if (finalDetour.empty() && bestDirectSize > 0) {
                    finalDetour.assign(chain.begin(), chain.begin() + static_cast<std::ptrdiff_t>(bestDirectSize));
                    finalDelta = bestDirectDelta;
                  }
                }

                if (!finalDetour.empty()) {
                  // Restore any chain edges beyond `finalDetour` (if truncated back to `bestDirectSize`)
                  std::unordered_set<size_t> keptE;
                  for (int dw : finalDetour) keptE.insert(static_cast<size_t>(dw) >> 1);
                  for (size_t ce : chainEdges) {
                    if (!keptE.count(ce) && inZone[ce] && !cumulativeKnown[ce]) fresh[ce] = 1;
                  }
                  for (int dw : finalDetour) {
                    aug.push_back(dw);
                    const size_t deIdx = static_cast<size_t>(dw) >> 1;
                    if (deIdx < numEdges) {
                      fresh[deIdx] = 0;
                      if (!priorKnown[deIdx]) newlySplicedByEarlier[deIdx] = 1;
                    }
                    if (deIdx < origNumEdges && inZone[deIdx] && !cumulativeKnown[deIdx]) {
                      cumulativeKnown[deIdx] = 1;
                      if (remCount > 0) remCount--;
                    }
                  }
                  prevW = static_cast<size_t>(finalDetour.back());
                  slack = std::max(0.0, slack - std::max(0.0, finalDelta));
                  modified = true;
                  break;
                } else {
                  for (size_t ce : chainEdges) {
                    if (inZone[ce] && !cumulativeKnown[ce]) fresh[ce] = 1;
                  }
                }
              }
            }
          }
        }

        aug.push_back(rawNext);
        prevW = target;
      }

      if (modified) {
        anyEarlierModified = true;
        std::vector<uint8_t> dayKnown = priorKnown;
        DayPlan rebuilt = buildDayPlanMetrics(
            g, de, world, net, extraPaths, farGround, transport, bikeSafety,
            ebikeSpeedKmh, customSpeedKmh, ebikeBatteryWh, allowDeadEnds,
            static_cast<int>(dayStartW), std::move(aug), dayKnown,
            dp.dayIndex, dp.scheduledDate);
        rebuilt.title = dp.title;
        dp = std::move(rebuilt);
      }
    }

    if (!modified && anyEarlierModified) {
      bool overlapsNew = false;
      for (int w : dp.ways) {
        const size_t e = static_cast<size_t>(w) >> 1;
        if (e < numEdges && newlySplicedByEarlier[e]) {
          overlapsNew = true;
          break;
        }
      }
      if (overlapsNew) {
        std::vector<uint8_t> dayKnown = priorKnown;
        DayPlan rebuilt = buildDayPlanMetrics(
            g, de, world, net, extraPaths, farGround, transport, bikeSafety,
            ebikeSpeedKmh, customSpeedKmh, ebikeBatteryWh, allowDeadEnds,
            static_cast<int>(dayStartW), dp.ways, dayKnown,
            dp.dayIndex, dp.scheduledDate);
        rebuilt.title = dp.title;
        dp = std::move(rebuilt);
      }
    }

    for (int w : dp.ways) {
      const size_t e = static_cast<size_t>(w) >> 1;
      if (e < priorKnown.size()) priorKnown[e] = 1;
    }
  }
}

std::vector<double> computeForwardDistances(
    const RouteGraph& g,
    const DeadEndGraphInfo& de,
    size_t startW,
    bool allowUturn) {
  std::vector<double> fwd(de.numWays, std::numeric_limits<double>::infinity());
  if (startW >= de.numWays) return fwd;
  using QItem = std::pair<double, size_t>;
  std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> pq;
  fwd[startW] = 0.0;
  pq.push({0.0, startW});
  while (!pq.empty()) {
    const auto [d, u] = pq.top();
    pq.pop();
    if (d > fwd[u]) continue;
    for (uint32_t k = g.first[u]; k < g.first[u + 1]; ++k) {
      const size_t v = g.to[k];
      if (v >= de.numWays || !de.ok[v]) continue;
      if (g.turn[k] == TURN_UTURN && (!allowUturn || !de.isTip[u])) continue;
      const double nd = d + static_cast<double>(g.across[k]) + static_cast<double>(g.len[v]);
      if (nd < fwd[v]) {
        fwd[v] = nd;
        pq.push({nd, v});
      }
    }
    if (allowUturn && de.hasSyntheticUturn(u)) {
      const size_t v = u ^ 1;
      if (v < de.numWays && de.ok[v]) {
        const double nd = d + 1.5 + static_cast<double>(g.len[v]);
        if (nd < fwd[v]) {
          fwd[v] = nd;
          pq.push({nd, v});
        }
      }
    }
  }
  return fwd;
}

int64_t quantCoordKey(double x, double z) {
  const int32_t qx = static_cast<int32_t>(std::llround(x * 2.0));
  const int32_t qz = static_cast<int32_t>(std::llround(z * 2.0));
  return (static_cast<int64_t>(qx) << 32) ^ static_cast<uint32_t>(qz);
}

int64_t gridCellKey(int cx, int cz) {
  return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
}

uint8_t classifyBridgeTurn(double ax, double az, double bx, double bz) {
  const double la = std::hypot(ax, az);
  const double lb = std::hypot(bx, bz);
  if (la < 1e-4 || lb < 1e-4) return static_cast<uint8_t>(TURN_STRAIGHT);
  const double dot = std::clamp((ax * bx + az * bz) / (la * lb), -1.0, 1.0);
  const double ang = std::acos(dot);
  if (ang <= 0.62) return static_cast<uint8_t>(TURN_STRAIGHT);
  const double cross = (ax * bz - az * bx) / (la * lb);
  return static_cast<uint8_t>(cross > 0.0 ? TURN_RIGHT : TURN_LEFT);
}

struct ExtraBridgeTurn {
  uint32_t to = 0;
  uint8_t turn = TURN_STRAIGHT;
  float across = 2.0f;
};

void rebuildGraphCsrWithExtras(RouteGraph& g, const std::vector<std::vector<ExtraBridgeTurn>>& extraOut) {
  const size_t n = static_cast<size_t>(std::max(0, g.n));
  std::vector<uint32_t> newFirst(n + 1, 0);
  std::vector<uint32_t> newTo;
  std::vector<uint8_t> newTurn;
  std::vector<float> newAcross;
  size_t total = g.to.size();
  for (const auto& v : extraOut) total += v.size();
  newTo.reserve(total);
  newTurn.reserve(total);
  newAcross.reserve(total);

  for (size_t w = 0; w < n; ++w) {
    newFirst[w] = static_cast<uint32_t>(newTo.size());
    const size_t startOut = newTo.size();
    if (w + 1 < g.first.size()) {
      for (uint32_t k = g.first[w]; k < g.first[w + 1]; ++k) {
        newTo.push_back(g.to[k]);
        newTurn.push_back(g.turn[k]);
        newAcross.push_back(g.across[k]);
      }
    }
    if (w < extraOut.size()) {
      for (const ExtraBridgeTurn& c : extraOut[w]) {
        if (c.to >= n || g.len[c.to] <= 0.0f) continue;
        bool exists = false;
        for (size_t idx = startOut; idx < newTo.size(); ++idx) {
          if (newTo[idx] == c.to && newTurn[idx] != TURN_UTURN) {
            exists = true;
            break;
          }
        }
        if (exists) continue;
        newTo.push_back(c.to);
        newTurn.push_back(c.turn);
        newAcross.push_back(c.across);
      }
    }
  }
  newFirst[n] = static_cast<uint32_t>(newTo.size());
  g.first = std::move(newFirst);
  g.to = std::move(newTo);
  g.turn = std::move(newTurn);
  g.across = std::move(newAcross);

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

std::vector<std::pair<double, double>> edgePolylinePts(
    const RouteGraph& g,
    const World* world,
    const NetData* net,
    const OsmAugmentedGraph* extra,
    size_t e) {
  std::vector<std::pair<double, double>> pts;
  if (extra && static_cast<int>(e) >= extra->baseEdgeCount) {
    const size_t exIdx = static_cast<size_t>(static_cast<int>(e) - extra->baseEdgeCount);
    if (exIdx < extra->extraEdgePolys.size() && extra->extraEdgePolys[exIdx].size() >= 4) {
      const auto& c = extra->extraEdgePolys[exIdx];
      pts.reserve(c.size() / 2);
      for (size_t i = 0; i + 1 < c.size(); i += 2) pts.emplace_back(static_cast<double>(c[i]), static_cast<double>(c[i + 1]));
      return pts;
    }
  }
  if (world && e < world->edges.size()) {
    const Edge* we = world->edges[static_cast<int>(e)];
    if (we && we->pl.pts.size() >= 6) {
      const size_t n = we->pl.cum.size();
      pts.reserve(n);
      for (size_t i = 0; i < n; ++i) pts.emplace_back(we->pl.pts[i * 3], we->pl.pts[i * 3 + 2]);
      return pts;
    }
  }
  if (net && e < net->edgeA.size()) {
    const std::vector<double> c = netPolyline(*net, static_cast<int>(e));
    if (c.size() >= 4) {
      pts.reserve(c.size() / 2);
      for (size_t i = 0; i + 1 < c.size(); i += 2) pts.emplace_back(c[i], c[i + 1]);
      return pts;
    }
  }
  const size_t w0 = e * 2;
  const size_t w1 = w0 + 1;
  if (w0 < g.x0.size() && g.len[w0] > 0.0f) {
    pts.emplace_back(static_cast<double>(g.x0[w0]), static_cast<double>(g.z0[w0]));
    pts.emplace_back(static_cast<double>(g.x1[w0]), static_cast<double>(g.z1[w0]));
  } else if (w1 < g.x0.size() && g.len[w1] > 0.0f) {
    pts.emplace_back(static_cast<double>(g.x1[w1]), static_cast<double>(g.z1[w1]));
    pts.emplace_back(static_cast<double>(g.x0[w1]), static_cast<double>(g.z0[w1]));
  }
  return pts;
}

}  // namespace

std::optional<RepairedPlannerGraph> preparePlannerGraph(
    const RouteGraph& gIn,
    const World* world,
    const NetData* net,
    const OsmAugmentedGraph* existingExtra,
    const PlanZone& zone,
    const ZoneFilters& filters,
    const TransportMode& transport) {
  const size_t baseWays = static_cast<size_t>(std::max(0, gIn.n));
  const size_t baseEdges = baseWays >> 1;
  if (baseEdges == 0 || !zone.valid() || transport == "tram") return std::nullopt;

  const bool isFootLike = (transport == "bicycle" || transport == "ebike" || transport == "foot");
  const bool wantOneWay = isFootLike && filters.allowOneWayDeadEndUturn;
  const bool wantStitch = filters.stitchDisconnectedStubs && filters.disconnectedStitchRadiusM >= 1.0;
  if (!wantOneWay && !wantStitch) return std::nullopt;

  double zMinX = 0, zMaxX = 0, zMinZ = 0, zMaxZ = 0;
  zoneBounds(zone, zMinX, zMaxX, zMinZ, zMaxZ);
  constexpr double kHalo = 320.0;

  RepairedPlannerGraph rep;
  rep.aug.graph = gIn;
  rep.bridgeEdgeStart = static_cast<int>(baseEdges);
  if (existingExtra) {
    rep.aug.baseEdgeCount = existingExtra->baseEdgeCount;
    rep.aug.extraEdgePolys = existingExtra->extraEdgePolys;
    rep.aug.extraEdgeNames = existingExtra->extraEdgeNames;
    const size_t needEx = baseEdges > static_cast<size_t>(std::max(0, rep.aug.baseEdgeCount))
                              ? (baseEdges - static_cast<size_t>(std::max(0, rep.aug.baseEdgeCount)))
                              : 0;
    if (rep.aug.extraEdgePolys.size() < needEx) rep.aug.extraEdgePolys.resize(needEx);
    if (rep.aug.extraEdgeNames.size() < needEx) rep.aug.extraEdgeNames.resize(needEx);
  } else {
    rep.aug.baseEdgeCount = static_cast<int>(baseEdges);
  }

  RouteGraph& g = rep.aug.graph;
  std::vector<uint8_t> inHalo(baseEdges, 0);
  std::vector<uint8_t> edgeInZone(baseEdges, 0);
  std::vector<size_t> haloEdges;
  haloEdges.reserve(std::min<size_t>(baseEdges, 16384));
  for (size_t e = 0; e < baseEdges; ++e) {
    double mx = 0, mz = 0;
    if (!edgeMidpoint(g, e, mx, mz)) continue;
    if (mx < zMinX - kHalo || mx > zMaxX + kHalo || mz < zMinZ - kHalo || mz > zMaxZ + kHalo) continue;
    inHalo[e] = 1;
    haloEdges.push_back(e);
    if (mx >= zMinX && mx <= zMaxX && mz >= zMinZ && mz <= zMaxZ && zoneContains(zone, mx, mz)) {
      edgeInZone[e] = 1;
    }
  }
  if (haloEdges.empty()) return std::nullopt;

  // --- Pass A: Unlock calm one-way cul-de-sac traps (SERVICE / LIVING_STREET / TRACK) for bicycle / e-bike / foot ---
  if (wantOneWay) {
    std::vector<uint8_t> eligW(baseWays, 0);
    std::vector<size_t> localEligWays;
    localEligWays.reserve(haloEdges.size() * 2);
    for (size_t e : haloEdges) {
      for (size_t d = 0; d < 2; ++d) {
        const size_t w = e * 2 + d;
        if (wayEligibleFor(g, world, w, filters, transport)) {
          eligW[w] = 1;
          localEligWays.push_back(w);
        }
      }
    }

    // Pick a well-connected hub inside the zone (largest weakly-connected component hub) to test strong reachability.
    size_t hubW = std::numeric_limits<size_t>::max();
    int hubDeg = -1;
    for (size_t e : haloEdges) {
      if (!edgeInZone[e]) continue;
      const size_t w0 = e * 2, w1 = w0 + 1;
      if (!eligW[w0] || !eligW[w1]) continue;
      const int deg = static_cast<int>((g.first[w0 + 1] - g.first[w0]) + (g.first[w1 + 1] - g.first[w1]));
      if (deg > hubDeg) {
        hubDeg = deg;
        hubW = w0;
      }
    }
    if (hubW != std::numeric_limits<size_t>::max()) {
      for (int passA = 0; passA < 2; ++passA) {
        std::vector<uint8_t> fwd(baseWays, 0), bwd(baseWays, 0);
        std::vector<size_t> q;
        q.reserve(localEligWays.size());
        fwd[hubW] = 1;
        q.push_back(hubW);
        for (size_t qi = 0; qi < q.size(); ++qi) {
          const size_t u = q[qi];
          for (uint32_t k = g.first[u]; k < g.first[u + 1]; ++k) {
            const size_t v = g.to[k];
            if (v < baseWays && eligW[v] && !fwd[v]) {
              fwd[v] = 1;
              q.push_back(v);
            }
          }
        }
        q.clear();
        bwd[hubW] = 1;
        q.push_back(hubW);
        for (size_t qi = 0; qi < q.size(); ++qi) {
          const size_t w = q[qi];
          for (uint32_t p = g.firstIn[w]; p < g.firstIn[w + 1]; ++p) {
            const size_t u = g.from[p];
            if (u < baseWays && eligW[u] && !bwd[u]) {
              bwd[u] = 1;
              q.push_back(u);
            }
          }
        }

        std::vector<std::pair<size_t, size_t>> toUnlock;
        for (size_t e : haloEdges) {
          if (!edgeInZone[e]) continue;
          const size_t w0 = e * 2, w1 = w0 + 1;
          const int cls = static_cast<int>(g.cls[g.len[w0] > 0.0f ? w0 : w1]);
          if (cls != LIVING_STREET && cls != SERVICE && cls != TRACK) continue;
          for (size_t d = 0; d < 2; ++d) {
            const size_t w = e * 2 + d;
            const size_t rw = w ^ 1;
            if (!eligW[w] || g.len[rw] > 0.0f) continue;
            if ((g.kind[w] & RG_BIKE_FOOTPATH) != 0) continue;
            if (!fwd[w] || !bwd[w]) {
              toUnlock.emplace_back(w, rw);
            }
          }
        }
        if (toUnlock.empty()) break;

        for (const auto& [w, rw] : toUnlock) {
          g.len[rw] = g.len[w];
          g.secs[rw] = std::max(1.0f, g.len[w] / 2.2f);
          g.cls[rw] = g.cls[w];
          g.kind[rw] = g.kind[w];
          g.x0[rw] = g.x1[w];
          g.z0[rw] = g.z1[w];
          g.x1[rw] = g.x0[w];
          g.z1[rw] = g.z0[w];
          if (rw < g.no.size() && w < g.no.size()) g.no[rw] = g.no[w];
          eligW[rw] = 1;
          localEligWays.push_back(rw);
        }
        constexpr double kSnapCell = 3.0;
        std::unordered_map<int64_t, std::vector<uint32_t>> nodeIn, nodeOut;
        nodeIn.reserve(localEligWays.size());
        nodeOut.reserve(localEligWays.size());
        for (size_t w : localEligWays) {
          nodeOut[gridCellKey(static_cast<int>(std::floor(g.x0[w] / kSnapCell)), static_cast<int>(std::floor(g.z0[w] / kSnapCell)))]
              .push_back(static_cast<uint32_t>(w));
          nodeIn[gridCellKey(static_cast<int>(std::floor(g.x1[w] / kSnapCell)), static_cast<int>(std::floor(g.z1[w] / kSnapCell)))]
              .push_back(static_cast<uint32_t>(w));
        }
        std::vector<std::vector<ExtraBridgeTurn>> extraOut(baseWays);
        for (const auto& [w, rw] : toUnlock) {
          const double rdx = static_cast<double>(g.x1[rw] - g.x0[rw]);
          const double rdz = static_cast<double>(g.z1[rw] - g.z0[rw]);
          const int scx = static_cast<int>(std::floor(g.x0[rw] / kSnapCell));
          const int scz = static_cast<int>(std::floor(g.z0[rw] / kSnapCell));
          for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
              auto itIn = nodeIn.find(gridCellKey(scx + dx, scz + dz));
              if (itIn == nodeIn.end()) continue;
              for (uint32_t u : itIn->second) {
                if (u == static_cast<uint32_t>(w) || u == static_cast<uint32_t>(rw)) continue;
                if (std::hypot(static_cast<double>(g.x1[u] - g.x0[rw]), static_cast<double>(g.z1[u] - g.z0[rw])) > 2.2) continue;
                const double udx = static_cast<double>(g.x1[u] - g.x0[u]);
                const double udz = static_cast<double>(g.z1[u] - g.z0[u]);
                extraOut[u].push_back(ExtraBridgeTurn{static_cast<uint32_t>(rw), classifyBridgeTurn(udx, udz, rdx, rdz), 2.0f});
              }
            }
          }
          // Topological fallback at rw's destination (original start of w): connect to reverse of incoming edges of w.
          for (uint32_t p = g.firstIn[w]; p < g.firstIn[w + 1]; ++p) {
            const size_t u = g.from[p];
            if (u >= baseWays) continue;
            const size_t uOpp = u ^ 1;
            if (uOpp < baseWays && eligW[uOpp] && uOpp != w && uOpp != rw) {
              const double vdx = static_cast<double>(g.x1[uOpp] - g.x0[uOpp]);
              const double vdz = static_cast<double>(g.z1[uOpp] - g.z0[uOpp]);
              extraOut[rw].push_back(ExtraBridgeTurn{static_cast<uint32_t>(uOpp), classifyBridgeTurn(rdx, rdz, vdx, vdz), 2.0f});
            }
          }
          const int ecx = static_cast<int>(std::floor(g.x1[rw] / kSnapCell));
          const int ecz = static_cast<int>(std::floor(g.z1[rw] / kSnapCell));
          for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
              auto itOut = nodeOut.find(gridCellKey(ecx + dx, ecz + dz));
              if (itOut == nodeOut.end()) continue;
              for (uint32_t v : itOut->second) {
                if (v == static_cast<uint32_t>(w) || v == static_cast<uint32_t>(rw)) continue;
                if (std::hypot(static_cast<double>(g.x0[v] - g.x1[rw]), static_cast<double>(g.z0[v] - g.z1[rw])) > 2.2) continue;
                const double vdx = static_cast<double>(g.x1[v] - g.x0[v]);
                const double vdz = static_cast<double>(g.z1[v] - g.z0[v]);
                extraOut[rw].push_back(ExtraBridgeTurn{v, classifyBridgeTurn(rdx, rdz, vdx, vdz), 2.0f});
              }
            }
          }
        }
        rebuildGraphCsrWithExtras(g, extraOut);
        rep.unlockedOneWayCount += static_cast<int>(toUnlock.size());
      }
    }
  }

  // --- Pass B: Auto-stitch disconnected road/parking stubs within `disconnectedStitchRadiusM` onto nearest anchored road ---
  if (wantStitch) {
    const double maxGapM = std::clamp(filters.disconnectedStitchRadiusM, 1.0, 40.0);
    std::vector<uint8_t> eligW(baseWays, 0);
    std::vector<uint8_t> eligE(baseEdges, 0);
    for (size_t e : haloEdges) {
      const size_t w0 = e * 2, w1 = w0 + 1;
      if (wayEligibleFor(g, world, w0, filters, transport)) eligW[w0] = 1;
      if (wayEligibleFor(g, world, w1, filters, transport)) eligW[w1] = 1;
      if (eligW[w0] || eligW[w1]) eligE[e] = 1;
    }

    // Undirected connected components over local eligible edges.
    std::unordered_map<size_t, std::vector<size_t>> uAdj;
    uAdj.reserve(haloEdges.size());
    for (size_t e : haloEdges) {
      if (!eligE[e]) continue;
      for (size_t d = 0; d < 2; ++d) {
        const size_t w = e * 2 + d;
        if (!eligW[w]) continue;
        for (uint32_t k = g.first[w]; k < g.first[w + 1]; ++k) {
          if (g.turn[k] == TURN_UTURN) continue;
          const size_t v = g.to[k];
          if (v >= baseWays || !eligW[v]) continue;
          const size_t e2 = v >> 1;
          if (e2 != e && eligE[e2]) {
            uAdj[e].push_back(e2);
            uAdj[e2].push_back(e);
          }
        }
      }
    }

    std::vector<int32_t> compId(baseEdges, -1);
    struct CompInfo {
      std::vector<size_t> edges;
      double totalLen = 0.0;
      size_t minEdge = 0;
      bool touchesZone = false;
    };
    std::vector<CompInfo> comps;
    for (size_t e : haloEdges) {
      if (!eligE[e] || compId[e] >= 0) continue;
      const int32_t cid = static_cast<int32_t>(comps.size());
      CompInfo ci;
      ci.minEdge = e;
      std::vector<size_t> q = {e};
      compId[e] = cid;
      for (size_t qi = 0; qi < q.size(); ++qi) {
        const size_t u = q[qi];
        ci.edges.push_back(u);
        ci.minEdge = std::min(ci.minEdge, u);
        if (edgeInZone[u]) ci.touchesZone = true;
        const size_t wr = g.len[u * 2] > 0.0f ? u * 2 : u * 2 + 1;
        ci.totalLen += static_cast<double>(g.len[wr]);
        auto it = uAdj.find(u);
        if (it == uAdj.end()) continue;
        for (size_t v : it->second) {
          if (compId[v] < 0) {
            compId[v] = cid;
            q.push_back(v);
          }
        }
      }
      comps.push_back(std::move(ci));
    }

    if (comps.size() > 1) {
      size_t mainCid = 0;
      for (size_t i = 1; i < comps.size(); ++i) {
        if (comps[i].totalLen > comps[mainCid].totalLen) mainCid = i;
      }
      std::vector<uint8_t> anchored(baseEdges, 0);
      for (size_t i = 0; i < comps.size(); ++i) {
        if (i == mainCid || comps[i].edges.size() >= 120 || comps[i].totalLen >= 5000.0) {
          for (size_t e : comps[i].edges) anchored[e] = 1;
        }
      }

      // Spatial index of anchored eligible roads (excluding motorways/expressways & private roads) + junction maps.
      constexpr double kSegCell = 40.0;
      std::unordered_map<int64_t, std::vector<size_t>> segGrid;
      std::unordered_map<int64_t, std::vector<uint32_t>> anchoredIn, anchoredOut;
      std::unordered_map<int64_t, std::vector<uint32_t>> stubIn, stubOut;
      segGrid.reserve(haloEdges.size());
      anchoredIn.reserve(haloEdges.size() * 2);
      anchoredOut.reserve(haloEdges.size() * 2);

      for (size_t e : haloEdges) {
        if (!eligE[e]) continue;
        for (size_t d = 0; d < 2; ++d) {
          const size_t w = e * 2 + d;
          if (!eligW[w]) continue;
          const int64_t k0 = quantCoordKey(g.x0[w], g.z0[w]);
          const int64_t k1 = quantCoordKey(g.x1[w], g.z1[w]);
          if (anchored[e]) {
            anchoredOut[k0].push_back(static_cast<uint32_t>(w));
            anchoredIn[k1].push_back(static_cast<uint32_t>(w));
          } else {
            stubOut[k0].push_back(static_cast<uint32_t>(w));
            stubIn[k1].push_back(static_cast<uint32_t>(w));
          }
        }
        if (!anchored[e]) continue;
        const size_t wr = g.len[e * 2] > 0.0f ? e * 2 : e * 2 + 1;
        const bool allowNoEntryAnchor = isFootLike && filters.includeMotorRestrictedForBike;
        if (g.cls[wr] <= TRUNK_LINK || (!allowNoEntryAnchor && (g.kind[wr] & RG_NO_ENTRY) != 0)) continue;
        if (!isFootLike && (g.kind[wr] & RG_BIKE_FOOTPATH) != 0) continue;
        const double pad = maxGapM + 6.0;
        const double xMin = std::min(static_cast<double>(g.x0[wr]), static_cast<double>(g.x1[wr])) - pad;
        const double xMax = std::max(static_cast<double>(g.x0[wr]), static_cast<double>(g.x1[wr])) + pad;
        const double zMin = std::min(static_cast<double>(g.z0[wr]), static_cast<double>(g.z1[wr])) - pad;
        const double zMax = std::max(static_cast<double>(g.z0[wr]), static_cast<double>(g.z1[wr])) + pad;
        const int cMinX = static_cast<int>(std::floor(xMin / kSegCell));
        const int cMaxX = static_cast<int>(std::floor(xMax / kSegCell));
        const int cMinZ = static_cast<int>(std::floor(zMin / kSegCell));
        const int cMaxZ = static_cast<int>(std::floor(zMax / kSegCell));
        if ((cMaxX - cMinX) <= 24 && (cMaxZ - cMinZ) <= 24) {
          for (int cz = cMinZ; cz <= cMaxZ; ++cz) {
            for (int cx = cMinX; cx <= cMaxX; ++cx) {
              segGrid[gridCellKey(cx, cz)].push_back(e);
            }
          }
        }
      }

      std::vector<size_t> candCids;
      for (size_t i = 0; i < comps.size(); ++i) {
        if (i == mainCid || comps[i].edges.size() > 120 || comps[i].totalLen >= 5000.0 || !comps[i].touchesZone) continue;
        candCids.push_back(i);
      }
      std::sort(candCids.begin(), candCids.end(), [&](size_t a, size_t b) { return comps[a].minEdge < comps[b].minEdge; });

      struct PendingBridge {
        int64_t targetNodeKey = 0;
        int64_t stubNodeKey = 0;
        float tx = 0, tz = 0;
        float sx = 0, sz = 0;
        float len = 0;
        std::vector<float> poly;
        size_t stubEdge = 0;
        std::vector<int> compEdges;
      };
      std::vector<PendingBridge> bridges;
      std::unordered_map<size_t, std::vector<std::pair<double, double>>> polyCache;

      for (size_t cid : candCids) {
        const CompInfo& ci = comps[cid];
        double bestGap = maxGapM + 1e-6;
        bool hasBest = false;
        PendingBridge bestBr;

        for (size_t se : ci.edges) {
          const size_t swr = g.len[se * 2] > 0.0f ? se * 2 : se * 2 + 1;
          const std::array<std::pair<double, double>, 2> ends = {{
              {static_cast<double>(g.x0[swr]), static_cast<double>(g.z0[swr])},
              {static_cast<double>(g.x1[swr]), static_cast<double>(g.z1[swr])},
          }};
          for (const auto& [sx, sz] : ends) {
            const int64_t sKey = quantCoordKey(sx, sz);
            if (!stubOut.count(sKey) || !stubIn.count(sKey)) continue;
            const int cx = static_cast<int>(std::floor(sx / kSegCell));
            const int cz = static_cast<int>(std::floor(sz / kSegCell));
            auto itCell = segGrid.find(gridCellKey(cx, cz));
            if (itCell == segGrid.end()) continue;
            for (size_t te : itCell->second) {
              auto itPoly = polyCache.find(te);
              if (itPoly == polyCache.end()) {
                itPoly = polyCache.emplace(te, edgePolylinePts(g, world, net, existingExtra, te)).first;
              }
              const auto& tPts = itPoly->second;
              if (tPts.size() < 2) continue;

              // Find closest projection onto `tPts` segments.
              double segBestD = bestGap;
              size_t segBestIdx = 0;
              double segProjX = 0, segProjZ = 0;
              double segBestT = 0.0;
              for (size_t si = 0; si + 1 < tPts.size(); ++si) {
                const double ax = tPts[si].first, az = tPts[si].second;
                const double bx = tPts[si + 1].first, bz = tPts[si + 1].second;
                const double dx = bx - ax, dz = bz - az;
                const double l2 = dx * dx + dz * dz;
                if (l2 < 1e-6) continue;
                const double t = std::clamp(((sx - ax) * dx + (sz - az) * dz) / l2, 0.0, 1.0);
                const double px = ax + t * dx;
                const double pz = az + t * dz;
                const double d = std::hypot(sx - px, sz - pz);
                if (d < segBestD) {
                  segBestD = d;
                  segBestIdx = si;
                  segProjX = px;
                  segProjZ = pz;
                  segBestT = t;
                }
              }
              if (segBestD >= bestGap) continue;

              // Compute polyline walk length from both endpoints of `tPts` to the projection point.
              double distFromStart = 0.0;
              for (size_t si = 0; si < segBestIdx; ++si) {
                distFromStart += std::hypot(tPts[si + 1].first - tPts[si].first, tPts[si + 1].second - tPts[si].second);
              }
              distFromStart += std::hypot(segProjX - tPts[segBestIdx].first, segProjZ - tPts[segBestIdx].second);

              double distFromEnd = std::hypot(tPts[segBestIdx + 1].first - segProjX, tPts[segBestIdx + 1].second - segProjZ);
              for (size_t si = segBestIdx + 1; si + 1 < tPts.size(); ++si) {
                distFromEnd += std::hypot(tPts[si + 1].first - tPts[si].first, tPts[si + 1].second - tPts[si].second);
              }

              const size_t tw0 = te * 2;
              const size_t tw1 = tw0 + 1;
              const double axNode = static_cast<double>(g.len[tw0] > 0.0f ? g.x0[tw0] : g.x1[tw1]);
              const double azNode = static_cast<double>(g.len[tw0] > 0.0f ? g.z0[tw0] : g.z1[tw1]);
              const double bxNode = static_cast<double>(g.len[tw0] > 0.0f ? g.x1[tw0] : g.x0[tw1]);
              const double bzNode = static_cast<double>(g.len[tw0] > 0.0f ? g.z1[tw0] : g.z0[tw1]);
              const int64_t kA = quantCoordKey(axNode, azNode);
              const int64_t kB = quantCoordKey(bxNode, bzNode);
              const bool okA = anchoredIn.count(kA) && anchoredOut.count(kA) && distFromStart <= 260.0;
              const bool okB = anchoredIn.count(kB) && anchoredOut.count(kB) && distFromEnd <= 260.0;
              if (!okA && !okB) continue;

              const bool useStart = (okA && okB) ? (distFromStart <= distFromEnd) : okA;
              const int64_t chosenKey = useStart ? kA : kB;
              const double tx = useStart ? axNode : bxNode;
              const double tz = useStart ? azNode : bzNode;
              const double walkLen = useStart ? distFromStart : distFromEnd;

              std::vector<float> bPoly;
              auto pushB = [&](double x, double z) {
                if (bPoly.size() >= 2 &&
                    std::hypot(static_cast<double>(bPoly[bPoly.size() - 2]) - x, static_cast<double>(bPoly.back()) - z) < 0.25) {
                  return;
                }
                bPoly.push_back(static_cast<float>(x));
                bPoly.push_back(static_cast<float>(z));
              };
              if (walkLen <= 2.5) {
                pushB(tx, tz);
                pushB(sx, sz);
              } else if (useStart) {
                pushB(tx, tz);
                for (size_t si = 0; si <= segBestIdx; ++si) pushB(tPts[si].first, tPts[si].second);
                if (segBestT > 1e-3) pushB(segProjX, segProjZ);
                pushB(sx, sz);
              } else {
                pushB(tx, tz);
                for (ptrdiff_t si = static_cast<ptrdiff_t>(tPts.size()) - 1; si > static_cast<ptrdiff_t>(segBestIdx); --si) {
                  pushB(tPts[static_cast<size_t>(si)].first, tPts[static_cast<size_t>(si)].second);
                }
                if (segBestT < 1.0 - 1e-3) pushB(segProjX, segProjZ);
                pushB(sx, sz);
              }
              if (bPoly.size() < 4) {
                bPoly = {static_cast<float>(tx), static_cast<float>(tz), static_cast<float>(sx), static_cast<float>(sz)};
              }
              double totalLen = 0.0;
              for (size_t bi = 0; bi + 3 < bPoly.size(); bi += 2) {
                totalLen += std::hypot(static_cast<double>(bPoly[bi + 2] - bPoly[bi]),
                                       static_cast<double>(bPoly[bi + 3] - bPoly[bi + 1]));
              }
              bestGap = segBestD;
              hasBest = true;
              bestBr = PendingBridge{
                  chosenKey, sKey,
                  static_cast<float>(tx), static_cast<float>(tz),
                  static_cast<float>(sx), static_cast<float>(sz),
                  static_cast<float>(std::max(2.0, totalLen)),
                  std::move(bPoly),
                  se,
                  {},
              };
            }
          }
        }
        if (hasBest) {
          bestBr.compEdges.reserve(ci.edges.size());
          for (size_t ce : ci.edges) bestBr.compEdges.push_back(static_cast<int>(ce));
          bridges.push_back(std::move(bestBr));
        }
      }

      if (!bridges.empty()) {
        rep.bridgedStubEdge.assign(baseEdges, 0);
        const size_t totalWays = baseWays + bridges.size() * 2;
        g.n = static_cast<int>(totalWays);
        g.len.resize(totalWays, 0.0f);
        g.secs.resize(totalWays, 0.0f);
        g.kind.resize(totalWays, 0);
        g.cls.resize(totalWays, SERVICE);
        g.x0.resize(totalWays, 0.0f);
        g.z0.resize(totalWays, 0.0f);
        g.x1.resize(totalWays, 0.0f);
        g.z1.resize(totalWays, 0.0f);
        if (!g.no.empty()) g.no.resize(totalWays, 0);

        std::vector<std::vector<ExtraBridgeTurn>> extraOut(totalWays);
        for (size_t bi = 0; bi < bridges.size(); ++bi) {
          const PendingBridge& br = bridges[bi];
          const size_t wB0 = baseWays + bi * 2;
          const size_t wB1 = wB0 + 1;
          const float secs = std::max(0.5f, br.len / 5.5f);
          const uint8_t kind = static_cast<uint8_t>(RG_MINOR | RG_URBAN);

          g.len[wB0] = g.len[wB1] = br.len;
          g.secs[wB0] = g.secs[wB1] = secs;
          g.cls[wB0] = g.cls[wB1] = static_cast<uint8_t>(SERVICE);
          g.kind[wB0] = g.kind[wB1] = kind;
          g.x0[wB0] = br.tx;
          g.z0[wB0] = br.tz;
          g.x1[wB0] = br.sx;
          g.z1[wB0] = br.sz;
          g.x0[wB1] = br.sx;
          g.z0[wB1] = br.sz;
          g.x1[wB1] = br.tx;
          g.z1[wB1] = br.tz;

          const size_t nP = br.poly.size() / 2;
          const double bStartDx = nP >= 2 ? static_cast<double>(br.poly[2] - br.poly[0]) : static_cast<double>(br.sx - br.tx);
          const double bStartDz = nP >= 2 ? static_cast<double>(br.poly[3] - br.poly[1]) : static_cast<double>(br.sz - br.tz);
          const double bEndDx = nP >= 2 ? static_cast<double>(br.poly[(nP - 1) * 2] - br.poly[(nP - 2) * 2])
                                        : static_cast<double>(br.sx - br.tx);
          const double bEndDz = nP >= 2 ? static_cast<double>(br.poly[(nP - 1) * 2 + 1] - br.poly[(nP - 2) * 2 + 1])
                                        : static_cast<double>(br.sz - br.tz);

          if (auto it = anchoredIn.find(br.targetNodeKey); it != anchoredIn.end()) {
            for (uint32_t u : it->second) {
              const double udx = static_cast<double>(g.x1[u] - g.x0[u]);
              const double udz = static_cast<double>(g.z1[u] - g.z0[u]);
              extraOut[u].push_back(ExtraBridgeTurn{static_cast<uint32_t>(wB0), classifyBridgeTurn(udx, udz, bStartDx, bStartDz), 2.0f});
            }
          }
          if (auto it = anchoredOut.find(br.targetNodeKey); it != anchoredOut.end()) {
            for (uint32_t v : it->second) {
              const double vdx = static_cast<double>(g.x1[v] - g.x0[v]);
              const double vdz = static_cast<double>(g.z1[v] - g.z0[v]);
              extraOut[wB1].push_back(ExtraBridgeTurn{v, classifyBridgeTurn(-bStartDx, -bStartDz, vdx, vdz), 2.0f});
            }
          }
          if (auto it = stubOut.find(br.stubNodeKey); it != stubOut.end()) {
            for (uint32_t v : it->second) {
              const double vdx = static_cast<double>(g.x1[v] - g.x0[v]);
              const double vdz = static_cast<double>(g.z1[v] - g.z0[v]);
              extraOut[wB0].push_back(ExtraBridgeTurn{v, classifyBridgeTurn(bEndDx, bEndDz, vdx, vdz), 2.0f});
            }
          }
          if (auto it = stubIn.find(br.stubNodeKey); it != stubIn.end()) {
            for (uint32_t u : it->second) {
              const double udx = static_cast<double>(g.x1[u] - g.x0[u]);
              const double udz = static_cast<double>(g.z1[u] - g.z0[u]);
              extraOut[u].push_back(ExtraBridgeTurn{static_cast<uint32_t>(wB1), classifyBridgeTurn(udx, udz, -bEndDx, -bEndDz), 2.0f});
            }
          }

          rep.aug.extraEdgePolys.push_back(br.poly);
          rep.aug.extraEdgeNames.emplace_back();
          rep.bridgeTargetStubEdge.push_back(static_cast<int>(br.stubEdge));
          for (int ce : br.compEdges) {
            if (ce >= 0 && static_cast<size_t>(ce) < baseEdges) rep.bridgedStubEdge[static_cast<size_t>(ce)] = 1;
          }
          rep.bridgeComponentEdges.push_back(br.compEdges);
        }

        rebuildGraphCsrWithExtras(g, extraOut);
        rep.stitchedStubCount = static_cast<int>(bridges.size());
      }
    }
  }

  if (rep.stitchedStubCount == 0 && rep.unlockedOneWayCount == 0) return std::nullopt;
  return rep;
}

Task<std::optional<SavedPlan>> planMultiDayZone(
    const RouteGraph& gIn,
    const World* world,
    const NetData* net,
    const std::vector<std::vector<float>>* tramTracks,
    MultiDayRequest req,
    std::function<void(double share)> progress) {
  // 3.3.5: a farm-road surface rule limited to the first N routes: the zone itself (what must be covered) keeps every
  // road, only those first routes are planned with the rule; the saved plan still remembers the rider's setting
  const ZoneFilters earlyFilters = req.filters;
  const int earlyRoutes = (earlyFilters.trackSurface != "any") ? std::clamp(earlyFilters.trackSurfaceDays, 0, 30) : 0;
  if (earlyRoutes > 0) req.filters.trackSurface = "any";
  RouteGraph tramG;
  const bool isTram = req.transport == "tram" && tramTracks && !tramTracks->empty();
  if (isTram) tramG = buildTramRouteGraph(*tramTracks);
  std::optional<RepairedPlannerGraph> repairedGraph;
  if (!isTram && req.zone.valid()) {
    repairedGraph = preparePlannerGraph(gIn, world, net, req.extraPaths, req.zone, req.filters, req.transport);
  }
  const RouteGraph& g = isTram ? tramG : (repairedGraph ? repairedGraph->aug.graph : gIn);
  const OsmAugmentedGraph* activeExtra = isTram ? nullptr : (repairedGraph ? &repairedGraph->aug : req.extraPaths);
  const size_t numEdges = static_cast<size_t>(g.n) >> 1;
  const size_t origNumEdges = repairedGraph ? static_cast<size_t>(repairedGraph->bridgeEdgeStart) : numEdges;
  if (numEdges == 0 || !req.zone.valid()) co_return std::nullopt;

  // 3.2.0: Strictly monotonic progress dispatcher (never jumps backwards!).
  double hiShare = 0.0;
  auto emitProg = [&](const std::string& stage, double rawShare, int curRoute, int estRoutes,
                      double covM, double totM, int doneRoutes) {
    const double clamped = std::clamp(rawShare, 0.0, 1.0);
    if (clamped > hiShare) hiShare = clamped;
    if (progress) progress(hiShare);
    if (req.detailedProgress) {
      PlanProgressInfo info;
      info.stage = stage;
      info.share = hiShare;
      info.currentRoute = curRoute;
      info.estimatedRoutes = std::max(curRoute, estRoutes);
      info.coveredM = std::min(totM, std::max(0.0, covM));
      info.totalM = std::max(0.0, totM);
      info.completedRoutes = doneRoutes;
      req.detailedProgress(info);
    }
  };

  std::vector<uint8_t> known(numEdges, 0);
  if (req.filters.excludeAlreadyDriven && !req.knownEdges.empty()) {
    const size_t n = std::min(origNumEdges, req.knownEdges.size());
    for (size_t i = 0; i < n; i++) known[i] = req.knownEdges[i];
  }

  // Collect all uncovered eligible edges inside the zone (tracking `geomInZone` so ineligible inside-zone edges stay excluded).
  std::vector<size_t> zoneEdges;
  std::vector<uint8_t> geomInZone(numEdges, 0);
  std::vector<uint8_t> inZone(numEdges, 0);
  double totalZoneM = 0;
  double uncoveredZoneM = 0;
  for (size_t e = 0; e < origNumEdges; e++) {
    double mx = 0, mz = 0;
    if (!edgeMidpoint(g, e, mx, mz)) continue;
    if (!zoneContains(req.zone, mx, mz)) continue;
    geomInZone[e] = 1;
    const size_t w0 = e * 2, w1 = w0 + 1;
    if (!wayEligibleFor(g, isTram ? nullptr : world, w0, req.filters, req.transport) &&
        !wayEligibleFor(g, isTram ? nullptr : world, w1, req.filters, req.transport))
      continue;
    const Edge* we = (!isTram && world && e < world->edges.size()) ? world->edges[static_cast<int>(e)] : nullptr;
    if ((!req.avoidAreas.empty() && edgeInAvoid(g, e, &req.avoidAreas)) ||
        (!req.avoidRoads.empty() && edgeInAvoidRoads(g, we, e, &req.avoidRoads)))
      continue;
    const double lm = static_cast<double>(g.len[w0] > 0 ? g.len[w0] : g.len[w1]);
    totalZoneM += lm;
    inZone[e] = 1;
    if (!known[e]) {
      zoneEdges.push_back(e);
      uncoveredZoneM += lm;
    }
  }
  if (repairedGraph) {
    for (size_t bi = 0; bi < repairedGraph->bridgeTargetStubEdge.size(); ++bi) {
      const size_t be = origNumEdges + bi;
      const size_t stubE = static_cast<size_t>(repairedGraph->bridgeTargetStubEdge[bi]);
      if (be < numEdges && stubE < origNumEdges && inZone[stubE]) {
        inZone[be] = 1;
        known[be] = known[stubE];
      }
    }
  }
  if (zoneEdges.empty() && req.filters.excludeAlreadyDriven && totalZoneM > 0.0) {
    // 3.1.6: If all streets in the city/zone were already driven before, fall back to planning over the full city
    // network instead of returning an empty batch so City 50 km always proposes colorful multi-route coverage.
    std::fill(known.begin(), known.end(), 0);
    uncoveredZoneM = 0.0;
    for (size_t e = 0; e < origNumEdges; e++) {
      if (!inZone[e]) continue;
      const size_t w0 = e * 2, w1 = w0 + 1;
      const double lm = static_cast<double>(g.len[w0] > 0 ? g.len[w0] : g.len[w1]);
      zoneEdges.push_back(e);
      uncoveredZoneM += lm;
    }
  }
  if (zoneEdges.empty()) co_return std::nullopt;

  // Precompute dead-end tree structure synchronized with exact `wayEligibleFor` inside the zone (plus outside connectors
  // and synthetic bridge connectors) so `deInfo`, `tour.cpp`, and `buildMopUpWays` agree 100% on every cul-de-sac tip!
  const auto basicAllow = [&](int w) -> bool {
    const size_t wu = static_cast<size_t>(w);
    if (wu >= g.len.size() || g.len[wu] <= 0) return false;
    if (isTram) return true;
    const size_t e = wu >> 1;
    if (e < origNumEdges) {
      const Edge* we = (world && e < world->edges.size()) ? world->edges[static_cast<int>(e)] : nullptr;
      if ((!req.avoidAreas.empty() && edgeInAvoid(g, e, &req.avoidAreas)) ||
          (!req.avoidRoads.empty() && edgeInAvoidRoads(g, we, e, &req.avoidRoads)))
        return false;
    }
    if (e >= origNumEdges) return true;  // Synthetic disconnected-stub bridge connector
    if (geomInZone[e]) return wayEligibleFor(g, world, wu, req.filters, req.transport);
    if (wayEligibleFor(g, world, wu, req.filters, req.transport)) return true;
    const bool isMotor = (req.transport == "car" || req.transport == "motorcycle" || req.transport == "bus");
    const uint8_t wNo = (!g.no.empty() && wu < g.no.size()) ? g.no[wu] : 0;
    const bool noAll = (wNo & NO_ALL) != 0;
    const bool bikeOkNoEntry =
        !isMotor && req.filters.includeMotorRestrictedForBike && g.cls[wu] > TRUNK_LINK &&
        ((req.transport == "foot") ? ((wNo & NO_PEDESTRIAN) == 0) : ((wNo & NO_BICYCLE) == 0));
    return (((g.kind[wu] & RG_NO_ENTRY) == 0) || bikeOkNoEntry) && !noAll &&
           (isMotor ? (req.filters.includeMotorway || g.cls[wu] > MOTORWAY_LINK) : g.cls[wu] > TRUNK_LINK);
  };
  const DeadEndGraphInfo deInfo = analyzeDeadEndGraph(g, basicAllow);

  // Estimate weighted ride length (accounting for 2x round-trip cost on dead-end streets!)
  double estWeightedM = 0.0;
  for (size_t e : zoneEdges) {
    const size_t w = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
    const double lm = static_cast<double>(g.len[w]);
    estWeightedM += lm * ((req.filters.includeDeadEnds && deInfo.deadEndEdge[e]) ? 2.05 : 1.25);
  }

  const std::string effSplit = !req.splitMode.empty() ? req.splitMode : (req.splitByKm ? "kmPerDay" : "days");
  int numDays = std::clamp(req.numDays, 1, 64);
  double fixedDayBudgetM = 0.0;
  const bool dynamicPetalBudget =
      req.roundTrip && ((effSplit == "kmPerDay" && req.targetKmPerDay > 0.5) || (effSplit == "hoursPerDay" && req.targetHoursPerDay > 0.1));
  if (effSplit == "kmPerDay" && req.targetKmPerDay > 0.5) {
    fixedDayBudgetM = req.targetKmPerDay * 1000.0;
    numDays = std::clamp(static_cast<int>(std::ceil(estWeightedM / fixedDayBudgetM)), 1, 64);
  } else if (effSplit == "hoursPerDay" && req.targetHoursPerDay > 0.1) {
    fixedDayBudgetM = durationHoursToTargetMetres(req.targetHoursPerDay, req.transport, req.ebikeSpeedKmh, req.customSpeedKmh);
    numDays = std::clamp(static_cast<int>(std::ceil(estWeightedM / std::max(800.0, fixedDayBudgetM))), 1, 64);
  } else if (effSplit == "totalHours" && req.totalTargetHours > 0.1) {
    const double totalBudgetM = durationHoursToTargetMetres(req.totalTargetHours, req.transport, req.ebikeSpeedKmh, req.customSpeedKmh);
    fixedDayBudgetM = std::max(800.0, totalBudgetM / static_cast<double>(numDays));
  }
  numDays = std::min(numDays, static_cast<int>(zoneEdges.size()));

  // Locate start way near departure point, preferring a road genuinely connected to/from the zone
  // (including synthetic cul-de-sac tip U-turns when includeDeadEnds is true!).
  const size_t numWays = static_cast<size_t>(std::max(0, g.n));
  std::vector<uint8_t> canReachZone(numWays, 0);
  std::vector<uint8_t> reachedFromZone(numWays, 0);
  {
    std::vector<int> q;
    q.reserve(zoneEdges.size() * 2);
    for (size_t e : zoneEdges) {
      for (size_t d = 0; d < 2; ++d) {
        const size_t w = e * 2 + d;
        if (w < numWays && g.len[w] > 0 && basicAllow(static_cast<int>(w))) {
          canReachZone[w] = 1;
          q.push_back(static_cast<int>(w));
        }
      }
    }
    for (size_t qi = 0; qi < q.size(); ++qi) {
      const size_t w = static_cast<size_t>(q[qi]);
      for (uint32_t p = g.firstIn[w]; p < g.firstIn[w + 1]; ++p) {
        if (!req.filters.includeDeadEnds && g.turn[g.inTurn[p]] == TURN_UTURN) continue;
        const size_t v = g.from[p];
        if (v < numWays && !canReachZone[v] && g.len[v] > 0) {
          canReachZone[v] = 1;
          q.push_back(static_cast<int>(v));
        }
      }
      if (req.filters.includeDeadEnds) {
        const size_t tipW = w ^ 1;
        if (deInfo.hasSyntheticUturn(tipW) && !canReachZone[tipW] && g.len[tipW] > 0) {
          canReachZone[tipW] = 1;
          q.push_back(static_cast<int>(tipW));
        }
      }
    }
    q.clear();
    for (size_t e : zoneEdges) {
      for (size_t d = 0; d < 2; ++d) {
        const size_t w = e * 2 + d;
        if (w < numWays && g.len[w] > 0 && basicAllow(static_cast<int>(w))) {
          reachedFromZone[w] = 1;
          q.push_back(static_cast<int>(w));
        }
      }
    }
    for (size_t qi = 0; qi < q.size(); ++qi) {
      const size_t w = static_cast<size_t>(q[qi]);
      for (uint32_t k = g.first[w]; k < g.first[w + 1]; ++k) {
        if (!req.filters.includeDeadEnds && g.turn[k] == TURN_UTURN) continue;
        const size_t v = g.to[k];
        if (v < numWays && !reachedFromZone[v] && g.len[v] > 0) {
          reachedFromZone[v] = 1;
          q.push_back(static_cast<int>(v));
        }
      }
      if (req.filters.includeDeadEnds && deInfo.hasSyntheticUturn(w)) {
        const size_t opp = w ^ 1;
        if (opp < numWays && !reachedFromZone[opp] && g.len[opp] > 0) {
          reachedFromZone[opp] = 1;
          q.push_back(static_cast<int>(opp));
        }
      }
    }
  }
  auto edgeConnectsToZone = [&](int w) -> bool {
    const int w0 = (w & ~1);
    const int w1 = w0 + 1;
    const bool outOk = (w0 >= 0 && static_cast<size_t>(w0) < numWays && g.len[static_cast<size_t>(w0)] > 0 && canReachZone[static_cast<size_t>(w0)]) ||
                       (w1 >= 0 && static_cast<size_t>(w1) < numWays && g.len[static_cast<size_t>(w1)] > 0 && canReachZone[static_cast<size_t>(w1)]);
    if (!outOk) return false;
    if (!req.roundTrip) return true;
    const bool inOk = (w0 >= 0 && static_cast<size_t>(w0) < numWays && g.len[static_cast<size_t>(w0)] > 0 && reachedFromZone[static_cast<size_t>(w0)]) ||
                      (w1 >= 0 && static_cast<size_t>(w1) < numWays && g.len[static_cast<size_t>(w1)] > 0 && reachedFromZone[static_cast<size_t>(w1)]);
    return inOk;
  };

  const auto depotAllow = [&](int w) -> bool {
    const size_t e = static_cast<size_t>(w) >> 1;
    return e < origNumEdges && basicAllow(w);
  };
  std::vector<int> rawCands = findNearestCandidateWays(g, req.start.x, req.start.z, depotAllow, 24);
  if (rawCands.empty()) {
    rawCands = findNearestCandidateWays(g, req.start.x, req.start.z,
                                        [&](int w) { return (static_cast<size_t>(w) >> 1) < origNumEdges; }, 24);
  }
  std::vector<int> depotCandidates;
  depotCandidates.reserve(8);
  for (int w : rawCands) {
    if (edgeConnectsToZone(w)) {
      depotCandidates.push_back(w);
      if (depotCandidates.size() >= 8) break;
    }
  }
  if (depotCandidates.empty() && !rawCands.empty()) {
    // Fallback if all 24 nearest were isolated: scan all eligible original ways for the nearest zone-connected road.
    const int connW = findNearestAllowedWay(g, req.start.x, req.start.z, [&](int w) {
      return depotAllow(w) && edgeConnectsToZone(w);
    });
    if (connW >= 0) depotCandidates.push_back(connW);
    for (int w : rawCands) {
      if (std::find(depotCandidates.begin(), depotCandidates.end(), w) == depotCandidates.end()) depotCandidates.push_back(w);
      if (depotCandidates.size() >= 6) break;
    }
  }
  if (depotCandidates.empty()) co_return std::nullopt;
  // Avoid anchoring the shared multi-day depot inside a bridged parking stub or SERVICE cul-de-sac when a real
  // through-street lies right beside the start point (e.g. house beside a parking aisle like Theodor-Heuss-Allee 5):
  // otherwise every single route of the batch would start and finish inside that cul-de-sac!
  auto isParkingStubDepot = [&](int w) -> bool {
    const size_t wu = static_cast<size_t>(w);
    const size_t e = wu >> 1;
    if (repairedGraph && e < repairedGraph->bridgedStubEdge.size() && repairedGraph->bridgedStubEdge[e]) return true;
    return wu < g.cls.size() && g.cls[wu] == SERVICE && e < deInfo.deadEndEdge.size() && deInfo.deadEndEdge[e];
  };
  if (depotCandidates.size() > 1 && isParkingStubDepot(depotCandidates[0])) {
    const size_t w0 = static_cast<size_t>(depotCandidates[0]);
    const double d0 = std::sqrt(pointToSegDist2(
        req.start.x, req.start.z,
        static_cast<double>(g.x0[w0]), static_cast<double>(g.z0[w0]),
        static_cast<double>(g.x1[w0]), static_cast<double>(g.z1[w0])));
    for (size_t i = 1; i < depotCandidates.size(); ++i) {
      const int wi = depotCandidates[i];
      const size_t wiu = static_cast<size_t>(wi);
      if (isParkingStubDepot(wi) || (wiu < g.cls.size() && g.cls[wiu] == SERVICE)) continue;
      const double di = std::sqrt(pointToSegDist2(
          req.start.x, req.start.z,
          static_cast<double>(g.x0[wiu]), static_cast<double>(g.z0[wiu]),
          static_cast<double>(g.x1[wiu]), static_cast<double>(g.z1[wiu])));
      if (di <= 40.0 && di <= d0 + 20.0) {
        std::rotate(depotCandidates.begin(), depotCandidates.begin() + static_cast<ptrdiff_t>(i),
                    depotCandidates.begin() + static_cast<ptrdiff_t>(i + 1));
        break;
      }
    }
  }
  int startWay = depotCandidates[0];

  // Pick departure direction along a depot edge that best faces the active petal (both share exact same depot).
  auto chooseDepotWays = [&](int baseWay, double targetCx, double targetCz) -> std::pair<int, int> {
    const int altWay = baseWay ^ 1;
    const bool baseValid = (baseWay >= 0 && static_cast<size_t>(baseWay) < numWays && g.len[static_cast<size_t>(baseWay)] > 0);
    const bool altValid = (altWay >= 0 && static_cast<size_t>(altWay) < numWays && g.len[static_cast<size_t>(altWay)] > 0);
    if (!altValid) return {baseWay, -1};
    if (!baseValid) return {altWay, -1};
    const bool baseOut = canReachZone[static_cast<size_t>(baseWay)] != 0;
    const bool altOut = canReachZone[static_cast<size_t>(altWay)] != 0;
    if (baseOut != altOut) return baseOut ? std::pair<int, int>{baseWay, altWay} : std::pair<int, int>{altWay, baseWay};
    const double vx = targetCx - req.start.x;
    const double vz = targetCz - req.start.z;
    const double d0 = (static_cast<double>(g.x1[static_cast<size_t>(baseWay)]) - static_cast<double>(g.x0[static_cast<size_t>(baseWay)])) * vx +
                      (static_cast<double>(g.z1[static_cast<size_t>(baseWay)]) - static_cast<double>(g.z0[static_cast<size_t>(baseWay)])) * vz;
    if (d0 >= 0.0) return {baseWay, altWay};
    return {altWay, baseWay};
  };

  // For fixed-day count campaigns (`days` / `totalHours` / non-roundTrip), pre-partition into balanced sectors.
  // When roundTrip == true (shared start/finish depot), use equal-length radial wedges around `req.start` so
  // each day leaves the depot into its own pie slice instead of crossing other days' corridors!
  std::vector<int> sectors;
  if (!dynamicPetalBudget) {
    if (req.roundTrip && numDays > 1) {
      const std::vector<size_t> radOrder = orderEdgesRadially(g, zoneEdges, req.start.x, req.start.z);
      std::unordered_map<size_t, int> edgeSec;
      edgeSec.reserve(radOrder.size());
      const double perDayM = std::max(1.0, uncoveredZoneM / static_cast<double>(numDays));
      double accM = 0.0;
      for (size_t e : radOrder) {
        const size_t w = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
        const int sec = std::clamp(static_cast<int>(std::floor(accM / perDayM)), 0, numDays - 1);
        edgeSec[e] = sec;
        accM += static_cast<double>(g.len[w]);
      }
      sectors.resize(zoneEdges.size(), 0);
      for (size_t i = 0; i < zoneEdges.size(); ++i) sectors[i] = edgeSec[zoneEdges[i]];
    } else {
      sectors = partitionEdgesIntoSectors(g, zoneEdges, numDays);
    }
    // 3.0.5: When rideProfile == "chillFirst", order sectors so Day 1 covers the calmest farm-track / car-free sector first.
    if ((req.rideProfile == "chillFirst" || req.rideProfile == "deepen" || req.rideProfile == "mainFirst" || req.rideProfile == "mainLast") && numDays > 1) {
      std::vector<double> chillScore(static_cast<size_t>(numDays), 0.0);
      std::vector<double> totalLen(static_cast<size_t>(numDays), 1.0);
      for (size_t i = 0; i < zoneEdges.size(); i++) {
        const size_t e = zoneEdges[i];
        const size_t w = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
        const double lm = static_cast<double>(g.len[w]);
        const int sec = sectors[i];
        totalLen[static_cast<size_t>(sec)] += lm;
        const Edge* we = (world && e < world->edges.size()) ? world->edges[static_cast<int>(e)] : nullptr;
        const int cls = static_cast<int>(g.cls[w]);
        double sc = 0.0;
        if (cls == TRACK) sc += 3.0;
        else if (cls == LIVING_STREET || hasCycleInfra(we)) sc += 1.6;
        if (isMajorArterial(g, we, e)) sc -= 2.5;
        double mx = 0, mz = 0;
        if (req.farGround && edgeMidpoint(g, e, mx, mz) && farBuilt(*req.farGround, mx, mz) == 0) sc += 1.5;
        // 3.3.5 main streets first: the sector richest in main streets becomes route 1
        if (req.rideProfile == "mainFirst" || req.rideProfile == "mainLast") {
          sc = (isMajorArterial(g, we, e) || cls <= TERTIARY_LINK) ? 3.0 : 0.0;
          if (req.rideProfile == "mainLast") sc = -sc;  // the sector poorest in main streets becomes route 1
        }
        chillScore[static_cast<size_t>(sec)] += lm * sc;
      }
      std::vector<int> order(static_cast<size_t>(numDays));
      for (int i = 0; i < numDays; i++) order[static_cast<size_t>(i)] = i;
      std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        return (chillScore[static_cast<size_t>(a)] / totalLen[static_cast<size_t>(a)]) >
               (chillScore[static_cast<size_t>(b)] / totalLen[static_cast<size_t>(b)]);
      });
      std::vector<int> remap(static_cast<size_t>(numDays), 0);
      for (int rank = 0; rank < numDays; rank++) remap[static_cast<size_t>(order[static_cast<size_t>(rank)])] = rank;
      for (int& sec : sectors) sec = remap[static_cast<size_t>(sec)];
    }
  }

  SavedPlan plan;
  plan.id = makePlanId();
  plan.title = !req.title.empty() ? req.title : (!req.zone.name.empty() ? req.zone.name : "Multi-day zone");
  plan.createdIso = nowIsoUtc();
  plan.scheduledDate = req.scheduledDate;
  plan.transport = req.transport;
  plan.kind = "multiday";
  plan.start = req.start;
  plan.roundTrip = req.roundTrip;
  plan.zone = req.zone;
  plan.filters = earlyFilters;
  plan.bikeSafety = req.bikeSafety;
  plan.totalZoneM = totalZoneM;

  // Compute generous zone + depot search bbox so mop-up Dijkstra stays focused on this city
  // instead of burning expansions in distant neighboring metropolitan networks.
  double zBMinX = 0.0, zBMaxX = 0.0, zBMinZ = 0.0, zBMaxZ = 0.0;
  zoneBounds(req.zone, zBMinX, zBMaxX, zBMinZ, zBMaxZ);
  zBMinX = std::min(zBMinX, req.start.x);
  zBMaxX = std::max(zBMaxX, req.start.x);
  zBMinZ = std::min(zBMinZ, req.start.z);
  zBMaxZ = std::max(zBMaxZ, req.start.z);
  const double zBPad = std::max(2000.0, 0.35 * std::hypot(zBMaxX - zBMinX, zBMaxZ - zBMinZ));
  const double mopBboxMinX = zBMinX - zBPad;
  const double mopBboxMaxX = zBMaxX + zBPad;
  const double mopBboxMinZ = zBMinZ - zBPad;
  const double mopBboxMaxZ = zBMaxZ + zBPad;

  // Align `deInfo` with `tour.cpp::open()` around the departure depot so `computeHomeDistances` and
  // `buildMopUpWays` can always depart from and return to a yard/driveway start just like `planTourInSlices`.
  DeadEndGraphInfo mopDeInfo = deInfo;
  {
    auto openDepotSide = [&](size_t firstW, bool forward) {
      if (firstW >= numWays || g.len[firstW] <= 0.0f) return;
      std::vector<size_t> stk = {firstW};
      std::unordered_set<size_t> seen = {firstW};
      while (!stk.empty()) {
        const size_t w = stk.back();
        stk.pop_back();
        if (w != firstW && mopDeInfo.ok[w]) continue;
        if (g.len[w] > 0.0f) mopDeInfo.ok[w] = 1;
        if (forward) {
          for (uint32_t k = g.first[w]; k < g.first[w + 1]; ++k) {
            const size_t v = g.to[k];
            if ((req.filters.includeDeadEnds || g.turn[k] != TURN_UTURN) && v < numWays &&
                g.len[v] > 0.0f && !seen.count(v) && seen.size() < 240) {
              seen.insert(v);
              stk.push_back(v);
            }
          }
        } else {
          for (uint32_t p = g.firstIn[w]; p < g.firstIn[w + 1]; ++p) {
            const size_t v = g.from[p];
            if ((req.filters.includeDeadEnds || g.turn[g.inTurn[p]] != TURN_UTURN) && v < numWays &&
                g.len[v] > 0.0f && !seen.count(v) && seen.size() < 240) {
              seen.insert(v);
              stk.push_back(v);
            }
          }
        }
      }
    };
    bool openedAny = false;
    for (size_t ci = 0; ci < std::min<size_t>(depotCandidates.size(), 6); ++ci) {
      const size_t w0 = static_cast<size_t>(depotCandidates[ci]);
      const size_t w1 = w0 ^ 1;
      if (w0 < numWays && !mopDeInfo.ok[w0]) {
        openDepotSide(w0, true);
        openDepotSide(w0, false);
        openedAny = true;
      }
      if (w1 < numWays && g.len[w1] > 0.0f && !mopDeInfo.ok[w1]) {
        openDepotSide(w1, true);
        openDepotSide(w1, false);
        openedAny = true;
      }
    }
    if (openedAny) {
      mopDeInfo = analyzeDeadEndGraph(g, [&](int w) {
        return w >= 0 && static_cast<size_t>(w) < numWays && mopDeInfo.ok[static_cast<size_t>(w)] != 0;
      });
    }
  }

  std::vector<uint8_t> cumulativeKnown = known;
  std::vector<int> dayStartWays;
  double coveredFreshZone = totalZoneM - uncoveredZoneM;
  const int maxLoops = dynamicPetalBudget ? 64 : numDays;
  int estTotalRoutes = std::max(1, numDays);
  int lockedGoalWay = -1;
  std::vector<double> depotFwdDist;
  std::vector<double> depotHomeDist;
  int distCachedStart = -1;
  int distCachedGoal = -1;

  emitProg("routing", 0.03, 1, estTotalRoutes, coveredFreshZone, totalZoneM, 0);

  std::shared_ptr<std::vector<uint8_t>> mixCats;  // 3.3.6: road type of every edge (built when a mix is asked for)
  for (int d = 0; d < maxLoops; d++) {
    std::vector<uint8_t> sectorMask(numEdges, 0);
    for (size_t e = 0; e < origNumEdges; ++e) {
      if (geomInZone[e]) sectorMask[e] = inZone[e] ? 3 : 4;
    }
    double secLenM = 0;
    double secCx = 0, secCz = 0;
    int secCount = 0;
    double targetM = 0.0;
    double remUncoveredM = 0.0;
    bool finalSweep = false;
    double remWeightedM = 0.0;
    double maxRemRoundTripM = 0.0;

    if (dynamicPetalBudget) {
      // 3.1.4 / 3.2.0: Compact Graph-BFS Petal Coverage — dynamically carve a geometrically round,
      // connected cluster starting from the farthest uncovered street in the leading angular slice,
      // accounting for 2x dead-end round-trip weight so every reachable road & cul-de-sac is swept cleanly!
      std::vector<size_t> remEdges;
      remEdges.reserve(zoneEdges.size());
      std::vector<uint8_t> isRem(numEdges, 0);
      double rMinX = 1e30, rMaxX = -1e30, rMinZ = 1e30, rMaxZ = -1e30;
      for (size_t e : zoneEdges) {
        if (cumulativeKnown[e]) continue;
        remEdges.push_back(e);
        isRem[e] = 1;
        const size_t w = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
        const double lm = static_cast<double>(g.len[w]);
        remUncoveredM += lm;
        remWeightedM += lm * ((req.filters.includeDeadEnds && deInfo.deadEndEdge[e]) ? 2.05 : 1.22);
        double emx = 0.0, emz = 0.0;
        if (edgeMidpoint(g, e, emx, emz)) {
          rMinX = std::min(rMinX, emx);
          rMaxX = std::max(rMaxX, emx);
          rMinZ = std::min(rMinZ, emz);
          rMaxZ = std::max(rMaxZ, emz);
        }
      }
      if (remEdges.empty() || remUncoveredM < 5.0) break;

      const int remEst = std::max(1, static_cast<int>(std::ceil(remWeightedM / std::max(1000.0, fixedDayBudgetM))));
      estTotalRoutes = std::max(static_cast<int>(plan.days.size()) + 1, static_cast<int>(plan.days.size()) + remEst);

      const std::vector<size_t> radRem = orderEdgesRadially(g, remEdges, req.start.x, req.start.z);
      const size_t leadN = std::max<size_t>(1, std::min<size_t>(radRem.size(), std::max<size_t>(12, radRem.size() / 10)));
      size_t seedE = radRem[0];
      double seedDist2 = -1.0;
      double seedX = req.start.x, seedZ = req.start.z;
      for (size_t i = 0; i < leadN; ++i) {
        double mx = 0.0, mz = 0.0;
        if (edgeMidpoint(g, radRem[i], mx, mz)) {
          const double d2 = (mx - req.start.x) * (mx - req.start.x) + (mz - req.start.z) * (mz - req.start.z);
          if (d2 > seedDist2) {
            seedDist2 = d2;
            seedE = radRem[i];
            seedX = mx;
            seedZ = mz;
          }
        }
      }
      const double seedDist = std::sqrt(std::max(0.0, seedDist2));
      finalSweep = (remWeightedM <= fixedDayBudgetM * 0.88);
      const double petalRideBudget =
          finalSweep ? remWeightedM
                     : std::max(fixedDayBudgetM * 0.48, fixedDayBudgetM - std::min(fixedDayBudgetM * 0.34, seedDist * 2.15));

      // Grow compact connected graph-BFS cluster around `seedE` so routes stay tight with minimal scatter.
      for (size_t e : remEdges) sectorMask[e] = 1;
      using BItem = std::pair<double, size_t>;
      std::priority_queue<BItem, std::vector<BItem>, std::greater<BItem>> bq;
      std::unordered_set<size_t> bseen;
      bseen.reserve(std::min<size_t>(remEdges.size() * 2 + 16, 4096));
      bq.push({0.0, seedE});
      bseen.insert(seedE);
      double accRide = 0.0;
      while (!bq.empty() && (secCount == 0 || accRide < petalRideBudget)) {
        const size_t ce = bq.top().second;
        bq.pop();
        if (isRem[ce] && sectorMask[ce] != 2) {
          sectorMask[ce] = 2;
          const size_t cw = g.len[ce * 2] > 0 ? ce * 2 : ce * 2 + 1;
          const double lm = static_cast<double>(g.len[cw]);
          secLenM += lm;
          accRide += lm * ((req.filters.includeDeadEnds && deInfo.deadEndEdge[ce]) ? 2.05 : 1.22);
          double mx = 0.0, mz = 0.0;
          if (edgeMidpoint(g, ce, mx, mz)) {
            secCx += mx;
            secCz += mz;
            secCount++;
          }
        }
        for (size_t dir = 0; dir < 2; ++dir) {
          const size_t cw = ce * 2 + dir;
          if (cw >= numWays || !deInfo.ok[cw]) continue;
          for (uint32_t k = g.first[cw]; k < g.first[cw + 1]; ++k) {
            const size_t ne = static_cast<size_t>(g.to[k]) >> 1;
            if (ne >= numEdges || !bseen.insert(ne).second) continue;
            double nmx = seedX, nmz = seedZ;
            edgeMidpoint(g, ne, nmx, nmz);
            const double prio = std::hypot(nmx - seedX, nmz - seedZ) + (isRem[ne] ? 0.0 : 120.0);
            bq.push({prio, ne});
          }
        }
      }
      // If `seedE` was in a disconnected component smaller than budget, pull remaining radial edges into petal cleanly.
      if (accRide < petalRideBudget) {
        for (size_t e : radRem) {
          if (sectorMask[e] == 2) continue;
          const size_t w = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
          const double lm = static_cast<double>(g.len[w]);
          sectorMask[e] = 2;
          secLenM += lm;
          accRide += lm * ((req.filters.includeDeadEnds && deInfo.deadEndEdge[e]) ? 2.05 : 1.22);
          double mx = 0.0, mz = 0.0;
          if (edgeMidpoint(g, e, mx, mz)) {
            secCx += mx;
            secCz += mz;
            secCount++;
          }
          if (accRide >= petalRideBudget) break;
        }
      }
      if (secCount == 0) break;
      secCx /= static_cast<double>(secCount);
      secCz /= static_cast<double>(secCount);
      const double stemDist = std::hypot(secCx - req.start.x, secCz - req.start.z);
      const double remSpan = (rMaxX > rMinX || rMaxZ > rMinZ) ? std::hypot(rMaxX - rMinX, rMaxZ - rMinZ) : 0.0;
      if (finalSweep) {
        const int refS = startWay;
        const int refG = lockedGoalWay >= 0 ? lockedGoalWay : startWay;
        if (distCachedStart != refS || distCachedGoal != refG || depotFwdDist.empty() || depotHomeDist.empty()) {
          depotFwdDist = computeForwardDistances(g, mopDeInfo, static_cast<size_t>(refS), req.filters.includeDeadEnds);
          depotHomeDist = computeHomeDistances(g, mopDeInfo, static_cast<size_t>(refG), static_cast<size_t>(refS), req.filters.includeDeadEnds);
          distCachedStart = refS;
          distCachedGoal = refG;
        }
        for (size_t e : remEdges) {
          const size_t w0 = e * 2, w1 = w0 + 1;
          double bestRt = std::numeric_limits<double>::infinity();
          if (w0 < depotFwdDist.size() && std::isfinite(depotFwdDist[w0]) && std::isfinite(depotHomeDist[w0])) {
            bestRt = std::min(bestRt, depotFwdDist[w0] + depotHomeDist[w0]);
          }
          if (w1 < depotFwdDist.size() && std::isfinite(depotFwdDist[w1]) && std::isfinite(depotHomeDist[w1])) {
            bestRt = std::min(bestRt, depotFwdDist[w1] + depotHomeDist[w1]);
          }
          if (std::isfinite(bestRt) && bestRt <= fixedDayBudgetM) {
            maxRemRoundTripM = std::max(maxRemRoundTripM, bestRt);
          }
        }
        // Never shrink finalSweep below actual road round-trip distance to the farthest remaining street or scatter span!
        const double reachNeed = maxRemRoundTripM > 0.0 ? (maxRemRoundTripM + remWeightedM * 1.35 + 1500.0) : 0.0;
        const double spanNeed = remWeightedM * 1.35 + remSpan * 1.65 + stemDist * 2.15;
        targetM = std::min(fixedDayBudgetM, std::max({1200.0, reachNeed, spanNeed}));
      } else {
        targetM = fixedDayBudgetM;
      }
    } else {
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
      const double stemDist = std::hypot(secCx - req.start.x, secCz - req.start.z);
      targetM = fixedDayBudgetM > 100.0
                    ? fixedDayBudgetM
                    : std::max(1200.0, secLenM * 1.35 + (req.roundTrip ? stemDist * 2.2 : stemDist * 1.2));
    }

    // Propagate active/overflow/covered status onto synthetic disconnected-stub bridge connectors across
    // ALL edges of each stub component; once every in-zone edge of a stub component is covered, mark the
    // bridge `sm = 7` (closed in `buildTransportTourOptions`) so later days never re-enter it!
    if (repairedGraph) {
      for (size_t bi = 0; bi < repairedGraph->bridgeTargetStubEdge.size(); ++bi) {
        const size_t be = origNumEdges + bi;
        if (be >= numEdges) continue;
        bool anyUncovered = false;
        bool anyActivePetal = false;
        if (bi < repairedGraph->bridgeComponentEdges.size() && !repairedGraph->bridgeComponentEdges[bi].empty()) {
          for (int rawSe : repairedGraph->bridgeComponentEdges[bi]) {
            const size_t se = static_cast<size_t>(rawSe);
            if (se < origNumEdges && inZone[se] && !cumulativeKnown[se]) {
              anyUncovered = true;
              if (sectorMask[se] == 2) anyActivePetal = true;
            }
          }
        } else {
          const size_t stubE = static_cast<size_t>(repairedGraph->bridgeTargetStubEdge[bi]);
          if (stubE < origNumEdges && inZone[stubE] && !cumulativeKnown[stubE]) {
            anyUncovered = true;
            if (sectorMask[stubE] == 2) anyActivePetal = true;
          }
        }
        if (anyUncovered) {
          cumulativeKnown[be] = 0;
          sectorMask[be] = anyActivePetal ? 6 : 5;
        } else {
          cumulativeKnown[be] = 1;
          sectorMask[be] = 7;
        }
      }
    }

    // 3.3.4 deepening mode: route 1 is fully calm; every following route goes a little deeper into the city
    const bool deepenDay = (req.rideProfile == "deepen");
    const double dayChill = (req.rideProfile == "chill")
                                ? 1.0
                                : (req.rideProfile == "mainLast"
                                       ? std::clamp(static_cast<double>(d) / std::max(1.0, static_cast<double>(std::max(1, numDays - 1))), 0.0, 1.0)
                                       : (req.rideProfile == "chillFirst" || req.rideProfile == "mainFirst")
                                       ? std::max(0.0, 1.0 - static_cast<double>(d) / std::max(1.0, static_cast<double>(std::max(1, numDays - 1))))
                                       : (deepenDay ? (d == 0 ? 1.0
                                                              : std::clamp(0.65 * (1.0 - static_cast<double>(d - 1) / std::max(1.0, static_cast<double>(numDays - 1))), 0.0, 0.65))
                                                    : 0.0));
    TourOptions baseOpt = buildTransportTourOptions(
        g, isTram ? nullptr : world, (earlyRoutes > 0 && d < earlyRoutes) ? earlyFilters : req.filters, req.transport, req.bikeSafety, req.strategy, &cumulativeKnown, &sectorMask,
        req.ebikeSpeedKmh, req.customSpeedKmh, req.rideProfile, req.hillMode, &req.avoidAreas, req.farGround, dayChill, &req.avoidRoads);
    baseOpt.maximizeCoverage = true;
    if (deepenDay && d == 0) {
      // the first, calm route: no repeats at all, an easy walk-like pace
      baseOpt.repeatWeight = 4.0;
      baseOpt.repeatFreeShare = 0.0;
      baseOpt.speedOverrideMs *= 0.85;
    }
    // 3.3.6 (issue #17): the first routes composed by road type (farm / main / ordinary shares and where they lie)
    if (req.filters.mixOn && (req.filters.mixRoutes == 0 || d < req.filters.mixRoutes)) {
      if (!mixCats) mixCats = buildRoadMixCategories(g, isTram ? nullptr : world);
      applyRoadMix(baseOpt, req.filters, mixCats);
    }
    TourSliceOptions sliceOpt;
    static_cast<TourOptions&>(sliceOpt) = std::move(baseOpt);
    sliceOpt.budgetMs = req.budgetPerDayMs;
    sliceOpt.seed = req.seed + static_cast<double>(d) * 37.0;

    // 3.2.0: Strictly monotonic progress band for route `d` — never jumps backwards even across retries!
    const int curRouteNum = static_cast<int>(plan.days.size()) + 1;
    const int remRoutesEst = std::max(1, estTotalRoutes - static_cast<int>(plan.days.size()));
    const double dayStartFrac = hiShare;
    const double dayEndFrac = std::min(0.95, dayStartFrac + (0.95 - dayStartFrac) / static_cast<double>(remRoutesEst));
    emitProg("routing", dayStartFrac, curRouteNum, estTotalRoutes, coveredFreshZone, totalZoneM, static_cast<int>(plan.days.size()));
    if (progress || req.detailedProgress) {
      double dayLocalHi = 0.0;
      sliceOpt.progress = [&](double s) {
        const double cs = std::clamp(s, 0.0, 1.0);
        if (cs <= dayLocalHi) return;
        dayLocalHi = cs;
        emitProg("routing", dayStartFrac + cs * (dayEndFrac - dayStartFrac),
                 curRouteNum, estTotalRoutes, coveredFreshZone, totalZoneM, static_cast<int>(plan.days.size()));
      };
    }

    int goalWayFixed = -1;
    if (!req.roundTrip) {
      const int nearSec = findNearestAllowedWay(g, secCx, secCz, sliceOpt.allow);
      if (nearSec >= 0) goalWayFixed = nearSec;
    }

    int usedStartWay = startWay;
    int usedGoalWay = startWay;
    std::optional<TourPlan> tp;
    const size_t candLimit = (d == 0) ? std::min<size_t>(depotCandidates.size(), 6) : 1;
    for (size_t ci = 0; ci < candLimit && (!tp || tp->ways.empty()); ++ci) {
      const int candBase = (ci == 0) ? startWay : depotCandidates[ci];
      const auto [primaryStart, fallbackStart] =
          req.roundTrip ? chooseDepotWays(candBase, secCx, secCz) : std::pair<int, int>{candBase, candBase ^ 1};

      // Build ordered (start, goal) attempts:
      // For round-trips, always try BOTH same-direction (through-street) AND opposite-direction (wayOut -> wayIn
      // for dead-ends / cul-de-sacs / courtyards) so starting from a home on a dead-end street always works!
      std::vector<std::pair<int, int>> attempts;
      auto pushPair = [&](int sW, int gW) {
        if (sW < 0 || static_cast<size_t>(sW) >= numWays || g.len[static_cast<size_t>(sW)] <= 0) return;
        if (gW < 0 || static_cast<size_t>(gW) >= numWays || g.len[static_cast<size_t>(gW)] <= 0) return;
        for (const auto& p : attempts) {
          if (p.first == sW && p.second == gW) return;
        }
        attempts.emplace_back(sW, gW);
      };
      if (req.roundTrip) {
        const std::array<std::pair<int, int>, 4> rtOrder = {{
            {primaryStart, primaryStart},
            {primaryStart, primaryStart ^ 1},
            {fallbackStart, fallbackStart},
            {fallbackStart, fallbackStart ^ 1},
        }};
        for (const auto& [sW, gW] : rtOrder) {
          if (sW >= 0 && gW >= 0 && static_cast<size_t>(sW) < numWays && static_cast<size_t>(gW) < numWays &&
              canReachZone[static_cast<size_t>(sW)] && reachedFromZone[static_cast<size_t>(gW)]) {
            pushPair(sW, gW);
          }
        }
        for (const auto& [sW, gW] : rtOrder) pushPair(sW, gW);
      } else {
        const int gW = goalWayFixed >= 0 ? goalWayFixed : primaryStart;
        pushPair(primaryStart, gW);
        pushPair(primaryStart, gW ^ 1);
        pushPair(fallbackStart, gW);
        pushPair(fallbackStart, gW ^ 1);
      }

      for (const auto& [sW, gW] : attempts) {
        usedStartWay = sW;
        usedGoalWay = gW;
        tp = co_await planTourInSlices(g, sW, gW, targetM, sliceOpt);
        if (tp && !tp->ways.empty()) {
          if (d == 0) {
            if (candBase != startWay) startWay = candBase;
            lockedGoalWay = gW;
          }
          break;
        }
      }
    }

    // Check how much fresh original zone distance `tp` actually added (excluding synthetic connector bridges);
    // if `planTourInSlices` stalled or left scattered reachable leftovers on finalSweep, invoke deterministic mop-up!
    auto measureAddedFresh = [&](const std::vector<int>& ws) -> double {
      double add = 0.0;
      std::unordered_set<size_t> localSeen;
      for (int w : ws) {
        const size_t e = static_cast<size_t>(w) >> 1;
        if (e < origNumEdges && inZone[e] && !cumulativeKnown[e] && localSeen.insert(e).second) {
          const size_t wr = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
          add += static_cast<double>(g.len[wr]);
        }
      }
      return add;
    };

    double addedZoneFreshM = (tp && !tp->ways.empty()) ? measureAddedFresh(tp->ways) : 0.0;
    const bool weakRegular = !finalSweep && remUncoveredM > 400.0 &&
                             addedZoneFreshM < std::min(remUncoveredM * 0.25, std::max(800.0, fixedDayBudgetM * 0.06));
    const bool weakFinal = finalSweep && remUncoveredM > 30.0 &&
                           addedZoneFreshM < std::min(remUncoveredM * 0.65, 6000.0);
    const bool tryMopUp = dynamicPetalBudget && remUncoveredM >= 5.0 &&
                          (addedZoneFreshM < 10.0 || weakFinal || weakRegular);
    if (tryMopUp) {
      std::vector<std::pair<size_t, size_t>> mopPairs;
      auto pushMopPair = [&](int sI, int gI) {
        if (sI < 0 || gI < 0 || static_cast<size_t>(sI) >= numWays || static_cast<size_t>(gI) >= numWays) return;
        if (g.len[static_cast<size_t>(sI)] <= 0.0f || g.len[static_cast<size_t>(gI)] <= 0.0f) return;
        const std::pair<size_t, size_t> pr{static_cast<size_t>(sI), static_cast<size_t>(gI)};
        if (std::find(mopPairs.begin(), mopPairs.end(), pr) == mopPairs.end()) mopPairs.push_back(pr);
      };
      const int prefG = lockedGoalWay >= 0 ? lockedGoalWay : usedGoalWay;
      pushMopPair(usedStartWay, prefG);
      pushMopPair(startWay, prefG);
      pushMopPair(startWay, startWay);
      pushMopPair(startWay, startWay ^ 1);
      pushMopPair(startWay ^ 1, startWay ^ 1);
      pushMopPair(startWay ^ 1, startWay);

      size_t bestMopS = static_cast<size_t>(usedStartWay);
      std::vector<int> bestMopWays;
      double bestMopAdded = 0.0;
      for (const auto& [sW, gW] : mopPairs) {
        const std::vector<double> homeDist = computeHomeDistances(g, mopDeInfo, gW, sW, req.filters.includeDeadEnds);
        if (sW >= homeDist.size() || !std::isfinite(homeDist[sW])) continue;
        std::vector<uint8_t> freshMask(numEdges, 0);
        std::vector<uint8_t> clusterMask(numEdges, 0);
        for (size_t e : zoneEdges) {
          if (!cumulativeKnown[e]) {
            freshMask[e] = 1;
            if (sectorMask[e] == 2) clusterMask[e] = 1;
          }
        }
        if (repairedGraph) {
          for (size_t bi = 0; bi < repairedGraph->bridgeTargetStubEdge.size(); ++bi) {
            const size_t be = origNumEdges + bi;
            if (be >= numEdges) continue;
            bool anyUnc = false;
            bool anyCl = false;
            if (bi < repairedGraph->bridgeComponentEdges.size() && !repairedGraph->bridgeComponentEdges[bi].empty()) {
              for (int rawSe : repairedGraph->bridgeComponentEdges[bi]) {
                const size_t se = static_cast<size_t>(rawSe);
                if (se < origNumEdges && inZone[se] && !cumulativeKnown[se]) {
                  anyUnc = true;
                  if (sectorMask[se] == 2) anyCl = true;
                }
              }
            } else {
              const size_t stubE = static_cast<size_t>(repairedGraph->bridgeTargetStubEdge[bi]);
              if (stubE < origNumEdges && inZone[stubE] && !cumulativeKnown[stubE]) {
                anyUnc = true;
                if (sectorMask[stubE] == 2) anyCl = true;
              }
            }
            if (anyUnc) {
              freshMask[be] = 1;
              if (anyCl) clusterMask[be] = 1;
            }
          }
        }
        const double mopBudget =
            std::max(targetM, std::min(fixedDayBudgetM, std::max(maxRemRoundTripM + remWeightedM * 1.5 + 2500.0, fixedDayBudgetM)));
        std::vector<int> candWays = buildMopUpWays(
            g, mopDeInfo, inZone, clusterMask, homeDist, sW, gW, mopBudget, req.filters.includeDeadEnds,
            std::move(freshMask), mopBboxMinX, mopBboxMaxX, mopBboxMinZ, mopBboxMaxZ);
        const double candAdded = measureAddedFresh(candWays);
        if (!candWays.empty() && candAdded > bestMopAdded) {
          bestMopAdded = candAdded;
          bestMopWays = std::move(candWays);
          bestMopS = sW;
          if (lockedGoalWay < 0) lockedGoalWay = static_cast<int>(gW);
          if (bestMopAdded >= 200.0 || bestMopAdded >= remUncoveredM * 0.5) break;
        }
      }
      if (!bestMopWays.empty() && bestMopAdded >= 5.0 && (addedZoneFreshM < 10.0 || bestMopAdded > addedZoneFreshM + 10.0)) {
        DayPlan mopDay = buildDayPlanMetrics(
            g, mopDeInfo, isTram ? nullptr : world, isTram ? nullptr : net, activeExtra,
            req.farGround, req.transport, req.bikeSafety, req.ebikeSpeedKmh, req.customSpeedKmh, req.ebikeBatteryWh,
            req.filters.includeDeadEnds, static_cast<int>(bestMopS), std::move(bestMopWays), cumulativeKnown,
            static_cast<int>(plan.days.size()),
            !req.scheduledDate.empty() ? addDaysIso(req.scheduledDate, static_cast<int>(plan.days.size())) : "");
        coveredFreshZone += bestMopAdded;
        plan.days.push_back(std::move(mopDay));
        dayStartWays.push_back(static_cast<int>(bestMopS));
        emitProg("mopup", dayEndFrac, static_cast<int>(plan.days.size()), estTotalRoutes,
                 coveredFreshZone, totalZoneM, static_cast<int>(plan.days.size()));
        continue;
      }
      if (addedZoneFreshM < 10.0) break;
    }

    if (!tp || tp->ways.empty()) {
      if (dynamicPetalBudget) break;
      continue;
    }
    if (dynamicPetalBudget && d > 0 && addedZoneFreshM < 5.0) break;

    // Count genuinely new unique city metres covered by this route & update cumulative mask so later routes avoid repeats!
    for (int w : tp->ways) {
      const size_t e = static_cast<size_t>(w) >> 1;
      if (e < numEdges && !cumulativeKnown[e]) {
        cumulativeKnown[e] = 1;
      }
    }
    coveredFreshZone += addedZoneFreshM;

    DayPlan day;
    day.dayIndex = static_cast<int>(plan.days.size());
    day.title = "Day " + std::to_string(day.dayIndex + 1);
    if (!req.scheduledDate.empty()) day.scheduledDate = addDaysIso(req.scheduledDate, day.dayIndex);
    day.ways = tp->ways;
    day.line = polylineForWays(g, isTram ? nullptr : world, isTram ? nullptr : net, usedStartWay, tp->ways, activeExtra);
    day.metres = tp->metres;
    day.fresh = tp->fresh;
    day.again = tp->again;
    day.uniqueStreets = tp->uniqueStreets;
    day.estSeconds = tp->estSeconds;
    day.riskScore = tp->riskScore;
    day.majorCrossings = tp->majorCrossings;
    day.turnaroundCount = tp->turnaroundCount;
    day.safeShare = computeSafeShare(g, isTram ? nullptr : world, tp->ways, req.bikeSafety);
    const ElevationBatteryStats eb = estimateElevationAndBattery(
        day.line, isTram ? nullptr : world, req.farGround, req.transport,
        req.ebikeSpeedKmh, req.customSpeedKmh, req.ebikeBatteryWh);
    day.climbM = eb.climbM;
    day.descentM = eb.descentM;
    day.maxGradePct = eb.maxGradePct;
    day.batteryWh = eb.batteryWh;
    day.batteryPct = eb.batteryPct;
    if (eb.climbM > 10.0) {
      const double hillSec = req.transport == "ebike" ? eb.climbM * 0.85 : (req.transport == "bicycle" ? eb.climbM * 2.5 : eb.climbM * 0.3);
      day.estSeconds += hillSec;
    }
    plan.days.push_back(std::move(day));
    dayStartWays.push_back(usedStartWay);
    emitProg("routing", dayEndFrac, static_cast<int>(plan.days.size()), estTotalRoutes,
             coveredFreshZone, totalZoneM, static_cast<int>(plan.days.size()));
  }

  if (plan.days.empty()) co_return std::nullopt;

  // 3.3.3 Phase 1: Weave any adjacent missed street connectors, parallel links, and branching dead-ends
  // directly into existing routes passing right past them (zero extra round-trip stems!).
  spliceMissedZoneEdgesIntoDays(
      g, mopDeInfo, isTram ? nullptr : world, isTram ? nullptr : net, activeExtra, req.farGround,
      inZone, zoneEdges, origNumEdges, known, cumulativeKnown, plan.days, dayStartWays, startWay, req.roundTrip,
      fixedDayBudgetM, req.transport, req.bikeSafety, req.ebikeSpeedKmh, req.customSpeedKmh,
      req.ebikeBatteryWh, req.filters.includeDeadEnds);

  // 3.3.3 Phase 2: Guaranteed Coverage Tail Sweeper — for dynamic round-trip campaigns (City 50 km),
  // explicitly pack any remaining strongly-reachable uncovered streets inside `fixedDayBudgetM` into
  // compact deterministic mop-up loops so zero reachable roads are left uncovered!
  if (dynamicPetalBudget && !plan.days.empty()) {
    size_t tailS = static_cast<size_t>(std::max(0, startWay));
    size_t tailG = static_cast<size_t>(lockedGoalWay >= 0 ? lockedGoalWay : startWay);
    std::vector<double> tailHome = computeHomeDistances(g, mopDeInfo, tailG, tailS, req.filters.includeDeadEnds);
    if (tailS >= tailHome.size() || !std::isfinite(tailHome[tailS])) {
      const std::array<std::pair<int, int>, 4> fallbacks = {{
          {startWay, startWay},
          {startWay, startWay ^ 1},
          {startWay ^ 1, startWay ^ 1},
          {startWay ^ 1, startWay},
      }};
      for (const auto& [fsW, fgW] : fallbacks) {
        if (fsW < 0 || fgW < 0 || static_cast<size_t>(fsW) >= numWays || static_cast<size_t>(fgW) >= numWays) continue;
        if (g.len[static_cast<size_t>(fsW)] <= 0.0f || g.len[static_cast<size_t>(fgW)] <= 0.0f) continue;
        std::vector<double> hTry = computeHomeDistances(g, mopDeInfo, static_cast<size_t>(fgW), static_cast<size_t>(fsW), req.filters.includeDeadEnds);
        if (static_cast<size_t>(fsW) < hTry.size() && std::isfinite(hTry[static_cast<size_t>(fsW)])) {
          tailS = static_cast<size_t>(fsW);
          tailG = static_cast<size_t>(fgW);
          tailHome = std::move(hTry);
          break;
        }
      }
    }
    if (tailS < tailHome.size() && std::isfinite(tailHome[tailS])) {
      const std::vector<double> tailFwd = computeForwardDistances(g, mopDeInfo, tailS, req.filters.includeDeadEnds);
      for (int tailIter = 0; tailIter < 24 && plan.days.size() < 72; ++tailIter) {
        std::vector<size_t> remReach;
        for (size_t e : zoneEdges) {
          if (cumulativeKnown[e]) continue;
          const size_t w0 = e * 2, w1 = w0 + 1;
          const bool ok0 = w0 < tailFwd.size() && std::isfinite(tailFwd[w0]) && std::isfinite(tailHome[w0]) &&
                           (tailFwd[w0] + tailHome[w0] <= fixedDayBudgetM);
          const bool ok1 = w1 < tailFwd.size() && std::isfinite(tailFwd[w1]) && std::isfinite(tailHome[w1]) &&
                           (tailFwd[w1] + tailHome[w1] <= fixedDayBudgetM);
          if (ok0 || ok1) remReach.push_back(e);
        }
        if (remReach.empty()) break;

        // Cluster remaining reachable edges around the farthest uncovered street for compact round-trip sweeping.
        size_t farE = remReach.front();
        double farD2 = -1.0;
        double farX = req.start.x, farZ = req.start.z;
        for (size_t e : remReach) {
          double mx = 0.0, mz = 0.0;
          if (edgeMidpoint(g, e, mx, mz)) {
            const double d2 = (mx - req.start.x) * (mx - req.start.x) + (mz - req.start.z) * (mz - req.start.z);
            if (d2 > farD2) {
              farD2 = d2;
              farE = e;
              farX = mx;
              farZ = mz;
            }
          }
        }
        (void)farE;
        std::sort(remReach.begin(), remReach.end(), [&](size_t a, size_t b) {
          double ax = farX, az = farZ, bx = farX, bz = farZ;
          edgeMidpoint(g, a, ax, az);
          edgeMidpoint(g, b, bx, bz);
          return ((ax - farX) * (ax - farX) + (az - farZ) * (az - farZ)) <
                 ((bx - farX) * (bx - farX) + (bz - farZ) * (bz - farZ));
        });

        std::vector<uint8_t> freshMask(numEdges, 0);
        std::vector<uint8_t> clMask(numEdges, 0);
        for (size_t e : zoneEdges) {
          if (!cumulativeKnown[e]) freshMask[e] = 1;
        }
        double accCl = 0.0;
        for (size_t e : remReach) {
          clMask[e] = 1;
          const size_t wr = g.len[e * 2] > 0.0f ? e * 2 : e * 2 + 1;
          accCl += static_cast<double>(g.len[wr]) * ((req.filters.includeDeadEnds && mopDeInfo.deadEndEdge[e]) ? 2.1 : 1.3);
          if (accCl >= fixedDayBudgetM * 0.65) break;
        }
        if (repairedGraph) {
          for (size_t bi = 0; bi < repairedGraph->bridgeTargetStubEdge.size(); ++bi) {
            const size_t be = origNumEdges + bi;
            if (be >= numEdges) continue;
            bool anyUnc = false, anyCl = false;
            if (bi < repairedGraph->bridgeComponentEdges.size() && !repairedGraph->bridgeComponentEdges[bi].empty()) {
              for (int rawSe : repairedGraph->bridgeComponentEdges[bi]) {
                const size_t se = static_cast<size_t>(rawSe);
                if (se < origNumEdges && inZone[se] && !cumulativeKnown[se]) {
                  anyUnc = true;
                  if (clMask[se]) anyCl = true;
                }
              }
            } else {
              const size_t stubE = static_cast<size_t>(repairedGraph->bridgeTargetStubEdge[bi]);
              if (stubE < origNumEdges && inZone[stubE] && !cumulativeKnown[stubE]) {
                anyUnc = true;
                if (clMask[stubE]) anyCl = true;
              }
            }
            if (anyUnc) {
              freshMask[be] = 1;
              if (anyCl) clMask[be] = 1;
            }
          }
        }

        std::vector<int> tailWays = buildMopUpWays(
            g, mopDeInfo, inZone, clMask, tailHome, tailS, tailG, fixedDayBudgetM, req.filters.includeDeadEnds,
            std::move(freshMask), mopBboxMinX, mopBboxMaxX, mopBboxMinZ, mopBboxMaxZ);
        double tailAdded = 0.0;
        {
          std::unordered_set<size_t> seenTail;
          for (int w : tailWays) {
            const size_t e = static_cast<size_t>(w) >> 1;
            if (e < origNumEdges && inZone[e] && !cumulativeKnown[e] && seenTail.insert(e).second) {
              const size_t wr = g.len[e * 2] > 0.0f ? e * 2 : e * 2 + 1;
              tailAdded += static_cast<double>(g.len[wr]);
            }
          }
        }
        if (tailWays.empty() || tailAdded < 1.0) break;

        DayPlan tailDay = buildDayPlanMetrics(
            g, mopDeInfo, isTram ? nullptr : world, isTram ? nullptr : net, activeExtra,
            req.farGround, req.transport, req.bikeSafety, req.ebikeSpeedKmh, req.customSpeedKmh, req.ebikeBatteryWh,
            req.filters.includeDeadEnds, static_cast<int>(tailS), std::move(tailWays), cumulativeKnown,
            static_cast<int>(plan.days.size()),
            !req.scheduledDate.empty() ? addDaysIso(req.scheduledDate, static_cast<int>(plan.days.size())) : "");
        coveredFreshZone += tailAdded;
        plan.days.push_back(std::move(tailDay));
        emitProg("mopup", std::min(0.99, hiShare + 0.01), static_cast<int>(plan.days.size()),
                 static_cast<int>(plan.days.size()), coveredFreshZone, totalZoneM, static_cast<int>(plan.days.size()));
        co_await plat::sleep(0);
      }
    }
  }

  // Recompute exact covered zone metres from `cumulativeKnown` so splicing & mop-up totals stay 100% consistent.
  coveredFreshZone = 0.0;
  for (size_t e = 0; e < origNumEdges; ++e) {
    if (!inZone[e] || !cumulativeKnown[e]) continue;
    const size_t wr = g.len[e * 2] > 0.0f ? e * 2 : e * 2 + 1;
    coveredFreshZone += static_cast<double>(g.len[wr]);
  }

  plan.kind = plan.days.size() > 1 ? "multiday" : "tour";
  plan.coveredZoneM = std::min(totalZoneM, coveredFreshZone);
  emitProg("done", 1.0, static_cast<int>(plan.days.size()), static_cast<int>(plan.days.size()),
           plan.coveredZoneM, totalZoneM, static_cast<int>(plan.days.size()));
  co_return plan;
}

Task<std::optional<SavedPlan>> togglePlanDeadEndsFast(
    const SavedPlan& basePlan,
    bool includeDeadEnds,
    const RouteGraph& gIn,
    const World* world,
    const NetData* net,
    const std::vector<std::vector<float>>* tramTracks,
    const PlannerSettings& settings,
    const FarGround* farGround,
    const OsmAugmentedGraph* extraPaths,
    std::function<void(const PlanProgressInfo&)> progress) {
  if (basePlan.days.empty()) co_return std::nullopt;
  RouteGraph tramG;
  const bool isTram = basePlan.transport == "tram" && tramTracks && !tramTracks->empty();
  if (isTram) tramG = buildTramRouteGraph(*tramTracks);

  const ZoneFilters targetFilters = [&]() {
    ZoneFilters f = basePlan.filters;
    f.includeDeadEnds = includeDeadEnds;
    return f;
  }();

  const bool hasZone = basePlan.zone && basePlan.zone->valid();
  std::optional<RepairedPlannerGraph> repairedGraph;
  if (!isTram && hasZone) {
    repairedGraph = preparePlannerGraph(gIn, world, net, extraPaths, *basePlan.zone, targetFilters, basePlan.transport);
  }
  const RouteGraph& g = isTram ? tramG : (repairedGraph ? repairedGraph->aug.graph : gIn);
  const OsmAugmentedGraph* activeExtra = isTram ? nullptr : (repairedGraph ? &repairedGraph->aug : extraPaths);
  const size_t numWays = static_cast<size_t>(std::max(0, g.n));
  const size_t numEdges = numWays >> 1;
  const size_t origNumEdges = repairedGraph ? static_cast<size_t>(repairedGraph->bridgeEdgeStart) : numEdges;
  if (numEdges == 0) co_return std::nullopt;

  double hiShare = 0.0;
  auto emitProg = [&](double rawShare, int curR, int estR, double covM, double totM, int doneR) {
    if (!progress) return;
    const double s = std::clamp(rawShare, 0.0, 1.0);
    if (s > hiShare) hiShare = s;
    PlanProgressInfo info;
    info.stage = "deadends";
    info.share = hiShare;
    info.currentRoute = curR;
    info.estimatedRoutes = std::max(curR, estR);
    info.coveredM = std::min(totM, std::max(0.0, covM));
    info.totalM = std::max(0.0, totM);
    info.completedRoutes = doneR;
    progress(info);
  };

  // Build eligible zone mask (if zone is present; otherwise allow all edges in g).
  std::vector<uint8_t> geomInZone(numEdges, 0);
  std::vector<uint8_t> inZone(numEdges, 0);
  double totalZoneM = 0.0;
  for (size_t e = 0; e < origNumEdges; ++e) {
    if (hasZone) {
      double mx = 0.0, mz = 0.0;
      if (!edgeMidpoint(g, e, mx, mz) || !zoneContains(*basePlan.zone, mx, mz)) continue;
    }
    geomInZone[e] = 1;
    const size_t w0 = e * 2, w1 = w0 + 1;
    if (!wayEligibleFor(g, isTram ? nullptr : world, w0, targetFilters, basePlan.transport) &&
        !wayEligibleFor(g, isTram ? nullptr : world, w1, targetFilters, basePlan.transport))
      continue;
    inZone[e] = 1;
    totalZoneM += static_cast<double>(g.len[w0] > 0 ? g.len[w0] : g.len[w1]);
  }
  if (repairedGraph) {
    for (size_t bi = 0; bi < repairedGraph->bridgeTargetStubEdge.size(); ++bi) {
      const size_t be = origNumEdges + bi;
      const size_t stubE = static_cast<size_t>(repairedGraph->bridgeTargetStubEdge[bi]);
      if (be < numEdges && stubE < origNumEdges && inZone[stubE]) inZone[be] = 1;
    }
  }
  if (totalZoneM < 1.0) totalZoneM = std::max(1.0, basePlan.totalZoneM);

  const auto basicAllow = [&](int w) -> bool {
    const size_t wu = static_cast<size_t>(w);
    if (wu >= g.len.size() || g.len[wu] <= 0) return false;
    if (isTram) return true;
    const size_t e = wu >> 1;
    if (e >= origNumEdges) return true;
    if (geomInZone[e]) return wayEligibleFor(g, world, wu, targetFilters, basePlan.transport);
    if (wayEligibleFor(g, world, wu, targetFilters, basePlan.transport)) return true;
    const bool isMotor = (basePlan.transport == "car" || basePlan.transport == "motorcycle" || basePlan.transport == "bus");
    const uint8_t wNo = (!g.no.empty() && wu < g.no.size()) ? g.no[wu] : 0;
    const bool noAll = (wNo & NO_ALL) != 0;
    const bool bikeOkNoEntry =
        !isMotor && targetFilters.includeMotorRestrictedForBike && g.cls[wu] > TRUNK_LINK &&
        ((basePlan.transport == "foot") ? ((wNo & NO_PEDESTRIAN) == 0) : ((wNo & NO_BICYCLE) == 0));
    return (((g.kind[wu] & RG_NO_ENTRY) == 0) || bikeOkNoEntry) && !noAll &&
           (isMotor ? (targetFilters.includeMotorway || g.cls[wu] > MOTORWAY_LINK) : g.cls[wu] > TRUNK_LINK);
  };
  const DeadEndGraphInfo deInfo = analyzeDeadEndGraph(g, basicAllow);

  const int fallbackStartW = findNearestAllowedWay(g, basePlan.start.x, basePlan.start.z, [&](int w) {
    return (static_cast<size_t>(w) >> 1) < origNumEdges && basicAllow(w);
  });
  if (fallbackStartW < 0) co_return std::nullopt;

  auto resolveDayStartGoal = [&](const DayPlan& dp) -> std::pair<size_t, size_t> {
    size_t gW = static_cast<size_t>(fallbackStartW);
    if (!dp.ways.empty() && dp.ways.back() >= 0 && static_cast<size_t>(dp.ways.back()) < numWays) {
      gW = static_cast<size_t>(dp.ways.back());
    }
    size_t sW = gW;
    if (basePlan.roundTrip && !dp.ways.empty() && dp.ways.front() >= 0 && static_cast<size_t>(dp.ways.front()) < numWays) {
      const size_t firstW = static_cast<size_t>(dp.ways.front());
      // Find valid predecessor of firstW that matches gW or gW^1 (shared depot!)
      if (deInfo.turnAcross(g, gW, firstW, true) >= 0.0) {
        sW = gW;
      } else if ((gW ^ 1) < numWays && deInfo.turnAcross(g, gW ^ 1, firstW, true) >= 0.0) {
        sW = gW ^ 1;
      } else {
        sW = static_cast<size_t>(fallbackStartW);
      }
    }
    return {sW, gW};
  };

  SavedPlan out = basePlan;
  out.id = makePlanId();
  out.createdIso = nowIsoUtc();
  out.filters.includeDeadEnds = includeDeadEnds;
  out.days.clear();
  out.totalZoneM = totalZoneM;

  std::vector<uint8_t> cumulativeKnown(numEdges, 0);
  double coveredZoneM = 0.0;
  const int nBase = static_cast<int>(basePlan.days.size());
  emitProg(0.08, 1, nBase, 0.0, totalZoneM, 0);

  if (!includeDeadEnds) {
    // --- Fast ON -> OFF: strip matched dead-end excursions [w_in .. w_in^1] & repair junctions without U-turns ---
    const auto [refStart, refGoal] = resolveDayStartGoal(basePlan.days.front());
    const std::vector<double> homeNoDead = computeHomeDistances(g, deInfo, refGoal, refStart, false);

    for (size_t di = 0; di < basePlan.days.size(); ++di) {
      const DayPlan& src = basePlan.days[di];
      if (src.ways.empty()) continue;
      const auto [sW, gW] = resolveDayStartGoal(src);
      std::vector<double> altHome;
      if (gW != refGoal) altHome = computeHomeDistances(g, deInfo, gW, sW, false);
      const std::vector<double>& homeUse = (gW == refGoal) ? homeNoDead : altHome;

      // Pass 1: Strip outermost balanced peeled dead-end excursions [w_in .. w_in^1].
      std::vector<int> cleaned;
      cleaned.reserve(src.ways.size());
      for (size_t i = 0; i < src.ways.size();) {
        const size_t wi = static_cast<size_t>(src.ways[i]);
        if (wi < numWays && deInfo.peeledWay[wi]) {
          size_t matchJ = std::numeric_limits<size_t>::max();
          for (size_t j = i + 1; j < src.ways.size(); ++j) {
            const size_t wj = static_cast<size_t>(src.ways[j]);
            if (wj == (wi ^ 1)) {
              matchJ = j;
              break;
            }
            if (wj >= numWays || !deInfo.deadEndEdge[wj >> 1]) break;
          }
          if (matchJ != std::numeric_limits<size_t>::max()) {
            i = matchJ + 1;
            continue;
          }
        }
        cleaned.push_back(src.ways[i]);
        ++i;
      }

      // Pass 2: Verify every transition without U-turns; splice short non-U-turn repairs if needed.
      std::vector<int> repaired;
      repaired.reserve(cleaned.size());
      size_t prevW = sW;
      for (int rawW : cleaned) {
        const size_t wi = static_cast<size_t>(rawW);
        if (wi >= numWays || !deInfo.ok[wi]) continue;
        if (deInfo.peeledWay[wi] && deInfo.isTip[wi]) continue;
        if (deInfo.turnAcross(g, prevW, wi, false) >= 0.0) {
          repaired.push_back(rawW);
          prevW = wi;
        } else {
          const auto br = shortestWayPathBounded(g, deInfo, prevW, wi, false, false, 6000.0);
          if (br) {
            for (int bw : *br) repaired.push_back(bw);
            prevW = wi;
          }
        }
      }
      // Close cleanly back to gW via monotonic non-U-turn home descent.
      if (!repaired.empty() && static_cast<size_t>(repaired.back()) != gW) {
        size_t cur = static_cast<size_t>(repaired.back());
        for (int guard = 0; guard < 10000 && cur != gW; ++guard) {
          size_t bestV = std::numeric_limits<size_t>::max();
          double bestD = std::numeric_limits<double>::infinity();
          for (uint32_t k = g.first[cur]; k < g.first[cur + 1]; ++k) {
            if (g.turn[k] == TURN_UTURN) continue;
            const size_t v = g.to[k];
            if (v >= numWays || (!deInfo.ok[v] && v != gW) || !std::isfinite(homeUse[v])) continue;
            const double d = static_cast<double>(g.across[k]) + static_cast<double>(g.len[v]) + homeUse[v];
            if (d < bestD) {
              bestD = d;
              bestV = v;
            }
          }
          if (bestV == std::numeric_limits<size_t>::max()) break;
          repaired.push_back(static_cast<int>(bestV));
          cur = bestV;
        }
      }

      // Skip routes that now contribute < 10 m of fresh non-dead-end zone streets.
      double freshCore = 0.0;
      std::unordered_set<size_t> localSeen;
      for (int w : repaired) {
        const size_t e = static_cast<size_t>(w) >> 1;
        if (e < origNumEdges && inZone[e] && !deInfo.deadEndEdge[e] && !cumulativeKnown[e] && localSeen.insert(e).second) {
          const size_t wr = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
          freshCore += static_cast<double>(g.len[wr]);
        }
      }
      if (!repaired.empty() && (freshCore >= 10.0 || out.days.empty())) {
        std::vector<uint8_t> beforeKnown = cumulativeKnown;
        DayPlan dp = buildDayPlanMetrics(
            g, deInfo, isTram ? nullptr : world, isTram ? nullptr : net, activeExtra,
            farGround, basePlan.transport, basePlan.bikeSafety, settings.ebikeSpeedKmh, settings.customSpeedKmh,
            settings.ebikeBatteryWh, false, static_cast<int>(sW), std::move(repaired), cumulativeKnown,
            static_cast<int>(out.days.size()), src.scheduledDate);
        for (size_t e = 0; e < origNumEdges; ++e) {
          if (cumulativeKnown[e] && !beforeKnown[e] && inZone[e]) {
            const size_t wr = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
            coveredZoneM += static_cast<double>(g.len[wr]);
          }
        }
        out.days.push_back(std::move(dp));
      }
      emitProg(0.10 + 0.88 * (static_cast<double>(di + 1) / static_cast<double>(std::max(1, nBase))),
               static_cast<int>(di + 1), nBase, coveredZoneM, totalZoneM, static_cast<int>(out.days.size()));
      if ((di & 3u) == 3u) co_await plat::sleep(0);
    }
  } else {
    // --- Fast OFF -> ON: Eulerian-DFS splice dead-end trees into existing routes + compact overflow routes ---
    std::vector<uint8_t> freshDead(numEdges, 0);
    for (size_t e = 0; e < numEdges; ++e) {
      if (inZone[e] && deInfo.deadEndEdge[e]) freshDead[e] = 1;
    }
    // Clear any dead-end edges already traversed by basePlan
    for (const DayPlan& dp : basePlan.days) {
      for (int w : dp.ways) {
        const size_t e = static_cast<size_t>(w) >> 1;
        if (e < numEdges) freshDead[e] = 0;
      }
    }

    const double baseBudgetM =
        (settings.splitMode == "kmPerDay" && settings.targetKmPerDay > 0.5)
            ? settings.targetKmPerDay * 1000.0
            : (settings.splitMode == "hoursPerDay" && settings.targetHoursPerDay > 0.1)
                  ? durationHoursToTargetMetres(settings.targetHoursPerDay, basePlan.transport, settings.ebikeSpeedKmh, settings.customSpeedKmh)
                  : std::max(15000.0, basePlan.days.front().metres);
    const double flexBudgetM = baseBudgetM * 1.08;

    std::vector<int> spurSeq;
    std::vector<size_t> newlyCov;
    for (size_t di = 0; di < basePlan.days.size(); ++di) {
      const DayPlan& src = basePlan.days[di];
      if (src.ways.empty()) continue;
      const auto [sW, gW] = resolveDayStartGoal(src);
      (void)gW;
      double slack = std::max(0.0, flexBudgetM - src.metres);
      std::vector<int> aug;
      aug.reserve(src.ways.size() + 64);
      size_t prevW = sW;

      for (int rawNext : src.ways) {
        const size_t nxtW = static_cast<size_t>(rawNext);
        const double dirAc = deInfo.turnAcross(g, prevW, nxtW, true);
        if (dirAc >= 0.0 && slack >= 10.0) {
          for (int iter = 0; iter < 8 && slack >= 10.0; ++iter) {
            size_t cand = std::numeric_limits<size_t>::max();
            for (uint32_t k = g.first[prevW]; k < g.first[prevW + 1]; ++k) {
              if (g.turn[k] == TURN_UTURN) continue;
              const size_t dv = g.to[k];
              if (dv >= numWays || !deInfo.ok[dv] || !deInfo.ok[dv ^ 1]) continue;
              const size_t de = dv >> 1;
              if (!deInfo.peeledWay[dv]) continue;
              if (!freshDead[de] && !deadEndSubtreeHasFresh(g, deInfo, inZone, freshDead, dv, 4)) continue;
              if (deInfo.turnAcross(g, dv ^ 1, nxtW, false) < 0.0) continue;
              cand = dv;
              break;
            }
            if (cand == std::numeric_limits<size_t>::max()) break;
            const double outAc = deInfo.turnAcross(g, cand ^ 1, nxtW, false);
            const double maxAvail = slack + dirAc - outAc;
            double treeLen = 0.0;
            if (maxAvail < 8.0 || !sweepDeadEndTreeFast(g, deInfo, inZone, prevW, cand, freshDead, maxAvail, spurSeq, treeLen, &newlyCov)) break;
            const double delta = treeLen + outAc - dirAc;
            if (delta > slack + 1e-3 || spurSeq.empty()) {
              for (size_t e : newlyCov) freshDead[e] = 1;
              break;
            }
            for (int sw : spurSeq) aug.push_back(sw);
            prevW = static_cast<size_t>(spurSeq.back());
            slack = std::max(0.0, slack - std::max(0.0, delta));
          }
        }
        aug.push_back(rawNext);
        prevW = nxtW;
      }

      std::vector<uint8_t> beforeKnown = cumulativeKnown;
      DayPlan dp = buildDayPlanMetrics(
          g, deInfo, isTram ? nullptr : world, isTram ? nullptr : net, activeExtra,
          farGround, basePlan.transport, basePlan.bikeSafety, settings.ebikeSpeedKmh, settings.customSpeedKmh,
          settings.ebikeBatteryWh, true, static_cast<int>(sW), std::move(aug), cumulativeKnown,
          static_cast<int>(out.days.size()), src.scheduledDate);
      for (size_t e = 0; e < origNumEdges; ++e) {
        if (cumulativeKnown[e] && !beforeKnown[e] && inZone[e]) {
          const size_t wr = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
          coveredZoneM += static_cast<double>(g.len[wr]);
        }
      }
      out.days.push_back(std::move(dp));
      emitProg(0.10 + 0.60 * (static_cast<double>(di + 1) / static_cast<double>(std::max(1, nBase))),
               static_cast<int>(di + 1), nBase + 1, coveredZoneM, totalZoneM, static_cast<int>(out.days.size()));
      if ((di & 3u) == 3u) co_await plat::sleep(0);
    }

    // Pass 2: Pack any remaining overflow dead-end trees into compact angular-clustered extra routes!
    double ovMinX = -1e18, ovMaxX = 1e18, ovMinZ = -1e18, ovMaxZ = 1e18;
    if (hasZone) {
      zoneBounds(*basePlan.zone, ovMinX, ovMaxX, ovMinZ, ovMaxZ);
      ovMinX = std::min(ovMinX, basePlan.start.x);
      ovMaxX = std::max(ovMaxX, basePlan.start.x);
      ovMinZ = std::min(ovMinZ, basePlan.start.z);
      ovMaxZ = std::max(ovMaxZ, basePlan.start.z);
      const double ovPad = std::max(2000.0, 0.35 * std::hypot(ovMaxX - ovMinX, ovMaxZ - ovMinZ));
      ovMinX -= ovPad;
      ovMaxX += ovPad;
      ovMinZ -= ovPad;
      ovMaxZ += ovPad;
    }
    const auto [ovStart, ovGoal] = resolveDayStartGoal(basePlan.days.front());
    const std::vector<double> homeOn = computeHomeDistances(g, deInfo, ovGoal, ovStart, true);
    if (ovStart < homeOn.size() && std::isfinite(homeOn[ovStart])) {
      for (int ov = 0; ov < 24; ++ov) {
        std::vector<size_t> remDead;
        for (size_t e = 0; e < origNumEdges; ++e) {
          if (freshDead[e] && !cumulativeKnown[e] && inZone[e]) remDead.push_back(e);
        }
        if (remDead.empty()) break;
        const std::vector<size_t> radDead = orderEdgesRadially(g, remDead, basePlan.start.x, basePlan.start.z);
        double seedX = basePlan.start.x, seedZ = basePlan.start.z;
        edgeMidpoint(g, radDead.front(), seedX, seedZ);
        std::sort(remDead.begin(), remDead.end(), [&](size_t a, size_t b) {
          double ax = seedX, az = seedZ, bx = seedX, bz = seedZ;
          edgeMidpoint(g, a, ax, az);
          edgeMidpoint(g, b, bx, bz);
          return ((ax - seedX) * (ax - seedX) + (az - seedZ) * (az - seedZ)) <
                 ((bx - seedX) * (bx - seedX) + (bz - seedZ) * (bz - seedZ));
        });
        std::vector<uint8_t> clMask(numEdges, 0);
        double acc = 0.0;
        for (size_t e : remDead) {
          const size_t w = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
          clMask[e] = 1;
          acc += static_cast<double>(g.len[w]) * 2.2;
          if (acc >= baseBudgetM * 0.65) break;
        }
        if (repairedGraph) {
          for (size_t bi = 0; bi < repairedGraph->bridgeTargetStubEdge.size(); ++bi) {
            const size_t be = origNumEdges + bi;
            const size_t stubE = static_cast<size_t>(repairedGraph->bridgeTargetStubEdge[bi]);
            if (be < numEdges && stubE < origNumEdges && clMask[stubE]) clMask[be] = 1;
          }
        }
        std::vector<int> ovWays = buildMopUpWays(
            g, deInfo, inZone, clMask, homeOn, ovStart, ovGoal, baseBudgetM, true, freshDead,
            ovMinX, ovMaxX, ovMinZ, ovMaxZ);
        bool addedAny = false;
        for (int w : ovWays) {
          const size_t e = static_cast<size_t>(w) >> 1;
          if (e < numEdges && freshDead[e]) {
            freshDead[e] = 0;
            if (e < origNumEdges) addedAny = true;
          }
        }
        if (!addedAny || ovWays.empty()) break;
        std::vector<uint8_t> beforeKnown = cumulativeKnown;
        DayPlan dp = buildDayPlanMetrics(
            g, deInfo, isTram ? nullptr : world, isTram ? nullptr : net, activeExtra,
            farGround, basePlan.transport, basePlan.bikeSafety, settings.ebikeSpeedKmh, settings.customSpeedKmh,
            settings.ebikeBatteryWh, true, static_cast<int>(ovStart), std::move(ovWays), cumulativeKnown,
            static_cast<int>(out.days.size()),
            !basePlan.scheduledDate.empty() ? addDaysIso(basePlan.scheduledDate, static_cast<int>(out.days.size())) : "");
        for (size_t e = 0; e < origNumEdges; ++e) {
          if (cumulativeKnown[e] && !beforeKnown[e] && inZone[e]) {
            const size_t wr = g.len[e * 2] > 0 ? e * 2 : e * 2 + 1;
            coveredZoneM += static_cast<double>(g.len[wr]);
          }
        }
        out.days.push_back(std::move(dp));
        emitProg(std::min(0.98, 0.72 + 0.04 * static_cast<double>(ov + 1)),
                 static_cast<int>(out.days.size()), static_cast<int>(out.days.size()) + 1,
                 coveredZoneM, totalZoneM, static_cast<int>(out.days.size()));
        co_await plat::sleep(0);
      }
    }
  }

  if (out.days.empty()) co_return std::nullopt;
  out.kind = out.days.size() > 1 ? "multiday" : "tour";
  out.coveredZoneM = std::min(totalZoneM, coveredZoneM);
  emitProg(1.0, static_cast<int>(out.days.size()), static_cast<int>(out.days.size()),
           out.coveredZoneM, totalZoneM, static_cast<int>(out.days.size()));
  co_return out;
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
      if (!d.actualLine.empty()) markEdgesNearLine(g, d.actualLine, 18.0, known, orig.filters.strictEdgeOverlapMatch);
    }
  }
  if (!actualTrackLine.empty()) markEdgesNearLine(g, actualTrackLine, 18.0, known, orig.filters.strictEdgeOverlapMatch);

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
  const PlannerSettings pcfg = loadPlannerSettings();
  TourOptions baseOpt = buildTransportTourOptions(
      g, isTram ? nullptr : world, orig.filters, orig.transport, orig.bikeSafety, "strict", &known, nullptr,
      pcfg.ebikeSpeedKmh, pcfg.customSpeedKmh, pcfg.rideProfile, pcfg.hillMode, &pcfg.avoidAreas, nullptr, 1.0, &pcfg.avoidRoads);
  std::vector<int> startCands = findNearestCandidateWays(g, fromSpot.x, fromSpot.z, baseOpt.allow, 6);
  if (startCands.empty()) startCands = findNearestCandidateWays(g, fromSpot.x, fromSpot.z, nullptr, 6);
  if (startCands.empty()) co_return std::nullopt;
  std::vector<int> goalCands;
  if (orig.roundTrip) {
    goalCands = findNearestCandidateWays(g, orig.start.x, orig.start.z, baseOpt.allow, 6);
    if (goalCands.empty()) goalCands = findNearestCandidateWays(g, orig.start.x, orig.start.z, nullptr, 6);
  } else if (!curDay.ways.empty()) {
    goalCands.push_back(curDay.ways.back());
  } else {
    goalCands = startCands;
  }
  if (goalCands.empty()) co_return std::nullopt;

  const double remainingM = std::max(800.0, curDay.metres * 0.8);
  TourSliceOptions sliceOpt;
  static_cast<TourOptions&>(sliceOpt) = std::move(baseOpt);
  sliceOpt.budgetMs = 300.0;
  sliceOpt.progress = progress;
  int usedStartW = startCands[0];
  std::optional<TourPlan> tp;
  for (size_t si = 0; si < std::min<size_t>(startCands.size(), 4) && (!tp || tp->ways.empty()); ++si) {
    const int sBase = startCands[si];
    const int gBase = goalCands[std::min(si, goalCands.size() - 1)];
    for (int sW : {sBase, sBase ^ 1}) {
      if (sW < 0 || sW >= g.n || g.len[static_cast<size_t>(sW)] <= 0) continue;
      for (int gW : {gBase, gBase ^ 1}) {
        if (gW < 0 || gW >= g.n || g.len[static_cast<size_t>(gW)] <= 0) continue;
        usedStartW = sW;
        tp = co_await planTourInSlices(g, sW, gW, remainingM, sliceOpt);
        if (tp && !tp->ways.empty()) break;
      }
      if (tp && !tp->ways.empty()) break;
    }
  }
  if (!tp || tp->ways.empty()) co_return std::nullopt;

  DayPlan nd = curDay;
  nd.ways = tp->ways;
  nd.line = polylineForWays(g, isTram ? nullptr : world, isTram ? nullptr : net, usedStartW, tp->ways);
  nd.metres = tp->metres;
  nd.fresh = tp->fresh;
  nd.again = tp->again;
  nd.uniqueStreets = tp->uniqueStreets;
  nd.estSeconds = tp->estSeconds;
  nd.riskScore = tp->riskScore;
  nd.majorCrossings = tp->majorCrossings;
  nd.turnaroundCount = tp->turnaroundCount;
  nd.safeShare = computeSafeShare(g, isTram ? nullptr : world, tp->ways, orig.bikeSafety);
  nd.actualLine = actualTrackLine;
  updated.days[static_cast<size_t>(clampedIdx)] = std::move(nd);
  if (progress) progress(1.0);
  co_return updated;
}

Task<std::optional<HomeRouteResult>> planRouteHome(
    const RouteGraph& origG,
    const World* world,
    const NetData* net,
    const std::vector<std::vector<float>>* tramTracks,
    HomeRouteRequest req) {
  RouteGraph tramG;
  const bool isTram = (req.transport == "tram");
  if (isTram && tramTracks) tramG = buildTramRouteGraph(*tramTracks);
  const RouteGraph& g = isTram ? tramG : origG;
  const size_t numWays = static_cast<size_t>(std::max(0, g.n));
  const size_t numEdges = numWays >> 1;
  if (numEdges == 0) co_return std::nullopt;

  std::vector<uint8_t> known = req.knownEdges;
  if (known.size() < numEdges) known.resize(numEdges, 0);
  if (req.actualTrackLine.size() >= 4) {
    markEdgesNearLine(g, req.actualTrackLine, 16.0, known, req.filters.strictEdgeOverlapMatch);
  }

  // Build transport- and safety-aware routing options (reuses full Cyclist Safety Mode weights).
  TourOptions opt = buildTransportTourOptions(
      g, isTram ? nullptr : world, req.filters, req.transport, req.bikeSafety, "strict", &known, nullptr,
      req.ebikeSpeedKmh, req.customSpeedKmh, req.rideProfile, req.hillMode, &req.avoidAreas, req.farGround, 1.0, &req.avoidRoads);

  auto findBestCandidatesNear = [&](double x, double z) -> std::vector<int> {
    std::vector<int> cands = findNearestCandidateWays(g, x, z, opt.allow, 8);
    std::vector<int> extra = findNearestCandidateWays(g, x, z, nullptr, 8);
    for (int w : extra) {
      if (std::find(cands.begin(), cands.end(), w) == cands.end()) cands.push_back(w);
      if (cands.size() >= 10) break;
    }
    return cands;
  };
  const std::vector<int> startCands = findBestCandidatesNear(req.from.x, req.from.z);
  const std::vector<int> goalCands = findBestCandidatesNear(req.home.x, req.home.z);
  if (startCands.empty() || goalCands.empty()) co_return std::nullopt;

  const double nomSpd = nominalSpeedMs(req.transport, req.ebikeSpeedKmh, req.customSpeedKmh);
  const double refSpeed = nomSpd > 0.0 ? nomSpd : 11.5;
  const std::string prio = (req.homeCfg.priority == "fastest" || req.homeCfg.priority == "shortest" ||
                            req.homeCfg.priority == "balanced" || req.homeCfg.priority == "unique")
                               ? req.homeCfg.priority
                               : std::string("balanced");
  const double safetyScale = std::clamp(req.homeCfg.safetyWeight, 0.0, 10.0) / 8.0;
  const double maxDetour = std::clamp(req.homeCfg.maxDetourFactor, 1.05, 2.0);

  struct SolvedPath {
    int startWay = -1;
    std::vector<int> ways;
    double metres = 0;
    double secs = 0;
    double fresh = 0;
    double again = 0;
    double risk = 0;
    int majorCrossings = 0;
  };

  auto waySecs = [&](int w) -> double {
    const double lv = static_cast<double>(g.len[static_cast<size_t>(w)]);
    if (nomSpd > 0.0) return lv / nomSpd;
    const double s = static_cast<double>(g.secs[static_cast<size_t>(w)]);
    return s > 0.0 ? s : (lv / 11.5);
  };

  auto runDijkstra = [&](double uniqueW, bool strictAllow, int sBase, int gBase) -> std::optional<SolvedPath> {
    constexpr double INF = std::numeric_limits<double>::infinity();
    std::vector<double> dist(numWays, INF);
    std::vector<int> prev(numWays, -1);
    using QItem = std::pair<double, int>;
    std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> pq;
    const int goalEdge = gBase >> 1;

    auto wayCost = [&](int w) -> double {
      const size_t wu = static_cast<size_t>(w);
      const double lv = std::max(0.5, static_cast<double>(g.len[wu]));
      const double sv = waySecs(w);
      double base = lv;
      if (prio == "fastest") base = sv * refSpeed;
      else if (prio == "shortest") base = lv;
      else base = 0.5 * lv + 0.5 * sv * refSpeed;

      const size_t e = wu >> 1;
      const bool isKnown = e < known.size() && known[e] != 0;
      const bool safeBridge = opt.freeRepeat && opt.freeRepeat(static_cast<int>(e));
      if (uniqueW > 0.01) {
        if (isKnown && !safeBridge) {
          double mult = 1.0;
          if (prio == "unique") mult = 1.0 + 0.45 * uniqueW;
          else if (prio == "balanced") mult = 1.0 + 0.24 * uniqueW;
          else mult = 1.0 + 0.09 * uniqueW;
          base *= mult;
        } else if (!isKnown) {
          // Gentle positive discount for unexplored streets keeps Dijkstra weights strictly positive.
          const double disc = (prio == "unique") ? 0.84 : (prio == "balanced" ? 0.91 : 0.96);
          base *= disc;
        }
      }

      if (opt.wayRisk && safetyScale > 0.01) {
        base += opt.wayRisk(w) * safetyScale;
      }
      if (!strictAllow && opt.allow && !opt.allow(w)) {
        // Fallback pass may use restricted connectors only with a strong penalty.
        base += lv * 8.0 + 400.0;
      }
      return std::max(0.1, base);
    };

    // Allow departing in either direction along the start street (critical on dead-ends / home driveways!).
    if (sBase >= 0 && static_cast<size_t>(sBase) < numWays && g.len[static_cast<size_t>(sBase)] > 0) {
      dist[static_cast<size_t>(sBase)] = 0.0;
      pq.emplace(0.0, sBase);
    }
    const int sAlt = sBase ^ 1;
    if (sAlt >= 0 && static_cast<size_t>(sAlt) < numWays && g.len[static_cast<size_t>(sAlt)] > 0) {
      dist[static_cast<size_t>(sAlt)] = 15.0;
      pq.emplace(15.0, sAlt);
    }
    int reached = -1;

    while (!pq.empty()) {
      const auto [d, u] = pq.top();
      pq.pop();
      if (d > dist[static_cast<size_t>(u)] + 1e-9) continue;
      if (u == gBase || (u >> 1) == goalEdge) {
        reached = u;
        break;
      }
      const uint32_t beg = g.first[static_cast<size_t>(u)];
      const uint32_t end = g.first[static_cast<size_t>(u) + 1];
      for (uint32_t k = beg; k < end; k++) {
        const int v = static_cast<int>(g.to[k]);
        if (v < 0 || static_cast<size_t>(v) >= numWays) continue;
        if (g.len[static_cast<size_t>(v)] <= 0) continue;
        if (strictAllow && opt.allow && !opt.allow(v) && (v >> 1) != goalEdge) continue;

        double step = wayCost(v);
        const uint8_t tk = g.turn[k];
        if (tk == TURN_UTURN) step += 60.0;
        else if (tk == TURN_LEFT) step += (prio == "fastest" ? 18.0 : 8.0);
        else if (tk == TURN_RIGHT) step += (prio == "fastest" ? 8.0 : 4.0);
        if (opt.turnRisk && safetyScale > 0.01) {
          step += opt.turnRisk(u, v, tk) * safetyScale;
        }
        const double nd = d + step;
        if (nd < dist[static_cast<size_t>(v)]) {
          dist[static_cast<size_t>(v)] = nd;
          prev[static_cast<size_t>(v)] = u;
          pq.emplace(nd, v);
        }
      }
    }

    if (reached < 0) return std::nullopt;
    std::vector<int> rev;
    int rootW = reached;
    for (int cur = reached; cur >= 0; cur = prev[static_cast<size_t>(cur)]) {
      rootW = cur;
      if (prev[static_cast<size_t>(cur)] >= 0) rev.push_back(cur);
      if (rev.size() > numWays) return std::nullopt;
    }
    std::reverse(rev.begin(), rev.end());

    SolvedPath sp;
    sp.startWay = rootW;
    sp.ways = std::move(rev);
    std::unordered_set<int> seenE;
    int prevW = rootW;
    for (int w : sp.ways) {
      const size_t wu = static_cast<size_t>(w);
      const double lv = static_cast<double>(g.len[wu]);
      sp.metres += lv;
      sp.secs += waySecs(w);
      const int eId = w >> 1;
      const bool already = (static_cast<size_t>(eId) < known.size() && known[static_cast<size_t>(eId)] != 0) ||
                           (seenE.count(eId) > 0);
      if (already) sp.again += lv;
      else sp.fresh += lv;
      seenE.insert(eId);
      if (opt.wayRisk) sp.risk += opt.wayRisk(w);
      if (opt.turnRisk) {
        // Find matching turn kind from prevW -> w
        uint8_t tk = TURN_STRAIGHT;
        const uint32_t beg = g.first[static_cast<size_t>(prevW)];
        const uint32_t end = g.first[static_cast<size_t>(prevW) + 1];
        for (uint32_t k = beg; k < end; k++) {
          if (static_cast<int>(g.to[k]) == w) {
            tk = g.turn[k];
            break;
          }
        }
        const double tr = opt.turnRisk(prevW, w, tk);
        sp.risk += tr;
        if (tr >= 140.0) sp.majorCrossings++;
      }
      prevW = w;
    }
    return sp;
  };

  // 1. Reference direct/fastest safe route (without uniqueness penalty), trying nearby fallback roads if the closest segment is isolated.
  bool strict = true;
  int useS = startCands[0];
  int useG = goalCands[0];
  std::optional<SolvedPath> ref = runDijkstra(0.0, true, useS, useG);
  if (!ref) {
    strict = false;
    ref = runDijkstra(0.0, false, useS, useG);
  }
  if (!ref) {
    for (size_t si = 0; si < std::min<size_t>(startCands.size(), 6) && !ref; ++si) {
      for (size_t gi = 0; gi < std::min<size_t>(goalCands.size(), 6) && !ref; ++gi) {
        if (si == 0 && gi == 0) continue;
        if (auto rStrict = runDijkstra(0.0, true, startCands[si], goalCands[gi])) {
          strict = true;
          useS = startCands[si];
          useG = goalCands[gi];
          ref = std::move(rStrict);
        } else if (auto rSoft = runDijkstra(0.0, false, startCands[si], goalCands[gi])) {
          strict = false;
          useS = startCands[si];
          useG = goalCands[gi];
          ref = std::move(rSoft);
        }
      }
    }
  }
  if (!ref) co_return std::nullopt;

  // 2. Uniqueness- & safety-weighted route home
  const double wantUniqueW = std::clamp(req.homeCfg.uniqueWeight, 0.0, 10.0);
  std::optional<SolvedPath> chosen = ref;
  if (wantUniqueW > 0.05) {
    auto exceedsDetour = [&](const SolvedPath& cand) -> bool {
      if (prio == "fastest") {
        return ref->secs > 1.0 && (cand.secs / ref->secs) > maxDetour + 0.02;
      }
      return ref->metres > 1.0 && (cand.metres / ref->metres) > maxDetour + 0.02;
    };
    if (auto cand = runDijkstra(wantUniqueW, strict, useS, useG)) {
      if (!exceedsDetour(*cand)) {
        chosen = std::move(cand);
      } else if (auto soft = runDijkstra(wantUniqueW * 0.35, strict, useS, useG)) {
        if (!exceedsDetour(*soft)) chosen = std::move(soft);
      }
    }
  }

  HomeRouteResult res;
  res.referenceMetres = ref->metres;
  res.referenceSeconds = ref->secs;
  res.detourRatio = (ref->metres > 1.0) ? (chosen->metres / ref->metres) : 1.0;
  res.uniqueShare = (chosen->metres > 1.0) ? std::clamp(chosen->fresh / chosen->metres, 0.0, 1.0) : 1.0;

  DayPlan dp;
  dp.dayIndex = 0;
  dp.title = !req.home.name.empty() ? req.home.name : "Home";
  dp.ways = chosen->ways;
  dp.line = polylineForWays(g, isTram ? nullptr : world, isTram ? nullptr : net, chosen->startWay, chosen->ways, isTram ? nullptr : req.extraPaths);
  // 3.0.7: Anchor polyline endpoints to exact off-road start/goal pins when they sit off the road centreline.
  if (dp.line.size() >= 4) {
    if (std::hypot(dp.line[0] - req.from.x, dp.line[1] - req.from.z) > 3.0) {
      dp.line.insert(dp.line.begin(), {req.from.x, req.from.z});
    }
    if (std::hypot(dp.line[dp.line.size() - 2] - req.home.x, dp.line.back() - req.home.z) > 3.0) {
      dp.line.push_back(req.home.x);
      dp.line.push_back(req.home.z);
    }
  }
  dp.metres = chosen->metres;
  dp.fresh = chosen->fresh;
  dp.again = chosen->again;
  std::unordered_set<int> uniqE;
  for (int w : chosen->ways) uniqE.insert(w >> 1);
  dp.uniqueStreets = static_cast<int>(uniqE.size());
  dp.estSeconds = chosen->secs;
  dp.riskScore = chosen->risk;
  dp.majorCrossings = chosen->majorCrossings;
  dp.safeShare = computeSafeShare(g, isTram ? nullptr : world, chosen->ways, req.bikeSafety);
  {
    const ElevationBatteryStats eb = estimateElevationAndBattery(
        dp.line, isTram ? nullptr : world, req.farGround, req.transport,
        req.ebikeSpeedKmh, req.customSpeedKmh, req.ebikeBatteryWh);
    dp.climbM = eb.climbM;
    dp.descentM = eb.descentM;
    dp.maxGradePct = eb.maxGradePct;
    dp.batteryWh = eb.batteryWh;
    dp.batteryPct = eb.batteryPct;
  }
  res.route = std::move(dp);
  co_return res;
}

Task<std::optional<PaceAdjustResult>> adaptRouteToTimeBudget(
    const RouteGraph& origG,
    const World* world,
    const NetData* net,
    const std::vector<std::vector<float>>* tramTracks,
    PaceAdjustRequest req) {
  RouteGraph tramG;
  const bool isTram = (req.transport == "tram");
  if (isTram && tramTracks) tramG = buildTramRouteGraph(*tramTracks);
  const RouteGraph& g = isTram ? tramG : origG;
  const size_t numWays = static_cast<size_t>(std::max(0, g.n));
  const size_t numEdges = numWays >> 1;
  if (numEdges == 0) co_return std::nullopt;

  const double budgetSec = std::max(60.0, req.remainingBudgetSec);
  RiderPaceProfile pace = req.pace;
  if (pace.nominalFlatKmh < 1.0) {
    pace = RiderPaceProfile::makeDefault(
        req.transport, effectiveSpeedKmh(req.transport, req.ebikeSpeedKmh, req.customSpeedKmh));
  }

  std::vector<uint8_t> known = req.knownEdges;
  if (known.size() < numEdges) known.resize(numEdges, 0);
  if (req.actualTrackLine.size() >= 4) {
    markEdgesNearLine(g, req.actualTrackLine, 16.0, known, req.filters.strictEdgeOverlapMatch);
  }
  if (req.activePlan) {
    for (const DayPlan& d : req.activePlan->days) {
      if (d.completed) {
        for (int w : d.ways) {
          const size_t e = static_cast<size_t>(w) >> 1;
          if (e < known.size()) known[e] = 1;
        }
      }
    }
  }

  // When behind schedule, avoid unnecessary climbs unless user explicitly requested a hilly replan
  const std::string effHill = req.honorHillMode
                                  ? req.hillMode
                                  : ((req.hillMode == "hilly") ? "any" : "flat");
  const std::string effProfile = req.honorHillMode
                                     ? req.rideProfile
                                     : ((req.rideProfile == "chill" || req.rideProfile == "chillFirst" || req.rideProfile == "deepen") ? "normal" : req.rideProfile);
  TourOptions opt = buildTransportTourOptions(
      g, isTram ? nullptr : world, req.filters, req.transport, req.bikeSafety, "strict", &known, nullptr,
      req.ebikeSpeedKmh, req.customSpeedKmh, effProfile, effHill, &req.avoidAreas, req.farGround, req.honorHillMode ? 1.0 : 0.35, &req.avoidRoads);

  // Precompute realistic directed traversal time per way using observed segment speeds, climbs, and descents
  const double cadenceMult = (req.transport == "foot") ? 1.02 : 1.05;
  std::vector<double> wayPaceSec(numWays, 1e9);
  for (size_t e = 0; e < numEdges; ++e) {
    const Edge* we = (!isTram && world && e < world->edges.size()) ? world->edges[static_cast<int>(e)] : nullptr;
    const int bucket = classifyRoadSpeedBucket(g, we, e);
    for (size_t d = 0; d < 2; ++d) {
      const size_t w = e * 2 + d;
      if (w >= numWays || g.len[w] <= 0) continue;
      const double lv = static_cast<double>(g.len[w]);
      double grade = 0.0;
      double h0 = 0.0, h1 = 0.0;
      if (sampleEdgeHeights(g, we, w, req.farGround, h0, h1)) {
        grade = std::clamp((h1 - h0) / std::max(10.0, lv), -0.25, 0.25);
      }
      const double vMs = pace.predictSpeedMs(grade, bucket);
      wayPaceSec[w] = (lv / std::max(0.5, vMs)) * cadenceMult;
    }
  }

  auto findBestCandidatesNear = [&](double x, double z) -> std::vector<int> {
    std::vector<int> cands = findNearestCandidateWays(g, x, z, opt.allow, 8);
    std::vector<int> extra = findNearestCandidateWays(g, x, z, nullptr, 8);
    for (int w : extra) {
      if (std::find(cands.begin(), cands.end(), w) == cands.end()) cands.push_back(w);
      if (cands.size() >= 10) break;
    }
    return cands;
  };
  const std::vector<int> startCands = findBestCandidatesNear(req.from.x, req.from.z);
  const std::vector<int> goalCands = findBestCandidatesNear(req.goal.x, req.goal.z);
  if (startCands.empty() || goalCands.empty()) co_return std::nullopt;

  struct PacePath {
    int startWay = -1;
    std::vector<int> ways;
    double metres = 0;
    double paceSecs = 0;
    double fresh = 0;
    double again = 0;
    double risk = 0;
    int majorCrossings = 0;
  };

  auto evalWays = [&](int rootW, const std::vector<int>& ways) -> PacePath {
    PacePath sp;
    sp.startWay = rootW;
    sp.ways = ways;
    std::unordered_set<int> seenE;
    int prevW = rootW;
    for (int w : ways) {
      const size_t wu = static_cast<size_t>(w);
      if (wu >= numWays) continue;
      const double lv = static_cast<double>(g.len[wu]);
      sp.metres += lv;
      sp.paceSecs += wayPaceSec[wu];
      const int eId = w >> 1;
      const bool already = (static_cast<size_t>(eId) < known.size() && known[static_cast<size_t>(eId)] != 0) ||
                           (seenE.count(eId) > 0);
      if (already) sp.again += lv;
      else sp.fresh += lv;
      seenE.insert(eId);
      if (opt.wayRisk) sp.risk += opt.wayRisk(w);
      if (opt.turnRisk) {
        uint8_t tk = TURN_STRAIGHT;
        const uint32_t beg = g.first[static_cast<size_t>(prevW)];
        const uint32_t end = g.first[static_cast<size_t>(prevW) + 1];
        for (uint32_t k = beg; k < end; ++k) {
          if (static_cast<int>(g.to[k]) == w) {
            tk = g.turn[k];
            break;
          }
        }
        const double tr = opt.turnRisk(prevW, w, tk);
        sp.risk += tr;
        if (tr >= 140.0) sp.majorCrossings++;
      }
      prevW = w;
    }
    return sp;
  };

  const double refSpeedMs = std::max(2.5, pace.predictSpeedMs(0.0, 1));
  const bool bikeSafeOn = (req.transport == "bicycle" || req.transport == "ebike" || req.transport == "foot") &&
                          req.bikeSafety.enabled;
  const double safetySecScale = bikeSafeOn ? (0.35 / refSpeedMs) : 0.0;

  // Time-optimal, terrain- & segment-speed-aware Dijkstra (strictly positive edge weights)
  auto runPaceDijkstra = [&](double uniqueW, bool strictAllow, int sBase, int gBase) -> std::optional<PacePath> {
    constexpr double INF = std::numeric_limits<double>::infinity();
    std::vector<double> dist(numWays, INF);
    std::vector<int> prev(numWays, -1);
    using QItem = std::pair<double, int>;
    std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> pq;
    const int goalEdge = gBase >> 1;

    if (sBase >= 0 && static_cast<size_t>(sBase) < numWays && g.len[static_cast<size_t>(sBase)] > 0) {
      dist[static_cast<size_t>(sBase)] = 0.0;
      pq.emplace(0.0, sBase);
    }
    const int sAlt = sBase ^ 1;
    if (sAlt >= 0 && static_cast<size_t>(sAlt) < numWays && g.len[static_cast<size_t>(sAlt)] > 0) {
      dist[static_cast<size_t>(sAlt)] = 6.0;
      pq.emplace(6.0, sAlt);
    }
    int reached = -1;

    while (!pq.empty()) {
      const auto [d, u] = pq.top();
      pq.pop();
      if (d > dist[static_cast<size_t>(u)] + 1e-9) continue;
      if (u == gBase || (u >> 1) == goalEdge) {
        reached = u;
        break;
      }
      const uint32_t beg = g.first[static_cast<size_t>(u)];
      const uint32_t end = g.first[static_cast<size_t>(u) + 1];
      for (uint32_t k = beg; k < end; ++k) {
        const int v = static_cast<int>(g.to[k]);
        if (v < 0 || static_cast<size_t>(v) >= numWays) continue;
        if (g.len[static_cast<size_t>(v)] <= 0) continue;
        if (strictAllow && opt.allow && !opt.allow(v) && (v >> 1) != goalEdge) continue;

        double stepSec = wayPaceSec[static_cast<size_t>(v)];
        const size_t ve = static_cast<size_t>(v) >> 1;
        const bool isKnown = ve < known.size() && known[ve] != 0;
        const bool safeBridge = opt.freeRepeat && opt.freeRepeat(static_cast<int>(ve));
        if (uniqueW > 0.01) {
          if (isKnown && !safeBridge) stepSec *= (1.0 + 0.18 * uniqueW);
          else if (!isKnown) stepSec *= 0.88;
        }
        const uint8_t tk = g.turn[k];
        if (tk == TURN_UTURN) stepSec += 18.0;
        else if (tk == TURN_LEFT) stepSec += 4.5;
        else if (tk == TURN_RIGHT) stepSec += 2.0;
        if (opt.wayRisk && safetySecScale > 0.0) stepSec += opt.wayRisk(v) * safetySecScale;
        if (opt.turnRisk && safetySecScale > 0.0) stepSec += opt.turnRisk(u, v, tk) * safetySecScale;
        if (!strictAllow && opt.allow && !opt.allow(v)) {
          stepSec += wayPaceSec[static_cast<size_t>(v)] * 6.0 + 90.0;
        }
        const double nd = d + std::max(0.05, stepSec);
        if (nd < dist[static_cast<size_t>(v)]) {
          dist[static_cast<size_t>(v)] = nd;
          prev[static_cast<size_t>(v)] = u;
          pq.emplace(nd, v);
        }
      }
    }

    if (reached < 0) return std::nullopt;
    std::vector<int> rev;
    int rootW = reached;
    for (int cur = reached; cur >= 0; cur = prev[static_cast<size_t>(cur)]) {
      rootW = cur;
      if (prev[static_cast<size_t>(cur)] >= 0) rev.push_back(cur);
      if (rev.size() > numWays) return std::nullopt;
    }
    std::reverse(rev.begin(), rev.end());
    return evalWays(rootW, rev);
  };

  // 1. Compute terrain- & pace-optimal fastest safe route to goal
  bool strict = true;
  int useS = startCands[0];
  int useG = goalCands[0];
  std::optional<PacePath> directFast = runPaceDijkstra(0.0, true, useS, useG);
  if (!directFast) {
    strict = false;
    directFast = runPaceDijkstra(0.0, false, useS, useG);
  }
  if (!directFast) {
    for (size_t si = 0; si < std::min<size_t>(startCands.size(), 6) && !directFast; ++si) {
      for (size_t gi = 0; gi < std::min<size_t>(goalCands.size(), 6) && !directFast; ++gi) {
        if (si == 0 && gi == 0) continue;
        if (auto dStrict = runPaceDijkstra(0.0, true, startCands[si], goalCands[gi])) {
          strict = true;
          useS = startCands[si];
          useG = goalCands[gi];
          directFast = std::move(dStrict);
        } else if (auto dSoft = runPaceDijkstra(0.0, false, startCands[si], goalCands[gi])) {
          strict = false;
          useS = startCands[si];
          useG = goalCands[gi];
          directFast = std::move(dSoft);
        }
      }
    }
  }
  if (!directFast) co_return std::nullopt;

  PacePath chosen = *directFast;
  bool usedShortLoop = false;

  // 2. If enough budget remains beyond direct fastest time, build a trimmed unique exploration loop
  //    that favors fast/downhill/flat fresh streets and iteratively scales to fit within budgetSec.
  if (budgetSec >= directFast->paceSecs * 1.18 && budgetSec >= 180.0) {
    std::vector<uint8_t> sectorMask;
    if (req.zone && req.zone->valid()) {
      sectorMask.assign(numEdges, 0);
      for (size_t e = 0; e < numEdges; ++e) {
        double mx = 0, mz = 0;
        if (edgeMidpoint(g, e, mx, mz) && zoneContains(*req.zone, mx, mz)) {
          sectorMask[e] = (e < known.size() && known[e] != 0) ? 1 : 2;
        }
      }
    }
    TourOptions loopOpt = buildTransportTourOptions(
        g, isTram ? nullptr : world, req.filters, req.transport, req.bikeSafety, "strict",
        &known, sectorMask.empty() ? nullptr : &sectorMask,
        req.ebikeSpeedKmh, req.customSpeedKmh, effProfile, effHill, &req.avoidAreas, req.farGround, req.honorHillMode ? 1.0 : 0.25, &req.avoidRoads);
    auto baseLike = loopOpt.like;
    auto wayPacePtr = std::make_shared<std::vector<double>>(wayPaceSec);
    const bool keepHilly = (req.honorHillMode && effHill == "hilly");
    loopOpt.like = [baseLike, wayPacePtr, &g, refSpeedMs, keepHilly](int e) -> double {
      double l = baseLike ? baseLike(e) : 1.0;
      if (keepHilly) return l;  // Preserve hilly climb bonus when user explicitly asked for more hills!
      const size_t w0 = static_cast<size_t>(e) * 2;
      const size_t w1 = w0 + 1;
      double bestRatio = 1.0;
      for (size_t w : {w0, w1}) {
        if (w < wayPacePtr->size() && g.len[w] > 1.0f && (*wayPacePtr)[w] > 0.1) {
          const double spd = static_cast<double>(g.len[w]) / (*wayPacePtr)[w];
          bestRatio = std::max(bestRatio, spd / refSpeedMs);
        }
      }
      return l * std::clamp(bestRatio, 0.35, 1.65);
    };
    loopOpt.speedOverrideMs = refSpeedMs;

    double targetM = std::max(directFast->metres * 1.08, budgetSec * 0.92 * refSpeedMs / cadenceMult);
    std::optional<PacePath> bestLoop;
    for (int iter = 0; iter < 2; ++iter) {
      TourSliceOptions sOpt;
      static_cast<TourOptions&>(sOpt) = loopOpt;
      sOpt.budgetMs = 140.0;
      sOpt.seed = 41.0 + iter * 7.0;
      std::optional<TourPlan> tp;
      int usedLoopS = useS;
      for (int sW : {useS, useS ^ 1}) {
        if (sW < 0 || static_cast<size_t>(sW) >= numWays || g.len[static_cast<size_t>(sW)] <= 0) continue;
        for (int gW : {useG, useG ^ 1}) {
          if (gW < 0 || static_cast<size_t>(gW) >= numWays || g.len[static_cast<size_t>(gW)] <= 0) continue;
          usedLoopS = sW;
          tp = co_await planTourInSlices(g, sW, gW, targetM, sOpt);
          if (tp && !tp->ways.empty()) break;
        }
        if (tp && !tp->ways.empty()) break;
      }
      if (!tp || tp->ways.empty()) break;
      PacePath cand = evalWays(usedLoopS, tp->ways);
      if (cand.paceSecs <= budgetSec * 1.03) {
        if (!bestLoop || cand.fresh > bestLoop->fresh) bestLoop = std::move(cand);
        break;
      }
      const double shrink = std::clamp((budgetSec * 0.92) / std::max(1.0, cand.paceSecs), 0.35, 0.90);
      targetM = std::max(directFast->metres * 1.02, targetM * shrink);
    }
    if (bestLoop && bestLoop->fresh > directFast->fresh + 40.0) {
      chosen = std::move(*bestLoop);
      usedShortLoop = true;
    }
  }

  // 3. If not using a trimmed loop, try a unique-biased fast Dijkstra route if it still fits budget
  if (!usedShortLoop) {
    if (auto uniqFast = runPaceDijkstra(1.2, strict, useS, useG)) {
      if (uniqFast->paceSecs <= budgetSec * 1.03 && uniqFast->fresh > directFast->fresh + 10.0) {
        chosen = std::move(*uniqFast);
      }
    }
  }

  DayPlan dp;
  dp.dayIndex = std::max(0, req.activeDayIndex);
  dp.title = !req.goal.name.empty() ? req.goal.name : "Adapted Route";
  dp.ways = chosen.ways;
  dp.line = polylineForWays(g, isTram ? nullptr : world, isTram ? nullptr : net, chosen.startWay, chosen.ways, isTram ? nullptr : req.extraPaths);
  if (dp.line.size() >= 4) {
    if (std::hypot(dp.line[0] - req.from.x, dp.line[1] - req.from.z) > 3.0) {
      dp.line.insert(dp.line.begin(), {req.from.x, req.from.z});
    }
    if (std::hypot(dp.line[dp.line.size() - 2] - req.goal.x, dp.line.back() - req.goal.z) > 3.0) {
      dp.line.push_back(req.goal.x);
      dp.line.push_back(req.goal.z);
    }
  }
  dp.metres = chosen.metres;
  dp.fresh = chosen.fresh;
  dp.again = chosen.again;
  std::unordered_set<int> uniqE;
  for (int w : chosen.ways) uniqE.insert(w >> 1);
  dp.uniqueStreets = static_cast<int>(uniqE.size());
  dp.estSeconds = chosen.paceSecs;
  dp.riskScore = chosen.risk;
  dp.majorCrossings = chosen.majorCrossings;
  dp.safeShare = computeSafeShare(g, isTram ? nullptr : world, chosen.ways, req.bikeSafety);
  dp.actualLine = req.actualTrackLine;
  {
    const ElevationBatteryStats eb = estimateElevationAndBattery(
        dp.line, isTram ? nullptr : world, req.farGround, req.transport,
        req.ebikeSpeedKmh, req.customSpeedKmh, req.ebikeBatteryWh);
    dp.climbM = eb.climbM;
    dp.descentM = eb.descentM;
    dp.maxGradePct = eb.maxGradePct;
    dp.batteryWh = eb.batteryWh;
    dp.batteryPct = eb.batteryPct;
  }

  PaceAdjustResult out;
  out.predictedSec = chosen.paceSecs;
  out.directFastestSec = directFast->paceSecs;
  out.shortenedLoop = usedShortLoop;
  out.fitsBudget = (chosen.paceSecs <= budgetSec * 1.03);
  out.savedSec = (req.currentRemainingEtaSec > chosen.paceSecs) ? (req.currentRemainingEtaSec - chosen.paceSecs) : 0.0;
  out.route = dp;

  // 4. If part of a multi-day zone plan with future days, shift skipped streets onto the remaining days
  if (req.activePlan && !req.activePlan->days.empty() && req.activePlan->zone && req.activePlan->zone->valid()) {
    const int dIdx = std::clamp(req.activeDayIndex, 0, static_cast<int>(req.activePlan->days.size()) - 1);
    SavedPlan upd = *req.activePlan;
    dp.title = upd.days[static_cast<size_t>(dIdx)].title;
    dp.scheduledDate = upd.days[static_cast<size_t>(dIdx)].scheduledDate;
    upd.days[static_cast<size_t>(dIdx)] = dp;
    for (int w : dp.ways) {
      const size_t e = static_cast<size_t>(w) >> 1;
      if (e < known.size()) known[e] = 1;
    }
    const int futureDays = static_cast<int>(upd.days.size()) - (dIdx + 1);
    if (futureDays > 0) {
      MultiDayRequest futReq;
      futReq.title = upd.title;
      futReq.transport = upd.transport;
      futReq.zone = *upd.zone;
      futReq.filters = upd.filters;
      futReq.bikeSafety = upd.bikeSafety;
      futReq.start = upd.start;
      futReq.roundTrip = upd.roundTrip;
      futReq.numDays = futureDays;
      futReq.ebikeSpeedKmh = req.ebikeSpeedKmh;
      futReq.customSpeedKmh = req.customSpeedKmh;
      futReq.rideProfile = req.rideProfile;
      futReq.hillMode = req.hillMode;
      futReq.ebikeBatteryWh = req.ebikeBatteryWh;
      futReq.avoidAreas = req.avoidAreas;
      futReq.avoidRoads = req.avoidRoads;
      futReq.farGround = req.farGround;
      futReq.knownEdges = known;
      futReq.budgetPerDayMs = 150.0;
      if (auto fut = co_await planMultiDayZone(g, world, net, tramTracks, futReq, nullptr)) {
        upd.days.resize(static_cast<size_t>(dIdx + 1));
        for (size_t i = 0; i < fut->days.size(); ++i) {
          DayPlan fd = fut->days[i];
          fd.dayIndex = dIdx + 1 + static_cast<int>(i);
          fd.title = "Day " + std::to_string(fd.dayIndex + 1);
          if (static_cast<size_t>(fd.dayIndex) < req.activePlan->days.size() &&
              !req.activePlan->days[static_cast<size_t>(fd.dayIndex)].scheduledDate.empty()) {
            fd.scheduledDate = req.activePlan->days[static_cast<size_t>(fd.dayIndex)].scheduledDate;
          }
          upd.days.push_back(std::move(fd));
        }
      }
    }
    const ZoneRoadStats st = analyzeZoneRoads(g, isTram ? nullptr : world, tramTracks, *upd.zone, upd.filters, upd.transport, &known);
    upd.totalZoneM = st.totalM;
    upd.coveredZoneM = st.coveredM;
    out.updatedPlan = std::move(upd);
  }

  co_return out;
}

std::optional<AvoidRoad> pickRoadAtPoint(
    const RouteGraph& g,
    const World* world,
    double wx,
    double wz,
    bool entireStreet) {
  const size_t numEdges = static_cast<size_t>(std::max(0, g.n)) >> 1;
  if (numEdges == 0) return std::nullopt;
  double bestD2 = 160.0 * 160.0;
  int bestEdge = -1;
  double bestX0 = 0, bestZ0 = 0, bestX1 = 0, bestZ1 = 0, bestMx = wx, bestMz = wz;
  int bestCls = static_cast<int>(RESIDENTIAL);

  for (size_t e = 0; e < numEdges; ++e) {
    const size_t w0 = e * 2;
    const size_t w = (w0 < g.len.size() && g.len[w0] > 0) ? w0 : (w0 + 1);
    if (w >= g.x0.size() || w >= g.x1.size() || g.len[w] <= 0) continue;
    const double ax = static_cast<double>(g.x0[w]), az = static_cast<double>(g.z0[w]);
    const double bx = static_cast<double>(g.x1[w]), bz = static_cast<double>(g.z1[w]);
    const double dx = bx - ax, dz = bz - az;
    const double l2 = dx * dx + dz * dz;
    const double t = (l2 > 1e-6) ? std::clamp(((wx - ax) * dx + (wz - az) * dz) / l2, 0.0, 1.0) : 0.0;
    const double px = ax + t * dx, pz = az + t * dz;
    const double d2 = (wx - px) * (wx - px) + (wz - pz) * (wz - pz);
    if (d2 < bestD2) {
      bestD2 = d2;
      bestEdge = static_cast<int>(e);
      bestX0 = ax;
      bestZ0 = az;
      bestX1 = bx;
      bestZ1 = bz;
      bestMx = 0.5 * (ax + bx);
      bestMz = 0.5 * (az + bz);
      bestCls = (w < g.cls.size()) ? static_cast<int>(g.cls[w]) : static_cast<int>(RESIDENTIAL);
    }
  }
  if (bestEdge < 0) return std::nullopt;
  const Edge* we = (world && static_cast<size_t>(bestEdge) < world->edges.size()) ? world->edges[bestEdge] : nullptr;
  AvoidRoad ar;
  ar.edgeId = bestEdge;
  ar.x = bestMx;
  ar.z = bestMz;
  ar.x0 = bestX0;
  ar.z0 = bestZ0;
  ar.x1 = bestX1;
  ar.z1 = bestZ1;
  ar.name = edgeRoadLabel(we, bestCls, static_cast<size_t>(bestEdge));
  // If road has no real street name (only fallback class #id), default to segment mode unless forced
  const bool hasRealName = we && (!we->name.empty() || !we->ref.empty());
  ar.entireStreet = entireStreet && hasRealName;
  return ar;
}

std::vector<RouteStreetItem> extractRouteStreets(
    const std::vector<int>& ways,
    const RouteGraph& g,
    const World* world,
    const FarGround* farGround,
    const std::vector<AvoidRoad>& avoidRoads) {
  std::vector<RouteStreetItem> out;
  const size_t numWays = static_cast<size_t>(std::max(0, g.n));
  for (int w : ways) {
    const size_t wu = static_cast<size_t>(w);
    if (w < 0 || wu >= numWays || g.len[wu] <= 0) continue;
    const size_t e = wu >> 1;
    const Edge* we = (world && e < world->edges.size()) ? world->edges[static_cast<int>(e)] : nullptr;
    const int cls = (wu < g.cls.size()) ? static_cast<int>(g.cls[wu]) : static_cast<int>(RESIDENTIAL);
    const std::string lbl = edgeRoadLabel(we, cls, e);
    const double lv = static_cast<double>(g.len[wu]);
    double climb = 0.0;
    double h0 = 0, h1 = 0;
    if (sampleEdgeHeights(g, we, wu, farGround, h0, h1) && h1 > h0) climb = h1 - h0;
    const bool av = edgeInAvoidRoads(g, we, e, &avoidRoads);

    if (!out.empty() && out.back().name == lbl) {
      out.back().metres += lv;
      out.back().climbM += climb;
      out.back().avoided = out.back().avoided || av;
      continue;
    }
    RouteStreetItem item;
    item.name = lbl;
    item.edgeId = static_cast<int>(e);
    item.metres = lv;
    item.climbM = climb;
    item.x0 = static_cast<double>(g.x0[wu]);
    item.z0 = static_cast<double>(g.z0[wu]);
    item.x1 = static_cast<double>(g.x1[wu]);
    item.z1 = static_cast<double>(g.z1[wu]);
    item.mx = 0.5 * (item.x0 + item.x1);
    item.mz = 0.5 * (item.z0 + item.z1);
    item.roadClass = cls;
    item.avoided = av;
    out.push_back(std::move(item));
  }
  return out;
}

std::vector<RouteStreetItem> extractLineStreets(
    const std::vector<double>& line,
    const RouteGraph& g,
    const World* world,
    const FarGround* farGround,
    const std::vector<AvoidRoad>& avoidRoads) {
  std::vector<int> matchedWays;
  const size_t n = line.size() / 2;
  if (n < 2) return {};
  // Sample along polyline every ~60 m to collect road edges
  double accum = 0.0;
  for (size_t i = 0; i + 1 < n; ++i) {
    const double x0 = line[i * 2], z0 = line[i * 2 + 1];
    const double x1 = line[(i + 1) * 2], z1 = line[(i + 1) * 2 + 1];
    if (!std::isfinite(x0) || !std::isfinite(z0) || !std::isfinite(x1) || !std::isfinite(z1)) continue;
    const double d = std::hypot(x1 - x0, z1 - z0);
    accum += d;
    if (i == 0 || i + 2 == n || accum >= 60.0) {
      accum = 0.0;
      if (auto picked = pickRoadAtPoint(g, world, 0.5 * (x0 + x1), 0.5 * (z0 + z1), false)) {
        const int w = picked->edgeId * 2;
        if (matchedWays.empty() || (matchedWays.back() >> 1) != picked->edgeId) {
          matchedWays.push_back(w);
        }
      }
    }
  }
  return extractRouteStreets(matchedWays, g, world, farGround, avoidRoads);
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
    if (d.climbM > 0.5) dj.set("climbM", jsRound(d.climbM));
    if (d.descentM > 0.5) dj.set("descentM", jsRound(d.descentM));
    if (d.maxGradePct > 0.1) dj.set("maxGradePct", jsRound(d.maxGradePct * 10.0) * 0.1);
    if (d.batteryWh > 0.5) dj.set("batteryWh", jsRound(d.batteryWh));
    if (d.batteryPct > 0.1) dj.set("batteryPct", jsRound(d.batteryPct * 10.0) * 0.1);
    if (d.turnaroundCount > 0) dj.set("turnaroundCount", d.turnaroundCount);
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
      d.climbM = jNum(dj, "climbM", 0.0);
      d.descentM = jNum(dj, "descentM", 0.0);
      d.maxGradePct = jNum(dj, "maxGradePct", 0.0);
      d.batteryWh = jNum(dj, "batteryWh", 0.0);
      d.batteryPct = jNum(dj, "batteryPct", 0.0);
      d.turnaroundCount = static_cast<int>(jNum(dj, "turnaroundCount", 0.0));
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

bool sameImportedTrack(const GpsTrackRecord& a, const GpsTrackRecord& b) {
  if (a.points.size() < 2 || b.points.size() < 2) return false;
  if (a.points.size() != b.points.size()) return false;
  const auto near5 = [](double x, double y) { return std::fabs(x - y) < 1e-5; };  // ~1 m
  const GpxTrackPoint& a0 = a.points.front();
  const GpxTrackPoint& b0 = b.points.front();
  const GpxTrackPoint& a1 = a.points.back();
  const GpxTrackPoint& b1 = b.points.back();
  return near5(a0.lat, b0.lat) && near5(a0.lon, b0.lon) && near5(a1.lat, b1.lat) && near5(a1.lon, b1.lon) &&
         std::fabs(a.distanceM - b.distanceM) <= 1.0 + 0.002 * std::max(a.distanceM, b.distanceM);
}

void thinImportedTrack(GpsTrackRecord& rec, double minStepM) {
  if (rec.points.size() < 3 || minStepM <= 0.0) return;
  std::vector<GpxTrackPoint> kept;
  kept.reserve(rec.points.size() / 4 + 2);
  kept.push_back(rec.points.front());
  for (size_t i = 1; i + 1 < rec.points.size(); ++i) {
    const GpxTrackPoint& p = rec.points[i];
    const GpxTrackPoint& last = kept.back();
    const double dLat = (p.lat - last.lat) * 111200.0;
    const double dLon = (p.lon - last.lon) * 111200.0 * std::cos(p.lat * 0.017453292519943295);
    if (std::hypot(dLat, dLon) >= minStepM || p.counted != last.counted || p.teleport != last.teleport) kept.push_back(p);
  }
  kept.push_back(rec.points.back());
  rec.points = std::move(kept);
}

std::shared_ptr<std::vector<uint8_t>> buildRoadMixCategories(const RouteGraph& g, const World* world) {
  auto cats = std::make_shared<std::vector<uint8_t>>(g.n > 0 ? static_cast<size_t>(g.n) >> 1 : 0, uint8_t{2});
  for (size_t e = 0; e < cats->size(); ++e) {
    const size_t wr = (g.len[e * 2] > 0) ? e * 2 : e * 2 + 1;
    const Edge* we = (world && e < world->edges.size()) ? world->edges[static_cast<int>(e)] : nullptr;
    const int cls = wr < g.cls.size() ? static_cast<int>(g.cls[wr]) : static_cast<int>(RESIDENTIAL);
    (*cats)[e] = (cls == TRACK) ? 0 : ((isMajorArterial(g, we, e) || cls <= TERTIARY_LINK) ? 1 : 2);
  }
  return cats;
}

bool applyRoadMix(TourOptions& opt, const ZoneFilters& f, const std::shared_ptr<std::vector<uint8_t>>& cats) {
  if (!f.mixOn || !cats) return false;
  const double pct[3] = {static_cast<double>(f.mixFarmPct), static_cast<double>(f.mixMainPct), static_cast<double>(f.mixSidePct)};
  const double sum = pct[0] + pct[1] + pct[2];
  if (sum <= 0.5) return false;
  const std::string* ats[3] = {&f.mixFarmAt, &f.mixMainAt, &f.mixSideAt};
  opt.mix.on = true;
  double boost[3];
  for (int c = 0; c < 3; ++c) {
    opt.mix.target[c] = pct[c] / sum;
    opt.mix.place[c] = (*ats[c] == "start") ? 0.22 : ((*ats[c] == "end") ? 0.78 : -1.0);
    boost[c] = opt.mix.target[c] < 0.01 ? 0.05 : std::clamp(std::pow(opt.mix.target[c] * 3.0, 0.9), 0.2, 3.5);
  }
  opt.mixCategory = [cats](int e) -> int {
    return (e >= 0 && static_cast<size_t>(e) < cats->size()) ? static_cast<int>((*cats)[static_cast<size_t>(e)]) : 2;
  };
  // steer the walk: types wanted in a large share are welcome, types wanted barely (or not at all) are not
  const auto innerLike = opt.like;
  const double b0 = boost[0], b1 = boost[1], b2 = boost[2];
  opt.like = [innerLike, cats, b0, b1, b2](int e) -> double {
    const double base = innerLike ? innerLike(e) : 1.0;
    const int c = (e >= 0 && static_cast<size_t>(e) < cats->size()) ? static_cast<int>((*cats)[static_cast<size_t>(e)]) : 2;
    return base * (c == 0 ? b0 : (c == 1 ? b1 : b2));
  };
  return true;
}

RepeatTune resolveRepeatTune(const ZoneFilters& f) {
  RepeatTune t;
  if (f.repeatMode == "balanced") {
    t.weight = 0.45;
    t.freeShare = 0.05;
  } else if (f.repeatMode == "tolerant") {
    t.weight = 0.12;
    t.freeShare = 0.15;
  } else if (f.repeatMode == "custom") {
    t.weight = std::clamp(f.repeatWeight, 0.0, 4.0);
    t.freeShare = std::clamp(f.repeatFreeShare, 0.0, 0.6);
  }
  return t;
}

PlanOverlapStats computePlanOverlapStats(const SavedPlan& plan, const RouteGraph& g, int buckets, int topHotspots) {
  PlanOverlapStats out;
  buckets = std::clamp(buckets, 2, 12);
  out.routeCount = static_cast<int>(plan.days.size());
  out.metresByPasses.assign(static_cast<size_t>(buckets), 0.0);
  out.perRouteRepeatM.assign(plan.days.size(), 0.0);
  const size_t numWays = g.n > 0 ? static_cast<size_t>(g.n) : 0;
  const size_t numEdges = numWays >> 1;
  if (numEdges == 0 || g.len.size() < numWays) return out;
  std::vector<int> passes(numEdges, 0), routesThrough(numEdges, 0), lastRoute(numEdges, -1);
  std::vector<float> edgeLen(numEdges, 0.0f);
  for (size_t d = 0; d < plan.days.size(); ++d) {
    for (int w : plan.days[d].ways) {
      if (w < 0 || static_cast<size_t>(w) >= numWays) continue;
      const size_t e = static_cast<size_t>(w) >> 1;
      const double lm = static_cast<double>(g.len[static_cast<size_t>(w)]);
      if (lm <= 0.0) continue;
      passes[e]++;
      if (edgeLen[e] <= 0.0f) edgeLen[e] = static_cast<float>(lm);
      if (lastRoute[e] != static_cast<int>(d)) {
        lastRoute[e] = static_cast<int>(d);
        routesThrough[e]++;
      }
      out.totalM += lm;
      if (passes[e] > 1) out.perRouteRepeatM[d] += lm;
    }
  }
  for (size_t e = 0; e < numEdges; ++e) {
    if (passes[e] <= 0) continue;
    const double lm = static_cast<double>(edgeLen[e]);
    out.uniqueM += lm;
    out.maxPasses = std::max(out.maxPasses, passes[e]);
    const size_t b = static_cast<size_t>(std::min(passes[e], buckets)) - 1;
    out.metresByPasses[b] += lm;
  }
  out.repeatM = std::max(0.0, out.totalM - out.uniqueM);
  out.repeatShare = out.totalM > 1.0 ? out.repeatM / out.totalM : 0.0;

  // Hotspots: busiest edges first, merged with everything within 150 m of an already chosen place.
  const bool haveXY = g.x0.size() >= numWays && g.z0.size() >= numWays && g.x1.size() >= numWays && g.z1.size() >= numWays;
  if (!haveXY || topHotspots <= 0) return out;
  const auto midX = [&](size_t e) { return 0.5 * (static_cast<double>(g.x0[e * 2]) + static_cast<double>(g.x1[e * 2])); };
  const auto midZ = [&](size_t e) { return 0.5 * (static_cast<double>(g.z0[e * 2]) + static_cast<double>(g.z1[e * 2])); };
  std::vector<size_t> cand;
  for (size_t e = 0; e < numEdges; ++e)
    if (routesThrough[e] >= 2) cand.push_back(e);
  std::sort(cand.begin(), cand.end(), [&](size_t a, size_t b) {
    if (routesThrough[a] != routesThrough[b]) return routesThrough[a] > routesThrough[b];
    if (passes[a] != passes[b]) return passes[a] > passes[b];
    if (edgeLen[a] != edgeLen[b]) return edgeLen[a] > edgeLen[b];
    return a < b;
  });
  constexpr double kMergeM = 150.0;
  for (size_t e : cand) {
    if (static_cast<int>(out.hotspots.size()) >= topHotspots) break;
    const double cx = midX(e), cz = midZ(e);
    bool merged = false;
    for (const OverlapHotspot& h : out.hotspots)
      if (std::hypot(h.x - cx, h.z - cz) < kMergeM) {
        merged = true;
        break;
      }
    if (merged) continue;
    OverlapHotspot h;
    h.x = cx;
    h.z = cz;
    h.edgeId = static_cast<int>(e);
    h.passes = passes[e];
    h.edgeMetres = static_cast<double>(edgeLen[e]);
    // Routes of the whole junction area (all edges within 100 m of the place).
    std::vector<uint8_t> seen(plan.days.size(), 0);
    for (size_t d = 0; d < plan.days.size(); ++d) {
      for (int w : plan.days[d].ways) {
        if (w < 0 || static_cast<size_t>(w) >= numWays) continue;
        const size_t we = static_cast<size_t>(w) >> 1;
        if (std::hypot(midX(we) - cx, midZ(we) - cz) <= 100.0) {
          seen[d] = 1;
          break;
        }
      }
    }
    for (size_t d = 0; d < seen.size(); ++d)
      if (seen[d]) h.routeIdx.push_back(static_cast<int>(d));
    h.routes = static_cast<int>(h.routeIdx.size());
    out.hotspots.push_back(std::move(h));
  }
  std::stable_sort(out.hotspots.begin(), out.hotspots.end(),
                   [](const OverlapHotspot& a, const OverlapHotspot& b) { return a.routes > b.routes; });
  return out;
}

PlannerSettings loadPlannerSettings() {
  PlannerSettings s;
  const auto raw = plat::localStorage().getItem(PLANNER_SETTINGS_KEY);
  Json o;
  if (!raw || raw->empty() || !Json::parse(*raw, o) || !o.isObject()) return s;
  s.transport = jStr(o, "transport", s.transport);
  if (o.has("filters")) s.filters = filtersFromJson(o.at("filters"));
  if (o.has("bikeSafety")) s.bikeSafety = bikeSafetyFromJson(o.at("bikeSafety"));
  if (o.has("home")) s.home = homeConfigFromJson(o.at("home"));
  s.defaultDays = std::clamp(static_cast<int>(jNum(o, "defaultDays", s.defaultDays)), 1, 30);
  s.targetKmPerDay = std::clamp(jNum(o, "targetKmPerDay", s.targetKmPerDay), 1.0, 200.0);
  s.splitByKm = jBool(o, "splitByKm", s.splitByKm);
  s.splitMode = jStr(o, "splitMode", s.splitByKm ? "kmPerDay" : "days");
  if (s.splitMode != "days" && s.splitMode != "kmPerDay" && s.splitMode != "hoursPerDay" && s.splitMode != "totalHours") {
    s.splitMode = s.splitByKm ? "kmPerDay" : "days";
  }
  s.targetHoursPerDay = std::clamp(jNum(o, "targetHoursPerDay", s.targetHoursPerDay), 0.25, 16.0);
  s.totalTargetHours = std::clamp(jNum(o, "totalTargetHours", s.totalTargetHours), 0.25, 100.0);
  s.tourByDuration = jBool(o, "tourByDuration", s.tourByDuration);
  s.tourHours = std::clamp(jNum(o, "tourHours", s.tourHours), 0.25, 24.0);
  s.ebikeSpeedKmh = std::clamp(jNum(o, "ebikeSpeedKmh", s.ebikeSpeedKmh), 12.0, 55.0);
  s.customSpeedKmh = std::clamp(jNum(o, "customSpeedKmh", s.customSpeedKmh), 0.0, 160.0);
  s.roundTrip = jBool(o, "roundTrip", s.roundTrip);
  s.syncToAccount = jBool(o, "syncToAccount", s.syncToAccount);
  s.rainLockHoldSec = std::clamp(jNum(o, "rainLockHoldSec", s.rainLockHoldSec), 1.0, 5.0);
  s.panelVertical = jBool(o, "panelVertical", s.panelVertical);
  s.panelScale = std::clamp(jNum(o, "panelScale", s.panelScale), 0.70, 1.60);
  s.panelTransparent = jBool(o, "panelTransparent", s.panelTransparent);
  s.panelBgOpacity = std::clamp(jNum(o, "panelBgOpacity", s.panelBgOpacity), 0.20, 0.95);
  s.countUniqueStreets = jBool(o, "countUniqueStreets", s.countUniqueStreets);
  s.rideProfile = jStr(o, "rideProfile", s.rideProfile);
  if (s.rideProfile != "normal" && s.rideProfile != "chill" && s.rideProfile != "chillFirst" && s.rideProfile != "deepen" && s.rideProfile != "mainFirst" && s.rideProfile != "mainLast") s.rideProfile = "normal";
  s.hillMode = jStr(o, "hillMode", s.hillMode);
  if (s.hillMode != "any" && s.hillMode != "flat" && s.hillMode != "hilly") s.hillMode = "any";
  s.ebikeBatteryWh = std::clamp(jNum(o, "ebikeBatteryWh", s.ebikeBatteryWh), 150.0, 2000.0);
  s.tripTimeBudgetHours = std::clamp(jNum(o, "tripTimeBudgetHours", s.tripTimeBudgetHours), 0.0, 24.0);
  s.returnBufferMin = std::clamp(jNum(o, "returnBufferMin", s.returnBufferMin), 1.0, 60.0);
  if (o.has("avoidAreas") && o.at("avoidAreas").isArray()) {
    for (const Json& aj : o.at("avoidAreas").array) {
      if (!aj.isObject()) continue;
      AvoidSpot sp;
      sp.x = jNum(aj, "x");
      sp.z = jNum(aj, "z");
      sp.radiusM = std::clamp(jNum(aj, "radiusM", 65.0), 15.0, 2000.0);
      sp.name = jStr(aj, "name");
      s.avoidAreas.push_back(std::move(sp));
    }
  }
  if (o.has("avoidRoads") && o.at("avoidRoads").isArray()) {
    for (const Json& rj : o.at("avoidRoads").array) {
      if (!rj.isObject()) continue;
      AvoidRoad ar;
      ar.name = jStr(rj, "name");
      ar.edgeId = static_cast<int>(jNum(rj, "edgeId", -1.0));
      ar.x = jNum(rj, "x");
      ar.z = jNum(rj, "z");
      ar.x0 = jNum(rj, "x0");
      ar.z0 = jNum(rj, "z0");
      ar.x1 = jNum(rj, "x1");
      ar.z1 = jNum(rj, "z1");
      ar.entireStreet = jBool(rj, "entireStreet", true);
      if (!ar.name.empty() || ar.edgeId >= 0) s.avoidRoads.push_back(std::move(ar));
    }
  }
  s.exactMapPin = jBool(o, "exactMapPin", s.exactMapPin);
  s.autoRecalcOnTransportChange = jBool(o, "autoRecalcOnTransportChange", s.autoRecalcOnTransportChange);
  return s;
}

void savePlannerSettings(const PlannerSettings& s) {
  Json o = Json::makeObject();
  o.set("transport", s.transport);
  o.set("filters", filtersToJson(s.filters));
  o.set("bikeSafety", bikeSafetyToJson(s.bikeSafety));
  o.set("home", homeConfigToJson(s.home));
  o.set("defaultDays", s.defaultDays);
  o.set("targetKmPerDay", s.targetKmPerDay);
  o.set("splitByKm", s.splitMode == "kmPerDay" || s.splitByKm);
  o.set("splitMode", s.splitMode);
  o.set("targetHoursPerDay", std::clamp(s.targetHoursPerDay, 0.25, 16.0));
  o.set("totalTargetHours", std::clamp(s.totalTargetHours, 0.25, 100.0));
  o.set("tourByDuration", s.tourByDuration);
  o.set("tourHours", std::clamp(s.tourHours, 0.25, 24.0));
  o.set("ebikeSpeedKmh", std::clamp(s.ebikeSpeedKmh, 12.0, 55.0));
  o.set("customSpeedKmh", std::clamp(s.customSpeedKmh, 0.0, 160.0));
  o.set("roundTrip", s.roundTrip);
  o.set("syncToAccount", s.syncToAccount);
  o.set("rainLockHoldSec", s.rainLockHoldSec);
  o.set("panelVertical", s.panelVertical);
  o.set("panelScale", std::clamp(s.panelScale, 0.70, 1.60));
  o.set("panelTransparent", s.panelTransparent);
  o.set("panelBgOpacity", std::clamp(s.panelBgOpacity, 0.20, 0.95));
  o.set("countUniqueStreets", s.countUniqueStreets);
  o.set("rideProfile", s.rideProfile);
  o.set("hillMode", s.hillMode);
  o.set("ebikeBatteryWh", std::clamp(s.ebikeBatteryWh, 150.0, 2000.0));
  o.set("tripTimeBudgetHours", std::clamp(s.tripTimeBudgetHours, 0.0, 24.0));
  o.set("returnBufferMin", std::clamp(s.returnBufferMin, 1.0, 60.0));
  Json av = Json::makeArray();
  for (const AvoidSpot& sp : s.avoidAreas) {
    Json aj = Json::makeObject();
    aj.set("x", jsRound(sp.x * 10.0) * 0.1);
    aj.set("z", jsRound(sp.z * 10.0) * 0.1);
    aj.set("radiusM", jsRound(sp.radiusM));
    aj.set("name", sp.name);
    av.push(std::move(aj));
  }
  o.set("avoidAreas", std::move(av));
  Json arArr = Json::makeArray();
  for (const AvoidRoad& ar : s.avoidRoads) {
    Json rj = Json::makeObject();
    rj.set("name", ar.name);
    rj.set("edgeId", ar.edgeId);
    rj.set("x", jsRound(ar.x * 10.0) * 0.1);
    rj.set("z", jsRound(ar.z * 10.0) * 0.1);
    rj.set("x0", jsRound(ar.x0 * 10.0) * 0.1);
    rj.set("z0", jsRound(ar.z0 * 10.0) * 0.1);
    rj.set("x1", jsRound(ar.x1 * 10.0) * 0.1);
    rj.set("z1", jsRound(ar.z1 * 10.0) * 0.1);
    rj.set("entireStreet", ar.entireStreet);
    arArr.push(std::move(rj));
  }
  o.set("avoidRoads", std::move(arArr));
  o.set("exactMapPin", s.exactMapPin);
  o.set("autoRecalcOnTransportChange", s.autoRecalcOnTransportChange);
  plat::localStorage().setItem(PLANNER_SETTINGS_KEY, o.stringify());
}

std::string exportPlannerBackupJson() {
  Json root = Json::makeObject();
  root.set("drivesimBackup", 1);
  root.set("exportedIso", nowIsoUtc());
  if (auto raw = plat::localStorage().getItem(PLANNER_SETTINGS_KEY)) {
    Json j;
    if (Json::parse(*raw, j) && j.isObject()) root.set("plannerSettings", std::move(j));
  }
  if (auto raw = plat::localStorage().getItem(GPS_CONFIG_KEY)) {
    Json j;
    if (Json::parse(*raw, j) && j.isObject()) root.set("gpsConfig", std::move(j));
  }
  Json plans = Json::makeArray();
  for (const SavedPlan& p : loadSavedPlans()) plans.push(savedPlanToJson(p));
  root.set("savedPlans", std::move(plans));

  Json tracks = Json::makeArray();
  for (const GpsTrackRecord& r : loadGpsTracks()) tracks.push(gpsTrackToJson(r, false));
  root.set("gpsTracks", std::move(tracks));

  Json tours = Json::makeArray();
  for (const TourRecord& tr : loadTours()) {
    Json tj = Json::makeObject();
    tj.set("date", tr.date);
    tj.set("planned", tr.planned);
    tj.set("driven", tr.driven);
    tj.set("fresh", tr.fresh);
    tj.set("done", tr.done);
    tj.set("uniqueStreets", tr.uniqueStreets);
    Json ln = Json::makeArray();
    for (double v : tr.line) ln.push(v);
    tj.set("line", std::move(ln));
    tours.push(std::move(tj));
  }
  root.set("tours", std::move(tours));

  Json favs = Json::makeArray();
  for (const FavouriteRecord& f : loadFavourites()) {
    Json fj = Json::makeObject();
    fj.set("name", f.name);
    fj.set("x", f.x);
    fj.set("z", f.z);
    fj.set("yaw", f.yaw);
    favs.push(std::move(fj));
  }
  root.set("favourites", std::move(favs));
  return root.stringify();
}

BackupImportResult importPlannerBackupJson(const std::string& jsonText) {
  BackupImportResult res;
  Json root;
  if (!Json::parse(jsonText, root) || !root.isObject()) return res;
  if (!root.has("drivesimBackup") && !root.has("savedPlans") && !root.has("gpsTracks") && !root.has("plannerSettings")) {
    return res;
  }
  res.ok = true;
  if (root.has("plannerSettings") && root.at("plannerSettings").isObject()) {
    plat::localStorage().setItem(PLANNER_SETTINGS_KEY, root.at("plannerSettings").stringify());
    // Re-validate through load/save
    savePlannerSettings(loadPlannerSettings());
  }
  if (root.has("gpsConfig") && root.at("gpsConfig").isObject()) {
    plat::localStorage().setItem(GPS_CONFIG_KEY, root.at("gpsConfig").stringify());
    saveGpsConfig(loadGpsConfig());
  }
  if (root.has("savedPlans") && root.at("savedPlans").isArray()) {
    for (const Json& pj : root.at("savedPlans").array) {
      if (auto sp = savedPlanFromJson(pj)) {
        saveSavedPlan(*sp);
        res.plansImported++;
      }
    }
  }
  if (root.has("gpsTracks") && root.at("gpsTracks").isArray()) {
    for (const Json& tj : root.at("gpsTracks").array) {
      if (auto tr = gpsTrackFromJson(tj)) {
        saveGpsTrack(*tr);
        res.tracksImported++;
      }
    }
  }
  if (root.has("tours") && root.at("tours").isArray()) {
    std::unordered_set<std::string> haveDates;
    for (const TourRecord& ex : loadTours()) haveDates.insert(ex.date);
    for (const Json& tj : root.at("tours").array) {
      if (!tj.isObject()) continue;
      TourRecord tr;
      tr.date = jStr(tj, "date");
      if (tr.date.empty() || haveDates.count(tr.date)) continue;
      tr.planned = jNum(tj, "planned");
      tr.driven = jNum(tj, "driven");
      tr.fresh = jNum(tj, "fresh");
      tr.done = jBool(tj, "done");
      tr.uniqueStreets = static_cast<int>(jNum(tj, "uniqueStreets"));
      if (tj.has("line") && tj.at("line").isArray()) {
        for (const Json& v : tj.at("line").array)
          if (v.isNumber()) tr.line.push_back(v.number);
      }
      saveTour(tr);
      haveDates.insert(tr.date);
      res.toursImported++;
    }
  }
  if (root.has("favourites") && root.at("favourites").isArray()) {
    for (const Json& fj : root.at("favourites").array) {
      if (!fj.isObject()) continue;
      FavouriteRecord f;
      f.name = jStr(fj, "name");
      f.x = jNum(fj, "x");
      f.z = jNum(fj, "z");
      f.yaw = jNum(fj, "yaw");
      if (!f.name.empty()) {
        saveFavourite(f);
        res.favsImported++;
      }
    }
  }
  return res;
}

}  // namespace fs
