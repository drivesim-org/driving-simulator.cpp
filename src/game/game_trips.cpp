// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/game.ts @ v1.7.7
/**
 * The Game's drives to places, tours and demonstrations (the autopilot), and what they
 * stand on: the roads of the whole map, the road network for planning ways, a place on a
 * road near a point.
 *
 * The methods are the original's, by its names and in its order:
 * wantNet, waysToMotorway, usableLane, routeGraphNow, roadSpot, edgeNear (game.ts:1092),
 * laneAt, planTour, startTrip, startPreset, endDemo, updateDemo (game.ts:2245),
 * takeOverCar (game.ts:3291), autopilotDriving (game.ts:3496), tourWishes (game.ts:6221).
 * (apPhaseKey, what the aeroplane's autopilot is doing – game.ts:216 –, is in game_plane.cpp)
 */
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "audio/audio.h"
#include "core/date.h"
#include "core/geom.h"
#include "world/routeoverlay.h"
#include "core/js.h"
#include "core/task.h"
#include "game/address.h"
#include "game/c26.h"
#include "game/game.h"
#include "sim/vehicle/carmodels.h"
#include "game/nav.h"
#include "game/routeextra.h"
#include "game/routepresets.h"
#include "game/takeover.h"
#include "game/tour.h"
#include "game/tourlog.h"
#include "game/vehicles.h"
#include "i18n/index.h"
#include "input/input.h"
#include "platform/plat.h"
#include "render/far.h"
#include "sim/autodriver.h"
#include "sim/autopilot.h"
#include "physics/flight.h"
#include "core/jsmath.h"
#include "sim/rules.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "ui/bigmap.h"
#include "ui/hud.h"
#include "spatial/far.h"
#include "world/lanes.h"
#include "world/netfile.h"
#include "world/netindex.h"
#include "world/routegraph.h"
#include "world/types.h"
#include "world/world.h"

