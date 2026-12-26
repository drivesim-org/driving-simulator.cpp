// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/game.ts @ v1.7.7 – the trams and trains, their lines and timetables, the stops, the lines of the
// city buses (game.ts:709–771, 3361, 4293–4328, 6093–6107, 6180–6268, 6686–6696)
#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "audio/audio.h"
#include "core/geom.h"
#include "game/clock.h"
#include "game/nav.h"
#include "game/onfoot.h"
#include "game/railedit.h"  // (2.4, lane t)
#include "physics/vehicle/index.h"
#include "game/game.h"
#include "game/timedtransit.h"
#include "game/transitsource.h"
#include "i18n/index.h"
#include "input/input.h"
#include "sim/rules.h"
#include "render/expvehicle.h"
#include "render/tramdesk.h"
#include "render/trams.h"
#include "render/transit.h"
#include "sim/timetable.h"
#include "world/mapfiles.h"
#include "sim/pedestrians.h"
#include "sim/traffic.h"
#include "ui/hud.h"
#include "world/mappart.h"  // (2.4, N6 rails – lane k2)
#include "core/js.h"
#include "render/fleet.h"
#include "world/buslines.h"
#include "world/loader.h"
#include "world/netindex.h"
#include "world/stops.h"

namespace fs {

namespace {

std::vector<StopPlaceInfo> collectStopInfo(const Stops* stops) {
  std::vector<StopPlaceInfo> out;
  if (!stops) return out;
  out.reserve(stops->places.size());
  for (const StopPlace& p : stops->places) out.push_back(StopPlaceInfo{p.id, p.name, p.town, p.x, p.z, p.kind});
  return out;
}

}  // namespace

void Game::railsRead(std::shared_ptr<const std::vector<RailJson>> json) {
  if (!json || json->empty()) return;
  // Ground the Baunatal corridor in the real KVG lines 2 and 5 BEFORE railEditRails so both
  // live simulation and the rail editor share the exact same real base tracks (including the 73 m link).
  std::vector<RailJson> realRails = *json;
  if (augmentRealRails(realRails) >= 0) json = std::make_shared<const std::vector<RailJson>>(std::move(realRails));
  json = railEditRails(*this, std::move(json));   // (2.4, lane t: as the patches have them – game/railedit.h)
  if (!json || json->empty()) return;
  rail = std::make_unique<RailTraffic>(*json);
  // Smooth junction/switch seams and vertical grade transitions so trams never hop at ZOB.
  smoothRailNetwork(rail->net);
  // Add the real Baunatal Stadtmitte tram stop mark and resolve accurate platform door sides once stops are known.
  if (stops) {
    patchRealRailStops(rail->net, collectStopInfo(stops.get()));
    rail->net.attachStopPlatforms(*stops);
  }
  tramMap.reset();
  // (the crossings and the roadworks hold the old one: they are given the new – game.ts:715)
  if (roadEvents) roadEvents->setTracks(&rail->net);
  if (levelCrossings) levelCrossings->setRail(rail.get());
  // (2.4, N6 rails – lane k2: tracks that are there at once – a map's part holds them, read before the display is made –
  //  come before the HUD: boot's applySettings after it applies them then)
  if (hud) applySettings();
  // 3.1.3: Wire tram lines & schedule immediately when rails arrive (never wait for a 3D frame while on the map).
  lineStopsDirty = true;
  updateLines();
  if (state == "map" && bigMap && bigMap->isOpen()) bigMap->redraw();
}

void Game::linesRead(std::shared_ptr<const LinesJson> json) {
  json = railEditLines(*this, std::move(json));   // (2.4, lane t)
  lines = json;
  lineStopsDirty = true;
  tramMap.reset();
  // … and their timetables (they refer to the lines by their place in that file)
  if (!json) return;
  [](Game* self, std::shared_ptr<const LinesJson> linesJson) -> Task<void> {
    // Real world grounding: augment tram lines 2/5 with the Baunatal corridor stops/tracks and await
    // the stops and rails so place lookups are by real Baunatal coordinates, never by name or fixed IDs.
    std::shared_ptr<const StopsJson> stopsJson;
    std::shared_ptr<const std::vector<RailJson>> railsJson;
    if (self->app.map) {
      try { stopsJson = co_await self->app.map->stops(); } catch (...) { stopsJson = nullptr; }
      try { railsJson = co_await self->app.map->rails(); } catch (...) { railsJson = nullptr; }
    }
    std::vector<StopPlaceInfo> info;
    if (stopsJson) {
      info.reserve(stopsJson->places.size());
      for (size_t i = 0; i < stopsJson->places.size(); i++) {
        const auto& [name, townIdx, kind, x, z] = stopsJson->places[i];
        const std::string town = townIdx >= 0 && townIdx < static_cast<int>(stopsJson->towns.size()) ? stopsJson->towns[static_cast<size_t>(townIdx)] : "";
        info.push_back(StopPlaceInfo{static_cast<int>(i), name, town, x, z, kind});
      }
    }
    RealCorridorStops corridor;
    std::vector<RailJson> realRails;
    if (railsJson) {
      corridor = findRealCorridorStops(*railsJson, stopsJson.get());
      realRails = *railsJson;
      if (stopsJson) {
        augmentRealRails(realRails);
        const std::shared_ptr<const LinesJson> aug = augmentRealTramLines(linesJson, stopsJson.get(), &realRails);
        if (aug) linesJson = aug;
        if (aug && aug != self->lines) {
          self->lines = aug;
          self->lineStopsDirty = true;
          self->tramMap.reset();
        }
      }
      if (self->rail && !info.empty()) {
        if (patchRealRailStops(self->rail->net, info)) {
          self->tramMap.reset();
          self->lineStopsDirty = true;
        }
        if (self->stops) self->rail->net.attachStopPlatforms(*self->stops);
      }
    }
    // (2.4, lane t; 2.5.0, lane z: with the headways of the buses' lines the patches made or changed)
    const std::shared_ptr<const TimetableJson> tj = busEditTimetable(*self, railEditTimetable(*self, co_await self->app.map->timetable()));
    if (!tj) co_return;
    try {
      // (2.4, lane t: read again after an edit – the timed buses and what is known of trips under way held the old one's patterns)
      const bool again = self->timetable != nullptr;
      // Validate the bus timetables against the real bus lines file when it is available.
      BusLinesRef busRef;
      bool haveBusRef = false;
      if (self->traffic && self->traffic->busLines()) {
        const BusLines* bl = self->traffic->busLines();
        busRef.lines.reserve(bl->lines.size());
        for (const BusLine* l : bl->lines) {
          if (!l) continue;
          BusLinesRef::Line row;
          row.ref = l->ref;
          if (l->osm != 0) row.osm = l->osm;
          busRef.lines.push_back(std::move(row));
        }
        haveBusRef = !busRef.lines.empty();
      }
      self->timetable = parseTimetable(*tj, linesJson.get(), haveBusRef ? &busRef : nullptr, info.empty() ? nullptr : &info, corridor.ok ? &corridor : nullptr);
      if (self->stops) attachStopInfo(*self->timetable, collectStopInfo(self->stops.get()));
      else if (!info.empty()) attachStopInfo(*self->timetable, info);
      if (again && self->traffic) {
        // (the timed buses' trips named the old one's patterns: they go, and their schedule is made anew)
        resyncBuses(*self->traffic);
        Game* g = self;
        BusScheduleHost h;
        h.timetable = [g] { return g->timetable.get(); };
        h.source = [g] { return g->transitData(); };
        h.traffic = [g]() -> Traffic& { return *g->traffic; };
        h.nowMs = [] { return gameClock.ms(); };
        h.nvvLive = [g]() -> const NvvLiveFeed* { return g->nvvLive.get(); };
        h.realClock = [] { return gameClock.real(); };
        self->busTimes = busSchedule(std::move(h));
        self->traffic->busSchedule = self->busTimes.get();
        self->transitSrc.reset();
        // (… and so did the trams' trips: their schedule is made anew with the lines – updateLines)
        if (self->rail) self->rail->schedule = nullptr;
        self->railSchedule.reset();
      } else if (self->transit && self->stops) {
        // First timetable read: the transit source was made before the timetable existed. Refresh it and
        // the stop boards now that both real lines and the timetable are in place.
        self->transitSrc.reset();
        attachStopInfo(*self->timetable, collectStopInfo(self->stops.get()));
      }
      self->lineStopsDirty = true;
      // 3.1.3: Rebuild tram lines & schedule immediately (even while BigMap pauses 3D frames) so trams appear
      // at the exact same instant as buses without waiting to leave the map or for the next tick.
      self->updateLines();
      if (self->transit) {
        self->transit->setTimetable(self->timetable.get());   // [stops lane] game.ts:747
        if (self->stops) self->transit->refreshStops();
      }
      if (self->state == "map" && self->bigMap && self->bigMap->isOpen()) self->bigMap->redraw();
    } catch (const std::exception& e) {
      plat::warn(std::string("the timetables could not be read: ") + e.what());
    }
  }(this, json).detach();
}

void Game::stopsRead(std::shared_ptr<const StopsJson> json) {
  json = railEditStops(*this, std::move(json));   // (2.4, lane t)
  if (!json) return;
  stops = std::make_unique<Stops>(*json);
  if (rail) {
    if (patchRealRailStops(rail->net, collectStopInfo(stops.get()))) {
      tramMap.reset();
      lineStopsDirty = true;
    }
    rail->net.attachStopPlatforms(*stops);
  }
  if (timetable) attachStopInfo(*timetable, collectStopInfo(stops.get()));
  if (transit) {
    transit->setStops(stops.get());   // [stops lane] game.ts:763
    if (timetable) transit->refreshStops();
  }
  traffic->crowd->stops = stops.get();
  stopSources.clear();
  for (const StopPlace& p : stops->places) stopSources.push_back(StopSource{p.name, p.town, p.x, p.z});
  // the lines of the city buses (they name the stops by their place in that file): the buses of the traffic run them
  // (2.4, lane t: the stops patches made count after the map's own – the bus lines count on the map's; they are read
  //  once – the stops read again after an edit leave them as they are)
  int places = railEdit && railEdit->edits.base.stops ? static_cast<int>(railEdit->edits.base.stops->places.size()) : static_cast<int>(stops->places.size());
  // (2.4, N6 rails – lane k2: a part with stops baked in says how many the map's own file has)
  if (app.map && app.map->part && app.map->part->bake.places > 0) places = app.map->part->bake.places;
  // (2.5.0, lane z: the map's file kept as the base of the patches' bus lines – game/game_busedit.cpp)
  if (!busLines && !(railEdit && railEdit->busesRead))
    [](Game* self, int n) -> Task<void> {
      std::shared_ptr<const BusLinesJson> got = co_await loadBusLinesJson(self->app.map.get(), n);
      busEditRead(*self, std::move(got));
      // The timetable is now validated against the real bus lines (and the buses of the traffic
      // run them): read it again from the map's own lines so patch refs stay on the map base.
      std::shared_ptr<const LinesJson> mapLines = co_await self->app.map->lines();
      if (mapLines) self->linesRead(mapLines);
    }(this, places).detach();
  std::vector<TramStopChoice> choices;
  for (const StopPlace* p : stops->tramPlaces()) choices.push_back(TramStopChoice{p->name, p->town, p->x, p->z});
  hud->setTramStops(std::move(choices));
  // with the stops, city buses come with the traffic: they call at the stops on their way
  laneStops.clear();
  traffic->busStops = [this](const Lane& lane) { return busStopsOn(lane); };
}

std::string Game::stopName(int path, double mark) {
  const RailPath* p = path >= 0 && path < static_cast<int>(rail->net.paths.size()) ? &rail->net.paths[static_cast<size_t>(path)] : nullptr;
  int i = -1;
  if (p)
    for (size_t k = 0; k < p->stops.size(); k++)
      if (std::abs(p->stops[k] - mark) < 0.5) {
        i = static_cast<int>(k);
        break;
      }
  if (i >= 0 && !p->stopNames[static_cast<size_t>(i)].empty()) return p->stopNames[static_cast<size_t>(i)];
  const std::string key = std::to_string(path) + ":" + jsStr(jsRound(mark));
  auto it = stopNames.find(key);
  std::string name;
  if (it == stopNames.end()) {
    RailSample smp;
    rail->net.sample(path, mark, smp);
    name = app.world->nearestRoad(smp.x, smp.z, 60, 0, hit) && hit.edge ? hit.edge->name : "";
    stopNames[key] = name;
  } else name = it->second;
  return !name.empty() ? name : tr("tramStop", settings.lang);
}

const std::vector<BusStopOnLane>& Game::busStopsOn(const Lane& lane) {
  auto known = laneStops.find(lane.id);
  if (known != laneStops.end()) return known->second;
  std::vector<BusStopOnLane> list;
  const Edge& e = *lane.edge;
  if (stops && e.len > 10) {
    PolySample smp;
    samplePolyline(e.pl, e.len / 2, smp);
    PolyProjection proj;
    std::vector<StopPlace*> near;
    for (const StopPlace* place : stops->near(smp.x, smp.z, e.len / 2 + 40, near)) {
      if (!(place->kind & STOP_FLAG_BUS)) continue;
      for (size_t pi = 0; pi < place->poles.size(); pi++) {
        const StopPole& pole = place->poles[pi];
        if ((pole.flags & STOP_FLAG_TRAM) && !(pole.flags & STOP_FLAG_BUS)) continue;
        projectOnPolyline(e.pl, pole.x, pole.z, proj);
        // The pole must sit just behind the kerb (within 4 m of the carriageway edge), never far off on a GLB sidewalk.
        if (proj.s < 1 || proj.s > e.len - 1 || std::abs(proj.off) > e.width / 2 + 4.0) continue;
        // on the right of the lane's direction: left of the edge (off > 0) when it runs against it
        const double sideOffset = lane.dir > 0 ? -proj.off : proj.off;
        if (sideOffset < 0.5) continue;
        // Stops stay on road asphalt or cleared custom bus bays, never on custom GLB pedestrian sidewalks.
        if (sideOffset > clampBusStopOffset(e, 0.0) + 4.0) continue;
        const double s = (lane.dir > 0 ? proj.s - lane.s0 : lane.s0 - proj.s) + 1.5;
        if (s <= 12 || s >= lane.len) continue;
        PolySample stopPoint;
        lanePoint(lane, s, stopPoint);
        if (!busStopOnAsphalt(*app.world, stopPoint.x, stopPoint.z, stopPoint.y + 2.0)) continue;
        list.push_back(BusStopOnLane{s, place->id * 64 + static_cast<int>(pi)});
      }
    }
    std::stable_sort(list.begin(), list.end(), [](const BusStopOnLane& a, const BusStopOnLane& b) { return a.s < b.s; });
  }
  return laneStops.emplace(lane.id, std::move(list)).first->second;
}

const BigMapHost::Tramways* Game::tramways() {
  if (!rail || rail->net.paths.empty()) return nullptr;
  if (tramMap && tramMapOf == rail.get() && tramMapStops == stops.get()) return &*tramMap;
  BigMapHost::Tramways m;
  std::unordered_set<int> tramLinePaths;
  if (lines)
    for (const LineJson& l : lines->lines)
      for (const auto& [p, d] : l.paths) {
        (void)d;
        tramLinePaths.insert(p);
      }
  for (size_t pi = 0; pi < rail->net.paths.size(); pi++) {
    const RailPath& p = rail->net.paths[pi];
    if (p.kind != RAIL_TRAM && p.kind != RAIL_LIGHT && !tramLinePaths.contains(static_cast<int>(pi))) continue;
    const size_t n = p.pts.size() / 3;
    std::vector<float> t(n * 2);
    for (size_t i = 0; i < n; i++) {
      t[i * 2] = static_cast<float>(p.pts[i * 3]);
      t[i * 2 + 1] = static_cast<float>(p.pts[i * 3 + 2]);
    }
    m.tracks.push_back(std::move(t));
  }
  if (stops)
    for (const StopPlace* p : stops->tramPlaces()) m.stops.push_back(BigMapHost::Tramways::Stop{p->x, p->z, p->name});
  m.version = (tramMap ? tramMap->version : 0) + 1;
  tramMap = std::move(m);
  tramMapOf = rail.get();
  tramMapStops = stops.get();
  return &*tramMap;
}

TransitSource* Game::transitData() {
  if (!transitSrc) {
    TransitGetters get;
    get.timetable = [this] { return timetable.get(); };
    get.lines = [this] { return lines.get(); };
    get.rail = [this] { return rail.get(); };
    get.busLines = [this] { return traffic ? traffic->busLines() : nullptr; };
    get.net = [this]() -> const NetIndex* { return netIndex.get(); };
    get.world = app.world;
    get.stops = [this] { return stops.get(); };
    get.nvvLive = [this] { return nvvLive.get(); };
    get.realClock = [] { return gameClock.real(); };
    transitSrc = transitSource(std::move(get));
  }
  return transitSrc.get();
}

void Game::stepRail(double dt, const PlayerState& player, bool withCars) {
  if (!rail) return;
  // trams and trains: they keep clear of the cars, the cars of them
  std::vector<RailObstacle>& others = railOthers;
  others.clear();
  if (withCars)
    for (const TrafficCar* c : traffic->cars) others.push_back(RailObstacle{c->x, c->z, 1.3});
  // (and the crowd of a march on its street)
  if (roadEvents) roadEvents->railBlocks(others);
  // (and the people on foot: the trams stop for them – 2.1.2)
  rail->people.clear();
  if (traffic->crowd)
    for (const Walker* p : traffic->crowd->people()) rail->people.push_back(RailObstacle{p->x, p->z, 0.35});
  rail->update(dt, RailPlayer{player.x, player.y, player.z, player.yaw, player.length, player.width}, others);
  rail->waitsFor(traffic->railWaits);   // [v23-tram] the cars a tram waits for clear its track
  if (traffic->crowd) rail->waitsFor(traffic->crowd->railWaits, 3);   // [v23-tram] … and the people standing about on it
}

void Game::updateLines() {
  if (!rail || !lines || rail->net.paths.empty() || !(lineStopsDirty || linesFor != rail.get())) return;
  // the lines: the trams run them, the departure boards list them
  lineStopsDirty = false;
  linesFor = rail.get();
  const std::vector<RailPath>& paths = rail->net.paths;
  // [stops lane] the departure boards list them (game.ts:6692)
  if (transit) {
    transit->lines.clear();
    for (const LineJson& l : lines->lines) {
      TransitScene::LineInfo info{};
      info.ref = l.ref;
      info.to = l.to;
      for (const auto& [p, mark] : l.stops) {
        std::string name;
        double sx = 0, sz = 0, sy = 0;
        bool hasSample = false;
        if (p >= 0 && p < static_cast<int>(paths.size())) {
          const RailPath& rp = paths[static_cast<size_t>(p)];
          auto at = std::find(rp.stops.begin(), rp.stops.end(), mark);
          if (at == rp.stops.end()) {
            at = std::find_if(rp.stops.begin(), rp.stops.end(), [&](double v) { return std::abs(v - mark) < 0.75; });
          }
          if (at != rp.stops.end()) {
            const size_t idx = static_cast<size_t>(at - rp.stops.begin());
            name = idx < rp.stopNames.size() ? rp.stopNames[idx] : "";
          }
          RailSample smp;
          rail->net.sample(p, mark, smp);
          sx = smp.x;
          sy = smp.y;
          sz = smp.z;
          hasSample = true;
        }
        int placeId = -1;
        std::string town;
        if (stops && hasSample) {
          std::vector<StopPlace*> near;
          const StopPlace* best = nullptr;
          double bestScore = 1e18;
          for (const StopPlace* sp : stops->near(sx, sz, 120, near)) {
            const double d = std::hypot(sp->x - sx, sp->z - sz);
            if (d > 120) continue;
            if (!name.empty() && sp->name == name && d < 1.0) {
              best = sp;
              bestScore = 0;
              break;
            }
            const double penalty = (!name.empty() && sp->name != name) ? 500.0 : 0.0;
            if (d + penalty < bestScore) {
              bestScore = d + penalty;
              best = sp;
            }
          }
          if (best) {
            placeId = best->id;
            town = best->town;
          }
        }
        info.stops.push_back(name);
        info.stopPlaces.push_back(placeId);
        info.stopTowns.push_back(town);
        info.stopX.push_back(sx);
        info.stopZ.push_back(sz);
      }
      transit->lines.push_back(std::move(info));
    }
  }
  // A tram line running over a track the map tags as railway (k = 2, e.g. KVG line 4 to Hessisch Lichtenau or
  // the Baunatal corridor) must be drivable by tram consists: mark those line-owned pieces as tram tracks.
  bool converted = false;
  for (const LineJson& l : lines->lines)
    for (const auto& [p, d] : l.paths) {
      (void)d;
      if (p >= 0 && p < static_cast<int>(rail->net.paths.size()) && rail->net.paths[static_cast<size_t>(p)].kind == RAIL_TRAIN) {
        rail->net.paths[static_cast<size_t>(p)].kind = RAIL_TRAM;
        converted = true;
      }
    }
  if (converted) tramMap.reset();
  // (every line in its place – the timetables count them so –, one that does not fit the tracks without a way)
  std::vector<RailLine> list;
  for (const LineJson& l : lines->lines) {
    RailLine r{l.ref, l.from, l.to, l.colour, l.kind, {}};
    const bool fits = std::all_of(l.paths.begin(), l.paths.end(), [&](const std::pair<int, int>& p) { return p.first < static_cast<int>(paths.size()); });
    if (fits)
      for (const auto& [p, d] : l.paths) r.seq.push_back(PathDir{p, d > 0 ? 1 : -1});
    list.push_back(std::move(r));
  }
  rail->setLines(std::move(list));
  if (timetable) {
    TramScheduleHost h;
    h.timetable = [this] { return timetable.get(); };
    h.lines = [this] { return lines.get(); };
    h.rail = [this]() -> RailTraffic& { return *rail; };
    h.nowMs = [] { return gameClock.ms(); };
    h.nvvLive = [this]() -> const NvvLiveFeed* { return nvvLive.get(); };
    h.realClock = [] { return gameClock.real(); };
    railSchedule = tramSchedule(std::move(h));
  } else railSchedule.reset();
  rail->schedule = railSchedule.get();
}

/** stops in the bus lesson (game.ts BUS_STOPS) */
constexpr int BUS_STOPS = 5;

Game::BusStopsHere Game::busStopsHere() {
  Lane* lane = currentLane();
  if (!lane) return {};
  BusStopsHere out;
  out.front = laneFront();
  for (const BusStopOnLane& s : busStopsOn(*lane)) {
    const int place = static_cast<int>(std::floor(s.id / 64.0));
    out.stops.push_back(BusStopAhead{s.id, s.s, stops && place >= 0 && place < static_cast<int>(stops->places.size()) ? stops->places[static_cast<size_t>(place)].name : ""});
  }
  return out;
}

void Game::updateBusLine(double dt) {
  BusService* bs = busService.get();
  if (!bs) return;
  const Vehicle& v = *vehicle;
  const std::string& lang = settings.lang;
  const BusStopsHere here = busStopsHere();
  std::vector<BusEvent> ev;
  bs->step(dt, here.front, here.stops, v.speed, static_cast<int>(input->c.indicator), ev);
  for (const BusEvent& e : ev) rules->noteAt(e.fault, e.severity, mpos[0], mpos[2], {}, 8);
  const BusStopAhead* next = bs->next(here.front, here.stops);
  busNav = next ? tr("tramNextStop", lang, {{"name", !next->name.empty() ? next->name : tr("tramStop", lang)}, {"d", std::max(0.0, jsRound(next->s - here.front))}}) : tr("tramNoStop", lang);
  lessonLine = tr("tramProgress", lang, {{"n", std::min(bs->served, BUS_STOPS)}, {"max", BUS_STOPS}});
  if (bs->served >= BUS_STOPS && !bs->doorsOpen && std::abs(v.speed) < 0.3) finish();
}

/** stops in the tram lesson (game.ts TRAM_STOPS) */
constexpr int TRAM_STOPS = 5;

void Game::placeTramProxy() {
  if (expvehicle::enabled() && tram && tram->v.kind != RAIL_TRAIN) {
    double px = 0, py = 0, pz = 0, pyaw = 0, ppitch = 0;
    if (tramFrontSectionPose(tram->v, false, px, py, pz, pyaw, ppitch)) {
      vehicle->teleport(px, py, pz, pyaw);
      vehicle->getModelPosition(mpos.data());
      return;
    }
  }
  const RailCar& c = tram->v.cars[0];
  vehicle->teleport(c.x, c.y, c.z, c.yaw);
  vehicle->getModelPosition(mpos.data());
}

void Game::noteTram(const std::vector<TramEvent>& events) {
  for (const TramEvent& e : events) {
    ViolationData data;
    for (const auto& [k, v] : e.data) data.emplace_back(k, v);
    rules->noteAt(e.fault, e.severity, mpos[0], mpos[2], data, 8);
  }
}

void Game::stepTram(double dt) {
  TramDriver& t = *tram;
  Controls& c = input->c;
  std::vector<TramEvent>& ev = tramEvents;
  ev.clear();
  if (tramAuto) {
    // driving by itself – until the controller is touched for a moment: then the player drives
    // (with the assisted autopilot only for as long as the controller is held: it drives on after)
    tramTake = c.throttle > 0.2 || c.brake > 0.2 || c.handbrake > 0.5 ? tramTake + dt : 0;
    if (tramHeld) {
      tramFree = c.throttle < 0.05 && c.brake < 0.05 && c.handbrake < 0.5 ? tramFree + dt : 0;
      if (tramFree > 2.5) {
        tramHeld = false;
        tramTake = 0;
        hud->message(tr("demoResumed", settings.lang));
      }
    } else if (tramTake > 0.18 && settings.autopilotAssist) {
      tramHeld = true;
      tramFree = 0;
      hud->message(tr("demoHeld", settings.lang));
    } else if (tramTake > 0.18) {
      tramAuto = false;
      hud->message(tr("demoTaken", settings.lang), tr("tramAutoAgain", settings.lang));
    }
    if (tramAuto && !tramHeld) t.drive(ev);
    // (sent to a place – "drive here", 2.1.2 –: there, standing; the player drives on)
    if (t.arrived) {
      t.arrived = false;
      tramAuto = false;
      hud->message(tr("demoArrived", settings.lang));
    }
  }
  if (walker || doorT >= 0) {
    // nobody in the cab: the tram stands braked, and the keys walk
    t.lever = -0.6;
    t.emergency = false;
    stepDoor(dt);
    stepWalk(dt);
  } else if (!tramAuto || tramHeld) {
    t.lever = std::max(-1.0, std::min(1.0, c.throttle - c.brake));
    t.emergency = c.handbrake > 0.5;
  }
  // the indicator asks for the way at the next switch
  t.wish = c.indicator < 0 ? 1 : c.indicator > 0 ? -1 : 0;
  t.step(dt, ev);
  // 3.1.5: Play door opening/closing chimes and door traction interlock warning beep.
  if (t.doorOpenChimePending) {
    t.doorOpenChimePending = false;
    if (audio) audio->click("airDoor");
  }
  if (t.doorCloseBeepPending) {
    t.doorCloseBeepPending = false;
    if (audio) audio->click("beep");
  }
  if (t.doorInterlockBeepPending) {
    t.doorInterlockBeepPending = false;
    if (audio) audio->click("beep");
  }
  placeTramProxy();
  rules->time += dt;
  signals->setWorldClock(gameNow(), plat::timezoneOffsetMin(gameNow()));
  signals->update(dt);
  // the other trams and trains (the player's is among them and is left to its driver)
  std::vector<RailObstacle>& others = railOthers;
  others.clear();
  for (const TrafficCar* car : traffic->cars) others.push_back(RailObstacle{car->x, car->z, 1.3});
  if (roadEvents) roadEvents->railBlocks(others);
  // (later: roadEvents.railBlocks – the crowd of a march on its street, game.ts:6155)
  // (the others appear around the player's tram and keep clear of it like of any other)
  const RailCar front = t.v.cars[0];
  // (and the people on foot: the trams stop for them – 2.1.2)
  rail->people.clear();
  if (traffic->crowd)
    for (const Walker* p : traffic->crowd->people()) rail->people.push_back(RailObstacle{p->x, p->z, 0.35});
  rail->update(dt, RailPlayer{front.x, front.y, front.z, front.yaw, t.v.consist->carLen, t.v.consist->width}, others);
  rail->waitsFor(traffic->railWaits);   // [v23-tram] the cars a tram waits for clear its track
  if (traffic->crowd) rail->waitsFor(traffic->crowd->railWaits, 3);   // [v23-tram] … and the people standing about on it
  // the road traffic keeps clear of every car of the tram
  std::vector<PlayerState>& boxes = railBoxes;
  boxes.clear();
  for (const auto& rv : rail->vehicles) {
    const std::vector<CarRole>& roles = carLayout(*rv->consist);
    for (size_t i = 0; i < rv->cars.size(); i++) {
      const RailCar& rc = rv->cars[i];
      PlayerState b;
      b.x = rc.x;
      b.y = rc.y;
      b.z = rc.z;
      b.yaw = rc.yaw;
      b.speed = rv->speed;
      b.length = roles[i].len;
      b.width = rv->consist->width;
      b.own = rv.get() == &t.v;
      boxes.push_back(b);
    }
  }
  traffic->obstacles.clear();
  for (PlayerState& b : boxes) traffic->obstacles.push_back(&b);
  PlayerState p;
  p.x = front.x;
  p.y = front.y;
  p.z = front.z;
  p.yaw = front.yaw;
  p.speed = t.speed();
  p.length = t.v.consist->carLen;
  p.width = t.v.consist->width;
  p.horn = c.horn;
  traffic->update(dt, p);
  for (const TrafficEvent& e : traffic->events) {
    if (e.type == "collision") rules->noteAt("crash", "fail", front.x, front.z, {{"speed", jsRound(t.speed() * 3.6)}}, 6);
    else if (e.type == "cyclistEndangered") rules->noteAt(e.hit ? "cyclistHit" : "cyclistCutOff", e.hit ? "fail" : "major", front.x, front.z, {}, 8);
  }
  noteTram(ev);
  // the lesson: a line with its stops
  if (lesson && lesson->kind == "tram") {
    const int n = std::min(t.served, TRAM_STOPS);
    lessonLine = tr("tramProgress", settings.lang, {{"n", n}, {"max", TRAM_STOPS}});
    if (t.served >= TRAM_STOPS && t.speed() < 0.1 && !t.doorsOpen) finish();
  }
  if (failT > 0 && time > failT) finish();
}

void Game::tramHud(HudState& hs, bool touch) {
  const std::string& lang = settings.lang;
  TramDriver& t = *tram;
  // the tram: the next stop, the controller, the switch asked for, the doors
  const TramDriver::Ahead& A = t.ahead;
  hs.limit = t.limit;
  hs.zone = 0;
  if (A.signalIn < 120 && A.signal >= 0) hs.junction = RuleContext::Junction{A.signalIn, 0, CTRL_SIGNALS, A.signal, -2, false};
  else hs.junction = std::nullopt;
  hs.gear = tramNotch(t.lever, t.emergency, t.reverseGear);
  hs.tramReverse = t.reverseGear;
  hs.tramDoorsOpen = t.doorsOpen || t.v.doors > 0.01;
  hs.navText = A.stop < 800 ? tr("tramNextStop", lang, {{"name", stopName(A.stopPath, A.stopMark)}, {"d", std::max(0.0, jsRound(A.stop))}}) : tr("tramNoStop", lang);
  const std::string control = t.emergency ? tr("tramEmergency", lang) : t.lever > 0.02 ? tr("tramPower", lang, {{"p", jsRound(t.lever * 100)}}) : t.lever < -0.02 ? tr("tramBrake", lang, {{"p", jsRound(-t.lever * 100)}}) : tr("tramCoast", lang);
  const std::string way = tr(t.wish > 0 ? "tramWayLeft" : t.wish < 0 ? "tramWayRight" : "tramWayStraight", lang);
  // where the power comes from: the wire (pantograph up, down, on its way) – or the regional tram's engine
  const std::string power = !t.wired() ? tr(t.hybrid() ? "tramEngine" : "tramNoWire", lang) : t.panto >= 0.999 ? tr("tramPantoUp", lang) : t.pantoUp ? tr("tramPantoRising", lang) : tr("tramPantoDown", lang);
  std::string doorLabel;
  if (t.doorPhase == TramDoorPhase::ClosingWarn || t.doorPhase == TramDoorPhase::Closing) {
    doorLabel = tr("tramDoorsClosing", lang);
  } else if (t.doorsOpen || t.v.doors > 0.001) {
    doorLabel = tr(t.v.doorSide < 0 ? "tramDoorsOpenLeft" : t.v.doorSide > 0 ? "tramDoorsOpenRight" : "tramDoorsOpenBoth", lang);
  } else {
    doorLabel = tr("tramDoorsClosed", lang);
  }
  std::vector<std::string> parts = {control, way, doorLabel, power};
  if (t.reverseGear) parts.insert(parts.begin(), tr("tramReverseMode", lang));
  const RailLine* line = t.v.line && t.v.line->index >= 0 && t.v.line->index < static_cast<int>(rail->lines.size()) ? &rail->lines[static_cast<size_t>(t.v.line->index)] : nullptr;
  if (line) parts.insert(parts.begin(), tr("tramLineTo", lang, {{"line", line->ref}, {"to", line->to}}));
  // standing at a stop of its line: on time by the timetable, or how late (or early)
  if (timetable && t.v.line && A.stop < 8 && A.stopPath >= 0 && t.speed() < 0.5) {
    RailSample smp;
    bool hasCoord = false;
    double stopX = 0, stopZ = 0;
    if (rail && A.stopPath >= 0 && A.stopPath < static_cast<int>(rail->net.paths.size())) {
      rail->net.sample(A.stopPath, A.stopMark, smp);
      stopX = smp.x;
      stopZ = smp.z;
      hasCoord = true;
    }
    const std::optional<ScheduledStop> sch = scheduledAtPlace(*timetable, t.v.line->index, stopName(A.stopPath, A.stopMark), stopX, stopZ, hasCoord, serviceTime(gameNow()));
    if (sch) {
      const double m = jsRound(sch->late / 60);
      parts.push_back(m == 0 ? tr("tramOnTime", lang) : m > 0 ? tr("tramLate", lang, {{"m", m}}) : tr("tramEarly", lang, {{"m", -m}}));
    }
  }
  if (lesson && lesson->kind == "tram") parts.insert(parts.begin(), lessonLine);
  if (tramAuto) parts.insert(parts.begin(), tr("tramAutoRunning", lang));
  hs.navSub = join(parts, " · ");
  hs.navArrow = 0;
  hs.navActive = false;
  hs.tip = "";
  hs.tipAction = "";
  if (t.doorInterlockWarn) {
    hs.tip = tr(touch ? "tramDoorInterlockTouch" : "tramDoorInterlock", lang);
    hs.tipAction = "KeyG";
  } else if (t.doorPhase == TramDoorPhase::ClosingWarn || t.doorPhase == TramDoorPhase::Closing) {
    hs.tip = tr("tramDoorsClosingTip", lang);
    hs.tipAction = "KeyG";
  } else if (t.doorsOpen && t.passengers() > 0) hs.tip = tr("tramPassengers", lang, {{"n", t.passengers()}});
  else if (!tramAuto && t.wired() && !t.pantoUp && !t.doorsOpen && t.speed() < 3) {
    // no power: the pantograph is down (as at the start of a drive)
    hs.tip = tr(touch ? "tramPantoRaiseTouch" : "tramPantoRaise", lang);
    hs.tipAction = "KeyP";
  } else if (!tramAuto && t.pantoUp && t.ahead.wireEndIn < 160) {
    // the wire ends ahead: the pantograph must be down before it does
    hs.tip = tr(touch ? "tramWireEndsTouch" : "tramWireEnds", lang, {{"d", jsRound(t.ahead.wireEndIn)}});
    hs.tipAction = "KeyP";
  } else if (t.doorsOpen) {
    hs.tip = tr(touch ? "tramCloseDoorsTouch" : "tramCloseDoors", lang);
    hs.tipAction = "KeyG";
  } else if (t.atUnservedStop()) {
    hs.tip = tr(touch ? "tramOpenDoorsTouch" : "tramOpenDoors", lang);
    hs.tipAction = "KeyG";
  } else if (A.switchIn < 60 && t.speed() > 0.5) hs.tip = tr("tramSwitchAhead", lang, {{"d", jsRound(A.switchIn)}});
}

}  // namespace fs
