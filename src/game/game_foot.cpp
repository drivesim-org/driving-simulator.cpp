// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/game/game.ts @ v1.7.7 (on foot: round the vehicle, out and in – game.ts:4594–4740, 4865–4955, 5053–5112;
// the tower crane's door – game.ts:4519–4560; tap to walk, stepWalk – game.ts:5380–5413; on foot as a pedestrian – game.ts:5414–5838)
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "audio/audio.h"
#include "core/geom.h"
#include "core/js.h"
#include "game/address.h"
#include "game/cardoors.h"
#include "game/clock.h"
#include "game/craneplay.h"
#include "game/game.h"
#include "game/onfoot.h"
#include "game/outdoors.h"
#include "game/settings.h"
#include "game/spawncar.h"
#include "game/vehicles.h"
#include "game/walkmodes.h"
#include "game/weather.h"
#include "i18n/index.h"
#include "input/input.h"
#include "platform/intl.h"
#include "render/bike.h"
#include "render/plane.h"
#include "render/semitruck.h"
#include "render/truck.h"
#include "physics/collision.h"
#include "physics/flight.h"
#include "sim/rules.h"
#include "sim/signals.h"
#include "sim/traffic.h"
#include "physics/trailer.h"
#include "physics/vehicle/vehicle.h"
#include "geo/geolocate.h"
#include "ui/hud.h"
#include "world/lanes.h"
#include "world/loader.h"
#include "world/pedlights.h"
#include "world/stops.h"
#include "world/types.h"
#include "world/world.h"

