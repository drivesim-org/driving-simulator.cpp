// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Game: watching a tram or bus of the timetables (game/spectate.h), anything
 * else the map shows or a tap chooses (game/pointwatch.h), taking it over,
 * getting into a model of the test place (game/showdrive.h) – game.ts:3142 …
 * 3436: startWatch, startPointWatch, pickBoxes, picked, takeOverTram,
 * showBeside, enterShow, endWatch, clearRail, stepWatch, takeOverWatched.
 * (takeOverCar is in game_trips.cpp, transitData in game_transit.cpp.)
 *
 * Origin: src/game/game.ts @ v1.7.7
 */
#include <cmath>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "game/clock.h"
#include "game/game.h"
#include "game/pointwatch.h"
#include "game/showdrive.h"
#include "game/spawncar.h"
#include "game/spectate.h"
#include "game/takeover.h"
#include "game/vehicles.h"
#include "i18n/index.h"
#include "input/input.h"
#include "render/tiles.h"
#include "sim/hooks.h"
#include "sim/rail.h"
#include "sim/roadevents.h"
#include "sim/signals.h"
#include "sim/pedestrians.h"
#include "sim/traffic.h"
#include "physics/vehicle/index.h"
#include "ui/bigmap.h"
#include "ui/hud.h"
#include "world/loader.h"