namespace fs {

namespace {

/** `new Date().toISOString()` */
std::string isoNow() {
  const DateFields f = utcFields(plat::dateMs());
  char buf[40];
  std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", f.year, f.month + 1, f.date, f.hours, f.minutes, f.seconds, f.milliseconds);
  return buf;
}

/** `{ name, x, z, yaw, kind: 'street' }`: a place on a street (`rough`: taken from the overview of the whole map) */
SpawnJson streetSpot(std::string name, double x, double z, double yaw, bool rough = false) {
  SpawnJson s;
  s.name = std::move(name);
  s.x = x;
  s.z = z;
  s.yaw = yaw;
  s.kind = "street";
  s.rough = rough;
  return s;
}

/**
 * `rules.allowed = new Set(nav.routeLanes.map((l) => l.edge))`: the roads the navigation sends the car through.
 * The rule monitor looks at the set through a pointer (sim/rules.h), so the set itself is kept here – one, as
 * the game has one drive at a time; made anew, in place, whenever the route is another one.
 */
std::unordered_set<const Edge*> allowedRoads;

const std::unordered_set<const Edge*>* allowedAlong(const std::vector<Lane*>& routeLanes) {
  allowedRoads.clear();
  for (const Lane* l : routeLanes) allowedRoads.insert(l->edge);
  return &allowedRoads;
}

/** `Math.max(0, Math.min(len, …))` and the like are the original's; `[...el.fwd, ...el.back]` is gone through as the two lists in turn */
template <class Visit>
void eachLane(const LaneGraph::EdgeLanes& el, Visit&& visit) {
  for (Lane* l : el.fwd) visit(*l);
  for (Lane* l : el.back) visit(*l);
}

}  // namespace

/**
 * Read the roads of the whole map (once): for ways to places far away, for
 * tours and for the large map.  Until they are there, only the roads around
 * the car are known.
 */
void Game::wantNet() {
  if (app.mapSource && app.mapSource->isSeamless()) wantBackbone();
  if (netAsked || netGaveUp || !app.map->pieces || plat::nowMs() < netRetryAt) return;
  netAsked = true;
  [](Game* self) -> Task<void> {
    std::string why;
    try {
      std::shared_ptr<const NetData> net = co_await self->app.map->net();
      std::shared_ptr<NetIndex> index = net ? co_await NetIndex::build(net) : nullptr;
      if (index) {
        // (the index is the game's alone from here on: what `build` made moves into the game's own)
        self->netIndex = std::make_unique<NetIndex>(std::move(*index));
        self->routeGraph.reset();
        self->nav->net = &self->netIndex->graph;
        self->editorNetReady();
        if (self->state == "map" && self->bigMap) self->bigMap->refreshPlan();
        co_return;
      }
      why = "no network in the map";
    } catch (const std::exception& err) {
      why = err.what();
    }
    // 2.0: asked again after a pause (10, 20, 30 s), read anew each time; after four tries the game gives up on it –
    // what waits for it ends then (the lesson's way, the demonstration drive) instead of waiting for ever
    self->app.map->forgetNet();
    self->netAsked = false;
    self->netTries++;
    self->netRetryAt = plat::nowMs() + 10000.0 * self->netTries;
    if (self->netTries >= 4) self->netGaveUp = true;
    plat::warn("the road network of the whole map could not be read (" + why + ")" + (self->netGaveUp ? ": given up" : ": asked again later"));
  }(this).detach();
}

void Game::wantBackbone() {
  if (backboneAsked || backbone || !app.mapSource || !app.mapSource->isSeamless()) return;
  backboneAsked = true;
  [](Game* self) -> Task<void> {
    try {
      std::shared_ptr<const BackboneGraph> bb = co_await self->app.mapSource->loadBackbone();
      if (bb && bb->graph.n > 0) {
        self->backboneRouter.prepare(static_cast<size_t>(bb->graph.n));
        self->backbone = std::move(bb);
      }
    } catch (const std::exception& err) {
      plat::warn(std::string("[seamless] backbone load failed: ") + err.what());
    }
  }(this).detach();
}

std::optional<SeamlessRoute> Game::planSeamlessRoute(double startX, double startZ, double goalX, double goalZ, int startWay) {
  const RouteGraph* local = routeGraphNow();
  if (!backbone && app.mapSource && app.mapSource->backbone()) {
    backbone = app.mapSource->backbone();
    if (backbone && backbone->graph.n > 0) backboneRouter.prepare(static_cast<size_t>(backbone->graph.n));
  }
  return fs::planSeamlessRoute(local, startWay, startX, startZ, local, -1, goalX, goalZ, backbone.get(), backboneRouter,
                               &routeFor, MACRO_SIZE);
}

/** The way to the nearest stretch of motorway that can be reached, through the roads of the whole map (for the motorway lesson far from one). */
std::optional<std::vector<int>> Game::waysToMotorway(const RouteGraph& g, Lane& lane, double x, double z) {
  const NetData* net = netIndex ? netIndex->net.get() : nullptr;
  if (!net) return std::nullopt;
  std::vector<std::pair<int, double>> near;
  for (size_t e = 0; e < net->edgeCls.size(); e++) {
    if (net->edgeCls[e] != MOTORWAY || net->edgeLen[e] < 250) continue;
    const double d = jsHypot(static_cast<double>(net->nodeX[net->edgeA[e]]) - x, static_cast<double>(net->nodeZ[net->edgeA[e]]) - z);
    // (a lesson, not a journey)
    if (d < 60000) near.emplace_back(static_cast<int>(e), d);
  }
  std::stable_sort(near.begin(), near.end(), [](const std::pair<int, double>& a, const std::pair<int, double>& b) { return a.second < b.second; });
  for (size_t i = 0; i < near.size() && i < 12; i++) {
    const int e = near[i].first;
    std::optional<std::vector<int>> ways = quickestToEdge(g, wayOf(lane), e);
    if (ways && !ways->empty()) return ways;
  }
  return std::nullopt;
}

/** May the car be put on this lane, or a way be planned from it: is it part of the network one can drive around in? */
std::function<bool(const Lane& l)> Game::usableLane() {
  if (app.map->pieces) {
    const NetIndex* index = netIndex.get();
    if (!index) return nullptr;
    return [index](const Lane& l) { return static_cast<size_t>(wayOf(l)) < index->main.size() && index->main[static_cast<size_t>(wayOf(l))] == 1; };  // (a road drawn in the editor: main once the network had it – Game::editorRoadsCame)
  }
  if (!mainSet) mainSet = mainNetwork(*app.world, *lanes);
  const std::unordered_set<int>* set = &*mainSet;
  return [set](const Lane& l) { return set->count(l.id) > 0; };
}

/** The road network for planning ways: that of the whole map if it comes in pieces (or loaded local roads when offline/fallback). */
RouteGraph* Game::routeGraphNow() {
  if (app.map->pieces) {
    if (netIndex) return &netIndex->graph;
    if (netGaveUp && lanes && app.world->edges.count() > 0) {
      if (!routeGraph || routeGraph->n != static_cast<int>(app.world->edges.size() * 2)) routeGraph = routeGraphOf(*lanes, true);
      return &*routeGraph;
    }
    return nullptr;
  }
  if (!routeGraph) routeGraph = routeGraphOf(*lanes);
  return &*routeGraph;
}

/**
 * A place on a road near (x, z) – to put the car at, or to drive to.
 * Where the roads are loaded it lies in a lane; elsewhere it is taken from
 * the overview of the whole map (`rough`) and put right when the car gets there.
 */
std::optional<SpawnJson> Game::roadSpot(double x, double z, const std::string& street, double maxDist) {
  World& world = *app.world;
  if (app.map->ready(x, z, maxDist + 60)) return findRoadSpot(world, *lanes, x, z, street, maxDist, usableLane());
  const NetIndex* index = netIndex.get();
  if (!index) return std::nullopt;
  const std::optional<NetSpot> hit = index->nearest(x, z, maxDist, [index](int e) { return index->main[static_cast<size_t>(e) * 2] == 1 || index->main[static_cast<size_t>(e) * 2 + 1] == 1; });
  if (!hit) return std::nullopt;
  // (along the road, the way it may be driven)
  return streetSpot("", hit->x, hit->z, index->main[static_cast<size_t>(hit->edge) * 2] ? hit->yaw : hit->yaw + PI, true);
}

/** Up to `limit` distinct candidate roads nearest to (x, z): public main roads first, then non-main within 150 m, plus any closer editor overlay road. */
std::vector<int> Game::edgesNear(double x, double z, size_t limit) {
  std::vector<int> out;
  if (limit == 0) return out;
  const auto addUnique = [&](int e) {
    if (e < 0 || out.size() >= limit) return;
    if (std::find(out.begin(), out.end(), e) == out.end()) out.push_back(e);
  };
  const NetIndex* index = netIndex.get();
  if (index) {
    const auto mainHits = index->nearestMany(x, z, 150, limit, [index](int e) {
      const size_t w = static_cast<size_t>(e) * 2;
      return w + 1 < index->main.size() && (index->main[w] == 1 || index->main[w + 1] == 1);
    });
    std::vector<NetSpot> fallbackHits;
    if (mainHits.size() < limit) fallbackHits = index->nearestMany(x, z, 150, limit);
    const double firstNetDist = !mainHits.empty() ? mainHits[0].d : !fallbackHits.empty() ? fallbackHits[0].d : JS_INF;
    // (2.4, lane x – N1: a road the editor made or changed is in no index of the whole map – the loaded world's road
    // there, if it is one of those and nearer: the trip goes onto the new motorway, not to the street beside it)
    int overlayEdge = -1;
    if (routeOverlay && app.world->nearestRoad(x, z, 60, 0, this->hit) && this->hit.edge && routeOverlay->has(this->hit.edge->id)) {
      PolyProjection p;
      projectOnPolyline(this->hit.edge->pl, x, z, p);
      overlayEdge = this->hit.edge->id;
      if (std::sqrt(p.d2) < firstNetDist) addUnique(overlayEdge);
    }
    for (const NetSpot& s : mainHits) addUnique(s.edge);
    if (overlayEdge >= 0) addUnique(overlayEdge);
    for (const NetSpot& s : fallbackHits) addUnique(s.edge);
    if (!out.empty()) return out;
  }
  if (app.map->ready(x, z, 120)) {
    if (app.world->nearestRoad(x, z, 60, 0, this->hit) && this->hit.edge) addUnique(this->hit.edge->id);
    if (out.size() < limit) {
      std::vector<std::pair<double, int>> local;
      PolyProjection p;
      app.world->edgesInBox(x - 60, z - 60, x + 60, z + 60, [&](Edge& e) {
        projectOnPolyline(e.pl, x, z, p);
        if (p.d2 < 60.0 * 60.0) local.emplace_back(p.d2, e.id);
      });
      std::sort(local.begin(), local.end());
      for (const auto& [d2, id] : local) addUnique(id);
    }
  }
  return out;
}

/** The road (its number in the map) nearest to a place, or -1. */
int Game::edgeNear(double x, double z) {
  const std::vector<int> list = edgesNear(x, z, 1);
  return list.empty() ? -1 : list[0];
}

// --------------------------------------- drives to places, tours, demonstrations
/** The lane nearest to a place that goes the way `yaw` points. */
Lane* Game::laneAt(double x, double z, double yaw) {
  PolyProjection& proj = this->proj;
  PolySample& smp = this->smp;
  const double fx = -jsSin(yaw);
  const double fz = -jsCos(yaw);
  Lane* lane = nullptr;
  double best = 40;
  app.world->edgesInBox(x - 20, z - 20, x + 20, z + 20, [&](Edge& e) {
    const LaneGraph::EdgeLanes* el = lanes->edgeLanes[e.id];
    projectOnPolyline(e.pl, x, z, proj);
    eachLane(*el, [&](Lane& l) {
      lanePoint(l, jsMax(0, jsMin(l.len, l.dir > 0 ? proj.s - l.s0 : l.s0 - proj.s)), smp);
      const double score = jsHypot(smp.x - x, smp.z - z) + (1 - (smp.tx * fx + smp.tz * fz)) * 6;
      if (score < best) {
        best = score;
        lane = &l;
      }
    });
  });
  return lane;
}

/**
 * A tour of about `metres` through as many different streets as possible:
 * from where the car stands back to there, or on to `end`.
 */
Task<std::optional<TourPreview>> Game::planTour(double metres, std::optional<SpawnJson> end, std::function<void(double share)> progress) {
  if (netRetryAt > plat::nowMs()) netRetryAt = 0;
  wantNet();
  lastRouteFail = RouteFailReason::None;
  // Wait briefly for net.bin.gz if it is still downloading (common right after opening the map on mobile).
  if (app.map->pieces && !routeGraphNow() && !netGaveUp) {
    const double waitStart = plat::nowMs();
    constexpr double MAX_WAIT_MS = 15000.0;
    while (!routeGraphNow() && !netGaveUp && bigMap && bigMap->isOpen()) {
      const double elapsed = plat::nowMs() - waitStart;
      if (elapsed >= MAX_WAIT_MS) break;
      if (progress) progress(0.02 + 0.08 * std::min(1.0, elapsed / MAX_WAIT_MS));
      co_await plat::sleep(150);
    }
  }
  const RouteGraph* gNow = routeGraphNow();
  // Fallback to currently loaded local road chunks if net.bin.gz is slow or unavailable (e.g. offline).
  if (!gNow && app.map->pieces && lanes && app.world->edges.count() > 0) {
    routeGraph = routeGraphOf(*lanes, true);
    gNow = &*routeGraph;
  }
  if (!gNow) {
    lastRouteFail = netGaveUp ? RouteFailReason::NetFailed : RouteFailReason::NetLoading;
    co_return std::nullopt;
  }
  const PlannerSettings pcfg = loadPlannerSettings();
  const bool wantBikePaths =
      (pcfg.transport == "bicycle" || pcfg.transport == "ebike" || pcfg.transport == "foot") &&
      (pcfg.filters.includeFootpaths || pcfg.filters.includeCycleways);
  const auto [gPlanPtr, extraPathsPtr] = activePlannerGraph(wantBikePaths);
  const RouteGraph& g = gPlanPtr ? *gPlanPtr : *gNow;
  double startX = mpos[0], startZ = mpos[2], startYaw = 0;
  Lane* from = nullptr;
  if (mapFrom != "menu" && vehicle) {
    vehicle->getModelPosition(mpos.data());
    startX = mpos[0];
    startZ = mpos[2];
    startYaw = vehicle->yaw;
    from = currentLane();
    if (!from) from = laneAt(startX, startZ, startYaw);
  } else {
    startYaw = menuPreview ? menuPreview->yaw : 0;
    from = laneAt(startX, startZ, startYaw);
  }
  auto pushUniqueWay = [&](std::vector<int>& dst, int w) {
    if (w < 0 || static_cast<size_t>(w) >= g.len.size() || g.len[static_cast<size_t>(w)] <= 0) return;
    if (std::find(dst.begin(), dst.end(), w) == dst.end()) dst.push_back(w);
  };
  auto nearestWaysInGraph = [&](double qx, double qz, double maxRadiusM, size_t maxCount) -> std::vector<int> {
    std::vector<std::pair<double, int>> cands;
    const size_t nEdges = g.len.size() >> 1;
    const double maxR2 = maxRadiusM * maxRadiusM;
    for (size_t e = 0; e < nEdges; ++e) {
      int w = -1;
      if (g.len[e * 2] > 0) w = static_cast<int>(e * 2);
      else if (g.len[e * 2 + 1] > 0) w = static_cast<int>(e * 2 + 1);
      if (w < 0) continue;
      const double x0 = static_cast<double>(g.x0[static_cast<size_t>(w)]);
      const double z0 = static_cast<double>(g.z0[static_cast<size_t>(w)]);
      const double dx = static_cast<double>(g.x1[static_cast<size_t>(w)]) - x0;
      const double dz = static_cast<double>(g.z1[static_cast<size_t>(w)]) - z0;
      const double l2 = dx * dx + dz * dz;
      const double t = l2 > 1e-9 ? std::clamp(((qx - x0) * dx + (qz - z0) * dz) / l2, 0.0, 1.0) : 0.0;
      const double rx = qx - (x0 + t * dx);
      const double rz = qz - (z0 + t * dz);
      const double d2 = rx * rx + rz * rz;
      if (d2 <= maxR2) cands.emplace_back(d2, w);
    }
    if (cands.size() > maxCount) {
      std::partial_sort(cands.begin(), cands.begin() + static_cast<ptrdiff_t>(maxCount), cands.end(),
                        [](const auto& a, const auto& b) { return a.first < b.first; });
      cands.resize(maxCount);
    } else {
      std::sort(cands.begin(), cands.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    std::vector<int> out;
    for (const auto& [d2, w] : cands) out.push_back(w);
    return out;
  };

  std::vector<int> startCands;
  if (from && static_cast<size_t>(wayOf(*from)) < g.len.size() && g.len[static_cast<size_t>(wayOf(*from))] > 0) {
    pushUniqueWay(startCands, wayOf(*from));
    pushUniqueWay(startCands, wayOf(*from) ^ 1);
  }
  const std::vector<int> nearEdges = edgesNear(startX, startZ, 8);
  for (const int e : nearEdges) {
    pushUniqueWay(startCands, e * 2);
    pushUniqueWay(startCands, e * 2 + 1);
  }
  if (startCands.empty()) {
    // Fallback when home/departure pin is > 150 m from the nearest road in netIndex (e.g. rural house / large lot).
    for (int w : nearestWaysInGraph(startX, startZ, 1500.0, 6)) {
      pushUniqueWay(startCands, w);
      pushUniqueWay(startCands, w ^ 1);
    }
  }
  int start = startCands.empty() ? -1 : startCands[0];
  if (start < 0) {
    lastRouteFail = RouteFailReason::OffRoad;
    co_return std::nullopt;
  }
  // It ends on the road it is meant to end on – whichever way that road is then driven: back
  // into a car park with one way in and out, the tour arrives facing the other way.
  std::vector<int> endEdges;
  std::vector<int> ends;
  if (end) {
    endEdges = edgesNear(end->x, end->z, 8);
    if (endEdges.empty()) {
      for (int w : nearestWaysInGraph(end->x, end->z, 1500.0, 4)) endEdges.push_back(w >> 1);
    }
    if (endEdges.empty()) {
      lastRouteFail = RouteFailReason::DestNoRoad;
      co_return std::nullopt;
    }
    for (size_t i = 0; i < endEdges.size() && i < 4; i++) {
      const int base = endEdges[i] * 2;
      for (const int w : {base, base ^ 1}) {
        if (static_cast<size_t>(w) < g.len.size() && g.len[static_cast<size_t>(w)] > 0) ends.push_back(w);
      }
    }
  } else {
    for (const int w : {start, start ^ 1}) {
      if (static_cast<size_t>(w) < g.len.size() && g.len[static_cast<size_t>(w)] > 0) ends.push_back(w);
    }
  }
  if (ends.empty()) {
    lastRouteFail = RouteFailReason::DestNoRoad;
    co_return std::nullopt;
  }
  const double seed = tourSeed++;
  std::optional<TourPlan> plan;
  // what the driver wishes: roads to leave out, the kind of street to look for
  const TourWishes wish = tourWishes(g);
  const FarGround* fg = (far && far->data) ? &*far->data : nullptr;
  TourSliceOptions opt;
  const bool wantDeadEnds = settings.tourPrefs.includeDeadEnds && pcfg.filters.includeDeadEnds;
  if (pcfg.transport != "car" || pcfg.customSpeedKmh >= 2.0 || pcfg.rideProfile != "normal" ||
      pcfg.hillMode != "any" || !pcfg.avoidAreas.empty() || !pcfg.avoidRoads.empty() ||
      wantDeadEnds || wantBikePaths) {
    ZoneFilters tourFilters = pcfg.filters;
    tourFilters.includeDeadEnds = wantDeadEnds;
    TourOptions tOpt = buildTransportTourOptions(
        g, app.world, tourFilters, pcfg.transport, pcfg.bikeSafety, settings.tourPrefs.mode,
        nullptr, nullptr, pcfg.ebikeSpeedKmh, pcfg.customSpeedKmh,
        pcfg.rideProfile, pcfg.hillMode, &pcfg.avoidAreas, fg, 1.0, &pcfg.avoidRoads);
    static_cast<TourOptions&>(opt) = std::move(tOpt);
    if (wish.avoid) {
      auto prevAllow = opt.allow;
      auto wishAvoid = wish.avoid;
      opt.allow = [prevAllow, wishAvoid](int w) {
        if (prevAllow && !prevAllow(w)) return false;
        return !wishAvoid(w);
      };
    }
    if (wish.like) {
      auto prevLike = opt.like;
      auto wishLike = wish.like;
      opt.like = [prevLike, wishLike](int e) {
        return (prevLike ? prevLike(e) : 1.0) * wishLike(e);
      };
    }
  } else {
    opt.avoid = wish.avoid;
    opt.like = wish.like;
  }
  opt.allowDeadEnds = wantDeadEnds;
  opt.budgetMs = 600;
  opt.seed = seed;
  opt.progress = progress;
  opt.mode = settings.tourPrefs.mode;

  // 3.0.1: group road edges sharing the same street name so the planner favours genuinely distinct streets.
  const size_t numEdges = static_cast<size_t>(g.n) >> 1;
  {
    auto groups = std::make_shared<std::vector<int>>(numEdges, -1);
    std::unordered_map<std::string, int> byName;
    int nextGroup = 0;
    const Sparse<Edge>& worldEdges = app.world->edges;
    for (size_t e = 0; e < numEdges; e++) {
      const Edge* edge = worldEdges[static_cast<int>(e)];
      if (!edge) continue;
      const std::string& raw = !edge->name.empty() ? edge->name : edge->ref;
      if (raw.empty()) continue;
      std::string norm;
      norm.reserve(raw.size());
      for (unsigned char ch : raw) {
        if (!std::isspace(ch)) norm.push_back(static_cast<char>(std::tolower(ch)));
      }
      if (norm.empty()) continue;
      auto it = byName.find(norm);
      if (it == byName.end()) {
        byName.emplace(std::move(norm), nextGroup);
        (*groups)[e] = nextGroup++;
      } else {
        (*groups)[e] = it->second;
      }
    }
    if (nextGroup > 0) {
      opt.streetGroup = [groups](int e) -> int {
        return (e >= 0 && static_cast<size_t>(e) < groups->size()) ? (*groups)[static_cast<size_t>(e)] : -1;
      };
    }
  }

  // 3.0.1: when requested (or in Explore mode), mark roads covered by previously counted tours & GPS tracks as known.
  if (settings.tourPrefs.avoidDriven || settings.tourPrefs.mode == "explore") {
    auto driven = std::make_shared<std::vector<uint8_t>>(numEdges, 0);
    markKnownDrivenEdges(g, *driven);
    bool anyKnown = false;
    for (uint8_t v : *driven) {
      if (v) {
        anyKnown = true;
        break;
      }
    }
    if (anyKnown) {
      opt.known = [driven](int e) -> bool {
        return e >= 0 && static_cast<size_t>(e) < driven->size() && (*driven)[static_cast<size_t>(e)] != 0;
      };
    }
  }
  const double startLen = static_cast<double>(g.len[static_cast<size_t>(start)]);
  // (a slice at a time: a long tour takes a while, and the map shows how far the planning is)
  for (const int goal : ends) {
    plan = co_await planTourInSlices(g, start, goal, metres, opt);
    if (plan) break;
  }
  bool canTurn = false;
  for (uint32_t k = g.first[static_cast<size_t>(start)]; k < g.first[static_cast<size_t>(start) + 1]; k++) if (g.to[k] == static_cast<uint32_t>(start ^ 1)) canTurn = true;
  if (!plan && canTurn) {
    // from a street with no way on (a cul-de-sac): turn round at its end first
    for (const int goal : ends) {
      std::optional<TourPlan> back = co_await planTourInSlices(g, start ^ 1, goal, jsMax(0, metres - startLen), opt);
      if (!back) continue;
      TourPlan turned;
      turned.ways.reserve(back->ways.size() + 1);
      turned.ways.push_back(start ^ 1);
      turned.ways.insert(turned.ways.end(), back->ways.begin(), back->ways.end());
      turned.metres = back->metres + startLen;
      turned.fresh = back->fresh;
      turned.again = back->again + startLen;
      turned.valued = back->valued;
      turned.uniqueEdges = back->uniqueEdges;
      turned.uniqueStreets = back->uniqueStreets;
      turned.uniqueShare = turned.metres > 0 ? std::clamp(turned.fresh / turned.metres, 0.0, 1.0) : 0.0;
      const double startSec = (static_cast<size_t>(start ^ 1) < g.secs.size() && g.secs[static_cast<size_t>(start ^ 1)] > 0.0f)
                                  ? static_cast<double>(g.secs[static_cast<size_t>(start ^ 1)]) * 1.15
                                  : startLen / 11.0;
      turned.estSeconds = back->estSeconds + startSec;
      plan = std::move(turned);
      break;
    }
  }
  if (!plan || plan->ways.empty()) {
    // Fallback for multi-segment dead-ends, cul-de-sacs, or isolated home driveways: try the opposite departure
    // direction and up to 6 nearest connected street candidates around the departure spot.
    const size_t maxTry = std::min<size_t>(startCands.size(), 8);
    for (size_t ci = 1; ci < maxTry && (!plan || plan->ways.empty()); ++ci) {
      const int candS = startCands[ci];
      std::vector<int> candGoals;
      if (end) {
        candGoals = ends;
      } else {
        pushUniqueWay(candGoals, candS);
        pushUniqueWay(candGoals, candS ^ 1);
      }
      for (const int goal : candGoals) {
        std::optional<TourPlan> alt = co_await planTourInSlices(g, candS, goal, metres, opt);
        if (alt && !alt->ways.empty()) {
          start = candS;
          plan = std::move(alt);
          break;
        }
      }
    }
  }
  if (!plan || plan->ways.empty()) {
    RouteFor tourRf = routeFor;
    if (settings.tourPrefs.noMotorway) tourRf.noMotorway = true;
    if (end) {
      lastRouteFail = diagnoseNoRoute(g, start, endEdges, tourRf);
    } else {
      const auto loopPossible = [&](const RouteOptions& ro) -> bool {
        for (uint32_t k = g.first[static_cast<size_t>(start)]; k < g.first[static_cast<size_t>(start) + 1]; k++) {
          const int t = static_cast<int>(g.to[k]);
          if (t == (start ^ 1)) continue;
          if (!ro.allowPrivateAccess && (g.kind[static_cast<size_t>(t)] & RG_NO_ENTRY) != 0) continue;
          if (!ro.ignoreMotorway && tourRf.noMotorway && g.cls[static_cast<size_t>(t)] <= MOTORWAY_LINK) continue;
          if (!ro.ignoreNoUse && !g.no.empty() && (g.no[static_cast<size_t>(t)] & tourRf.noUse) != 0) continue;
          if (!ro.ignoreWayCost && tourRf.wayCost && tourRf.wayCost(t) == JS_INF) continue;
          if (quickestToEdgeOpt(g, t, start >> 1, ro, &tourRf)) return true;
        }
        return false;
      };
      if (tourRf.noMotorway && loopPossible(RouteOptions{.ignoreMotorway = true})) lastRouteFail = RouteFailReason::MotorwayBan;
      else if (tourRf.noUse != 0 && loopPossible(RouteOptions{.ignoreNoUse = true})) lastRouteFail = RouteFailReason::VehicleRestricted;
      else if (tourRf.wayCost && loopPossible(RouteOptions{.ignoreWayCost = true})) lastRouteFail = RouteFailReason::RoadClosed;
      else if (loopPossible(RouteOptions{.allowPrivateAccess = true})) lastRouteFail = RouteFailReason::PrivateAccess;
      else if ((start ^ 1) < g.n && g.len[static_cast<size_t>(start ^ 1)] > 0 &&
               g.first[static_cast<size_t>(start ^ 1)] < g.first[static_cast<size_t>(start ^ 1) + 1]) {
        lastRouteFail = RouteFailReason::OneWayDeadEnd;
      } else {
        lastRouteFail = RouteFailReason::Disconnected;
      }
    }
    co_return std::nullopt;
  }
  // its line on the map: from the car along the roads, each in the direction it is driven
  std::vector<double> line{startX, startZ};
  const Sparse<Edge>& edges = app.world->edges;
  const NetData* net = netIndex ? netIndex->net.get() : nullptr;
  const auto add = [&](int w, double fromS) {
    const int eId = w >> 1;
    if (extraPathsPtr && eId >= extraPathsPtr->baseEdgeCount) {
      const size_t exIdx = static_cast<size_t>(eId - extraPathsPtr->baseEdgeCount);
      if (exIdx < extraPathsPtr->extraEdgePolys.size() && extraPathsPtr->extraEdgePolys[exIdx].size() >= 4) {
        const std::vector<float>& c = extraPathsPtr->extraEdgePolys[exIdx];
        if ((w & 1) == 0) {
          for (size_t i = 0; i + 1 < c.size(); i += 2) {
            line.push_back(static_cast<double>(c[i]));
            line.push_back(static_cast<double>(c[i + 1]));
          }
        } else {
          for (ptrdiff_t i = static_cast<ptrdiff_t>(c.size()) - 2; i >= 0; i -= 2) {
            line.push_back(static_cast<double>(c[static_cast<size_t>(i)]));
            line.push_back(static_cast<double>(c[static_cast<size_t>(i + 1)]));
          }
        }
        return;
      }
    }
    const Edge* e = edges[eId];
    if (!e) {
      // (a road that is not loaded: its course from the overview of the map)
      const std::vector<double> c = net ? netPolyline(*net, w >> 1) : std::vector<double>();
      if ((w & 1) == 0) {
        for (size_t i = 0; i + 1 < c.size(); i += 2) {
          line.push_back(c[i]);
          line.push_back(c[i + 1]);
        }
      } else {
        for (ptrdiff_t i = static_cast<ptrdiff_t>(c.size()) - 2; i >= 0; i -= 2) {
          line.push_back(c[static_cast<size_t>(i)]);
          line.push_back(c[static_cast<size_t>(i) + 1]);
        }
      }
      return;
    }
    const Polyline3& p = e->pl;
    const int n = static_cast<int>(p.cum.size());
    for (int i = 0; i < n; i++) {
      const size_t k = static_cast<size_t>((w & 1) == 0 ? i : n - 1 - i);
      // (of the road the car stands on, only what lies ahead)
      if (fromS >= 0 && ((w & 1) == 0 ? p.cum[k] < fromS : p.cum[k] > fromS)) continue;
      line.push_back(p.pts[k * 3]);
      line.push_back(p.pts[k * 3 + 2]);
    }
  };
  // (the road the car stands on, looked up anew by its number: the planning took a while, and what the
  // original keeps alive by holding `from` may have been dropped and loaded again here meanwhile)
  double startS = -1;
  if (const Edge* fromEdge = edges[start >> 1]) {
    projectOnPolyline(fromEdge->pl, startX, startZ, proj);
    startS = proj.s;
  }
  add(start, startS);
  for (const int w : plan->ways) add(w, -1);
  TourPreview out;
  out.plan = std::move(*plan);
  // (`Float32Array.from(line)`)
  out.line.assign(line.begin(), line.end());
  out.from = start;
  out.end = end ? *end : streetSpot("", startX, startZ, startYaw);
  co_return out;
}

/**
 * Drive to these places, one after the other, from where the car stands –
 * or along a tour.  `self`: the player drives and is shown the way;
 * otherwise it is a demonstration drive: the car drives by itself.
 */
void Game::startTrip(const std::vector<SpawnJson>& stops_, bool self, const TourPreview* tour_) {
  if (lesson || (stops_.empty() && !tour_) || (state != "map" && state != "drive" && state != "pause")) return;
  wantNet();
  lastRouteFail = RouteFailReason::None;
  // (what was handed in may be the map's own, which closing the map clears: held here for as long as it is read)
  const std::vector<SpawnJson> stops = stops_;
  const std::optional<TourPreview> tour = tour_ ? std::optional<TourPreview>(*tour_) : std::nullopt;
  if (state == "map" && mapFrom == "menu") {
    // Launched from the Main Menu map: begin a free drive at the chosen start spot and engage the planned trip once placed.
    closeMap();
    const Settings::LastStart ls = settings.lastStart;
    begin("free", ls.spawn, true, ls.address ? &*ls.address : nullptr);
    afterPlace = [this, stops, self, tour] { startTrip(stops, self, tour ? &*tour : nullptr); };
    return;
  }
  endWatch();
  routeWatch = nullptr;
  // (on foot beside the vehicle: back into the seat first; a tram is driven by hand only)
  if (walker) leaveWalk();
  if (aircraft) {
    Aircraft& plane = *aircraft;
    // the aeroplane by itself: to the (first) place chosen, at least 300 m above the ground there, circling it –
    // or down onto the runway of an airfield if the place is one
    if (!self && !stops.empty()) {
      const SpawnJson& to = stops[0];
      const std::optional<LandingRunway> field = air ? landingRunway(air->airfields, to.x, to.z) : std::nullopt;
      const double alt = std::max(plane.altitude(), groundHeight(to.x, to.z) + 300);
      const std::optional<RunwayAt> rw = plane.onGround() && air ? runwayAt(air->airfields, plane.pos.x, plane.pos.z, plane.yaw()) : std::nullopt;
      flightGoto.reset();
      flyingTo.reset();
      // (the port's, 2.1.3: on the ground away from a runway the autopilot cannot take off – it said "on", and stood still
      //  for ever; now it says why, as its own button does)
      if (plane.onGround() && !rw && !(field && field->distance < 1500)) {
        hud->message(tr("apNoRunway", settings.lang));
        if (state == "map") closeMap();
        else if (state == "pause") resume();
        return;
      }
      // (the port's, 2.1.3: round the place itself, as tight as a gentle turn allows – 1.7.7's 800 m left the place
      //  far off to the side; the playtest of 2.1.2 did not feel it flew there)
      const GotoOptions round{.radius = FLY_ORBIT};
      if (field && field->distance < 1500 && !plane.onGround()) flightAuto->land(*field->runway, field->fromSecond);
      else if (rw) {
        // on a runway: take off first, then there (stepFlight hands over once it climbs)
        flightAuto->takeoff(*rw->runway, rw->fromSecond);
        flightGoto = FlightGoto{to.x, to.z, alt};
        flyingTo = std::array<double, 2>{to.x, to.z};
      } else {
        flightAuto->goto_(to.x, to.z, alt, round);
        flyingTo = std::array<double, 2>{to.x, to.z};
      }
      flightAuto->takeOver({flight.throttle, flight.trim});
      flightTake = 0;
      apPhaseWas = flightAuto->state.phase;
      hud->message(tr("apOn", settings.lang));
    }
    if (state == "map") closeMap();
    else if (state == "pause") resume();
    return;
  }
  if (tram) {
    // the tram follows its tracks: to a place chosen by itself over them (2.1.2) – else "by itself" is its demonstration drive
    if (!self && !stops.empty()) {
      tramDriveTo(stops[0].x, stops[0].z);
      if (state == "map") closeMap();
      return;
    }
    if (!self) {
      tram->goal.reset();
      tramAuto = true;
      tramTake = 0;
      tramHeld = false;
      if (state == "map") closeMap();
      hud->message(tr("tramAutoOn", settings.lang));
    }
    return;
  }
  if (state == "map") {
    mapFrom = "drive";
    closeMap();
  } else if (state == "pause") resume();
  std::unique_ptr<AutoDriver> driver;
  if (!self) {
    // the driver has no hand for a gear lever: the car gets the automatic gearbox for it
    toAutomatic();
    Vehicle& v = *vehicle;
    v.resetDrivetrain(true);
    Controls& c = input->c;
    c.seatbelt = true;
    c.ignition = true;
    c.handbrake = 0;
    c.gear = 1;
    c.indicator = 0;
    c.hazard = false;
    AutoDriverOptions opts;
    opts.spec = v.spec;
    opts.front = def->outline.front;
    opts.truck = def->heavy;
    if (def->model == "bicycle") {
      const PlannerSettings pcfg = loadPlannerSettings();
      opts.maxSpeedKmh = (def->kind == "ebike") ? std::clamp(pcfg.ebikeSpeedKmh, 15.0, 45.0)
                                                : (def->governed > 0.0 ? def->governed : 22.0);
    } else if (def->governed > 0.0) {
      opts.maxSpeedKmh = def->governed;
    }
    // (`caps: this.def.caps` – none said: by `truck`)
    if (def->caps) opts.caps = std::optional<RuleMonitor::Caps>(RuleMonitor::Caps{def->caps->rural, def->caps->motorway});
    driver = std::make_unique<AutoDriver>(*app.world, *signals, *rules, traffic.get(), opts);
  }
  nav->clear();
  hud->routeLanes.clear();
  demo = std::make_unique<Demo>();
  demo->stops = tour ? std::vector<SpawnJson>{tour->end} : stops;
  demo->index = 0;
  demo->driver = std::move(driver);
  demo->active = !self;
  demo->look = 0;
  demo->remark = "";
  demo->takeT = 0;
  demo->held = false;
  demo->freeT = 0;
  demo->lost = 0;
  demo->searchAt = 0;
  demo->stuck = 0;
  demo->rescues = 0;
  demo->rescuedAt = -100;
  demo->autoTurned = false;
  if (tour) demo->tour = Demo::Tour{.ways = tour->plan.ways, .from = tour->from, .metres = tour->plan.metres, .fresh = tour->plan.fresh, .uniqueStreets = tour->plan.uniqueStreets, .odo = vehicle->odometer, .set = false, .line = tour->line};
  else demo->tour = std::nullopt;
  hud->clearNotices();
}

/**
 * A set route (game/routepresets.ts): planned from the road the vehicle is on through its places
 * and back, then driven by the player with the way shown, as a tour – leaving it, or driving
 * along it the other way, is a fault (RouteWatch).
 */
void Game::startPreset(const std::string& id) {
  // (2.2: the game's own routes and those of the world editor's patches – game/routeextra.h)
  const RoutePreset* preset = routePreset(id);
  const std::string lang = settings.lang;
  if (!preset || lesson) return;
  if (state == "map" && mapFrom == "menu") {
    closeMap();
    const Settings::LastStart ls = settings.lastStart;
    begin("free", ls.spawn, true, ls.address ? &*ls.address : nullptr);
    afterPlace = [this, id] { startPreset(id); };
    return;
  }
  lastRouteFail = RouteFailReason::None;
  Lane* lane = currentLane();
  const RouteGraph* g = routeGraphNow();
  if (!lane || !g) {
    // (not on a road – or the roads of the whole map are still being read)
    wantNet();
    lastRouteFail = !lane ? RouteFailReason::OffRoad : (netGaveUp ? RouteFailReason::NetFailed : RouteFailReason::NetLoading);
    hud->message(tr(lane ? "realityLoading" : "routes.noRoad", lang), tr(routeFailKey(lastRouteFail), lang));
    return;
  }
  const int from = wayOf(*lane);
  const std::optional<PresetPlan> plan = netIndex ? planPreset(*g, from, *preset, netIndex->main) : planPreset(*g, from, *preset);
  if (!plan) {
    RouteFailReason reason = RouteFailReason::Disconnected;
    if (preset->points.empty()) {
      reason = RouteFailReason::DestNoRoad;
    } else if (routeFor.noMotorway &&
               std::any_of(preset->points.begin(), preset->points.end(), [](const RoutePoint& pt) { return pt.road == "motorway"; })) {
      reason = RouteFailReason::MotorwayBan;
    } else {
      const std::vector<uint8_t> main = netIndex ? netIndex->main : mainWays(*g);
      int curWay = from;
      bool diagnosed = false;
      for (size_t i = 0; i <= preset->points.size(); i++) {
        const RoutePoint& pt = preset->points[i % preset->points.size()];
        const std::vector<int> snapped = snapPoint(*g, pt, main);
        std::vector<int> goalEdges;
        for (int w : snapped) {
          const int e = w >> 1;
          if (std::find(goalEdges.begin(), goalEdges.end(), e) == goalEdges.end()) goalEdges.push_back(e);
        }
        if (goalEdges.empty()) goalEdges = edgesNear(pt.x, pt.z, 8);
        if (goalEdges.empty()) {
          reason = RouteFailReason::DestNoRoad;
          diagnosed = true;
          break;
        }
        std::optional<std::vector<int>> leg;
        int nextWay = -1;
        for (int e : goalEdges) {
          if (e == (curWay >> 1)) {
            leg = std::vector<int>{};
            nextWay = curWay;
            break;
          }
          if (auto r = quickestToEdge(*g, curWay, e)) {
            nextWay = r->empty() ? curWay : r->back();
            leg = std::move(r);
            break;
          }
        }
        if (!leg) {
          reason = diagnoseNoRoute(*g, curWay, goalEdges, routeFor);
          diagnosed = true;
          break;
        }
        curWay = nextWay;
      }
      if (!diagnosed) reason = diagnoseNoRoute(*g, from, edgesNear(preset->points[0].x, preset->points[0].z, 8), routeFor);
    }
    lastRouteFail = reason;
    hud->message(tr("routes.none", lang), tr(routeFailKey(reason), lang));
    return;
  }
  const NetData* net = netIndex ? netIndex->net.get() : nullptr;
  TourPreview way;
  way.plan = TourPlan{.ways = plan->ways, .metres = plan->metres, .fresh = plan->metres, .again = 0, .valued = plan->metres};
  way.line = routeLine(*g, from, plan->ways, net ? std::function<std::vector<double>(int)>([net](int e) { return netPolyline(*net, e); }) : nullptr);
  way.from = from;
  const RoutePoint& p0 = preset->points[0];
  const std::string name = routeNameOf(preset->id, lang) ? *routeNameOf(preset->id, lang) /* 2.6 lane x */ : tr("routes." + preset->id + ".name", lang);
  way.end = streetSpot(name, p0.x, p0.z, 0);
  // --- 2.6 lane c: a scene's "drive" has the autopilot drive the set route (game_scene.cpp) ---
  const bool byItself = c26 && c26->presetByItself;
  startTrip({}, !byItself, &way);
  // (2.6 lane x: an exam route of a patch is judged as strictly as the test)
  if (routeKindOf(preset->id) == "exam") rules->strict = true;
  if (!demo || byItself) return;
  // --- end 2.6 lane c ---
  routeWatch = std::make_unique<RouteWatch>(from, plan->ways);
  hud->message(name, tr("routes.started", lang, {{"km", formatUnit(plan->metres / 1000, Unit::Kilometer, lang, 1)}}));
}

/** The drive is over: the car has arrived, the player takes it over, or there is no way to go on. */
void Game::endDemo(const std::string& why_, const std::string& detailKey) {
  if (!this->demo) return;
  // (`why` may be a text of the drive that ends here)
  const std::string why = why_;
  const std::unique_ptr<Demo> demo = std::move(this->demo);
  this->demo = nullptr;
  routeWatch = nullptr;
  // a tour is kept with its date – also one given up half-way (skipped when unique counting is paused)
  if (demo->tour && countUniqueStreets) {
    const double driven = vehicle->odometer - demo->tour->odo;
    if (driven > 200) {
      TourRecord record;
      record.date = isoNow();
      record.planned = jsRound(demo->tour->metres);
      record.driven = jsRound(driven);
      record.fresh = jsRound(demo->tour->fresh);
      record.done = why == "arrived";
      record.line = thinLine(demo->tour->line);
      record.prefs = settings.tourPrefs;
      record.uniqueStreets = demo->tour->uniqueStreets;
      saveTour(record);
    }
  }
  nav->clear();
  hud->routeLanes.clear();
  hud->backboneRouteLine.clear();
  seamlessRoute.reset();
  rules->allowed = nullptr;
  Controls& c = input->c;
  c.indicator = 0;
  const std::string lang = settings.lang;
  if (why == "arrived") {
    // (the car that drove by itself is left standing; the player's own stays in the player's hands)
    if (demo->active) c.handbrake = 1;
    audio->click("chime");
    const auto km = [&](double m) { return formatUnit(m / 1000, Unit::Kilometer, lang, 1); };
    if (demo->tour) hud->message(tr("tourDone", lang), tr("tourResult", lang, {{"km", km(vehicle->odometer - demo->tour->odo)}, {"fresh", km(demo->tour->fresh)}, {"again", km(jsMax(0, demo->tour->metres - demo->tour->fresh))}}));
    else hud->message(tr("demoArrived", lang));
  } else if (why == "lost") {
    if (demo->active) c.handbrake = 1;
    hud->message(tr("demoNoRoute", lang), detailKey.empty() ? std::string() : tr(detailKey, lang));
  } else if (why == "ended") {
    if (demo->active) c.handbrake = 1;
    hud->message(tr("tripEnded", lang));
    if (pre3dTrackReturn_.valid && pre3dTrackReturn_.fromState == "drive" && state == "drive") {
      const SpawnJson retSpot = pre3dTrackReturn_.spot;
      const std::optional<VehicleKind> prevVeh = pre3dTrackReturn_.prevVehicle;
      pre3dTrackReturn_.valid = false;
      if (prevVeh && !prevVeh->empty() && settings.vehicle != *prevVeh && VEHICLES.find(*prevVeh)) {
        settings.vehicle = *prevVeh;
        AddressHit retAddr;
        retAddr.x = retSpot.x;
        retAddr.z = retSpot.z;
        retAddr.label = retSpot.name;
        begin("free", settings.lastStart.spawn, true, &retAddr);
      } else {
        state = "pause";
        teleportSpot(retSpot);
      }
    }
  } else hud->message(tr("demoTaken", lang), tr("demoTakenSub", lang));
}

/** Where the demonstration drive is heading: the route to the next of its places. */
void Game::updateDemo(double dt, PlayerState& p) {
  Demo& demo = *this->demo;
  Lane* lane = currentLane();
  const AutoCommand* cmd = demo.active && demo.driver ? &demo.driver->cmd : nullptr;
  const std::string lang = settings.lang;
  // The end of a street the way leads back out of: the car is turned round on the spot.
  // (Turning in the road means going back and forth, which the driver of this drive does not do.)
  if (cmd && cmd->turnRound) {
    const Lane& to = *cmd->turnRound->to;
    lanePoint(to, jsMin(3, to.len / 2), smp);
    const double y = app.world->surfaceAt(smp.x, smp.z, smp.y + 1.5, hit) ? hit.y : smp.y;
    putOnRoad(Spot{.x = smp.x, .y = y, .z = smp.z, .yaw = jsAtan2(-smp.tx, -smp.tz)});
    camSnap = true;
    hud->message(tr("demoTurned", lang));
    return;
  }
  // Standing, and not for a light, a line or traffic: something is in the way that the driver
  // cannot pass (a fault of the map), or the car has left the road.  It is put back into its
  // lane a little further on.  (Waiting for others who do not move either: after a long while, too.)
  if (!cmd || demo.held || std::fabs(p.speed) > 0.3) demo.stuck = 0;
  else if (!nav->busy()) demo.stuck = 0;
  else if (cmd->waiting && lane) demo.stuck += (cmd->remark == "red" || cmd->remark == "emergency" || cmd->remark == "corridor") ? 0 : dt * 0.45;
  else demo.stuck += dt;
  if (demo.stuck > 7) {
    demo.stuck = 0;
    // (put further on each time it is stuck again soon after: past whatever stands in the way)
    demo.rescues = time - demo.rescuedAt < 60 ? demo.rescues + 1 : 0;
    demo.rescuedAt = time;
    const Place g = lane ? Place{.x = p.x, .z = p.z, .yaw = p.yaw} : Place{.x = lastGood.x, .z = lastGood.z, .yaw = lastGood.yaw};
    const std::optional<Spot> spot = freeSpot(g.x, g.z, g.yaw, 8 + 14 * demo.rescues);
    if (spot) {
      putOnRoad(*spot);
      camSnap = true;
      hud->message(tr("demoRescued", lang));
      return;
    }
    if (!lane) {
      lastRouteFail = RouteFailReason::OffRoad;
      endDemo("lost", routeFailKey(RouteFailReason::OffRoad));
      return;
    }
  }
  if (!lane) {
    // not on a road of the network (a yard, a field): there is no way from here
    demo.lost += dt;
    if (demo.lost > 4 && !nav->busy()) {
      lastRouteFail = RouteFailReason::OffRoad;
      endDemo("lost", routeFailKey(RouteFailReason::OffRoad));
    }
    return;
  }
  const bool last = demo.index >= static_cast<int>(demo.stops.size()) - 1;
  const SpawnJson& stop = demo.stops[static_cast<size_t>(demo.index)];
  if (!nav->busy()) {
    bool found = false;
    RouteFailReason failReason = RouteFailReason::Disconnected;
    std::optional<Demo::Tour>& tour = demo.tour;
    const RouteGraph* gNow = routeGraphNow();
    // (the roads of the whole map are still being read: a moment – 2.0: or never, when they could not be read)
    if (!gNow && !backbone) {
      if (netGaveUp) {
        lastRouteFail = RouteFailReason::NetFailed;
        endDemo("lost", routeFailKey(RouteFailReason::NetFailed));
      }
      return;
    }
    // (a search that finds no way runs through the roads of the whole map: not every picture, then)
    if (time < demo.searchAt) return;
    {
      const int here = wayOf(*lane);
      std::optional<std::vector<int>> ways;
      std::vector<int> candidates;
      if (gNow) {
        // 3D Navigator & LaneGraph always operate strictly on the real 3D road graph (`*gNow`),
        // never on the augmented 2D bike/footpath planner graph whose synthetic ways have no 3D lanes.
        const RouteGraph& g = *gNow;
        nav->net = gNow;
        if (tour) {
          // Ensure tour ways are sanitized onto the real 3D base graph (no synthetic footpaths or duplicates).
          if (!tour->set) {
            std::vector<int> full;
            full.reserve(1 + tour->ways.size());
            if (tour->from >= 0) full.push_back(tour->from);
            full.insert(full.end(), tour->ways.begin(), tour->ways.end());
            std::vector<int> clean = sanitizeWaysFor3d(g, full);
            if (!clean.empty()) {
              tour->from = clean.front();
              tour->ways.assign(clean.begin() + 1, clean.end());
            }
          }
          // If already on `tour->from` or slightly ahead on the initial stretch of `tour->ways`,
          // continue forward without doubling back or duplicating `here` as the first step.
          if (here == tour->from) {
            std::vector<int> rest = tour->ways;
            while (!rest.empty() && rest.front() == here) rest.erase(rest.begin());
            ways = std::move(rest);
          } else {
            size_t hitIdx = tour->ways.size();
            const size_t scanEnd = std::min<size_t>(tour->ways.size(), 24);
            for (size_t k = 0; k < scanEnd; ++k) {
              if (tour->ways[k] == here) {
                hitIdx = k;
                break;
              }
            }
            if (hitIdx < tour->ways.size()) {
              std::vector<int> rest(tour->ways.begin() + static_cast<std::ptrdiff_t>(hitIdx + 1), tour->ways.end());
              while (!rest.empty() && rest.front() == here) rest.erase(rest.begin());
              ways = std::move(rest);
            } else {
              std::optional<std::vector<int>> lead = quickest(g, here, tour->from);
              if (!lead) {
                if (auto priv = quickestTimedOpt(g, here, tour->from, RouteOptions{.allowPrivateAccess = true})) lead = std::move(priv->ways);
              }
              if (lead) {
                for (int tw : tour->ways) {
                  if (!lead->empty() && lead->back() == tw) continue;
                  lead->push_back(tw);
                }
                while (!lead->empty() && lead->front() == here) lead->erase(lead->begin());
                ways = std::move(lead);
              } else {
                failReason = diagnoseNoRoute(g, here, {tour->from >> 1}, routeFor);
              }
            }
          }
        } else {
          // Always try local gNow first whenever it has candidate edges near stop (even > MACRO_SIZE),
          // falling back to backbone only if gNow does not cover the destination or cannot reach it.
          candidates = edgesNear(stop.x, stop.z, 8);
          const auto tryPlan = [&](int startWay, const RouteOptions& opt) -> std::optional<std::vector<int>> {
            for (int edge : candidates) {
              if (edge == (startWay >> 1)) return std::vector<int>{};
              if (auto r = quickestToEdgeOpt(g, startWay, edge, opt)) return r;
            }
            return std::nullopt;
          };
          if (!candidates.empty()) {
            // 1. Strict search across up to 8 candidate destination edges
            ways = tryPlan(here, RouteOptions{});
            // 2. Fallback: allow exiting/entering multi-hop private yards (RG_NO_ENTRY) with steep +1800 s penalty
            if (!ways) ways = tryPlan(here, RouteOptions{.allowPrivateAccess = true});
            // 3. Recovery for dead-end / private-track barriers without TURN_UTURN: check opposite lane (here ^ 1)
            if (!ways && demo.active && !demo.autoTurned && std::fabs(p.speed) < 5.0) {
              const int opp = here ^ 1;
              if (opp >= 0 && opp < g.n && g.len[static_cast<size_t>(opp)] > 0) {
                std::optional<std::vector<int>> oppWays = tryPlan(opp, RouteOptions{});
                if (!oppWays) oppWays = tryPlan(opp, RouteOptions{.allowPrivateAccess = true});
                if (oppWays) {
                  std::optional<Spot> turnSpot;
                  if (const LaneGraph::EdgeLanes* el = lanes->edgeLanes[lane->edge->id]) {
                    const std::vector<Lane*>& oppLanes = (opp & 1) == 0 ? el->fwd : el->back;
                    if (!oppLanes.empty()) {
                      const Lane& to = *oppLanes[0];
                      projectOnPolyline(to.edge->pl, p.x, p.z, proj);
                      const double rawS = to.dir > 0 ? proj.s - to.s0 : to.s0 - proj.s;
                      const double margin = jsMin(3.0, to.len * 0.5);
                      const double atS = jsMax(margin, jsMin(to.len - margin, rawS));
                      lanePoint(to, atS, smp);
                      const double oppYaw = jsAtan2(-smp.tx, -smp.tz);
                      turnSpot = freeSpot(smp.x, smp.z, oppYaw, 0);
                      if (!turnSpot) {
                        const double y = app.world->surfaceAt(smp.x, smp.z, smp.y + 1.5, hit) ? hit.y : smp.y;
                        turnSpot = Spot{.x = smp.x, .y = y, .z = smp.z, .yaw = oppYaw};
                      }
                    }
                  }
                  if (!turnSpot) turnSpot = freeSpot(p.x, p.z, p.yaw + PI, 0);
                  if (turnSpot) {
                    putOnRoad(*turnSpot);
                    demo.autoTurned = true;
                    demo.searchAt = 0;
                    demo.lost = 0;
                    camSnap = true;
                    hud->message(tr("demoTurned", lang));
                    return;
                  }
                }
              }
            }
          }
        }
      }
      if (!ways && !tour && backbone) {
        if (auto sr = planSeamlessRoute(p.x, p.z, stop.x, stop.z, here)) {
          seamlessRoute = std::move(*sr);
          hud->backboneRouteLine = seamlessRoute->line;
          if (!seamlessRoute->localWays.empty()) {
            if (gNow) nav->net = gNow;
            nav->setWays(seamlessRoute->localWays, *lane, false);
          }
          found = true;
        }
      } else if (ways) {
        seamlessRoute.reset();
        hud->backboneRouteLine.clear();
        nav->setWays(*ways, *lane, tour.has_value());
        if (tour) tour->set = true;
        found = true;
      }
      if (!found) {
        if (!gNow) failReason = netGaveUp ? RouteFailReason::NetFailed : RouteFailReason::NetLoading;
        else if (!tour) failReason = diagnoseNoRoute(*gNow, here, candidates, routeFor);
        lastRouteFail = failReason;
      }
    }
    if (!found) {
      // no way there from here (yet): try again shortly – three times –, then give up
      nav->clear();
      demo.searchAt = time + 1;
      demo.lost += 1.2;
      if (demo.lost > 3) endDemo("lost", routeFailKey(failReason));
      return;
    }
    demo.lost = 0;
    lastRouteFail = RouteFailReason::None;
    hud->routeLanes = *nav->routeLanes;
    rules->allowed = allowedAlong(*nav->routeLanes);
  }
  // where the car that drives by itself comes to a halt: at the last place – on a tour, which may
  // pass that place before, only once the end is near
  if (demo.driver) demo.driver->halt = last && (!demo.tour || nav->left() <= 1) ? std::optional<AutoDriver::Halt>(AutoDriver::Halt{.x = stop.x, .z = stop.z}) : std::nullopt;
  const NavHint& h = nav->update(dt, lane, laneFront(), p.x, p.z);
  // a set route: kept – or left, or driven the other way (game/routepresets.ts)
  const std::optional<RouteFault> off = routeWatch ? routeWatch->update(wayOf(*lane), vehicle->odometer) : std::nullopt;
  if (off) rules->note(*off, *off == "routeReverse" ? "major" : "minor", {}, 20);
  // (the display keeps the lanes themselves, not the navigation's list: another route is one of other lanes)
  if (hud->routeLanes != *nav->routeLanes) {
    hud->routeLanes = *nav->routeLanes;
    rules->allowed = allowedAlong(*nav->routeLanes);
  }
  if (h.done && !last) {
    demo.index++;
    demo.autoTurned = false;
    nav->clear();
    audio->click("chime");
    hud->message(tr("demoStop", lang, {{"n", demo.index}}));
  } else if (h.done && !demo.active) endDemo("arrived");
}

/**
 * Take over a car of the traffic watched – any car, a bus, an emergency
 * vehicle: a free drive from where it is, as the game's vehicle nearest to
 * it (game/takeover.ts takeKindOf), standing at first – a bus on a line
 * shown its line's way.  The vehicle chosen in the menu stays what it was.
 */
void Game::takeOverCar(int id) {
  TrafficCar* car = nullptr;
  for (TrafficCar* c : traffic->cars) {
    if (c->id == id) {
      car = c;
      break;
    }
  }
  if (!car) return;
  const std::string lang = settings.lang;
  // (`car.drawn ?? car`)
  const Place d = car->drawn ? Place{.x = car->drawn->x, .z = car->drawn->z, .yaw = car->drawn->yaw} : Place{.x = car->x, .z = car->z, .yaw = car->yaw};
  const VehicleKind kind = takeKindOf(car->style);
  const std::optional<BusOnLine> line = car->bus ? car->bus->line : std::nullopt;
  TransitSource* src = line ? transitData() : nullptr;
  std::optional<TourPreview> way;
  if (line && src) {
    TakeOver at = lineTakeOver(*src, line->index, line->k);
    at.x = d.x;
    at.z = d.z;
    at.yaw = d.yaw;
    at.stop = "";
    way = lineWay(*src, at);
  }
  const int paint = !car->em && !car->bus ? car->color : -1;
  const bool taxi = car->taxi;  // (2.6 lane n)
  endWatch(false);
  if (demo) endDemo("ended");
  const VehicleKind was = settings.vehicle;
  settings.vehicle = kind;
  // --- 2.6 lane cars: a real car of the traffic is driven as that car ---
  const std::string wasModel = settings.carModel;
  const int bodyOf = carModelOfStyle(car->style);
  settings.carModel = bodyOf >= 0 ? carModels()[static_cast<size_t>(bodyOf)].id : "";
  // --- lane cars: end ---
  parkedAt = Place{.x = d.x, .z = d.z, .yaw = d.yaw};
  // (it keeps the drive from beginning on foot)
  intoParked = true;
  const AddressHit at{.label = tr("mapPlace", lang), .street = "", .x = d.x, .z = d.z, .exact = true};
  try {
    begin("free", 0, true, &at);
  } catch (...) {
    settings.vehicle = was;
    settings.carModel = wasModel;   // (2.6 lane cars)
    throw;
  }
  settings.vehicle = was;
  settings.carModel = wasModel;   // (2.6 lane cars)
  // --- 2.6 lane n --- (a taxi stays one: the bus lanes whose plate lets taxis on are its to drive along)
  if (rules) rules->taxi = taxi;
  // --- lane n: end ---
  // (a car of the traffic: in its paint)
  if (PlayerCar* pc = paint >= 0 && def->model == "car" ? playerCar() : nullptr) pc->exterior.setPaint(paint);   // (2.6 lane cars: whichever body)
  if (way) afterPlace = [this, way] { startTrip({}, true, &*way); };
  // (a bus of a line stays one: its display goes on saying which)
  if (line) {
    busLineRef = line->ref;
    busLineTo = line->to;
  }
  hud->message(tr("watchTakenVehicle", lang, {{"what", tr(VEHICLES.at(kind).name, lang)}}));
}

/** Does the autopilot drive now (the car's, or the tram's), without the player at the controls? */
bool Game::autopilotDriving() {
  // (later: lessonWatch – game.ts:3497)
  return (demo && demo->active && demo->driver && !demo->held) || (tramAuto && !tramHeld);
}

/**
 * The wishes for a tour (settings.tourPrefs) as the planner takes them:
 * motorways and expressways left out altogether if so wished; main roads
 * still used to get somewhere but not looked for; streets of the kind of
 * houses asked for (from the far view's buildings) more welcome than others.
 */
Game::TourWishes Game::tourWishes(const RouteGraph& g_) {
  // (the wishes are kept by the planner while it plans – a slice at a time –: what they look at is held by value,
  // the network and the far view by their address, which is theirs for as long as the map is open)
  const TourPrefs p = settings.tourPrefs;
  const RouteGraph* g = &g_;
  TourWishes out;
  if (p.noMotorway || p.noExpress) {
    out.avoid = [p, g](int w) {
      const int cls = g->cls[static_cast<size_t>(w)];
      return (p.noMotorway && cls <= MOTORWAY_LINK) || (p.noExpress && cls >= TRUNK && cls <= TRUNK_LINK);
    };
  }
  const FarTerrain* far = this->far.get();
  const auto kind = [far, g](int e) -> int {
    const size_t k = static_cast<size_t>(e) * 2;
    return far->data ? farBuilt(*far->data, (static_cast<double>(g->x1[k]) + static_cast<double>(g->x1[k + 1])) / 2, (static_cast<double>(g->z1[k]) + static_cast<double>(g->z1[k + 1])) / 2) : -1;
  };
  // welcome by the buildings along the street: none, small houses, rows and blocks, tall ones
  std::optional<std::array<double, 4>> by;
  if (p.mostly == "small") by = std::array<double, 4>{0.35, 2.5, 0.6, 0.3};
  else if (p.mostly == "town") by = std::array<double, 4>{0.25, 0.7, 1.8, 2.5};
  else if (p.mostly == "country") by = std::array<double, 4>{2.2, 0.7, 0.4, 0.3};
  if (p.noMain || by) {
    out.like = [p, g, by, kind](int e) -> double {
      const int c = g->cls[static_cast<size_t>(e) * 2];
      const bool main = c >= PRIMARY && c <= SECONDARY_LINK;
      const int k = by ? kind(e) : -1;
      return (p.noMain && main ? 0.15 : 1) * (by && k >= 0 ? (*by)[static_cast<size_t>(k)] : 1);
    };
  }
  return out;
}

// -----------------------------------------------------------------------------
// 3.0.3: Zone Road-km Analyzer, Multi-Day Transport/Bike-Safe Planner & Recalculator
// -----------------------------------------------------------------------------

void Game::setCountUniqueStreets(bool on) {
  const bool changed = (countUniqueStreets != on);
  countUniqueStreets = on;
  if (!on && path) path->breakLine();
  gpsNavCfg.countForUnique = on;
  saveGpsConfig(gpsNavCfg);
  if (gpsNav) gpsNav->setCountingUnique(on);
  if (changed) {
    PlannerSettings ps = loadPlannerSettings();
    if (ps.countUniqueStreets != on) {
      ps.countUniqueStreets = on;
      savePlannerSettings(ps);
    }
  }
}

void Game::markKnownDrivenEdges(const RouteGraph& g, std::vector<uint8_t>& known, bool strictOverlap) const {
  const size_t nEdges = static_cast<size_t>(g.n) >> 1;
  const size_t pathSz = path ? path->points.size() : 0;
  const size_t gpsSz = (gpsNav && gpsNav->active()) ? gpsNav->countedWorldLine().size() : 0;
  const uint64_t trkRev = gpsTracksRevision();
  const double now = plat::nowMs();
  if (cachedKnownN_ == g.n && cachedKnownMask_.size() == nEdges &&
      cachedKnownPathSz_ == pathSz && cachedKnownGpsSz_ == gpsSz &&
      cachedKnownTracksRev_ == trkRev && cachedKnownStrict_ == strictOverlap &&
      (now - cachedKnownAtMs_) < 5000.0) {
    known = cachedKnownMask_;
    return;
  }

  known.assign(nEdges, 0);
  // Use a tight 7 m match radius for exact simulator 3D polylines (driven path & past tours) so driving
  // one carriageway or parallel cycleway never falsely marks an adjacent street 8..14 m away as driven.
  if (path && path->points.size() >= 4) {
    markEdgesNearLine(g, path->points, 7.0, known, strictOverlap);
  }
  for (const TourRecord& tr : loadTours()) {
    if (tr.line.size() >= 4) markEdgesNearLine(g, tr.line, 7.0, known, strictOverlap);
  }
  const double qnan = std::numeric_limits<double>::quiet_NaN();
  for (const GpsTrackRecord& rec : loadGpsTracks()) {
    if (!rec.countForUnique || rec.points.size() < 2) continue;
    std::vector<double> line;
    line.reserve(rec.points.size() * 2);
    for (const GpxTrackPoint& pt : rec.points) {
      if (!pt.counted) {
        if (!line.empty() && std::isfinite(line.back())) {
          line.push_back(qnan);
          line.push_back(qnan);
        }
        continue;
      }
      const auto [wx, wz] = (app.mapSource && app.mapSource->isSeamless())
                                ? app.mapSource->latLonToWorld(pt.lat, pt.lon)
                                : latLonToWorld(pt.lat, pt.lon);
      line.push_back(wx);
      line.push_back(wz);
    }
    if (line.size() >= 4) markEdgesNearLine(g, line, 16.0, known, strictOverlap);
  }
  if (gpsNav && gpsNav->active()) {
    const std::vector<double>& activeCounted = gpsNav->countedWorldLine();
    if (activeCounted.size() >= 4) markEdgesNearLine(g, activeCounted, 16.0, known, strictOverlap);
  }
  cachedKnownMask_ = known;
  cachedKnownN_ = g.n;
  cachedKnownPathSz_ = pathSz;
  cachedKnownGpsSz_ = gpsSz;
  cachedKnownTracksRev_ = trkRev;
  cachedKnownAtMs_ = now;
  cachedKnownStrict_ = strictOverlap;
}

std::optional<AvoidRoad> Game::pickRoadAtForMap(double wx, double wz, bool entireStreet) {
  wantNet();
  const RouteGraph* g = routeGraphNow();
  if (!g && app.map && app.map->pieces && lanes && app.world && app.world->edges.count() > 0) {
    routeGraph = routeGraphOf(*lanes, true);
    g = &*routeGraph;
  }
  if (!g) return std::nullopt;
  return pickRoadAtPoint(*g, app.world, wx, wz, entireStreet);
}

std::vector<RouteStreetItem> Game::routeStreetsForMap(const std::vector<int>& ways, const std::vector<double>& line) {
  const RouteGraph* g = routeGraphNow();
  if (!g && app.map && app.map->pieces && lanes && app.world && app.world->edges.count() > 0) {
    routeGraph = routeGraphOf(*lanes, true);
    g = &*routeGraph;
  }
  if (!g) return {};
  const FarGround* fg = (far && far->data) ? &*far->data : nullptr;
  const PlannerSettings pcfg = loadPlannerSettings();
  if (!ways.empty()) {
    return extractRouteStreets(ways, *g, app.world, fg, pcfg.avoidRoads);
  }
  return extractLineStreets(line, *g, app.world, fg, pcfg.avoidRoads);
}

std::pair<const RouteGraph*, const OsmAugmentedGraph*> Game::activePlannerGraph(bool includeBikeFootpaths) {
  const RouteGraph* base = routeGraphNow();
  if (!base && app.map && app.map->pieces && lanes && app.world && app.world->edges.count() > 0) {
    routeGraph = routeGraphOf(*lanes, true);
    base = &*routeGraph;
  }
  if (!base) return {nullptr, nullptr};
  if (!includeBikeFootpaths || osmBikePaths_.empty()) return {base, nullptr};
  if (!osmAugGraph_ || osmAugBaseN_ != base->n || osmAugPathsVer_ != osmBikePaths_.version) {
    osmAugGraph_ = augmentRouteGraphWithOsmPaths(*base, osmBikePaths_);
    osmAugBaseN_ = base->n;
    osmAugPathsVer_ = osmBikePaths_.version;
  }
  return {&osmAugGraph_->graph, &*osmAugGraph_};
}

void Game::requestOsmBikePathsForBox(double minX, double minZ, double maxX, double maxZ) {
  if (!std::isfinite(minX) || !std::isfinite(minZ) || !std::isfinite(maxX) || !std::isfinite(maxZ)) return;
  if (osmBikePaths_.coversBox(minX, minZ, maxX, maxZ, 120.0)) return;
  const double now = plat::nowMs();
  if (osmPathsFetching_ || (now - osmPathsLastTryMs_ < 8000.0)) return;
  ensureOsmBikePathsForBox(minX, minZ, maxX, maxZ).detach();
}

Task<void> Game::ensureOsmBikePathsForBox(double minX, double minZ, double maxX, double maxZ) {
  if (osmBikePaths_.coversBox(minX, minZ, maxX, maxZ, 120.0)) co_return;
  if (osmPathsFetching_) co_return;
  const std::shared_ptr<bool> guard = osmLifeGuard_.alive;
  const auto toLatLon = [this](double wx, double wz) -> std::pair<double, double> {
    if (app.mapSource && app.mapSource->isSeamless()) return app.mapSource->worldToLatLon(wx, wz);
    return worldToLatLon(wx, wz);
  };
  const auto fromLatLon = [this](double lat, double lon) -> std::pair<double, double> {
    if (app.mapSource && app.mapSource->isSeamless()) return app.mapSource->latLonToWorld(lat, lon);
    return latLonToWorld(lat, lon);
  };
  const double pad = 450.0;
  const auto [lat0, lon0] = toLatLon(minX - pad, maxZ + pad);
  const auto [lat1, lon1] = toLatLon(maxX + pad, minZ - pad);
  const double sLat = std::min(lat0, lat1);
  const double nLat = std::max(lat0, lat1);
  const double wLon = std::min(lon0, lon1);
  const double eLon = std::max(lon0, lon1);
  if (!std::isfinite(sLat) || !std::isfinite(nLat) || !std::isfinite(wLon) || !std::isfinite(eLon)) co_return;

  // Coarse 0.05 deg cache key around box centre (~5.5 km) so nearby views reuse one cached Overpass fetch.
  const double cLat = 0.5 * (sLat + nLat);
  const double cLon = 0.5 * (wLon + eLon);
  const std::string key = std::to_string(static_cast<int>(std::llround(cLat * 20.0))) + "_" +
                          std::to_string(static_cast<int>(std::llround(cLon * 20.0)));
  if (key == osmPathsLastKey_ && !osmBikePaths_.empty()) co_return;

  osmPathsFetching_ = true;
  osmPathsLastTryMs_ = plat::nowMs();
  std::optional<OsmPathNetwork> fetched = co_await fetchOverpassBikeablePaths(sLat, wLon, nLat, eLon, fromLatLon, key);
  if (!*guard) co_return;
  osmPathsFetching_ = false;
  if (fetched && !fetched->empty()) {
    const int nextVer = osmBikePaths_.version + 1;
    osmBikePaths_ = std::move(*fetched);
    osmBikePaths_.version = nextVer;
    osmPathsLastKey_ = key;
    osmAugGraph_.reset();
    if (bigMap && bigMap->isOpen()) {
      bigMap->onOsmBikePathsLoaded();
    }
  }
}

ZoneRoadStats Game::analyzeZoneRoadsForMap(
    const PlanZone& zone,
    const ZoneFilters& filters,
    const TransportMode& transport) {
  wantNet();
  const bool wantBikePaths =
      (transport == "bicycle" || transport == "ebike" || transport == "foot") &&
      (filters.includeFootpaths || filters.includeCycleways);
  if (wantBikePaths && zone.valid()) {
    const double zMinX = zone.kind == "circle" ? (zone.cx - zone.radiusM) : zone.minX;
    const double zMaxX = zone.kind == "circle" ? (zone.cx + zone.radiusM) : zone.maxX;
    const double zMinZ = zone.kind == "circle" ? (zone.cz - zone.radiusM) : zone.minZ;
    const double zMaxZ = zone.kind == "circle" ? (zone.cz + zone.radiusM) : zone.maxZ;
    requestOsmBikePathsForBox(zMinX, zMinZ, zMaxX, zMaxZ);
  }
  const auto [g, aug] = activePlannerGraph(wantBikePaths);
  (void)aug;
  if (!g) return ZoneRoadStats{};

  std::vector<uint8_t> known;
  if (filters.excludeAlreadyDriven) {
    known.assign(static_cast<size_t>(g->n) >> 1, 0);
    markKnownDrivenEdges(*g, known, filters.strictEdgeOverlapMatch);
  }
  const BigMapHost::Tramways* trams = tramways();
  return analyzeZoneRoads(
      *g, app.world, trams ? &trams->tracks : nullptr,
      zone, filters, transport,
      known.empty() ? nullptr : &known);
}

ZoneCoverageOverlay Game::zoneCoverageOverlayForMap(
    const PlanZone& zone,
    const ZoneFilters& filters,
    const TransportMode& transport) {
  wantNet();
  const bool wantBikePaths =
      (transport == "bicycle" || transport == "ebike" || transport == "foot") &&
      (filters.includeFootpaths || filters.includeCycleways);
  const auto [g, aug] = activePlannerGraph(wantBikePaths);
  (void)aug;
  if (!g) return ZoneCoverageOverlay{};
  std::vector<uint8_t> known(static_cast<size_t>(g->n) >> 1, 0);
  markKnownDrivenEdges(*g, known, filters.strictEdgeOverlapMatch);
  return buildZoneCoverageOverlay(*g, app.world, zone, filters, transport, &known);
}

Task<std::optional<SavedPlan>> Game::planMultiDayForMap(
    MultiDayRequest req,
    std::function<void(double share)> progress) {
  auto userDetailed = std::move(req.detailedProgress);
  double hiShare = 0.0;
  auto emitStage = [&](const std::string& stage, double rawShare) {
    const double s = std::clamp(rawShare, 0.0, 1.0);
    if (s > hiShare) hiShare = s;
    if (progress) progress(hiShare);
    if (userDetailed) {
      PlanProgressInfo info;
      info.stage = stage;
      info.share = hiShare;
      userDetailed(info);
    }
  };

  if (netRetryAt > plat::nowMs()) netRetryAt = 0;
  wantNet();
  if (app.map && app.map->pieces && !routeGraphNow() && !netGaveUp) {
    emitStage("net", 0.02);
    const double waitStart = plat::nowMs();
    constexpr double MAX_WAIT_MS = 12000.0;
    while (!routeGraphNow() && !netGaveUp && bigMap && bigMap->isOpen()) {
      const double elapsed = plat::nowMs() - waitStart;
      if (elapsed >= MAX_WAIT_MS) break;
      emitStage("net", 0.02 + 0.08 * std::min(1.0, elapsed / MAX_WAIT_MS));
      co_await plat::sleep(150);
    }
  }
  const bool wantBikePaths =
      (req.transport == "bicycle" || req.transport == "ebike" || req.transport == "foot") &&
      (req.filters.includeFootpaths || req.filters.includeCycleways);
  if (wantBikePaths && req.zone.valid()) {
    const double zMinX = req.zone.kind == "circle" ? (req.zone.cx - req.zone.radiusM) : req.zone.minX;
    const double zMaxX = req.zone.kind == "circle" ? (req.zone.cx + req.zone.radiusM) : req.zone.maxX;
    const double zMinZ = req.zone.kind == "circle" ? (req.zone.cz - req.zone.radiusM) : req.zone.minZ;
    const double zMaxZ = req.zone.kind == "circle" ? (req.zone.cz + req.zone.radiusM) : req.zone.maxZ;
    if (!osmBikePaths_.coversBox(zMinX, zMinZ, zMaxX, zMaxZ, 120.0)) {
      emitStage("osm", std::max(hiShare, 0.10));
      requestOsmBikePathsForBox(zMinX, zMinZ, zMaxX, zMaxZ);
      const double w0 = plat::nowMs();
      constexpr double MAX_OSM_WAIT_MS = 3500.0;
      while (osmPathsFetching_ && (plat::nowMs() - w0) < MAX_OSM_WAIT_MS) {
        const double frac = std::min(1.0, (plat::nowMs() - w0) / MAX_OSM_WAIT_MS);
        emitStage("osm", 0.10 + 0.08 * frac);
        co_await plat::sleep(120);
      }
    }
  }
  const auto [g, aug] = activePlannerGraph(wantBikePaths);
  if (!g) co_return std::nullopt;
  req.extraPaths = aug;

  if (req.filters.excludeAlreadyDriven && req.knownEdges.empty()) {
    req.knownEdges.assign(static_cast<size_t>(g->n) >> 1, 0);
    markKnownDrivenEdges(*g, req.knownEdges, req.filters.strictEdgeOverlapMatch);
  }
  if (!req.farGround && far && far->data) req.farGround = &*far->data;
  req.seed = tourSeed++;
  const BigMapHost::Tramways* trams = tramways();
  const NetData* netPtr = netIndex ? netIndex->net.get() : nullptr;

  // Map planMultiDayZone [0..1] cleanly into [routeBase..1.0] so progress NEVER jumps backwards!
  const double routeBase = std::clamp(hiShare, 0.0, 0.20);
  if (userDetailed) {
    req.detailedProgress = [userDetailed, &hiShare, routeBase](const PlanProgressInfo& raw) {
      PlanProgressInfo mapped = raw;
      const double mShare = routeBase + std::clamp(raw.share, 0.0, 1.0) * (1.0 - routeBase);
      if (mShare > hiShare) hiShare = mShare;
      mapped.share = hiShare;
      userDetailed(mapped);
    };
  }
  std::function<void(double)> mappedSimple;
  if (progress) {
    mappedSimple = [progress, &hiShare, routeBase](double s) {
      const double mShare = routeBase + std::clamp(s, 0.0, 1.0) * (1.0 - routeBase);
      if (mShare > hiShare) hiShare = mShare;
      progress(hiShare);
    };
  }
  co_return co_await planMultiDayZone(
      *g, app.world, netPtr, trams ? &trams->tracks : nullptr,
      std::move(req), std::move(mappedSimple));
}

Task<std::optional<SavedPlan>> Game::togglePlanDeadEndsForMap(
    const SavedPlan& basePlan,
    bool includeDeadEnds,
    const PlannerSettings& settings,
    std::function<void(const PlanProgressInfo&)> progress) {
  wantNet();
  const bool wantBikePaths =
      (basePlan.transport == "bicycle" || basePlan.transport == "ebike" || basePlan.transport == "foot") &&
      (basePlan.filters.includeFootpaths || basePlan.filters.includeCycleways);
  const auto [g, aug] = activePlannerGraph(wantBikePaths);
  if (!g) co_return std::nullopt;
  const FarGround* fg = (far && far->data) ? &*far->data : nullptr;
  const BigMapHost::Tramways* trams = tramways();
  const NetData* netPtr = netIndex ? netIndex->net.get() : nullptr;
  co_return co_await togglePlanDeadEndsFast(
      basePlan, includeDeadEnds, *g, app.world, netPtr, trams ? &trams->tracks : nullptr,
      settings, fg, aug, std::move(progress));
}

std::optional<PlanOverlapStats> Game::planOverlapStatsForMap(const SavedPlan& plan) {
  const bool wantBikePaths =
      (plan.transport == "bicycle" || plan.transport == "ebike" || plan.transport == "foot") &&
      (plan.filters.includeFootpaths || plan.filters.includeCycleways);
  const auto [g, aug] = activePlannerGraph(wantBikePaths);
  (void)aug;
  if (!g) return std::nullopt;
  PlanOverlapStats st = computePlanOverlapStats(plan, *g);
  const FarGround* fg = (far && far->data) ? &*far->data : nullptr;
  const PlannerSettings pcfg = loadPlannerSettings();
  for (OverlapHotspot& h : st.hotspots) {
    if (h.edgeId < 0) continue;
    const std::vector<RouteStreetItem> names = extractRouteStreets({h.edgeId * 2}, *g, app.world, fg, pcfg.avoidRoads);
    if (!names.empty()) h.street = names.front().name;
  }
  return st;
}

Task<std::optional<SavedPlan>> Game::recalculatePlanForMap(
    const SavedPlan& plan,
    int activeDayIndex,
    const SpawnJson& fromSpot,
    const std::vector<double>& actualTrack,
    std::function<void(double share)> progress) {
  wantNet();
  const bool wantBikePaths =
      (plan.transport == "bicycle" || plan.transport == "ebike" || plan.transport == "foot") &&
      (plan.filters.includeFootpaths || plan.filters.includeCycleways);
  const auto [g, aug] = activePlannerGraph(wantBikePaths);
  (void)aug;
  if (!g) co_return std::nullopt;
  const BigMapHost::Tramways* trams = tramways();
  const NetData* netPtr = netIndex ? netIndex->net.get() : nullptr;
  co_return co_await recalculatePlanFrom(
      plan, activeDayIndex, fromSpot, actualTrack,
      *g, app.world, netPtr, trams ? &trams->tracks : nullptr,
      std::move(progress));
}

Task<std::optional<HomeRouteResult>> Game::planHomeRouteForMap(HomeRouteRequest req) {
  wantNet();
  const bool wantBikePaths =
      (req.transport == "bicycle" || req.transport == "ebike" || req.transport == "foot") &&
      (req.filters.includeFootpaths || req.filters.includeCycleways);
  const auto [g, aug] = activePlannerGraph(wantBikePaths);
  if (!g) co_return std::nullopt;
  req.extraPaths = aug;

  if (req.filters.excludeAlreadyDriven && req.knownEdges.empty()) {
    req.knownEdges.assign(static_cast<size_t>(g->n) >> 1, 0);
    markKnownDrivenEdges(*g, req.knownEdges, req.filters.strictEdgeOverlapMatch);
  }
  if (!req.farGround && far && far->data) req.farGround = &*far->data;
  const BigMapHost::Tramways* trams = tramways();
  const NetData* netPtr = netIndex ? netIndex->net.get() : nullptr;
  co_return co_await planRouteHome(
      *g, app.world, netPtr, trams ? &trams->tracks : nullptr, std::move(req));
}

Task<std::optional<PaceAdjustResult>> Game::adaptRouteForPaceForMap(PaceAdjustRequest req) {
  wantNet();
  const bool wantBikePaths =
      (req.transport == "bicycle" || req.transport == "ebike" || req.transport == "foot") &&
      (req.filters.includeFootpaths || req.filters.includeCycleways);
  const auto [g, aug] = activePlannerGraph(wantBikePaths);
  if (!g) co_return std::nullopt;
  req.extraPaths = aug;

  if (req.filters.excludeAlreadyDriven && req.knownEdges.empty()) {
    req.knownEdges.assign(static_cast<size_t>(g->n) >> 1, 0);
    markKnownDrivenEdges(*g, req.knownEdges, req.filters.strictEdgeOverlapMatch);
  }
  if (!req.farGround && far && far->data) req.farGround = &*far->data;
  const BigMapHost::Tramways* trams = tramways();
  const NetData* netPtr = netIndex ? netIndex->net.get() : nullptr;
  co_return co_await adaptRouteToTimeBudget(
      *g, app.world, netPtr, trams ? &trams->tracks : nullptr, std::move(req));
}

void Game::refreshGpsRouteProfile(const std::vector<double>& routeLine, const std::string& transport, double plannedDurationSec) {
  if (!gpsNav) return;
  const RouteGraph* g = routeGraphNow();
  const FarGround* fg = (far && far->data) ? &*far->data : nullptr;
  const PlannerSettings pcfg = loadPlannerSettings();
  std::vector<RouteSegmentProfile> prof = buildRouteSegmentProfile(
      routeLine, g, app.world, fg, transport, pcfg.ebikeSpeedKmh, pcfg.customSpeedKmh);
  gpsNav->setRouteProfile(std::move(prof), plannedDurationSec);
}

void Game::startSavedPlanDay(const SavedPlan& plan, int dayIndex, bool self) {
  if (dayIndex < 0 || dayIndex >= static_cast<int>(plan.days.size())) return;
  const DayPlan& d = plan.days[static_cast<size_t>(dayIndex)];
  // 3.1.3: Save pre-preview location and vehicle so Back returns cleanly to where the player originally was.
  if (!pre3dTrackReturn_.valid) {
    pre3dTrackReturn_.valid = true;
    pre3dTrackReturn_.fromState = (state == "map") ? mapFrom : state;
    pre3dTrackReturn_.prevVehicle = settings.vehicle;
    pre3dTrackReturn_.spot = SpawnJson{};
    pre3dTrackReturn_.spot.x = (pre3dTrackReturn_.fromState == "menu") ? menuFocus.x : mpos[0];
    pre3dTrackReturn_.spot.z = (pre3dTrackReturn_.fromState == "menu") ? menuFocus.z : mpos[2];
    pre3dTrackReturn_.spot.yaw = vehicle ? vehicle->yaw : 0.0;
    pre3dTrackReturn_.spot.kind = "street";
  }
  // Automatically match the 3D vehicle to the saved route's transport mode (e.g. bicycle/ebike for cycling plans).
  const VehicleKind wantVeh = vehicleKindForTransport(plan.transport, settings.vehicle, self);
  const bool needVehicleSwitch = (wantVeh != settings.vehicle && VEHICLES.find(wantVeh) != nullptr);
  if (needVehicleSwitch) settings.vehicle = wantVeh;

  // Align the placed vehicle onto the exact starting way & heading of the tour so autopilot immediately rolls forward.
  const auto orientToTourStart = [this](const std::optional<TourPreview>& tpCopy) {
    if (!tpCopy || tpCopy->from < 0 || !lanes || !vehicle) return;
    const int edgeId = tpCopy->from >> 1;
    if (edgeId < 0 || static_cast<size_t>(edgeId) >= lanes->edgeLanes.size()) return;
    const LaneGraph::EdgeLanes* el = lanes->edgeLanes[static_cast<size_t>(edgeId)];
    if (!el) return;
    const std::vector<Lane*>& list = (tpCopy->from & 1) == 0 ? el->fwd : el->back;
    if (list.empty()) return;
    const Lane& startLane = *list.front();
    lanePoint(startLane, jsMin(4.0, startLane.len * 0.25), smp);
    const double y = (app.world && app.world->surfaceAt(smp.x, smp.z, smp.y + 1.5, hit)) ? hit.y : smp.y;
    putOnRoad(Spot{.x = smp.x, .y = y, .z = smp.z, .yaw = jsAtan2(-smp.tx, -smp.tz)});
    camSnap = true;
  };

  const auto launchFromStart = [&](const SpawnJson& startSpot, const std::vector<SpawnJson>& stops, const TourPreview* tp) {
    const std::optional<TourPreview> tpCopy = tp ? std::optional<TourPreview>(*tp) : std::nullopt;
    if ((state == "map" && mapFrom == "menu") || needVehicleSwitch) {
      if (state == "map") closeMap();
      AddressHit startAddr;
      startAddr.label = !startSpot.name.empty() ? startSpot.name : plan.title;
      startAddr.x = startSpot.x;
      startAddr.z = startSpot.z;
      begin("free", settings.lastStart.spawn, true, &startAddr);
      afterPlace = [this, stops, self, tpCopy, orientToTourStart] {
        orientToTourStart(tpCopy);
        startTrip(stops, self, tpCopy ? &*tpCopy : nullptr);
      };
      return;
    }
    if (canTeleport() && std::hypot(mpos[0] - startSpot.x, mpos[2] - startSpot.z) > 80.0) {
      teleportSpot(startSpot);
      afterPlace = [this, stops, self, tpCopy, orientToTourStart] {
        orientToTourStart(tpCopy);
        startTrip(stops, self, tpCopy ? &*tpCopy : nullptr);
      };
      return;
    }
    orientToTourStart(tpCopy);
    startTrip(stops, self, tp);
  };
  SpawnJson startSpot = plan.start;
  if (d.line.size() >= 2) {
    if (auto snapped = roadSpot(d.line[0], d.line[1], "", 160)) startSpot = *snapped;
    else {
      startSpot.x = d.line[0];
      startSpot.z = d.line[1];
      startSpot.kind = "street";
    }
  }
  if (!d.ways.empty()) {
    const RouteGraph* gNow = routeGraphNow();
    std::vector<int> cleanWays;
    if (gNow) {
      cleanWays = sanitizeWaysFor3d(*gNow, d.ways);
    } else {
      cleanWays.reserve(d.ways.size());
      for (int w : d.ways) {
        if (w < 0) continue;
        if (!cleanWays.empty() && cleanWays.back() == w) continue;
        cleanWays.push_back(w);
      }
    }
    if (!cleanWays.empty()) {
      TourPreview tp;
      tp.from = cleanWays.front();
      // `tp.plan.ways` MUST contain the ways strictly AFTER `tp.from` (never duplicating `tp.from` at index 0!).
      tp.plan.ways.assign(cleanWays.begin() + 1, cleanWays.end());
      tp.plan.metres = d.metres;
      tp.plan.fresh = d.fresh;
      tp.plan.again = d.again;
      tp.plan.uniqueStreets = d.uniqueStreets;
      tp.plan.estSeconds = d.estSeconds;
      tp.plan.riskScore = d.riskScore;
      tp.plan.majorCrossings = d.majorCrossings;
      tp.line.assign(d.line.begin(), d.line.end());
      if (gNow && tp.from >= 0 && tp.from < gNow->n) {
        const size_t wi = static_cast<size_t>(tp.from);
        startSpot.x = gNow->x0[wi];
        startSpot.z = gNow->z0[wi];
        startSpot.yaw = jsAtan2(-(gNow->x1[wi] - gNow->x0[wi]), -(gNow->z1[wi] - gNow->z0[wi]));
        startSpot.kind = "street";
      }
      tp.end = plan.start;
      if (d.line.size() >= 2) {
        tp.end.x = d.line[d.line.size() - 2];
        tp.end.z = d.line.back();
        tp.end.kind = "street";
      }
      launchFromStart(startSpot, {}, &tp);
      return;
    }
  }
  if (!plan.stops.empty()) {
    launchFromStart(startSpot, plan.stops, nullptr);
    return;
  }
  if (d.line.size() >= 4) {
    SpawnJson dst;
    dst.name = d.title;
    dst.x = d.line[d.line.size() - 2];
    dst.z = d.line.back();
    dst.kind = "street";
    launchFromStart(startSpot, {dst}, nullptr);
  }
}

void Game::startGpsTrackIn3d(const GpsTrackRecord& rec, bool self) {
  if (rec.points.size() < 2) return;
  // 3.1.3: Preserve pre-3D-track location so Back restores the user's real original location.
  if (!pre3dTrackReturn_.valid) {
    pre3dTrackReturn_.valid = true;
    pre3dTrackReturn_.fromState = (state == "map") ? mapFrom : state;
    pre3dTrackReturn_.spot = SpawnJson{};
    pre3dTrackReturn_.spot.x = (pre3dTrackReturn_.fromState == "menu") ? menuFocus.x : mpos[0];
    pre3dTrackReturn_.spot.z = (pre3dTrackReturn_.fromState == "menu") ? menuFocus.z : mpos[2];
    pre3dTrackReturn_.spot.yaw = vehicle ? vehicle->yaw : 0.0;
    pre3dTrackReturn_.spot.kind = "street";
  }
  auto toWorld = [this](double lat, double lon) -> std::pair<double, double> {
    if (app.mapSource && app.mapSource->isSeamless()) return app.mapSource->latLonToWorld(lat, lon);
    return latLonToWorld(lat, lon);
  };
  std::vector<std::pair<double, double>> wpts;
  wpts.reserve(rec.points.size());
  for (const GpxTrackPoint& pt : rec.points) {
    if (!pt.teleport) wpts.push_back(toWorld(pt.lat, pt.lon));
  }
  if (wpts.size() < 2) {
    wpts.clear();
    for (const GpxTrackPoint& pt : rec.points) wpts.push_back(toWorld(pt.lat, pt.lon));
  }
  // Pick start spot and up to 12 evenly spaced waypoints along the real GPS track
  const auto [sx0, sz0] = wpts.front();
  SpawnJson startSpot;
  if (auto snapped = roadSpot(sx0, sz0, "", 160)) startSpot = *snapped;
  else {
    startSpot.x = sx0;
    startSpot.z = sz0;
    startSpot.kind = "street";
  }

  std::vector<SpawnJson> stops;
  const size_t n = wpts.size();
  const size_t targetStops = std::min<size_t>(12, n - 1);
  for (size_t k = 1; k <= targetStops; ++k) {
    const size_t idx = (k == targetStops) ? (n - 1) : (k * (n - 1)) / targetStops;
    const auto [wx, wz] = wpts[idx];
    SpawnJson sp;
    if (auto snapped = roadSpot(wx, wz, "", 160)) sp = *snapped;
    else {
      sp.x = wx;
      sp.z = wz;
      sp.kind = "street";
    }
    if (sp.name.empty()) sp.name = rec.title + " #" + std::to_string(k);
    if (!stops.empty() && std::hypot(stops.back().x - sp.x, stops.back().z - sp.z) < 25.0) continue;
    stops.push_back(std::move(sp));
  }
  if (stops.empty()) return;

  if (state == "map" && mapFrom == "menu") {
    // 3.1.3: Spawn directly at the GPS track start (not settings.lastStart) and engage manual or autopilot drive.
    closeMap();
    AddressHit startAddr;
    startAddr.label = rec.title;
    startAddr.x = startSpot.x;
    startAddr.z = startSpot.z;
    begin("free", settings.lastStart.spawn, true, &startAddr);
    afterPlace = [this, stops, self] { startTrip(stops, self, nullptr); };
    return;
  }
  if (canTeleport()) {
    teleportSpot(startSpot);
    afterPlace = [this, stops, self] { startTrip(stops, self, nullptr); };
    return;
  }
  startTrip(stops, self, nullptr);
}

}  // namespace fs