namespace fs {

const std::string& checkTextKey(const CheckId& id) {
  static const auto* text = new std::map<CheckId, std::string>{{"tyres", "checkTyres"}, {"front", "checkFront"}, {"rear", "checkRear"}, {"coupling", "checkCoupling"}};
  return text->at(id);
}

namespace {

/** "Licht, Reifen und Spiegel": what was not checked, as the language writes a list */
std::string missingList(const OnFoot& w, const std::string& lang) {
  std::vector<std::string> items;
  for (const CheckId& id : w.missing()) items.push_back(tr(checkTextKey(id), lang));
  return plat::formatList(items, localeOf(lang), {.style = "long", .type = "conjunction"});
}

/** Check whether (px, pz) lies inside an oriented vehicle rectangle expanded by `margin`. */
bool insideObbXZ(double px, double pz, double cx, double cz, double yaw, double front, double rear, double hw, double margin) {
  const double s = std::sin(yaw);
  const double c = std::cos(yaw);
  const double dx = px - cx;
  const double dz = pz - cz;
  const double ahead = -dx * s - dz * c;
  const double right = dx * c - dz * s;
  return ahead < front + margin && ahead > -rear - margin && std::abs(right) < hw + margin;
}

/** Look up a live traffic city bus by its stable id. */
TrafficCar* findTrafficBusById(const Traffic* traffic, int64_t id) {
  if (!traffic || id == 0) return nullptr;
  for (TrafficCar* c : traffic->cars) {
    if (c && c->id == id && c->bus) return c;
  }
  return nullptr;
}

/** Format a compact tyre/brake inspection hint when looking closely at a car wheel (e.g. crouched). */
std::string tyreInspectTip(const Game& g, const OnFoot& w, const std::string& lang) {
  if (!g.vehicle || g.def->kind == "pedestrian" || g.def->model == "motorcycle" || g.def->model == "plane" || g.tram) return "";
  const VehicleDef& d = *g.def;
  if (d.axles.size() < 2) return "";
  const double cx = g.mpos[0];
  const double cy = g.mpos[1];
  const double cz = g.mpos[2];
  const double yaw = g.vehicle->yaw;
  const double s = std::sin(yaw);
  const double c = std::cos(yaw);
  const double fx = -std::sin(w.yaw) * std::cos(w.pitch);
  const double fy = std::sin(w.pitch);
  const double fz = -std::cos(w.yaw) * std::cos(w.pitch);

  // VehicleHealth corner ordering: 0=FL, 1=FR, 2=RL, 3=RR
  const double aFront = d.axles.front();
  const double aRear = d.axles.back();
  const double trk = std::max(0.5, d.track);
  struct Corner {
    const char* tag;
    double ahead;
    double right;
  };
  const std::array<Corner, 4> corners = {{{ "FL", aFront, -trk }, { "FR", aFront, trk }, { "RL", aRear, -trk }, { "RR", aRear, trk }}};

  int bestIdx = -1;
  double bestScore = 1e9;
  const double reach = w.crouching ? 2.4 : 1.95;
  for (int i = 0; i < 4; i++) {
    const double wx = cx - s * corners[i].ahead + c * corners[i].right;
    const double wy = cy + 0.34;
    const double wz = cz - c * corners[i].ahead - s * corners[i].right;
    const double hx = wx - w.x;
    const double hy = wy - w.eyeY;
    const double hz = wz - w.z;
    const double hd = std::hypot(hx, hz);
    if (hd > reach) continue;
    const double dist = std::hypot(hd, hy);
    const double facing = (hx * fx + hy * fy + hz * fz) / std::max(dist, 1e-6);
    if (facing < 0.78) continue;
    if (dist < bestScore) {
      bestScore = dist;
      bestIdx = i;
    }
  }
  if (bestIdx < 0) return "";
  const size_t idx = static_cast<size_t>(bestIdx);
  const VehicleHealth& vh = g.vehicleHealth;
  const int treadPct = std::clamp(static_cast<int>(std::lround((1.0 - vh.tyreWear[idx]) * 100.0)), 0, 100);
  const int padPct = std::clamp(static_cast<int>(std::lround(vh.brakePad[idx] * 100.0)), 0, 100);
  const int brkC = static_cast<int>(std::lround(vh.brakeTemp[idx]));

  std::string out = std::string(corners[bestIdx].tag) + " · " + tr("health.tyre", lang) + " ";
  if (vh.wheelDetached[idx]) out += tr("health.detached", lang);
  else if (vh.tyreBlown[idx]) out += tr("health.blown", lang);
  else out += std::to_string(treadPct) + "%";

  out += " · " + tr("health.brake", lang) + " " + std::to_string(padPct) + "% (" + std::to_string(brkC) + "°C";
  if (vh.brakeTemp[idx] > 380.0) out += " " + tr("health.fade", lang);
  out += ")";
  if (vh.suspBend[idx] > 0.15) out += " · " + tr("health.susp", lang) + " " + tr("health.bent", lang);
  return out;
}

}  // namespace

// ------------------------------------------------- on foot: round the vehicle, out and in

WalkVehicle Game::walkVehicle() {
  Vehicle& v = *vehicle;
  v.getModelPosition(mpos.data());
  WalkVehicle out;
  if (tram) {
    // the tram: its cars in the way, the door of the cab at the front on the right
    const std::vector<CarRole>& roles = carLayout(*tram->v.consist);
    const double hw = tram->v.consist->width / 2;
    for (size_t i = 0; i < tram->v.cars.size(); i++) {
      const RailCar& c = tram->v.cars[i];
      WalkUnit wu;
      wu.x = c.x;
      wu.z = c.z;
      wu.yaw = c.yaw;
      wu.front = roles[i].len / 2;
      wu.rear = roles[i].len / 2;
      wu.hw = hw;
      out.units.push_back(wu);
    }
    out.y = tram->v.cars[0].y + 0.3;
    out.door = roles[0].len / 2 - 1.4;
    out.doorSide = 1;
    return out;
  }
  const VehicleDef& d = *def;
  WalkUnit u;
  u.x = mpos[0];
  u.z = mpos[2];
  u.yaw = v.yaw;
  u.front = d.outline.front;
  u.rear = d.outline.rear;
  u.hw = d.outline.hw;
  u.axles = d.axles;
  u.track = d.track;
  out.units.push_back(u);
  const Trailer* t = trailer.get();
  const std::optional<TrailerOutline> o = trailerOf(d);
  if (t && t->coupled && o && d.trailer) {
    WalkUnit tu;
    tu.x = t->x;
    tu.z = t->z;
    tu.yaw = t->yaw;
    tu.front = o->front;
    tu.rear = o->rear;
    tu.hw = o->hw;
    tu.axles = d.trailer->axleSpread > 0 ? std::vector<double>{d.trailer->axleSpread / 2, -d.trailer->axleSpread / 2} : std::vector<double>{0};
    tu.track = d.trailer->track / 2;
    out.units.push_back(tu);
    out.hitch = WalkVehicle::Point{t->hitchX, t->hitchY, t->hitchZ};
  }
  out.y = mpos[1];
  out.door = d.door;
  out.doorSide = d.doorSide != 0 ? d.doorSide : -1;
  return out;
}

void Game::getOut() {
  Vehicle& v = *vehicle;
  Controls& c = input->c;
  const std::string& lang = settings.lang;
  if (walker || doorT >= 0 || opens.busy() || (demo && demo->active) || task) return;
  // (later: out of the aeroplane: leavePlane – game.ts:4649)
  if (tram) {
    // out of the tram's cab: it stands braked meanwhile (the passengers' doors as they are)
    if (tram->speed() > 0.1 || tramAuto) return;
    walkStart = false;
    startDoor("out");
    return;
  }
  if (std::abs(v.speed) > 0.3) {
    tipText = tr("stopFirst", lang);
    tipUntil = time + 3;
    return;
  }
  if (playerCar() && opens.passenger()) {
    // a passenger: out through the door of that seat (what the driver has to see to is not the passenger's)
    walkStart = false;
    opens.beginOut();
    return;
  }
  v.getModelPosition(mpos.data());
  const double x = mpos[0];
  const double z = mpos[2];
  // (a motorcycle has no parking brake to set: the engine off is enough)
  if (!settings.arcadeDrive && ((c.handbrake < 0.5 && def->doorSide != 0) || v.engineRunning)) rules->noteAt("notSecured", "minor", x, z);
  // what comes from behind on the side where the door opens: within four seconds of it (a motorcycle has no door)
  const double side = def->doorSide;
  const double s = std::sin(v.yaw);
  const double co = std::cos(v.yaw);
  bool coming = false;
  struct Mover {
    double x, z, v, yaw;
  };
  std::vector<Mover> movers;
  for (const TrafficCar* k : traffic->cars) movers.push_back({k->x, k->z, k->v, k->yaw});
  if (traffic->cyclists)
    for (const Cyclist* k : traffic->cyclists->list) movers.push_back({k->x, k->z, k->v, k->yaw});
  for (const Mover& m : movers) {
    const double dx = m.x - x;
    const double dz = m.z - z;
    const double ahead = -dx * s - dz * co;
    const double right = dx * co - dz * s;
    const double along = std::cos(m.yaw - v.yaw);
    if (right * side > 0.4 && right * side < 4.5 && ahead < 3 && ahead > -60 && along > 0.5 && m.v > 1 && (0.5 - ahead) / m.v < 4) coming = true;
  }
  // (only a door on the left opens into the road: the front door of a bus opens towards the kerb,
  // a motorcycle has none)
  const bool looked = time - lookedBackAt < 5;
  if (side < 0 && coming) rules->noteAt("doorTraffic", "major", x, z);
  else if (side < 0 && !looked) rules->noteAt("doorCheck", "hint", x, z);
  // (whatever was done: the vehicle does not roll away)
  c.handbrake = 1;
  c.seatbelt = false;
  parkedSteer = c.steer;
  walkStart = false;
  // (the car: its door opens, no fade – game/openplay.ts)
  if (playerCar()) opens.beginOut();
  else startDoor("out");
}

void Game::getIn() {
  OnFoot* w = walker.get();
  const std::string& lang = settings.lang;
  if (!w || doorT >= 0 || opens.busy()) return;
  // 3.0.0: handle transit alighting, nearby boarding, or signal button when away from own vehicle
  if (footRiding()) {
    alightOrRequestStop(false);
    return;
  }
  const bool nearOwnVehicle = w->atDoor() || (playerCar() && opens.at(w).has_value());
  if (!nearOwnVehicle && (footBoardTramId != 0 || footBoardBusId != 0)) {
    if (boardNearbyTransit()) return;
  }
  if (!nearOwnVehicle && footPole) {
    footAction();
    return;
  }
  if (playerCar()) {
    // the car: into the seat of the door one stands at (at the bonnet or the boot: open or shut it)
    const std::optional<OpeningSpot> at = opens.at(w);
    if (at && !isDoor(at->id)) {
      opens.toggleAt(w);
      return;
    }
    if (!at || !isDoor(at->id)) {
      tipText = tr("toDoor", lang);
      tipUntil = time + 3;
      return;
    }
    if (at->id == "fl" && walkStart && !w->allChecked()) rules->noteAt("preCheck", "hint", mpos[0], mpos[2], {{"missing", missingList(*w, lang)}}, 30);
    opens.beginIn(at->id);
    return;
  }
  if (!w->atDoor()) {
    tipText = tr("toDoor", lang);
    tipUntil = time + 3;
    return;
  }
  // a drive that began on foot: was the vehicle looked at?
  if (walkStart && !w->allChecked()) rules->noteAt("preCheck", "hint", mpos[0], mpos[2], {{"missing", missingList(*w, lang)}}, 30);
  startDoor("in");
}

void Game::startOnFoot() {
  Controls& c = input->c;
  c.handbrake = 1;
  c.seatbelt = false;
  vehicle->resetDrivetrain(false);
  parkedSteer = 0;
  walkStart = true;
  enterWalk();
}

void Game::enterWalk() {
  const WalkVehicle wv = walkVehicle();
  auto w = std::make_unique<OnFoot>(wv);
  // (where its parts open; out of the car through another door: beside that one)
  const bool isBoxTruck = dynamic_cast<PlayerTruck*>(&model()) != nullptr || dynamic_cast<PlayerRigid*>(&model()) != nullptr;
  opens.walk(*w, wv, playerCar(), isBoxTruck);
  w->y = footGround(w->x, w->z, mpos[1] + 1);
  w->runSpeed = settings.runSpeed / 3.6;
  w->resetKinematics();
  walker = std::move(w);
  footRide = FootRide{};
  footBoardTramId = 0;
  footBoardBusId = 0;
  footArmDist = 3.3;
  footEHeld = false;
  // (nobody sits on the motorcycle while its rider walks round it)
  if (PlayerBike* bike = dynamic_cast<PlayerBike*>(&model())) bike->setRider(false);
  else if (PlayerBicycle* pb = dynamic_cast<PlayerBicycle*>(&model())) pb->setRider(false);
  walkSince = time;
  input->resetLook(false, true);
  markers->show(walker->spots, [this](double x, double z) { return footGround(x, z, mpos[1] + 1); });
}

void Game::leaveWalk() {
  liveGeoOn = false;
  if (hud) hud->liveOn = false;
  if (footRiding()) {
    if (footRide.kind == FootRide::Kind::Tram && rail && rail->keepId == footRide.tramId) rail->keepId = 0;
    if (footRide.kind == FootRide::Kind::Bus && traffic && traffic->keepId == footRide.busId) traffic->keepId = 0;
    footRide = FootRide{};
  }
  footBoardTramId = 0;
  footBoardBusId = 0;
  walker = nullptr;
  figure->hide();
  if (PlayerBike* bike = dynamic_cast<PlayerBike*>(&model())) bike->setRider(true);
  else if (PlayerBicycle* pb = dynamic_cast<PlayerBicycle*>(&model())) pb->setRider(true);
  if (def->model == "motorcycle" || def->model == "bicycle") input->c.seatbelt = true;
  markers->hide();
  cameraMode = "cockpit";
  input->resetLook(false, false);
}

void Game::startDoor(const std::string& way) {
  doorWay = way;
  doorT = 0;
  doorFrom.pos.copy(app.camera->position);
  doorFrom.quat.copy(app.camera->quaternion);
  if (soundscape300) soundscape300->playDoor(true, def && def->heavy);
  audio->click("door");
  fadeEl.addClass("on");
}

void Game::stepDoor(double dt) {
  if (doorT < 0) return;
  const double before = doorT;
  doorT += dt;
  if (before < 0.35 && doorT >= 0.35) {
    if (doorWay == "out") enterWalk();
    else leaveWalk();
  }
  if (before < 0.6 && doorT >= 0.6) {
    if (soundscape300) soundscape300->playDoor(false, def && def->heavy);
    audio->click("doorShut");
    fadeEl.removeClass("on");
  }
  if (doorT >= 1) doorT = -1;
}

bool Game::walkerAway() {
  const OnFoot* w = walker.get();
  if (footRiding()) return false;
  return w && def->kind != "pedestrian" && std::hypot(w->x - mpos[0], w->z - mpos[2]) > TETHER;
}

// ------------------------------------------------- the tower crane: its operator climbs down, and up again

void Game::towerDoor() {
  CraneWork* cw = crane.get();
  if (!cw || cw->type != "tower" || state != "drive") return;
  if (const OnFoot* w = walker.get()) {
    if (!cw->atTowerFoot(w->x, w->z)) {
      tipText = tr("craneTooFar", settings.lang);
      tipUntil = time + 3;
      return;
    }
    walker = nullptr;
    figure->hide();
    cw->setAway(false);
    cameraMode = "cockpit";
    input->resetLook(false, false);
    input->c.lookZoom = 22;
    camSnap = true;
    audio->click("door");
    return;
  }
  vehicle->getModelPosition(mpos.data());
  const double y0 = mpos[1];
  const CranePlace at = cw->towerExit([this, y0](double x, double z) {
    const double y = footGround(x, z, y0 + 2);
    return std::isfinite(y) && !collider->circleBlocked(x, y, z, 0.4);
  });
  cw->setAway(true);
  leaveOnFoot(at.x, at.z, at.yaw, y0);
}

void Game::leaveOnFoot(double x, double z, double yaw, double yRef) {
  const double y = footGround(x, z, yRef + 2);
  walker = std::make_unique<OnFoot>(std::nullopt, OnFoot::Start{x, std::isfinite(y) ? y : yRef, z, yaw});
  walker->runSpeed = settings.runSpeed / 3.6;
  walker->resetKinematics();
  footRide = FootRide{};
  footBoardTramId = 0;
  footBoardBusId = 0;
  footArmDist = 3.3;
  walkSince = time;
  cameraMode = "cockpit";
  input->resetLook(false, true);
  camSnap = true;
  audio->click("door");
}

// ------------------------------------------------- a car here (game/spawncar.ts)

std::unique_ptr<SpawnCars> Game::makeSpawnCars() {
  SpawnCarHost h;
  h.scene = app.scene;
  h.camera = app.camera;
  h.canvas = app.canvas;
  h.ui = ui;
  h.collider = collider.get();
  h.heightAt = [this](double x, double z) { return app.tiles->heightAt(x, z); };
  h.ground = [this](double x, double z) {
    const double ty = app.tiles->heightAt(x, z);
    const double fy = footGround(x, z, ty + 3);
    return std::isfinite(fy) ? fy : ty;
  };
  h.canSpawn = [this] { return canSpawnCar(); };
  h.canEnter = [this] { return canEnterParked(); };
  h.player = [this] {
    if (const OnFoot* w = walker.get()) return SpawnCarPlace{w->x, w->z, w->yaw};
    vehicle->getModelPosition(mpos.data());
    return SpawnCarPlace{mpos[0], mpos[2], vehicle->yaw};
  };
  h.others = [this] {
    std::vector<SpawnCarCircle> out;
    if (const OnFoot* w = walker.get()) out.push_back({w->x, w->z, 0.5});
    // (later: !wrecked, !tram – game.ts:4897)
    if (state == "drive") {
      if (aircraft) out.push_back({aircraft->pos.x, aircraft->pos.z, 6});
      else {
        // (the player's vehicle: its circles along its axis, as the collider has them)
        vehicle->getModelPosition(mpos.data());
        const double s = std::sin(vehicle->yaw);
        const double c = std::cos(vehicle->yaw);
        for (const double o : def->circles) out.push_back({mpos[0] + s * o, mpos[2] + c * o, def->radius});
      }
    }
    return out;
  };
  h.roadSpot = [this](double x, double z, double d) -> std::optional<SpawnCarPlace> {
    if (!app.map->ready(x, z, d + 60)) return std::nullopt;
    const std::optional<SpawnJson> sp = findRoadSpot(*app.world, *lanes, x, z, "", d, usableLane());
    if (!sp) return std::nullopt;
    return SpawnCarPlace{sp->x, sp->z, sp->yaw};
  };
  h.exact = [this] { return settings.placeExact; };
  h.paint = [this] { return static_cast<int>((playerCar() ? playerCar() : &car)->exterior.paint->color.getHex()); };   // (2.6 lane cars)
  h.carOutline = VEHICLES.at("car").outline;
  h.enter = [this](Parked& p) { enterParked(p); };
  h.tip = [this](const std::string& text) {
    tipText = text;
    tipUntil = time + 5;
  };
  h.t = [this](const std::string& k) { return tr(k, settings.lang); };
  return std::make_unique<SpawnCars>(std::move(h));
}

bool Game::canSpawnCar(bool fromMap) {
  if (!(fromMap ? state == "map" && mapFrom != "menu" : state == "drive") || lesson || task || (demo && demo->active) || watcher || forklift || showOn || footRiding()) return false;
  return walker != nullptr || (crane && crane->operating);
}

bool Game::canEnterParked() {
  if (state != "drive" || lesson || task || (demo && demo->active) || watcher || doorT >= 0 || opens.busy() || footRiding()) return false;
  if (walker || (crane && crane->operating)) return true;
  return !aircraft && !tram && !forklift && std::abs(vehicle->speed) < 0.5;
}

void Game::enterParked(const Parked& p_) {
  if (!canEnterParked()) return;
  // (the parked vehicle is gone from the module once it is got into: what is needed of it is kept here)
  const Parked p = p_;
  const VehicleDef& d = *def;
  vehicle->getModelPosition(mpos.data());
  // (later: wrecked – game.ts:4943)
  const bool stays = !aircraft && !tram && d.kind != "pedestrian" && d.kind != "forklift" && !d.trailer;
  const double height = d.model == "car" || d.model == "motorcycle" ? 1.6 : 3.6;
  if (stays) {
    LeftVehicle from;
    from.kind = settings.vehicle;
    from.x = mpos[0];
    from.y = mpos[1];
    from.z = mpos[2];
    from.yaw = vehicle->yaw;
    from.outline = d.outline;
    from.height = height;
    from.root = d.model == "car" ? nullptr : ObjectPtr(model().root);
    spawnCars->swap(&p_, &from);
  } else spawnCars->swap(&p_, nullptr);
  endWatch(false);
  if (demo) endDemo("ended");
  settings.vehicle = p.kind;
  saveSettings(settings);
  parkedAt = Place{p.x, p.z, p.yaw};
  intoParked = true;
  const AddressHit at{.label = tr("mapPlace", settings.lang), .street = "", .x = p.x, .z = p.z, .exact = true};
  begin("free", 0, true, &at);
}

// ------------------------------------------------- 3.0.0 surface-aware procedural footsteps

void Game::playFootstep(const OnFoot& w, bool landed) {
  const bool onSurf = app.world && app.world->surfaceAt(w.x, w.z, w.y + 1.0, hit);
  const WeatherState& wn = weatherNow();
  double wetness = std::max(wn.wet, rainIntensity(wn) * 0.65);
  if (wading && wading->depth.at(w.x, w.z) > 0.02) wetness = 1.0;

  const FootSurface surf = detectFootSurface(onSurf, onSurf ? hit.zone : 2, onSurf ? hit.surf : SURF_GRASS, wetness);
  const FootstepAcoustic ac = footstepAcoustic(surf, wetness, w.running, w.crouching, landed);

  if (!audio) return;
  const AudioContext ctx = audio->context();
  const GainNode master = audio->masterGain();
  if (!ctx || !master || ctx.state() != "running") {
    audio->click("step");
    return;
  }

  // Lazily create one shared white-noise buffer per AudioContext (zero per-step allocations)
  if (!footNoiseBuf || !(footNoiseCtx == ctx)) {
    const double sr = std::max(16000.0, ctx.sampleRate());
    const int n = static_cast<int>(sr * 0.25);
    std::vector<float> buf(static_cast<size_t>(n));
    uint32_t rng = 0x51e7f00du;
    for (int i = 0; i < n; i++) {
      rng = rng * 1664525u + 1013904223u;
      buf[static_cast<size_t>(i)] = static_cast<float>((static_cast<double>(rng & 0x00ffffffu) / 8388608.0) - 1.0);
    }
    footNoiseBuf = ctx.createBuffer(1, n, sr);
    footNoiseBuf.copyToChannel(buf, 0);
    footNoiseCtx = ctx;
  }

  footStepLeft = !footStepLeft;
  const double pitchVar = footStepLeft ? 0.95 : 1.05;
  const double t = ctx.currentTime();

  auto burst = [&](double when, const char* filterType, double freq, double q, double level, double dur) {
    if (level <= 1e-4) return;
    AudioBufferSourceNode src = ctx.createBufferSource();
    src.buffer(footNoiseBuf);
    BiquadFilterNode flt = ctx.createBiquadFilter();
    flt.type(filterType);
    flt.frequency.value(std::clamp(freq, 60.0, 9000.0));
    flt.Q.value(std::clamp(q, 0.4, 8.0));
    GainNode g = ctx.createGain();
    g.gain.setValueAtTime(std::clamp(level, 0.001, 0.65), when);
    g.gain.exponentialRampToValueAtTime(0.0008, when + std::max(0.02, dur));
    src.connect(flt).connect(g).connect(master);
    src.onended([g] { g.disconnect(); });
    src.start(when, footStepLeft ? 0.01 : 0.07, std::max(0.025, dur + 0.01));
  };

  // Layer 1: heel strike (low-pass impulse; louder running/landing, softer crouched)
  burst(t, "lowpass", ac.heelFreq * pitchVar, 1.0, 0.13 * ac.gain, landed ? 0.095 : 0.055);
  // Layer 2: sole texture (cobble stone clack, grass brush, gravel crunch)
  burst(t + 0.022, "bandpass", ac.soleFreq * pitchVar, ac.soleQ, 0.068 * ac.gain, ac.soleDur);
  if (surf == FootSurface::Gravel) {
    // Secondary gravel grain crunch during foot roll
    burst(t + 0.052, "bandpass", (ac.soleFreq * 1.18) * pitchVar, 1.3, 0.042 * ac.gain, 0.065);
  }
  // Layer 3: wet puddle splash layer in rain or water
  if (ac.splashGain > 0.05) {
    burst(t + 0.014, "bandpass", 2550.0 * pitchVar, 1.1, 0.085 * ac.splashGain, 0.085);
  }
}

// ------------------------------------------------- 3.0.0 SOTA camera & figure

bool Game::footCamera(Camera& cam, double dt) {
  const OnFoot* w = walker.get();
  if (!w && doorT < 0 && !opens.blending()) return false;

  cam.near = 0.06;
  cam.fov = 62;
  Vector3& to = tmpV;
  Quaternion& q = tmpQ;

  const double focusFov = w ? (62.0 - 28.0 * w->focusBlend) : 62.0;

  // 1) Passenger window-seat camera inside a live KVG tram or city bus cabin
  if (w && footRiding()) {
    bool placed = false;
    if (footRide.kind == FootRide::Kind::Tram && rail) {
      if (const RailVehicle* rv = rail->byId(footRide.tramId); rv && !rv->cars.empty()) {
        const size_t ci = static_cast<size_t>(std::clamp(footRide.tramCarIdx, 0, static_cast<int>(rv->cars.size()) - 1));
        const RailCar& rc = rv->cars[ci];
        const std::vector<CarRole>& roles = carLayout(*rv->consist);
        const double len = ci < roles.size() ? roles[ci].len : 8.5;
        const CabinSeatPose seat = transitSeatPose(rc.x, rc.y, rc.z, rc.yaw, len, false, footRide.lookYaw);
        to.set(seat.x, seat.y, seat.z);
        q.setFromEuler(Euler(footRide.lookPitch, seat.yaw + footGlance, 0, Euler::YXZ));
        placed = true;
      }
    } else if (footRide.kind == FootRide::Kind::Bus && traffic) {
      if (const TrafficCar* bus = findTrafficBusById(traffic.get(), footRide.busId)) {
        const double bx = bus->drawn ? bus->drawn->x : bus->x;
        const double bz = bus->drawn ? bus->drawn->z : bus->z;
        const double byaw = bus->drawn ? bus->drawn->yaw : bus->yaw;
        const CabinSeatPose seat = transitSeatPose(bx, bus->y, bz, byaw, bus->length, true, footRide.lookYaw);
        to.set(seat.x, seat.y, seat.z);
        q.setFromEuler(Euler(footRide.lookPitch, seat.yaw + footGlance, 0, Euler::YXZ));
        placed = true;
      }
    }
    if (!placed) {
      to.set(w->x, w->eyeY, w->z);
      q.setFromEuler(Euler(w->pitch, w->yaw + footGlance, 0, Euler::YXZ));
    }
    if (footRide.blend < 1.0) {
      footRide.blend = std::min(1.0, footRide.blend + dt / 0.35);
      const double k = footRide.blend * footRide.blend * (3.0 - 2.0 * footRide.blend);
      cam.position.copy(footRide.enterPos).lerp(to, k);
      cam.quaternion.copy(footRide.enterQuat).slerp(q, k);
    } else {
      cam.position.copy(to);
      cam.quaternion.copy(q);
    }
    cam.fov = input->zoom.fov(focusFov);
    cam.updateProjectionMatrix();
    return true;
  }

  // 2) Third-person spring-arm camera preventing clips through walls, cars, or terrain
  if (w && settings.footView == "behind") {
    const Vector3& head = headV.set(w->x, w->eyeY - 0.08, w->z);
    const double pitch = std::max(-1.1, std::min(0.55, w->pitch - 0.20));
    const double gy0 = w->yaw + footGlance;
    const double targetDist = 3.3 - 1.1 * w->focusBlend;
    const double dirX = std::sin(gy0) * std::cos(pitch);
    const double dirY = -std::sin(pitch);
    const double dirZ = std::cos(gy0) * std::cos(pitch);

    const bool checkOwnVeh = vehicle && def->kind != "pedestrian" && !tram && !aircraft;
    const double ownH = def->model == "car" || def->model == "motorcycle" ? 1.75 : 3.6;

    const auto obstructed = [&](double px, double py, double pz) -> bool {
      if (collider && collider->circleBlocked(px, std::max(w->y, py - 0.35), pz, 0.24)) return true;
      const double gy = footGround(px, pz, py + 1.0);
      if (std::isfinite(gy) && py < gy + 0.32) return true;
      if (checkOwnVeh && py < mpos[1] + ownH &&
          insideObbXZ(px, pz, mpos[0], mpos[2], vehicle->yaw, def->outline.front, def->outline.rear, def->outline.hw, 0.24)) {
        return true;
      }
      if (traffic) {
        for (const TrafficCar* c : traffic->cars) {
          if (!c) continue;
          if (std::abs(c->x - px) > 10.0 || std::abs(c->z - pz) > 10.0) continue;
          const double ch = c->bus ? 3.3 : 1.75;
          if (py < c->y + ch && insideObbXZ(px, pz, c->x, c->z, c->yaw, c->length * 0.5, c->length * 0.5, c->width * 0.5, 0.22)) {
            return true;
          }
        }
      }
      return false;
    };

    const SpringArmHit arm = solveSpringArm(head.x, head.y, head.z, dirX, dirY, dirZ, targetDist, 0.55, obstructed);
    // Asymmetric smoothing: pull forward quickly on obstruction, ease back out smoothly when clear
    const double rate = arm.dist < footArmDist ? 24.0 : 6.5;
    footArmDist += (arm.dist - footArmDist) * (1.0 - std::exp(-dt * rate));
    footArmDist = std::clamp(footArmDist, 0.55, targetDist);
    to.set(head.x + dirX * footArmDist, head.y + dirY * footArmDist, head.z + dirZ * footArmDist);
    const double gy = footGround(to.x, to.z, to.y + 1.0);
    if (std::isfinite(gy)) to.y = std::max(to.y, gy + 0.38);
    tmpM.lookAt(to, head, Vector3(0, 1, 0));
    q.setFromRotationMatrix(tmpM);
  } else if (w) {
    // 3) First-person camera: phase-locked head-bob, subtle strafe roll (<= 1.2 deg), smooth crouch & kerb spring
    const double bobY = -std::cos(w->bobPhase * 2.0) * 0.030 * w->bobAmp;
    const double bobRight = std::sin(w->bobPhase) * 0.015 * w->bobAmp;
    const double yawNow = w->yaw + footGlance;
    const double rx = std::cos(yawNow);
    const double rz = -std::sin(yawNow);
    to.set(w->x + rx * bobRight, w->eyeY + bobY, w->z + rz * bobRight);
    q.setFromEuler(Euler(w->pitch, yawNow, w->strafeRoll, Euler::YXZ));
  } else {
    to.copy(eyeWorld);
    if (def->model == "plane" && planeModel) q.copy(planeModel->root->quaternion);
    else q.copy(model().root->quaternion);
  }

  if (opens.blending()) {
    const double k = opens.blend();
    cam.position.copy(doorFrom.pos).lerp(to, k);
    cam.quaternion.copy(doorFrom.quat).slerp(q, k);
  } else if (doorT >= 0) {
    const double k = std::min(1.0, doorT / 0.6);
    cam.position.copy(doorFrom.pos).lerp(to, k);
    cam.quaternion.copy(doorFrom.quat).slerp(q, k);
  } else {
    cam.position.copy(to);
    cam.quaternion.copy(q);
  }
  cam.fov = input->zoom.fov(focusFov);
  cam.updateProjectionMatrix();
  return true;
}

void Game::footFigure() {
  const OnFoot* fw = walker.get();
  if (fw && !footRiding() && settings.footView == "behind" && doorT < 0) {
    const WeatherState& wn = weatherNow();
    const bool umbrella = rainOf(RainWeather{.kind = wn.kind, .intensity = wn.intensity}) > 0.2;
    const double crouchDrop = (EYE - fw->eyeHeight) * 0.52;
    figure->show(fw->x, fw->y - crouchDrop, fw->z, fw->bodyYaw, fw->distance, fw->speed > 0.22, time, umbrella);
  } else {
    figure->hide();
  }
}

void Game::footHud(HudState& hs, bool touch) {
  const OnFoot* w = walker.get();
  if (!w) return;
  const std::string& lang = settings.lang;

  // 1) Riding as a passenger aboard a live KVG tram or city bus
  if (footRiding()) {
    const bool isBus = footRide.kind == FootRide::Kind::Bus;
    std::string title = tr(isBus ? "busRide" : "rideSpeed", lang, {{"speed", jsRound(footRide.speed * 3.6)}});
    if (!footRide.lineRef.empty()) {
      title += " · " + tr("tramLineTo", lang, {{"line", footRide.lineRef}, {"to", footRide.lineTo}});
    }
    hs.navText = title;
    if (!footRide.nextStop.empty() && footRide.nextStopDist >= 0) {
      hs.navSub = tr("tramNextStop", lang, {{"name", footRide.nextStop}, {"d", std::max(0.0, jsRound(footRide.nextStopDist))}});
    } else {
      hs.navSub = "";
    }
    hs.navArrow = 0;
    hs.navActive = false;
    hs.tip = "";
    hs.tipAction = "";
    if (time < tipUntil) {
      hs.tip = tipText;
    } else if (footRide.canAlight) {
      hs.tip = tr(touch ? "rideGetOffTouch" : "rideGetOff", lang);
      hs.tipAction = "KeyG";
    } else if (footRide.stopRequested) {
      hs.tip = std::string("🔔 ") + tr(isBus ? "rideWaitBus" : "rideWait", lang);
    } else {
      hs.tip = tr(isBus ? "rideWaitBus" : "rideWait", lang);
      hs.tipAction = "KeyG";
    }
    return;
  }

  auto boardPrefix = [&]() -> std::string {
    if (footBoardLine.empty()) return "";
    return tr("tramLineTo", lang, {{"line", footBoardLine}, {"to", footBoardTo}}) + " · ";
  };

  // 2) Pedestrian walking in town
  if (def->kind == "pedestrian") {
    hs.navText = tr(w->running ? "footRunning" : "footWalking", lang, {{"speed", jsRound(w->speed * 3.6)}});
    hs.navSub = "";
    hs.navArrow = 0;
    hs.navActive = false;
    hs.tip = "";
    hs.tipAction = "";
    if (time < tipUntil) {
      hs.tip = tipText;
    } else if (footBoardTramId != 0) {
      hs.tip = boardPrefix() + tr(touch ? "footBoardTouch" : "footBoard", lang);
      hs.tipAction = "KeyG";
    } else if (footBoardBusId != 0) {
      hs.tip = boardPrefix() + tr(touch ? "footBusTouch" : "footBus", lang);
      hs.tipAction = "KeyG";
    } else if (footPole && signals->pedestrian(footPole->controller, footPole->group) == "red" && !signals->requested(footPole->controller)) {
      hs.tip = tr(touch ? "footButtonTouch" : "footButton", lang);
      hs.tipAction = "KeyG";
    } else if (walkCtl.waitingSignal) {
      hs.tip = tr("pedRequested", lang);
    } else if (time - walkSince < 12) {
      hs.tip = tr(touch ? "footHelpTouch" : "footHelp", lang);
    }
    return;
  }

  // 3) On foot beside player vehicle (Abfahrtkontrolle + doors/bonnet/boot + tyre/brake inspection + transit boarding)
  hs.navText = tr(w->allChecked() ? "checkDone" : "walkTitle", lang);
  std::string sub;
  for (const OnFoot::Progress& p : w->progress()) {
    if (!sub.empty()) sub += "  ";
    sub += tr(checkTextKey(p.id), lang) + " " + (p.done >= p.of ? std::string("✓") : p.of > 1 ? std::to_string(p.done) + "/" + std::to_string(p.of) : std::string("·"));
  }
  hs.navSub = sub;
  hs.navArrow = 0;
  hs.navActive = false;
  hs.tip = "";
  hs.tipAction = "";
  const std::optional<WalkHud> open = time < tipUntil ? std::nullopt : opens.walkHud(w, touch, lang, dynamic_cast<PlayerCar*>(&model()) != nullptr);
  if (time < tipUntil) {
    hs.tip = tipText;
  } else if (open) {
    hs.tip = open->tip;
    hs.tipAction = open->action;
  } else if (w->atDoor()) {
    hs.tip = tr(touch ? "getInTouch" : "getIn", lang);
    hs.tipAction = "KeyG";
  } else if (footBoardTramId != 0) {
    hs.tip = boardPrefix() + tr(touch ? "footBoardTouch" : "footBoard", lang);
    hs.tipAction = "KeyG";
  } else if (footBoardBusId != 0) {
    hs.tip = boardPrefix() + tr(touch ? "footBusTouch" : "footBus", lang);
    hs.tipAction = "KeyG";
  } else if (footPole && signals->pedestrian(footPole->controller, footPole->group) == "red" && !signals->requested(footPole->controller)) {
    hs.tip = tr(touch ? "footButtonTouch" : "footButton", lang);
    hs.tipAction = "KeyG";
  } else if (const std::string inspect = tyreInspectTip(*this, *w, lang); !inspect.empty()) {
    hs.tip = inspect;
  } else if (w->tooFar) {
    hs.tip = tr("tooFar", lang, {{"d", jsRound(std::hypot(w->x - mpos[0], w->z - mpos[2]))}});
  } else if (time - walkSince < 10) {
    hs.tip = tr(touch ? "walkHelpTouch" : "walkHelp", lang);
  }
}

// ------------------------------------------------- 3.0.0 live KVG tram & city bus boarding

void Game::scanBoardableTransit(const OnFoot& w) {
  footBoardTramId = 0;
  footBoardTramCar = 0;
  footBoardTramSide = 1;
  footBoardBusId = 0;
  footBoardLine.clear();
  footBoardTo.clear();

  double bestDist = 4.51;

  // 1) Live KVG trams (rail->vehicles)
  if (rail) {
    for (const std::unique_ptr<RailVehicle>& rv : rail->vehicles) {
      if (!rv || rv->player || !rv->consist || rv->cars.empty()) continue;
      if (std::abs(rv->speed) >= 1.2) continue;
      const std::vector<CarRole>& roles = carLayout(*rv->consist);
      for (size_t i = 0; i < rv->cars.size(); i++) {
        const RailCar& rc = rv->cars[i];
        const double carLen = i < roles.size() ? roles[i].len : rv->consist->carLen;
        const TransitDoorMatch m = matchTransitDoors(w.x, w.z, rc.x, rc.z, rc.yaw, carLen, rv->consist->width, rv->speed, rv->doorSide, false, 4.5, 1.2);
        if (m.found && m.dist < bestDist) {
          bestDist = m.dist;
          footBoardTramId = rv->id;
          footBoardTramCar = static_cast<int>(i);
          footBoardTramSide = m.side;
          footBoardBusId = 0;
          footBoardLine.clear();
          footBoardTo.clear();
          if (rv->line && rv->line->index >= 0 && static_cast<size_t>(rv->line->index) < rail->lines.size()) {
            footBoardLine = rail->lines[static_cast<size_t>(rv->line->index)].ref;
            footBoardTo = rail->lines[static_cast<size_t>(rv->line->index)].to;
          }
        }
      }
    }
  }

  // 2) Live city buses (traffic->cars with bus state)
  if (traffic) {
    for (const TrafficCar* c : traffic->cars) {
      if (!c || !c->bus) continue;
      if (std::abs(c->v) >= 1.2) continue;
      const double bx = c->drawn ? c->drawn->x : c->x;
      const double bz = c->drawn ? c->drawn->z : c->z;
      const double byaw = c->drawn ? c->drawn->yaw : c->yaw;
      const TransitDoorMatch m = matchTransitDoors(w.x, w.z, bx, bz, byaw, c->length, c->width, c->v, 1, true, 4.5, 1.2);
      if (m.found && m.dist < bestDist) {
        bestDist = m.dist;
        footBoardBusId = c->id;
        footBoardTramId = 0;
        footBoardLine.clear();
        footBoardTo.clear();
        if (c->bus->line) {
          footBoardLine = c->bus->line->ref;
          footBoardTo = c->bus->line->to;
        }
      }
    }
  }
}

bool Game::boardNearbyTransit() {
  OnFoot* w = walker.get();
  if (!w || footRiding()) return false;

  if (footBoardTramId != 0 && rail) {
    if (RailVehicle* rv = rail->byId(footBoardTramId); rv && !rv->cars.empty() && std::abs(rv->speed) < 1.2) {
      footRide = FootRide{};
      footRide.kind = FootRide::Kind::Tram;
      footRide.tramId = rv->id;
      footRide.tramCarIdx = std::clamp(footBoardTramCar, 0, static_cast<int>(rv->cars.size()) - 1);
      footRide.alightSide = footBoardTramSide != 0 ? footBoardTramSide : (rv->doorSide != 0 ? rv->doorSide : 1);
      footRide.lookYaw = 0;
      footRide.lookPitch = -0.04;
      footRide.blend = 0.0;
      footRide.enterPos.copy(app.camera->position);
      footRide.enterQuat.copy(app.camera->quaternion);
      footRide.lineRef = footBoardLine;
      footRide.lineTo = footBoardTo;
      footRide.canAlight = true;
      rail->keepId = rv->id;
      walkCtl.cancel();
      figure->hide();
      if (soundscape300) soundscape300->playDoor(true, true);
      if (audio) audio->click("door");
      return true;
    }
  }

  if (footBoardBusId != 0 && traffic) {
    if (TrafficCar* bus = findTrafficBusById(traffic.get(), footBoardBusId); bus && std::abs(bus->v) < 1.2) {
      footRide = FootRide{};
      footRide.kind = FootRide::Kind::Bus;
      footRide.busId = bus->id;
      footRide.alightSide = 1;
      footRide.lookYaw = 0;
      footRide.lookPitch = -0.04;
      footRide.blend = 0.0;
      footRide.enterPos.copy(app.camera->position);
      footRide.enterQuat.copy(app.camera->quaternion);
      footRide.lineRef = footBoardLine;
      footRide.lineTo = footBoardTo;
      footRide.canAlight = true;
      traffic->keepId = bus->id;
      walkCtl.cancel();
      figure->hide();
      if (soundscape300) soundscape300->playDoor(true, true);
      if (audio) audio->click("airDoor");
      return true;
    }
  }
  return false;
}

bool Game::alightOrRequestStop(bool force) {
  OnFoot* w = walker.get();
  if (!w || !footRiding()) return false;
  const std::string& lang = settings.lang;
  const bool isBus = footRide.kind == FootRide::Kind::Bus;

  // While moving, press stop-request bell ("Wagen haelt") for the next stop
  if (!force && !footRide.canAlight) {
    footRide.stopRequested = true;
    if (audio) audio->click(isBus ? "chime" : "bell");
    tipText = std::string("🔔 ") + tr(isBus ? "rideWaitBus" : "rideWait", lang);
    tipUntil = time + 4;
    return true;
  }

  // Find a safe alighting spot on the platform/pavement clear of tracks and traffic
  double vx = w->x, vy = w->y, vz = w->z, vyaw = w->yaw, vw = 2.4;
  int side = footRide.alightSide;

  if (footRide.kind == FootRide::Kind::Tram && rail) {
    if (const RailVehicle* rv = rail->byId(footRide.tramId); rv && !rv->cars.empty()) {
      const size_t ci = static_cast<size_t>(std::clamp(footRide.tramCarIdx, 0, static_cast<int>(rv->cars.size()) - 1));
      const RailCar& rc = rv->cars[ci];
      vx = rc.x;
      vy = rc.y;
      vz = rc.z;
      vyaw = rc.yaw;
      vw = rv->consist ? rv->consist->width : 2.4;
      if (rv->doorSide != 0) side = rv->doorSide;
    }
    if (rail->keepId == footRide.tramId) rail->keepId = 0;
  } else if (footRide.kind == FootRide::Kind::Bus && traffic) {
    if (const TrafficCar* bus = findTrafficBusById(traffic.get(), footRide.busId)) {
      vx = bus->drawn ? bus->drawn->x : bus->x;
      vy = bus->y;
      vz = bus->drawn ? bus->drawn->z : bus->z;
      vyaw = bus->drawn ? bus->drawn->yaw : bus->yaw;
      vw = bus->width > 0.5 ? bus->width : 2.55;
      side = 1;
    }
    if (traffic->keepId == footRide.busId) traffic->keepId = 0;
  }

  const auto isCarriageway = [this, vy](double px, double pz) {
    return app.world && app.world->surfaceAt(px, pz, vy + 2.0, hit) && hit.zone == 0;
  };
  const auto blockedWithRail = [this](double px, double py, double pz, double r) {
    if (collider && collider->circleBlocked(px, py, pz, r)) return true;
    if (rail && rail->touching(RailPlayer{px, py, pz, 0, r * 2.0, r * 2.0})) return true;
    return false;
  };

  const AlightSpot spot = findAlightSpot(
      vx, vy, vz, vyaw, vw, side, [this](double gx, double gz, double gyRef) { return footGround(gx, gz, gyRef); }, blockedWithRail, isCarriageway);

  w->x = spot.x;
  w->y = spot.y;
  w->z = spot.z;
  w->yaw = spot.yaw;
  w->pitch = -0.08;
  w->resetKinematics();
  footRide = FootRide{};
  footArmDist = 3.3;
  if (soundscape300) soundscape300->playDoor(false, true);
  if (audio) audio->click(isBus ? "airDoor" : "doorShut");
  return true;
}

void Game::stepFootRide(double dt) {
  OnFoot* w = walker.get();
  if (!w || !footRiding()) return;

  // Free look-around out the cabin windows (mouse, arrows, RMB Focus Zoom)
  const Input::Cam& cam = input->takeCam();
  const WalkMode mode = walkModeOf(settings.walkControls, inputMode == "touch");
  const Input::Walk want = input->walkInput(mode);
  footRide.lookYaw = std::clamp(footRide.lookYaw + cam.yaw + want.turn * 1.9 * dt, -2.6, 2.6);
  footRide.lookPitch = std::clamp(footRide.lookPitch + cam.pitch, -0.95, 0.75);
  const double targetFocus = want.focusZoom ? 1.0 : 0.0;
  w->focusBlend += (targetFocus - w->focusBlend) * (1.0 - std::exp(-dt * 10.0));

  // Sync live vehicle pose, route line, next stop, and alighting eligibility
  if (footRide.kind == FootRide::Kind::Tram) {
    RailVehicle* rv = rail ? rail->byId(footRide.tramId) : nullptr;
    if (!rv || rv->cars.empty()) {
      alightOrRequestStop(true);
      return;
    }
    const size_t ci = static_cast<size_t>(std::clamp(footRide.tramCarIdx, 0, static_cast<int>(rv->cars.size()) - 1));
    const RailCar& rc = rv->cars[ci];
    const std::vector<CarRole>& roles = carLayout(*rv->consist);
    const double len = ci < roles.size() ? roles[ci].len : 8.5;
    const CabinSeatPose seat = transitSeatPose(rc.x, rc.y, rc.z, rc.yaw, len, false, footRide.lookYaw);
    w->x = seat.x;
    w->y = rc.y;
    w->z = seat.z;
    w->yaw = seat.yaw;
    w->pitch = footRide.lookPitch;
    w->speed = std::abs(rv->speed);
    w->running = false;
    footRide.speed = std::abs(rv->speed);
    const bool wasCanAlight = footRide.canAlight;
    footRide.canAlight = std::abs(rv->speed) < 1.2 && (rv->doors > 0.05 || rv->dwell > 0 || std::abs(rv->speed) < 0.25);
    if (rv->doorSide != 0) footRide.alightSide = rv->doorSide;
    if (footRide.stopRequested && footRide.canAlight) {
      // Hold doors open slightly longer at requested stop so passenger can step out comfortably
      if (rv->dwell < 4.0) rv->dwell = 4.0;
      if (!wasCanAlight && audio) audio->click("chime");
    }
    if (rv->line && rv->line->index >= 0 && static_cast<size_t>(rv->line->index) < rail->lines.size()) {
      footRide.lineRef = rail->lines[static_cast<size_t>(rv->line->index)].ref;
      footRide.lineTo = rail->lines[static_cast<size_t>(rv->line->index)].to;
    }
    if (const std::optional<RailTraffic::NextStop> ns = rail->nextStop(*rv, 3000)) {
      footRide.nextStop = stopName(ns->path, ns->mark);
      footRide.nextStopDist = ns->dist;
    } else {
      footRide.nextStop.clear();
      footRide.nextStopDist = -1;
    }
    if (def->kind == "pedestrian" && vehicle) {
      vehicle->teleport(rc.x, rc.y, rc.z, rc.yaw);
      vehicle->getModelPosition(mpos.data());
    }
  } else if (footRide.kind == FootRide::Kind::Bus) {
    TrafficCar* bus = findTrafficBusById(traffic.get(), footRide.busId);
    if (!bus) {
      alightOrRequestStop(true);
      return;
    }
    const double bx = bus->drawn ? bus->drawn->x : bus->x;
    const double bz = bus->drawn ? bus->drawn->z : bus->z;
    const double byaw = bus->drawn ? bus->drawn->yaw : bus->yaw;
    const CabinSeatPose seat = transitSeatPose(bx, bus->y, bz, byaw, bus->length, true, footRide.lookYaw);
    w->x = seat.x;
    w->y = bus->y;
    w->z = seat.z;
    w->yaw = seat.yaw;
    w->pitch = footRide.lookPitch;
    w->speed = std::abs(bus->v);
    w->running = false;
    footRide.speed = std::abs(bus->v);
    const bool wasCanAlight = footRide.canAlight;
    footRide.canAlight = std::abs(bus->v) < 1.2 && (bus->bus->doors || bus->bus->dwell > 0 || std::abs(bus->v) < 0.25);
    if (footRide.stopRequested && footRide.canAlight) {
      if (bus->bus->dwell < 4.0) bus->bus->dwell = 4.0;
      if (!wasCanAlight && audio) audio->click("chime");
    }
    if (bus->bus->line) {
      footRide.lineRef = bus->bus->line->ref;
      footRide.lineTo = bus->bus->line->to;
    }
    footRide.nextStop.clear();
    footRide.nextStopDist = -1;
    if (bus->lane && stops) {
      const double frontS = bus->s + bus->length * 0.5;
      for (const BusStopOnLane& st : busStopsOn(*bus->lane)) {
        if (st.s >= frontS - 3.0) {
          const int place = stopPlaceOf(st.id);
          if (place >= 0 && static_cast<size_t>(place) < stops->places.size()) {
            footRide.nextStop = stops->places[static_cast<size_t>(place)].name;
            footRide.nextStopDist = std::max(0.0, st.s - frontS);
          }
          break;
        }
      }
    }
    if (def->kind == "pedestrian" && vehicle) {
      vehicle->teleport(bx, bus->y, bz, byaw);
      vehicle->getModelPosition(mpos.data());
    }
  }

  // E key inside cabin (in addition to G): alight at stop or ring stop-request bell
  const bool eNow = keys.contains("KeyE");
  if (eNow && !footEHeld) {
    footEHeld = true;
    alightOrRequestStop(false);
  } else if (!eNow) {
    footEHeld = false;
  }
}

// ------------------------------------------------- tap to walk, a step on foot

void Game::tapToWalk(double x, double z) {
  OnFoot* w = walker.get();
  if (!w || state != "drive" || doorT >= 0 || footRiding()) return;
  if (walkModeOf(settings.walkControls, inputMode == "touch") != "tap" || std::hypot(x - w->x, z - w->z) > 400) return;
  const double minX = std::min(x, w->x) - 30;
  const double minZ = std::min(z, w->z) - 30;
  const double maxX = std::max(x, w->x) + 30;
  const double maxZ = std::max(z, w->z) + 30;

  std::vector<FootRoad> roads;
  app.world->edgesInBox(minX, minZ, maxX, maxZ, [&roads](Edge& e) {
    if (!LaneGraph::drivable(e, false)) return;
    FootRoad r;
    r.pl = &e.pl;
    r.half = e.width / 2;
    r.swL = e.swL;
    r.swR = e.swR;
    for (const CrossingJson& c : e.xings) {
      if (c.k == XING_SIGNAL || c.k == XING_ZEBRA) r.xings.push_back(c.s);
      if (c.k == XING_SIGNAL && c.sc) {
        r.signalXings.push_back(FootSignalXing{.s = c.s, .controller = *c.sc, .group = c.g.value_or(0)});
      }
    }
    roads.push_back(std::move(r));
  });

  // Tap-to-Walk 2.0: gather signal poles and stopped cars for local obstacle steering
  std::vector<FootObstacle> obstacles;
  for (const PedPole& p : pedPoles) {
    if (p.x >= minX && p.x <= maxX && p.z >= minZ && p.z <= maxZ) obstacles.push_back({p.x, p.z, 0.14});
  }
  if (traffic) {
    for (const TrafficCar* c : traffic->cars) {
      if (!c || std::abs(c->v) > 0.5) continue;
      if (c->x >= minX && c->x <= maxX && c->z >= minZ && c->z <= maxZ) {
        obstacles.push_back({c->x, c->z, std::max(0.9, c->width * 0.55)});
      }
    }
  }
  const double refY = w->y;
  const auto blockedProbe = [this, refY](double px, double pz, double rad) {
    const double gy = footGround(px, pz, refY + 1.5);
    return !std::isfinite(gy) || (collider && collider->circleBlocked(px, gy, pz, rad));
  };
  walkCtl.goTo(planFootPath(w->x, w->z, x, z, roads, obstacles, blockedProbe));
}

void Game::stepWalk(double dt) {
  OnFoot* w = walker.get();
  if (!w) return;
  if (footRiding()) {
    stepFootRide(dt);
    return;
  }
  const Input::Cam& cam = input->takeCam();
  const WalkLook look{cam.yaw, cam.pitch, cam.right, cam.fwd};
  // (the way of walking chosen in the settings, a way being walked after a tap: game/walkmodes.ts)
  const WalkMode mode = walkModeOf(settings.walkControls, inputMode == "touch");
  const Input::Walk want = input->walkInput(mode);

  // Tap-to-Walk 2.0: hook for automatic pedestrian signal button press and green-light waiting
  WalkSignalHook sigHook;
  if (signals) {
    sigHook.state = [this](int ctrl, int grp) { return signals->pedestrian(ctrl, grp); };
    sigHook.requested = [this](int ctrl) { return signals->requested(ctrl); };
    sigHook.request = [this](int ctrl) { signals->request(ctrl); };
  }
  const double refY = w->y;
  const auto reactiveProbe = [this, refY](double px, double pz, double rad) {
    const double gy = footGround(px, pz, refY + 1.0);
    return !std::isfinite(gy) || (collider && collider->circleBlocked(px, gy, pz, rad));
  };

  const WalkStep step = walkCtl.step(dt, WalkIntent{want.fwd, want.side, want.turn, want.run}, WalkControl::At{w->x, w->z, w->yaw},
                                     look.yaw != 0 || look.pitch != 0, signals ? &sigHook : nullptr, reactiveProbe);
  if (walkCtl.signalJustRequested) {
    if (audio) audio->click("tick");
    tipText = tr("pedRequested", settings.lang);
    tipUntil = time + 4;
  }
  if (walkCtl.blocked) {
    walkCtl.blocked = false;
    tipText = tr("walk.blocked", settings.lang);
    tipUntil = time + 3;
  }
  WalkMove move;
  move.fwd = step.fwd;
  move.turn = step.turn;
  move.run = step.run;
  move.side = step.side;
  move.jump = want.jump;
  move.crouch = want.crouch;
  move.slow = want.slow;
  move.focusZoom = want.focusZoom;
  move.paceDelta = want.paceDelta;

  const OnFoot::Result r = w->update(
      dt, move, look, [this](double x, double z, double yRef) { return footGround(x, z, yRef); },
      [this](double x, double y, double z, double rad) { return collider->circleBlocked(x, y, z, rad); });
  if (r.step || r.landed) playFootstep(*w, r.landed);
  if (r.checked) {
    audio->click("tick");
    markers->update(w->spots);
    if (w->allChecked()) {
      tipText = tr("checkDone", settings.lang);
      tipUntil = time + 5;
    }
  }

  // When walking outside own vehicle (non-pedestrian start), also scan boardable transit/poles and handle E
  if (def->kind != "pedestrian") {
    footPole = poleInReach(pedPoles, w->x, w->z, 1.8);
    scanBoardableTransit(*w);
    const bool eNow = keys.contains("KeyE");
    if (eNow && !footEHeld) {
      footEHeld = true;
      if (footBoardTramId != 0 || footBoardBusId != 0) boardNearbyTransit();
      else if (footPole && !w->atDoor()) footAction();
    } else if (!eNow) {
      footEHeld = false;
    }
  }
}

// ------------------------------------------------- on foot, as a pedestrian

void Game::startPedestrian() {
  Vehicle& v = *vehicle;
  v.getModelPosition(mpos.data());
  const double yaw = v.yaw;
  const double rx = std::cos(yaw);
  const double rz = -std::sin(yaw);
  double x = mpos[0];
  double z = mpos[2];
  for (double d = 1.5; d <= 16; d += 0.5) {
    const double px = mpos[0] + rx * d;
    const double pz = mpos[2] + rz * d;
    const bool road = app.world->surfaceAt(px, pz, mpos[1] + 2, hit) && hit.zone == 0;
    const double y = footGround(px, pz, mpos[1] + 1);
    if (!road && std::isfinite(y) && !collider->circleBlocked(px, y, pz, 0.35)) {
      x = px;
      z = pz;
      break;
    }
  }
  auto w = std::make_unique<OnFoot>(std::nullopt, OnFoot::Start{x, footGround(x, z, mpos[1] + 1), z, yaw});
  w->runSpeed = settings.runSpeed / 3.6;
  w->resetKinematics();
  walker = std::move(w);
  walkSince = time;
  footRide = FootRide{};
  footBoardTramId = 0;
  footBoardBusId = 0;
  footArmDist = 3.3;
  footEHeld = false;
  footCrossing = nullptr;
  footOnRoad = false;
  footAlong = 0;
  cameraMode = "cockpit";
  input->resetLook(false, true);
  v.teleport(x, walker->y, z, yaw);
  v.getModelPosition(mpos.data());
}

void Game::stepFoot(double dt) {
  OnFoot* w = walker.get();
  if (!w) return;
  if (footRiding()) {
    stepFootRide(dt);
  } else {
    stepWalk(dt);
    // the game's vehicle stands where the person is: the camera, the map, the traffic keep to it
    vehicle->teleport(w->x, w->y, w->z, w->yaw);
    vehicle->getModelPosition(mpos.data());
  }
  rules->time += dt;
  signals->setWorldClock(gameNow(), plat::timezoneOffsetMin(gameNow()));
  signals->update(dt);

  const bool riding = footRiding();
  PlayerState player;
  player.x = w->x;
  player.y = w->y;
  player.z = w->z;
  player.yaw = w->yaw;
  player.speed = w->speed;
  player.length = riding ? 0.1 : 0.6;
  player.width = riding ? 0.1 : 0.6;
  player.onFoot = !riding;
  stepRail(dt, player, true);
  railBoxes.clear();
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
      railBoxes.push_back(b);
    }
  }
  traffic->obstacles.clear();
  for (PlayerState& b : railBoxes) traffic->obstacles.push_back(&b);
  traffic->update(dt, player);
  const std::string& lang = settings.lang;
  if (!riding) {
    for (const TrafficEvent& e : traffic->events) {
      if (e.type == "collision") rules->noteAt("pedHit", "fail", w->x, w->z, {}, 6);
      else if (e.type == "forcedBrake") rules->noteAt("pedForcedBrake", "major", w->x, w->z, {}, 10);
    }
    // a tram does not give way: whoever stands on its track is hit
    if (rail->touching(RailPlayer{player.x, player.y, player.z, player.yaw, player.length, player.width})) rules->noteAt("pedHit", "fail", w->x, w->z, {}, 6);
    footRules(dt, *w);
    // what is within reach: a button, a KVG tram at a stop, or a city bus at a stop
    footPole = poleInReach(pedPoles, w->x, w->z, 1.8);
    scanBoardableTransit(*w);
    // E key while walking (in addition to G): board transit or press pedestrian signal button
    const bool eNow = keys.contains("KeyE");
    if (eNow && !footEHeld) {
      footEHeld = true;
      footAction();
    } else if (!eNow) {
      footEHeld = false;
    }
  } else {
    footPole = nullptr;
    footBoardTramId = 0;
    footBoardBusId = 0;
  }
  if (failT < 0 && rules->failed()) {
    failT = time + 2.5;
    tipText = tr("pedHitTip", lang);
    tipUntil = time + 4;
  }
  if (failT > 0 && time > failT) finish();
}