namespace fs {

void Game::startWatch(const WatchRequest& v) {
  if (state == "map" && mapFrom == "menu") {
    // from the main menu: a free drive begins (the vehicle and the place chosen there), and the watching with it once placed
    closeMap();
    const Settings::LastStart ls = settings.lastStart;
    begin("free", ls.spawn, true, ls.address ? &*ls.address : nullptr);
    const WatchRequest req = v;
    afterPlace = [this, req] { startWatch(req); };
    return;
  }
  TransitSource* src = transitData();
  if (!src || lesson || replay || (state != "map" && state != "drive" && state != "pause")) return;
  if (watcher) watcher->dispose();
  watcher = nullptr;
  // 3.0.0: keep an already-spawned watched bus alive instead of wiping it and forcing a phantom reload
  bool alreadyHaveBus = false;
  if (v.kind == "bus" && traffic) {
    for (TrafficCar* c : traffic->cars)
      if (c->bus && c->bus->trip == v.trip) {
        alreadyHaveBus = true;
        traffic->keepId = c->id;
        break;
      }
  }
  clearRail();
  if (!alreadyHaveBus) traffic->clear();
  WatchHost host;
  host.hud = [this] { return ui.querySelector(".hud"); };
  host.ui = ui;
  host.lang = [this] { return settings.lang; };
  host.source = src;
  host.rail = [this]() -> RailTraffic& { return *rail; };
  host.traffic = [this]() -> Traffic& { return *traffic; };
  host.lanes = lanes.get();
  // 3.0.0: 140 m chunk check + never block permanently when a tile is outside coverage or failed to load
  host.ready = [this](double x, double z) {
    if (!app.map->ready(x, z, 140)) return false;
    return !app.tiles->covers(x, z) || app.tiles->lost(x, z) || !std::isnan(app.tiles->heightAt(x, z));
  };
  host.ground = [this](double x, double z) { return groundHeight(x, z); };
  host.takeOver = [this](const WatchRequest& w, const TakeOver& at) { takeOverWatched(w, at); };
  host.back = [this] { endWatch(); };
  host.nextView = [this] { watchView(); };  // v223/b
  watcher = std::make_unique<Watcher>(v, std::move(host));
  input->resetLook(true);  // (v223/b: watching begins behind it – looking round orbits it)
  if (state == "map") {
    mapFrom = "drive";
    closeMap();
  } else if (state == "pause") resume();
}

void Game::startPointWatch(const WatchWhat& what) {
  if (lesson || replay || (state != "map" && state != "drive" && state != "pause")) return;
  const std::string lang = settings.lang;
  WatchTarget target;
  if (what.kind == "em" || what.kind == "car") {
    // an emergency vehicle (from the map), or any car, bus or emergency vehicle tapped (game/takeover.ts) – each can be taken over
    TrafficCar* car = nullptr;
    for (TrafficCar* c : traffic->cars)
      if (c->id == what.id) {
        car = c;
        break;
      }
    if (!car) return;
    static const std::vector<std::string> names = {"emPolice", "emAmbulance", "emFire", "emDoctor"};
    const std::optional<BusOnLine>& line = car->bus ? car->bus->line : std::nullopt;
    if (car->em) {
      const int k = car->em->kind;
      target.title = tr(k >= 0 && static_cast<size_t>(k) < names.size() ? names[static_cast<size_t>(k)] : "emPolice", lang);
    } else if (car->bus) {
      std::string t = tr("transitBus", lang) + " " + (line ? line->ref + " → " + line->to : "");
      while (!t.empty() && t.back() == ' ') t.pop_back();
      target.title = t;
    } else target.title = tr("watchCar", lang);
    target.sub = car->em ? tr(car->em->call ? "emOnCall" : "emPatrol", lang) : "";
    target.length = car->length;
    const int64_t id = what.id;
    target.get = [this, id]() -> std::optional<WatchAt> {
      for (const TrafficCar* c : traffic->cars)
        if (c->id == id) {
          // (as it is drawn: eased through the corners of its way – sim/smoothpose.ts)
          return c->drawn ? WatchAt{.x = c->drawn->x, .y = c->y, .z = c->drawn->z, .yaw = c->drawn->yaw} : WatchAt{.x = c->x, .y = c->y, .z = c->z, .yaw = c->yaw};
        }
      return std::nullopt;
    };
    target.take = [this, id] { takeOverCar(static_cast<int>(id)); };
    // (v223/b: the driver's seat – on the left, behind the windscreen; a bus's high up at its front)
    target.seat = car->length > 9 ? WatchSeat{.fwd = car->length / 2 - 1.1, .up = 2.3, .left = 0.65}
                                  : WatchSeat{.fwd = car->length / 2 - 2.0, .up = car->length > 5.5 ? 1.9 : 1.15, .left = 0.37};
  }
  // --- v223/b (issue #6 item 5): somebody on foot of the crowd – tapped, or chosen on the big map ---
  else if (what.kind == "ped") {
    const Walker* p = nullptr;
    if (traffic->crowd)
      for (const Walker* q : traffic->crowd->people())
        if (q->id == what.id && q->state != "gone") p = q;
    if (!p) return;
    target.title = tr("watchPerson", lang);
    target.sub = "";
    target.length = 0.5;
    // (their own eyes: a little in front of the face, so that the head does not fill the picture)
    target.seat = WatchSeat{.fwd = 0.22, .up = 1.62, .left = 0};
    // (by the id, as a tram or a bus is kept (spectate.h): a person freed is gone, and the address – or, with a new
    //  crowd, the id – of the next one is not theirs: the look and the place must match too)
    const int id = what.id, look = p->colour;
    auto last = std::make_shared<std::array<double, 2>>(std::array<double, 2>{p->x, p->z});
    target.get = [this, id, look, last]() -> std::optional<WatchAt> {
      if (!traffic->crowd) return std::nullopt;
      for (const Walker* q : traffic->crowd->people())
        if (q->id == id && q->colour == look && q->state != "gone" && std::hypot(q->x - (*last)[0], q->z - (*last)[1]) < 25) {
          *last = {q->x, q->z};
          return WatchAt{.x = q->x, .y = q->y, .z = q->z, .yaw = q->yaw};
        }
      return std::nullopt;
    };
  }
  // --- end v223/b ---
  else if (what.kind == "rail") {
    // a tram or a train tapped: a tram can be taken over (from its next stop)
    const RailVehicle* v = nullptr;
    for (const auto& q : rail->vehicles)
      if (q->id == what.id) {
        v = q.get();
        break;
      }
    if (!v) return;
    const bool isTram = v->kind != RAIL_TRAIN;
    const std::string ref = v->line && static_cast<size_t>(v->line->index) < rail->lines.size() ? rail->lines[static_cast<size_t>(v->line->index)].ref : "";
    std::string t = tr(isTram ? "transitTram" : "watchTrain", lang) + " " + ref;
    while (!t.empty() && t.back() == ' ') t.pop_back();
    target.title = t;
    target.sub = "";
    target.length = consistLength(*v->consist);
    const int id = what.id;
    target.get = [this, id]() -> std::optional<WatchAt> {
      for (const auto& q : rail->vehicles)
        if (q->id == id) {
          const RailCar& c = q->cars[(q->cars.size() - 1) / 2];
          return WatchAt{.x = c.x, .y = c.y, .z = c.z, .yaw = q->cars[0].yaw};
        }
      return std::nullopt;
    };
    if (isTram) target.take = [this, id] { takeOverTram(id); };
    // (v223/b: the cab of its first car)
    {
      const std::vector<CarRole>& roles = carLayout(*v->consist);
      const double len = roles.empty() ? 8 : roles[0].len;
      target.seat = WatchSeat{.fwd = len / 2 - 1.4, .up = isTram ? 2.35 : 2.6, .left = 0};
      target.cab = [this, id]() -> std::optional<WatchAt> {
        for (const auto& q : rail->vehicles)
          if (q->id == id && !q->cars.empty()) return WatchAt{.x = q->cars[0].x, .y = q->cars[0].y, .z = q->cars[0].z, .yaw = q->cars[0].yaw};
        return std::nullopt;
      };
    }
  } else {
    const RoadEventInfo ev = *what.ev;
    const bool isDemo = ev.kind == "demo";
    target.title = isDemo ? tr("eventDemoTitle", lang, {{"place", ev.detail}}) : tr("eventWorks", lang);
    target.sub = ev.street;
    target.length = isDemo ? 40 : 24;
    target.get = [this, ev, isDemo]() -> std::optional<WatchAt> {
      if (isDemo && roadEvents)
        if (const auto c = roadEvents->crowdAt(ev.x, ev.z, gameClock.ms())) return WatchAt{.x = c->x, .y = c->y, .z = c->z, .yaw = c->yaw};
      return WatchAt{.x = ev.x, .y = std::nan(""), .z = ev.z, .yaw = 0};
    };
  }
  if (watcher) watcher->dispose();
  watcher = nullptr;
  PointWatchHost host;
  host.hud = [this] { return ui.querySelector(".hud"); };
  host.ui = ui;
  host.t = [this](const std::string& k, const TrParams& p) { return tr(k, settings.lang, p); };
  host.backText = [this] { return tr("watchBack", settings.lang); };
  // (v223/b: somebody on foot is not on a trip)
  host.goneText = [this, ped = what.kind == "ped"] { return tr(ped ? "watchPersonGone" : "watchGone", settings.lang); };
  host.ground = [this](double x, double z) { return groundHeight(x, z); };
  host.back = [this] { endWatch(); };
  host.nextView = [this] { watchView(); };  // v223/b
  watcher = std::make_unique<PointWatcher>(std::move(target), std::move(host));
  input->resetLook(true);  // (v223/b: watching begins behind it – looking round orbits it)
  if (state == "map") {
    mapFrom = "drive";
    closeMap();
  } else if (state == "pause") resume();
}

// ------------------------------------------------- any vehicle watched, taken over; the models of the test place got into (game/takeover.ts, showdrive.ts)
std::optional<std::vector<PickBox>> Game::pickBoxes() {
  // (later: riding, busRide – game.ts:3261)
  if (state != "drive" || lesson || task || (demo && demo->active) || (spawnCars && spawnCars->picking) || doorT >= 0 || opens.busy()) return std::nullopt;
  std::vector<PickBox> out;
  // (on foot, or standing in the vehicle seen from outside – in the driver's seat a tap is for its screen and mirrors)
  const bool still = walker != nullptr || (std::abs(vehicle->speed) < 0.5 && cameraMode != "cockpit" && !aircraft && !tram);
  if (showOn && !watcher && still)
    for (const PickBox& b : showSpots.boxes()) out.push_back(b);
  if (watcher || (still && !forklift && !crane && !showOn)) {
    for (const TrafficCar* c : traffic->cars) {
      PickBox b;
      b.x = c->drawn ? c->drawn->x : c->x;
      b.y = c->y;
      b.z = c->drawn ? c->drawn->z : c->z;
      b.yaw = c->drawn ? c->drawn->yaw : c->yaw;
      b.height = c->length > 7 ? 3.1 : c->length > 5 ? 2.7 : 1.5;
      b.front = c->length / 2;
      b.rear = c->length / 2;
      b.hw = c->width / 2;
      b.what = PickTarget{.kind = "car", .id = static_cast<int>(c->id), .i = -1};
      out.push_back(b);
    }
    // (v223/b, issue #6 item 5: and the people on foot – a box a little wider than they are, for a finger)
    if (traffic->crowd)
      for (const Walker* p : traffic->crowd->people()) {
        if (p->state == "gone") continue;
        PickBox b;
        b.x = p->x;
        b.y = p->y;
        b.z = p->z;
        b.yaw = p->yaw;
        b.height = 1.9;
        b.front = 0.45;
        b.rear = 0.45;
        b.hw = 0.45;
        b.what = PickTarget{.kind = "ped", .id = p->id, .i = -1};
        out.push_back(b);
      }
    for (const auto& v : rail->vehicles) {
      if (v->player) continue;
      const std::vector<CarRole>& roles = carLayout(*v->consist);
      for (size_t i = 0; i < v->cars.size() && i < roles.size(); i++) {
        const RailCar& rc = v->cars[i];
        PickBox b;
        b.x = rc.x;
        b.y = rc.y;
        b.z = rc.z;
        b.yaw = rc.yaw;
        b.height = 3.4;
        b.front = roles[i].len / 2;
        b.rear = roles[i].len / 2;
        b.hw = v->consist->width / 2;
        b.what = PickTarget{.kind = "rail", .id = v->id, .i = -1};
        out.push_back(b);
      }
    }
  }
  return out;
}

void Game::picked(const PickTarget& t) {
  if (t.kind == "show") enterShow(t.i);
  else startPointWatch(WatchWhat{.kind = t.kind, .id = t.id, .ev = std::nullopt});
}

/** Take over a tram watched: a drive of the tram from the stop nearest to it, on its line. */
void Game::takeOverTram(int id) {
  const RailVehicle* v = nullptr;
  for (const auto& q : rail->vehicles)
    if (q->id == id) {
      v = q.get();
      break;
    }
  if (!v) return;
  const std::string lang = settings.lang;
  const RailCar f = v->cars[0];
  const std::string ref = v->line && static_cast<size_t>(v->line->index) < rail->lines.size() ? rail->lines[static_cast<size_t>(v->line->index)].ref : "";
  endWatch(false);
  if (demo) endDemo("ended");
  const VehicleKind was = settings.vehicle;
  settings.vehicle = "tram";
  const TramStopChoice stop{.name = "", .town = "", .x = f.x, .z = f.z};
  try {
    tramLineRef = ref;
    begin("free", 0, true, nullptr, &stop);
  } catch (...) {
    settings.vehicle = was;
    throw;
  }
  settings.vehicle = was;
  hud->message(tr("watchTakenVehicle", lang, {{"what", tr(VEHICLES.at("tram").name, lang)}}));
}

int Game::showBeside() {
  const OnFoot* w = walker.get();
  if (!w || !showOn || watcher) return -1;
  const int i = showSpots.near(w->x, w->z);
  if (i < 0) return -1;
  const ShowSpot& s = showSpots.list[static_cast<size_t>(i)];
  vehicle->getModelPosition(mpos.data());
  return std::hypot(s.x - w->x, s.z - w->z) < std::hypot(mpos[0] - w->x, mpos[2] - w->z) ? i : -1;
}

void Game::enterShow(int i) {
  if (!showOn || state != "drive" || watcher || !showSpots.choose(i)) return;
  const ShowSpot& s = showSpots.list[static_cast<size_t>(i)];
  // (the vehicle chosen from now on, as when getting into a parked one)
  settings.vehicle = s.kind;
  if (s.kind == "car") settings.carModel = s.carModel;   // (2.6 lane cars: a real car is driven as that car)
  saveSettings(settings);
  intoParked = true;
  begin("show", 0, true);
}

void Game::endWatch(bool clear) {
  if (!watcher) return;
  // (it is let go only after this step: endWatch may be called from inside it – its bar's buttons)
  std::unique_ptr<WatchView> w = std::move(watcher);
  w->dispose();
  if (clear) {
    clearRail();
    traffic->clear();
  }
  camSnap = true;
  // (v223/b: looking round as the player's own camera wants it again)
  input->resetLook(cameraMode == "chase", cameraMode == "free");
  fc.ready = false;
  watchGone = std::move(w);
}

void Game::clearRail() {
  std::vector<std::unique_ptr<RailVehicle>> own;
  for (auto& q : rail->vehicles)
    if (q->player) own.push_back(std::move(q));
  rail->clear();
  for (auto& q : own) rail->vehicles.push_back(std::move(q));
}

void Game::stepWatch(double dt) {
  WatchView& w = *watcher;
  w.step(dt, input->c);
  // (the step may have ended the watching: its question answered)
  if (!watcher) return;
  const PlayerState g = w.ghost;
  signals->setWorldClock(gameNow(), plat::timezoneOffsetMin(gameNow()));
  signals->update(dt);
  std::vector<RailObstacle>& others = railOthers;
  others.clear();
  for (const TrafficCar* car : traffic->cars) others.push_back(RailObstacle{car->x, car->z, 1.3});
  // (and the crowd of a march on its street)
  if (roadEvents) roadEvents->railBlocks(others);
  // (and the people on foot: the trams stop for them – 2.1.2)
  rail->people.clear();
  if (traffic->crowd)
    for (const Walker* p : traffic->crowd->people()) rail->people.push_back(RailObstacle{p->x, p->z, 0.35});
  rail->update(dt, RailPlayer{g.x, g.y, g.z, g.yaw, g.length, g.width}, others);
  rail->waitsFor(traffic->railWaits);   // [v23-tram] the cars a tram waits for clear its track
  if (traffic->crowd) rail->waitsFor(traffic->crowd->railWaits, 3);   // [v23-tram] … and the people standing about on it
  std::vector<PlayerState>& boxes = railBoxes;
  boxes.clear();
  for (const auto& rv : rail->vehicles) {
    const std::vector<CarRole>& roles = carLayout(*rv->consist);
    for (size_t i = 0; i < rv->cars.size() && i < roles.size(); i++) {
      const RailCar& rc = rv->cars[i];
      PlayerState b;
      b.x = rc.x;
      b.y = rc.y;
      b.z = rc.z;
      b.yaw = rc.yaw;
      b.speed = rv->speed;
      b.length = roles[i].len;
      b.width = rv->consist->width;
      boxes.push_back(b);
    }
  }
  traffic->obstacles.clear();
  for (PlayerState& b : boxes) traffic->obstacles.push_back(&b);
  traffic->update(dt, g);
}

// --- v223/b (issue #6 item 5): somebody on foot near a place of the big map ---
int Game::personNear(double x, double z, double r) const {
  if (!traffic || !traffic->crowd) return 0;
  int best = 0;
  double bestD = r;
  for (const Walker* p : traffic->crowd->people()) {
    if (p->state == "gone") continue;
    const double d = std::hypot(p->x - x, p->z - z);
    if (d <= bestD) {
      bestD = d;
      best = p->id;
    }
  }
  return best;
}

// --- v223/b (issue #6 item 3): the camera's modes while watching ---
void Game::watchView() {
  if (!watcher) return;
  const std::string& v = watcher->nextView();
  // (looking round: orbiting behind it, the head in the seat, the free camera's drags and keys – as when driving)
  input->resetLook(v == "chase", v == "free");
  fc.ready = false;
  const std::string& lang = settings.lang;
  if (v == "free") hud->message(tr("viewFree", lang), tr(inputMode == "touch" ? "freeCamTouch" : "freeCamKeys", lang));
  else hud->message(tr(v == "cockpit" ? "viewCockpit" : v == "passenger" ? "cam.passenger" : "viewChase", lang));
}

void Game::watchCamera(Camera& cam, double dt) {
  WatchView& w = *watcher;
  w.syncPose();
  if (w.view == "free") {
    // (the game's free camera, going along with what is watched)
    const Vector3 centre(w.at.x, w.at.y, w.at.z);
    freeCamera(cam, centre, w.at.yaw, w.length() > 9);
    cam.updateProjectionMatrix();
    return;
  }
  w.camera(cam, input->c, dt);
}
// --- end v223/b ---

void Game::takeOverWatched(const WatchRequest& w, const TakeOver& at) {
  TransitSource* src = transitSrc.get();
  endWatch(false);
  const VehicleKind was = settings.vehicle;
  // (for this drive only: the vehicle chosen in the menu stays what it was)
  settings.vehicle = w.kind == "tram" ? "tram" : "bus";
  try {
    if (w.kind == "tram") {
      tramLineRef = w.ref;
      const TramStopChoice stop{.name = at.stop, .town = "", .x = at.x, .z = at.z};
      begin("free", 0, true, nullptr, &stop);
    } else {
      const AddressHit hit{.label = w.ref + " → " + w.dest, .street = "", .x = at.x, .z = at.z, .exact = true};
      begin("free", 0, true, &hit);
      busLineRef = w.ref;
      busLineTo = w.dest;
      const std::optional<TourPreview> way = src ? lineWay(*src, at) : std::nullopt;
      if (way) afterPlace = [this, way] { startTrip({}, true, &*way); };
    }
  } catch (...) {
    settings.vehicle = was;
    throw;
  }
  settings.vehicle = was;
  hud->message(tr("watchTaken", settings.lang, {{"ref", w.ref}, {"dest", w.dest}}));
}

}  // namespace fs