void Game::footRules(double dt, OnFoot& w) {
  World& world = *app.world;
  const bool onRoad = world.surfaceAt(w.x, w.z, w.y + 1, hit) && hit.zone == 0 && hit.edge != nullptr;
  if (!onRoad || !hit.edge) {
    footOnRoad = false;
    footCrossing = nullptr;
    footAlong = std::max(0.0, footAlong - dt * 2);
    return;
  }
  const Edge& e = *hit.edge;
  // where along the road, and which crossing (if any) the person is on
  PolyProjection& pr = proj;
  projectOnPolyline(e.pl, w.x, w.z, pr);
  const CrossingJson* at = nullptr;
  const CrossingJson* near = nullptr;
  for (const CrossingJson& c : e.xings) {
    if (c.k != XING_SIGNAL && c.k != XING_ZEBRA && c.k != XING_UNMARKED) continue;
    const double d = std::abs(pr.s - c.s);
    if (d <= c.w / 2 + 1) at = &c;
    else if (d < 30 && (c.k == XING_SIGNAL || c.k == XING_ZEBRA)) near = &c;
  }
  const bool stepping = !footOnRoad;
  footOnRoad = true;
  if (stepping) {
    footCrossing = at;
    // onto the road against the red light (once green turns red on the way, one goes on – that is allowed)
    if (at && at->k == XING_SIGNAL && at->sc && signals->pedestrian(*at->sc, at->g.value_or(0)) == "red") rules->noteAt("pedRed", "major", w.x, w.z, {}, 15);
    // across the road a few steps from a crossing (or a light) that is not used
    else if (!at && near) rules->noteAt("pedCrossing", "minor", w.x, w.z, {}, 20);
  }
  // along the road rather than across it, where there is a pavement
  samplePolyline(e.pl, pr.s, smp);
  const double along = std::abs(std::cos(w.yaw) * -smp.tz + std::sin(w.yaw) * -smp.tx) * w.speed;
  footAlong += along * dt;
  if (footAlong > 25 && (e.swL > 0 || e.swR > 0)) {
    rules->noteAt("pedRoad", "minor", w.x, w.z, {}, 30);
    footAlong = 0;
  }
}

void Game::footAction() {
  const std::string& lang = settings.lang;
  // 1) Alight from tram/bus at stop or ring stop-request bell while moving
  if (footRiding()) {
    alightOrRequestStop(false);
    return;
  }
  // 2) Board a stopped/slow KVG tram or city bus (<= 4.5 m from doors, speed < 1.2 m/s)
  if (footBoardTramId != 0 || footBoardBusId != 0) {
    if (boardNearbyTransit()) return;
  }
  // 3) Press the pedestrian crossing push button
  if (footPole) {
    const PedPole& p = *footPole;
    const std::string st = signals->pedestrian(p.controller, p.group);
    if (st == "dark") tipText = tr("pedLightDark", lang);
    else if (st == "green") tipText = tr("pedLightGreen", lang);
    else {
      signals->request(p.controller);
      audio->click("tick");
      tipText = tr("pedRequested", lang);
    }
    tipUntil = time + 4;
  }
}

void Game::toggleLiveGeo() {
  if (liveGeoOn) {
    liveGeoOn = false;
    if (hud) {
      hud->liveOn = false;
      hud->message(tr("liveLocationOff", settings.lang));
    }
    if (state == "pause") resume();
    return;
  }
  if (!walker || !plat::geolocation()) {
    if (hud) hud->message(tr("myLocationNone", settings.lang));
    return;
  }
  liveGeoOn = true;
  liveGeoNext = 0;
  if (hud) hud->liveOn = true;
  if (state == "pause") resume();
  stepLiveGeo(0);
}

void Game::stepLiveGeo(double /*dt*/) {
  if (!liveGeoOn) return;
  if (!walker || footRiding()) {
    liveGeoOn = false;
    if (hud) hud->liveOn = false;
    return;
  }
  if (liveGeoBusy || time < liveGeoNext) return;
  liveGeoBusy = true;
  liveGeoNext = time + 3.0;
  [](Game* self) -> Task<void> {
    const WorldMetaJson& m = self->app.world->json.meta;
    const LocateResult r = co_await locate(MapBounds{m.minX, m.maxX, m.minZ, m.maxZ});
    self->liveGeoBusy = false;
    if (!self->liveGeoOn || !self->walker) co_return;
    if (!r.ok) {
      self->liveGeoOn = false;
      if (self->hud) {
        self->hud->liveOn = false;
        self->hud->message(tr(r.why == "outside" ? "myLocationOutside" : r.why == "denied" ? "myLocationDenied" : "myLocationNone", self->settings.lang));
      }
      co_return;
    }
    OnFoot& w = *self->walker;
    const double d = std::hypot(r.x - w.x, r.z - w.z);
    if (d > 80.0) {
      const double y = self->footGround(r.x, r.z, w.y + 4.0);
      if (std::isfinite(y)) {
        w.x = r.x;
        w.y = y;
        w.z = r.z;
        w.resetKinematics();
        self->walkCtl.cancel();
      }
    } else if (d > 1.5) {
      self->walkCtl.goTo({{r.x, r.z}});
    }
  }(this).detach();
}

}  // namespace fs
